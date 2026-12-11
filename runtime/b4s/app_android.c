/* B4S: the Android app's native side, in libmain.so (loaded by GameActivity, which is SDL's
 * SDLActivity; see app/ and runtime/CMakeLists.txt B4S_APP).
 *
 *  - The guest address window [32, 128) GiB is reserved as the library loads, before SDL, the
 *    GPU driver or anything else in the process can map there (the adb binaries do it first
 *    thing in main).
 *  - SDL_main, called by SDL on its own thread, sends stdout/stderr to B4S_LOG_FILE (the runtime
 *    and the renderer print their log there; LOG_* lines also go to logcat), changes to
 *    B4S_WORKDIR (basara.ini and the other relative paths), and runs the loader (b4s/loader.c)
 *    with the arguments GameActivity.getArguments() gave.
 *  - JNI: the on-screen controls (GameActivity.nativeSetTouchState), the in-game menu (B4S, 2026-12-07: its
 *    pause and switches, below) and the surface hook (SDLSurface.b4sNativeSurface), which hands the renderer
 *    each new ANativeWindow so it can make its swapchain again after a pause (gpu/shim/window.cpp). */
#include <android/log.h>
#include <android/native_window_jni.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void runtime_memory_reserve(void);                                  /* pcport/runtime_memory.c */
void runtime_pad_set_touch(uint32_t buttons, int lx, int ly, int rx, int ry); /* pcport/runtime_pad.c */
void runtime_pad_set_touch_port(int user);                          /* pcport/runtime_pad.c */
void b4s_lat_set_event_time(int64_t event_ns);                     /* b4s/input_latency.c */
void bbgpu_android_set_surface(void *native_window);                /* gpu/shim/window.cpp */
int b4s_loader_main(int argc, char **argv);                         /* b4s/loader.c */
void b4s_thread_budget_init(void);                                  /* b4s/thread_placement.c */
#ifdef B4S_PGO_GENERATE
void b4s_pgo_start(void); /* b4s/pgo_dump.c, in the instrumented build only (runtime/CMakeLists.txt B4S_PGO) */
#endif

#define TAG "B4S/app"

__attribute__((constructor)) static void reserve_guest_window(void) {
    __android_log_write(ANDROID_LOG_INFO, TAG, "libmain loaded: reserving the guest window [32, 128) GiB");
    runtime_memory_reserve(); /* exits with 21 (and a logcat line) when it can't */
}

__attribute__((visibility("default"))) int SDL_main(int argc, char *argv[]) {
    const char *log = getenv("B4S_LOG_FILE");
    if (log && *log) {
        const int fd = open(log, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
            close(fd);
        } else {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "cannot open the log %s: %s", log, strerror(errno));
        }
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    const char *dir = getenv("B4S_WORKDIR");
    if (dir && *dir && chdir(dir) != 0)
        fprintf(stderr, "B4S: cannot change to %s: %s\n", dir, strerror(errno));
    fprintf(stderr, "B4S: app start, %d arguments:", argc);
    for (int i = 0; i < argc; ++i) fprintf(stderr, " %s", argv[i]);
    fputc('\n', stderr);
    /* GameActivity.deviceInfo(): game mode, sustained performance, exclusive cores, refresh rates. */
    const char *device = getenv("B4S_DEVICE_INFO");
    if (device && *device) fprintf(stderr, "B4S: device: %s\n", device);
    __android_log_print(ANDROID_LOG_INFO, TAG, "starting the game (log: %s)", log && *log ? log : "logcat only");
#ifdef B4S_PGO_GENERATE
    /* B4S, 2026-12-10 (docs/research/pgo-thinlto-2026-12-10.md): the counters to <B4S_WORKDIR>/pgo. */
    b4s_pgo_start();
#endif
    /* B4S, 2026-12-06: B4S_THREAD_BUDGET sets the helper pools' sizes in the environment before the GPU starts
     * (docs/research/thread-budget.md); its start line goes to the log. */
    b4s_thread_budget_init();
    const int rc = b4s_loader_main(argc, argv);
    fprintf(stderr, "B4S: loader returned %d\n", rc);
    return rc;
}

/* GameActivity's on-screen controls: PS4 button bits, sticks 0..255 or -1 (not touched). */
JNIEXPORT void JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeSetTouchState(JNIEnv *env, jclass cls, jint buttons,
                                                                                    jint lx, jint ly, jint rx, jint ry) {
    (void)env;
    (void)cls;
    runtime_pad_set_touch((uint32_t)buttons, lx, ly, rx, ry);
}

