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
 *  - JNI: the on-screen controls (GameActivity.nativeSetTouchState) and the surface hook
 *    (SDLSurface.b4sNativeSurface), which hands the renderer each new ANativeWindow so it can
 *    make its swapchain again after a pause (gpu/shim/window.cpp). */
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
void bbgpu_android_set_surface(void *native_window);                /* gpu/shim/window.cpp */
int b4s_loader_main(int argc, char **argv);                         /* b4s/loader.c */
void b4s_thread_budget_init(void);                                  /* b4s/thread_placement.c */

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