/* B4S, 2026-12-10 (b4s/input_latency.h; docs/research/input-latency-2026-12-10.md): the time the input event that
 * follows on this thread happened (MotionEvent/KeyEvent event time, CLOCK_MONOTONIC ns): the touch state above, or a
 * gamepad key or axis SDL passes on next. The "Input latency:" line counts a press from there. */
JNIEXPORT void JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeNoteInputTime(JNIEnv *env, jclass cls, jlong event_ns) {
    (void)env;
    (void)cls;
    b4s_lat_set_event_time((int64_t)event_ns);
}

/* B4S, 2026-12-07: GameActivity's in-game menu (PauseMenu.java), in place of the ImGui one on Android. It opens from the
 * on-screen "MENU" button, or when L3+R3 on a gamepad or Insert on a keyboard asked for it (gpu/shim/bbport_overlay.cpp;
 * the activity polls nativeTakeMenuRequest). While it is open the game stands still at its flip (gpu/shim/window.cpp).
 * Its switches act at once: the cheat caves' flag bytes and the HUD minimal flag (b4s/loader.c), the performance
 * overlay (b4s/perf_android.c), a controller rescan; each change goes to the game's log as the ImGui menu's did. */
void bbgpu_android_set_menu_pause(int paused);                 /* gpu/shim/window.cpp */
int b4s_overlay_take_menu_request(void) __attribute__((weak));  /* gpu/shim/bbport_overlay.cpp */
void b4s_overlay_request_pad_rescan(void) __attribute__((weak)); /* gpu/shim/bbport_overlay.cpp */
unsigned char *b4s_cheat_flags(void) __attribute__((weak));     /* b4s/loader.c: NULL without patches-cheats.bin */
int b4s_cheat_set(int which, int mode) __attribute__((weak));   /* b4s/loader.c: the mode in force, -1 without it */
int b4s_cheat_trigger(void) __attribute__((weak));              /* b4s/loader.c: 1 with the trigger cave */
int b4s_cheat_invincible(void) __attribute__((weak));           /* b4s/loader.c: 1 with Kebal (B4S, 2026-12-11) */
unsigned char *b4s_lite_hud_flag(void) __attribute__((weak));   /* b4s/loader.c: NULL without patches-litehud.bin */
int b4s_lite_hud_parts(void) __attribute__((weak));
void b4s_hud_set(int on) __attribute__((weak));                 /* b4s/perf_android.c */
int b4s_hud_enabled(void) __attribute__((weak));
void b4s_avplayer_shutdown(int wait_ms) __attribute__((weak));  /* gpu/compat/avplayer_android.cpp */

#define MENU_CHEATS 4 /* B4S, 2026-12-11: + invincible ("Kebal") */
static const char *const menu_cheat_keys[MENU_CHEATS] = {"onehit", "basara", "drive", "invincible"};

/* A line in the game's log, written to its descriptor at once (the UI thread takes no stdio lock, as b4sNativeLog). */
static void menu_log(const char *line) {
    char buf[256];
    int n = snprintf(buf, sizeof buf, "%s\n", line);
    if (n <= 0) return;
    if (n >= (int)sizeof buf) n = (int)sizeof buf - 1;
    const ssize_t written = write(1, buf, (size_t)n);
    (void)written;
}

JNIEXPORT jboolean JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeTakeMenuRequest(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    return b4s_overlay_take_menu_request && b4s_overlay_take_menu_request() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeSetMenuPause(JNIEnv *env, jclass cls,
                                                                                  jboolean paused) {
    (void)env;
    (void)cls;
    menu_log(paused ? "Menu: open (the game waits)" : "Menu: closed");
    bbgpu_android_set_menu_pause(paused ? 1 : 0);
}

/* The cheats' modes, two bits each (onehit bits 0-1, basara 2-3, drive 4-5, invincible 6-7: 0 off, 1 on / Unlimited,
 * 2 Trigger), bit 8 when the cheat file has the trigger modes (B4S, 2026-12-09), bit 9 when it has Kebal (B4S,
 * 2026-12-11), or -1 when the cheat file is not in force. */
JNIEXPORT jint JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeCheats(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    unsigned char *flags = b4s_cheat_flags ? b4s_cheat_flags() : NULL;
    if (!flags) return -1;
    jint bits = b4s_cheat_trigger && b4s_cheat_trigger() ? 1 << 8 : 0;
    if (b4s_cheat_invincible && b4s_cheat_invincible()) bits |= 1 << 9;
    for (int k = 0; k < MENU_CHEATS; ++k) bits |= (jint)(__atomic_load_n(&flags[k], __ATOMIC_RELAXED) & 3) << (2 * k);
    return bits;
}

/* Sets one cheat's mode (0 off, 1 on / Unlimited, 2 Trigger; clamped to what the cheat and the file have). */
JNIEXPORT void JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeSetCheat(JNIEnv *env, jclass cls, jint which,
                                                                              jint mode) {
    (void)env;
    (void)cls;
    if (!b4s_cheat_set || which < 0 || which >= MENU_CHEATS) return;
    const int now = b4s_cheat_set(which, mode);
    if (now < 0) return;
    static const char *const mode_names[3] = {"off", "unlimited", "trigger"};
    char line[96];
    snprintf(line, sizeof line, "Menu: cheat %s = %d (%s, live)", menu_cheat_keys[which], now,
             which == 1 || which == 2 ? mode_names[now] : now ? "on" : "off");
    menu_log(line);
}

/* B4S, 2026-12-09 ("HUD minimal", docs/research/lite-edition-2026-12-09.md): the flag byte of patches-litehud.bin's
 * stubs (b4s/loader.c setup_lite_hud): its bits (1 dialog, 2 notice), or -1 when the file is not in force. */
JNIEXPORT jint JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeLiteHud(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    unsigned char *flag = b4s_lite_hud_flag ? b4s_lite_hud_flag() : NULL;
    return flag ? (jint)__atomic_load_n(flag, __ATOMIC_RELAXED) : -1;
}

/* One switch: on hides every part the file has (b4s_lite_hud_parts), off none; the stubs read the byte at each draw. */
JNIEXPORT void JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeSetLiteHud(JNIEnv *env, jclass cls, jboolean on) {
    (void)env;
    (void)cls;
    unsigned char *flag = b4s_lite_hud_flag ? b4s_lite_hud_flag() : NULL;
    if (!flag) return;
    const int bits = on && b4s_lite_hud_parts ? b4s_lite_hud_parts() : 0;
    __atomic_store_n(flag, (unsigned char)bits, __ATOMIC_RELAXED);
    char line[96];
    snprintf(line, sizeof line, "Menu: HUD minimal = %d (live; flag 0x%02x)", on ? 1 : 0, bits);
    menu_log(line);
}

JNIEXPORT jboolean JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeHudOn(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    return b4s_hud_enabled && b4s_hud_enabled() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeSetHud(JNIEnv *env, jclass cls, jboolean on) {
    (void)env;
    (void)cls;
    if (!b4s_hud_set) return;
    b4s_hud_set(on ? 1 : 0);
    menu_log(on ? "Menu: performance overlay = 1 (live)" : "Menu: performance overlay = 0 (live)");
}

/* B4S, 2026-12-09 (custom FPS lock, docs/research/fps-lock-2026-12-09.md): the in-game menu's "Batas FPS". The renderer
 * reads the cap at every flip and present (gpu/.../videoout/driver.cpp, vk_swapchain.cpp), so a new one acts at the next
 * frame; the thermal governor takes it as the player's lock (b4s/perf_android.c); `surface_rate` > 0 asks the panel for
 * a mode at that rate (gpu/shim/window.cpp: 40 -> 120 Hz), 0 withdraws the request (the system decides), below 0
 * leaves it as it is (frame generation's 60, an env.txt B4S_FRAME_RATE). */
unsigned bbgpu_frame_cap(void) __attribute__((weak));                /* gpu/.../videoout/driver.cpp */
void bbgpu_set_frame_cap(unsigned fps) __attribute__((weak));
void bbgpu_set_surface_frame_rate(float fps) __attribute__((weak));  /* gpu/shim/window.cpp */
void b4s_perf_set_user_cap(unsigned fps) __attribute__((weak));      /* b4s/perf_android.c */

/* The frame cap in force now (the player's lock, or the thermal governor's step under it); -1 without a renderer. */
JNIEXPORT jint JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeFrameCap(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    return bbgpu_frame_cap ? (jint)bbgpu_frame_cap() : -1;
}

JNIEXPORT void JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeSetFrameCap(JNIEnv *env, jclass cls, jint fps,
                                                                                 jfloat surface_rate) {
    (void)env;
    (void)cls;
    if (!bbgpu_set_frame_cap || fps < 0 || fps > 120) return;
    const unsigned before = bbgpu_frame_cap ? bbgpu_frame_cap() : 0;
    bbgpu_set_frame_cap((unsigned)fps);
    if (b4s_perf_set_user_cap) b4s_perf_set_user_cap((unsigned)fps);
    if (surface_rate >= 0.0f && bbgpu_set_surface_frame_rate) bbgpu_set_surface_frame_rate(surface_rate);
    char line[160];
    if (surface_rate > 0.0f)
        snprintf(line, sizeof line, "Menu: frame cap %u -> %d fps (live; surface frame rate %.0f)", before, (int)fps,
                 (double)surface_rate);
    else
        snprintf(line, sizeof line, "Menu: frame cap %u -> %d fps (live; surface frame rate %s)", before, (int)fps,
                 surface_rate < 0.0f ? "unchanged" : "left to the system");
    menu_log(line);
}

/* B4S, 2026-12-10 (FPSRATA, docs/research/fps-rata-2026-12-10.md): the in-game menu's "Otomatis" (B4S_FPS_AUTO's
 * controller, b4s/perf_android.c) up to `ceiling` with the surface asked for `surface_rate` (the ladder's panel mode; the
 * menu set the cap to the ceiling with nativeSetFrameCap first), or off (0: a fixed lock, which nativeSetFrameCap sets
 * after this). The monitor takes it within a second. */
void b4s_perf_set_fps_auto(unsigned ceiling, float surface_rate) __attribute__((weak)); /* b4s/perf_android.c */

JNIEXPORT void JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeSetFpsAuto(JNIEnv *env, jclass cls, jint ceiling,
                                                                                jfloat surface_rate) {
    (void)env;
    (void)cls;
    if (!b4s_perf_set_fps_auto || ceiling < 0 || ceiling > 120) return;
    b4s_perf_set_fps_auto((unsigned)ceiling, surface_rate);
    char line[128];
    if (ceiling > 0)
        snprintf(line, sizeof line, "Menu: frame rate Otomatis up to %d fps (live; surface frame rate %.0f)", (int)ceiling,
                 (double)surface_rate);
    else
        snprintf(line, sizeof line, "Menu: frame rate Otomatis off (a fixed lock)");
    menu_log(line);
}

/* B4S, 2026-12-11 (owner): the in-game menu's "2 pemain: sentuh + gamepad": 0 off, 1 or 2 the user the on-screen controls
 * play (the gamepad plays the other one); in force from the game's next pad read (pcport/runtime_pad.c touch_port). */
JNIEXPORT void JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeSetTouchPort(JNIEnv *env, jclass cls, jint user) {
    (void)env;
    (void)cls;
    runtime_pad_set_touch_port((int)user);
    char line[160];
    if (user == 1 || user == 2)
        snprintf(line, sizeof line, "Menu: 2 players (touch + gamepad) on (live): on-screen controls -> user %d, gamepad -> user %d",
                 (int)user, 3 - (int)user);
    else
        snprintf(line, sizeof line, "Menu: 2 players (touch + gamepad) off (live)");
    menu_log(line);
}

JNIEXPORT void JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeRescanPads(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    if (!b4s_overlay_request_pad_rescan) return;
    b4s_overlay_request_pad_rescan();
    menu_log("Menu: rescan controllers (at the game's next input sample)");
}

/* B4S, 2026-12-09: the game's process is about to be killed (GameSessionService.onTaskRemoved, GameActivity.onDestroy):
 * the movies' decoders given back first, as SDL's quit does (gpu/shim/bbgpu.cpp); waits up to 300 ms. */
JNIEXPORT void JNICALL Java_io_github_dezer04_b4s_GameActivity_nativeReleaseMedia(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    if (b4s_avplayer_shutdown) b4s_avplayer_shutdown(300);
}

/* B4S, 2026-12-02 (0.1.2): a line in the game's log from Java (GameActivity's lifecycle, SDLSurface's callbacks,
 * the UI thread watchdog), so a tester's log shows what Android did. Written to the log's descriptor at once (no
 * stdio lock a stuck thread could hold) and to logcat. */
JNIEXPORT void JNICALL Java_org_libsdl_app_SDLSurface_b4sNativeLog(JNIEnv *env, jclass cls, jstring line) {
    (void)cls;
    const char *text = line ? (*env)->GetStringUTFChars(env, line, NULL) : NULL;
    if (!text) return;
    char buf[2048];
    int n = snprintf(buf, sizeof buf, "B4S UI: %s\n", text);
    __android_log_write(ANDROID_LOG_INFO, TAG, text);
    (*env)->ReleaseStringUTFChars(env, line, text);
    if (n <= 0) return;
    if (n >= (int)sizeof buf) {
        n = (int)sizeof buf - 1;
        buf[n - 1] = '\n';
    }
    const ssize_t written = write(2, buf, (size_t)n);
    (void)written;
}

/* SDLSurface: the surface after surfaceChanged, null as surfaceDestroyed starts. */
JNIEXPORT void JNICALL Java_org_libsdl_app_SDLSurface_b4sNativeSurface(JNIEnv *env, jclass cls, jobject surface) {
    (void)cls;
    ANativeWindow *window = surface ? ANativeWindow_fromSurface(env, surface) : NULL; /* acquired */
    if (surface && !window) __android_log_write(ANDROID_LOG_ERROR, TAG, "no ANativeWindow for the new surface");
    bbgpu_android_set_surface(window);
}
