package io.github.dezer04.b4s;

import android.content.pm.ActivityInfo;
import android.os.Bundle;
import android.os.Process;
import android.system.Os;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.Toast;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/**
 * The game: SDL's activity running libmain.so (the loader as SDL_main, FEXCore, the PC port's
 * runtime and renderer, SDL3 and libadrenotools), with the on-screen controls on top.
 *
 * Before SDL starts the native side, this sets its environment (b4s/app_android.c,
 * b4s/vk_driver.c, the renderer's BB_* switches) and builds the loader's command line from the
 * files in /sdcard/B4S (AppFiles). A game read straight from the player's .pkg files gets the
 * reader's index and the packages' file descriptors (B4S_PKG_INDEX, B4S_PKG_FDS: b4s/pkgfs.c). It runs
 * in its own process (":game"), which ends with the game.
 *
 * B4S, 2026-12-07: the in-game menu (PauseMenu) opens over the held game from "≡ MENU", L3+R3 or Insert.
 * B4S, 2026-12-08 (docs/research/fitur-tambahan-2026-12-08.md): the save is backed up before the runtime starts
 * (SaveData.startBackup), GameSessionService keeps the process in memory while the game runs, and the touch controls take
 * the player's opacity, size and buzz (TouchLayout), changed live from the menu's Kontrol.
 * B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" (touchPort): the on-screen controls play one player and a gamepad
 * the other (runtime/pcport/runtime_pad.c touch_port), the controls staying on screen while the pad is used.
 */
public final class GameActivity extends SDLActivity implements TouchControlsView.Listener {
    private static final String TAG = "B4S";

    /** The on-screen controls (b4s/app_android.c -> pcport/runtime_pad.c): PS4 bits, sticks 0..255 or -1. */
    static native void nativeSetTouchState(int buttons, int lx, int ly, int rx, int ry);
    /**
     * B4S, 2026-12-10 (b4s/input_latency.h; docs/research/input-latency-2026-12-10.md): when the input event the native
     * side hears of next on this thread happened (MotionEvent/KeyEvent event time in ns, CLOCK_MONOTONIC): the touch state,
     * or the gamepad key or axis SDL passes on. The "Input latency:" line counts a press from there.
     */
    static native void nativeNoteInputTime(long eventNs);
    private boolean inputTimeReady = true;
    // B4S, 2026-12-07: the in-game menu (PauseMenu, b4s/app_android.c): whether L3+R3 or Insert asked for it, the game held
    // at its flip while it is open, the cheats' flag bytes (two bits each, onehit, basara, drive, invincible: 0 off, 1 on /
    // Unlimited, 2 Trigger; bit 8 when the file has Trigger, bit 9 when it has Kebal; -1 without the cheat file; B4S,
    // 2026-12-09: modes; 2026-12-11: Kebal), the performance overlay, a controller rescan.
    static native boolean nativeTakeMenuRequest();
    static native void nativeSetMenuPause(boolean paused);
    static native int nativeCheats();
    static native void nativeSetCheat(int which, int mode);
    // B4S, 2026-12-09: "HUD minimal" (AppFiles.LITE_HUD_PATCH): its flag's bits (-1 without the file), one switch.
    static native int nativeLiteHud();
    static native void nativeSetLiteHud(boolean on);
    static native boolean nativeHudOn();
    static native void nativeSetHud(boolean on);
    static native void nativeRescanPads();
    // B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" while playing (runtime_pad.c touch_port): 0 off, 1 or 2 the user the
    // on-screen controls play (the gamepad plays the other one).
    static native void nativeSetTouchPort(int user);
    // B4S, 2026-12-09 (custom FPS lock, FpsLock): the frame cap in force (-1 without a renderer) and a new lock while
    // playing, with the surface frame rate to ask the panel for (> 0), to withdraw (0) or to leave (< 0).
    static native int nativeFrameCap();
    static native void nativeSetFrameCap(int fps, float surfaceRate);
    // B4S, 2026-12-10 (agent FPSRATA): "Otomatis" up to a ceiling with the surface rate asked for it, or off (0).
    static native void nativeSetFpsAuto(int ceiling, float surfaceRate);
    // B4S, 2026-12-09: the movies' decoders given back before the process is killed (b4s/app_android.c).
    static native void nativeReleaseMedia();

    /** B4S, 2026-12-09: nativeReleaseMedia, if libmain is there (it waits up to 300 ms). */
    static void releaseMedia() {
        try {
            nativeReleaseMedia();
        } catch (Throwable t) {
            Log.w(TAG, "could not release the movie decoders", t);
        }
    }

    private TouchControlsView touch;
    private boolean nativeReady;
    private boolean leaving;
    // B4S, 2026-12-07: the in-game menu open now (or null), the game held for it (nativeSetMenuPause), and the layout
    // editor started from it (LayoutEditorActivity, in the launcher's process) over the held game.
    private PauseMenu pauseMenu;
    private boolean menuPaused, editingLayout;
    /** The GPU driver this game started with (AppFiles.effectiveDriver), for the menu's Umum. */
    private String driverInUse;
    /**
     * B4S, 2026-12-09 (custom FPS lock): what the start set that the in-game "Batas FPS" must respect: the game's own 30
     * fps mode (B4S_FPS30: the lock stays 30), and a surface frame rate the lock must not move (frame generation's 60, an
     * env.txt B4S_FRAME_RATE).
     */
    private boolean startFps30, surfaceRateFixed;
    /** B4S, 2026-12-10: env.txt's B4S_FPS_AUTO=1 (b4s/perf_android.c): a cap under the lock may be its step, not heat. */
    private boolean fpsAuto;
    /** B4S, 2026-12-10 (agent FPSRATA): "Otomatis" in force, its ceiling (the lock); 0: a fixed lock. */
    private int autoCeiling;
    /** The player's lock in force: B4S_FRAME_CAP as the game started (env.txt's line included), then the in-game menu's. */
    private int lockInForce = FpsLock.DEFAULT;
    /**
     * B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" in force (AppFiles.touchPort, env.txt's B4S_TOUCH_PORT, then the
     * in-game menu's): 0 off; 1 or 2, the player the on-screen controls play, the gamepad playing the other one. While on, a
     * gamepad never hides the on-screen controls (gamepadUsed).
     */
    private int touchPort;
    /** B4S, 2026-12-11: env.txt's B4S_TOUCH_PORT set this start's (a launcher change is then not taken in onResume). */
    private boolean touchPortFromEnv;
    /** B4S, 2026-12-11: the "Gamepad = Pemain N" notice shown for a pad present at the start (once). */
    private boolean startPadNotice;
    /** B4S, 2026-12-11: libmain has nativeSetTouchPort (false after an older one refused it once). */
    private boolean touchPortSwitch = true;
    /** B4S, 2026-12-10 (env.txt B4S_SHADER_PREPARE=1): the recipe's state at this start and the driver's cache folder. */
    private String shaderRecipe;
    private File shaderGpuDir;
    private static final int REQUEST_TOUCH_LAYOUT = 1;
    /** B4S, 2026-12-08: GameSessionService asked for (on the first resume, while the game is on screen). */
    private boolean sessionService;
    private final android.os.Handler menuPoll = new android.os.Handler(android.os.Looper.getMainLooper());

    @Override
    protected String[] getLibraries() {
        // SDL3 is linked into libmain.so (runtime/CMakeLists.txt B4S_APP).
        return new String[] {"main"};
    }

    /** The loader's arguments (b4s/loader.c); argv[0] is SDL's. */
    @Override
    protected String[] getArguments() {
        final List<String> a = new ArrayList<>();
        a.add(new File(AppFiles.bootDir(), "boot-linked.bin").getPath());
        a.add("--app0");
        a.add(AppFiles.app0Dir(this).getPath());
        a.add("--user");
        a.add(AppFiles.userDir().getPath());
        a.add("--import-names");
        a.add(new File(AppFiles.bootDir(), "import_names.txt").getPath());
        final File content = AppFiles.contentProfile();
        if (content != null) {
            a.add("--content-profile");
            a.add(content.getPath());
            if (content.equals(AppFiles.dlcProfile())) {
                a.add("--dlc-dir"); // the add-ons unpacked from the player's DLC packages
                a.add(AppFiles.dlcDir().getPath());
            }
        }
        final File patches = AppFiles.patchFile(this);
        if (patches != null) {
            a.add("--patches");
            a.add(patches.getPath());
        }
        a.add("--timeout");
        a.add("0"); // no watchdog in the app (the adb tests stop after 120 s by default)
        Log.i(TAG, "loader arguments: " + a);
        return a.toArray(new String[0]);
    }

    /** Always landscape, either way up. */
    @Override
    public void setOrientationBis(int w, int h, boolean resizable, String hint) {
        setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE);
    }

    private static void setenv(String key, String value) {
        try {
            Os.setenv(key, value, true);
        } catch (Exception e) {
            Log.w(TAG, "setenv " + key, e);
        }
    }

    /** The game's environment, read by the native side as it starts. env.txt comes last and wins. */
    private void prepareEnvironment() {
        final File data = AppFiles.dataDir();
        if (!AppFiles.userDir().isDirectory() && !AppFiles.userDir().mkdirs()) Log.w(TAG, "cannot create the user folder");
        if (!AppFiles.logDir().isDirectory() && !AppFiles.logDir().mkdirs()) Log.w(TAG, "cannot create the log folder");
        AppFiles.rotateLog();
        backUpSave();
        setenv("B4S_LOG_FILE", AppFiles.gameLog().getPath());
        setenv("B4S_WORKDIR", data.getPath());
        // The app's own files, for logs that must not stall on /sdcard (B4S_NGS2_LOG=1: ngs2.log); the
        // last run's sound graph log goes next to game.log as ngs2-prev.log.
        setenv("B4S_PRIVATE_DIR", getFilesDir().getPath());
        AppFiles.keepPrivateLog(this, "ngs2.log", "ngs2-prev.log");
        // B4S: the renderer's user folder (shader and pipeline caches). Its static initializer runs while
        // libmain loads, before any native code of ours, and an app process's cwd is "/": unset, this made
        // it create "/user" and abort on the read-only root. App-private storage is fast and always writable.
        // B4S, 2026-12-02: the phone's own driver gets caches of its own (gpu-system): a pipeline cache made by
        // Turnip is no use to it, and a tester's Qualcomm driver was the first to see one. Turnip keeps "gpu".
        driverInUse = AppFiles.effectiveDriver(this);
        // B4S, 2026-12-09: the G925 build keeps the screen's size in the renderer's backstop too (b4s_mali_surface.h;
        // AppFiles.maliSurfaceSafeDriver). env.txt's B4S_MALI_SURFACE comes later and wins.
        if (mali() && AppFiles.maliSurfaceSafeDriver(driverInUse)) setenv("B4S_MALI_SURFACE", "native");
        // B4S, 2026-12-09 (docs/research/mali-0x88-root-cause-2026-12-09.md): JimVulkan r10 imports the swapchain's dma-bufs
        // non-shareable, and SurfaceFlinger's first shade blur over our layer then lost the device (kbase 0x88, 9 ms after).
        // Imported COHERENT_LOCAL instead (b4s/kbase_import_hook.c), the owner's POCO X7 Pro took shade pulls at the full screen
        // size without a loss or artifacts ("uncached" stopped the loss too but flickered). env.txt's line still wins.
        if (mali() && AppFiles.jimVulkanR10(driverInUse)) setenv("B4S_KBASE_IMPORT", "local");
        final boolean systemDriver = AppFiles.DRIVER_SYSTEM.equals(driverInUse);
        final File gpuDir = new File(getFilesDir(), systemDriver ? "gpu-system" : "gpu");
        if (!gpuDir.isDirectory() && !gpuDir.mkdirs()) Log.w(TAG, "cannot create the GPU cache folder");
        setenv("BB_GPU_USER_DIR", gpuDir.getPath());
        // The last run's GPU stall note (b4s/gpu_stall.c), read by the launcher when that run ended.
        if (new File(getFilesDir(), "gpu_stall.txt").delete()) Log.i(TAG, "old GPU stall note removed");
        // B4S, 2026-12-02: the run after one that stalled the GPU records breadcrumbs (vk_breadcrumbs.cpp;
        // env.txt still decides, it comes last).
        final boolean stalledBefore = new File(CrashReport.dir(this), CrashReport.BREADCRUMBS_NEXT_RUN).delete();
        if (stalledBefore) {
            setenv("BB_BREADCRUMBS", "1");
            Log.i(TAG, "GPU breadcrumbs on for this run (the last one stalled the GPU)");
        }
        // B4S, 2026-12-07 ("lean", docs/research/cpu-per-draw-plan.md): the stream-reuse memo with 2048 slots, the
        // recorder's state dedup, and breadcrumbs per group of 16 draws (one per draw on the run after a GPU stall, so a
        // hang still names its draw). Poco X6, A-B-B-A: +7 % fps on Kualitas, +11 % on Super Ringan at a 60 fps limit;
        // GPU command thread -12 %, recorder -13 %, copies -65 %. env.txt's lines win.
        setenv("B4S_PM4_STREAM_REUSE", "1");
        setenv("B4S_STREAM_REUSE_SLOTS", "2048");
        setenv("BB_REC_DEDUP", "1");
        setenv("B4S_CRUMB_EVERY", stalledBefore ? "1" : "16");
        // The recompiled game code (tools/recomp/build_module.sh), when the APK carries it as librecomp.so:
        // the game's functions run natively, under FEX only what the module leaves out. env.txt can point
        // B4S_RECOMP at another module or turn it off (B4S_RECOMP=none).
        // Mode aman (the launcher's Settings): none, every function under FEX, for a phone the module crashes on.
        final File recomp = new File(getApplicationInfo().nativeLibraryDir, "librecomp.so");
        if (AppFiles.safeMode(this)) setenv("B4S_RECOMP", "none");
        else if (recomp.isFile()) setenv("B4S_RECOMP", recomp.getPath());
        // The boot image the loader reads: the bridge names exports from it and sends the game's libc string
        // functions to the phone's libc (without it, a bundled module only finds one next to librecomp.so).
        setenv("B4S_RECOMP_BOOT", new File(AppFiles.bootDir(), "boot-linked.bin").getPath());
        openPackages();
        // The GPU driver: the bundled Turnip (or the player's) through libadrenotools, whose hooks are
        // in nativeLibraryDir; without one, the phone's own driver (Vulkan 1.3 or newer is needed).
        try {
            final File driver = AppFiles.stageDriver(this);
            if (driver != null) {
                setenv("B4S_GPU_DRIVER", driver.getPath());
                setenv("B4S_GPU_HOOK_DIR", getApplicationInfo().nativeLibraryDir);
            }
        } catch (Exception e) {
            Log.e(TAG, "could not prepare the GPU driver", e);
            Toast.makeText(this, Lang.t(R.string.game_driver_failed, e.getMessage()), Toast.LENGTH_LONG).show();
        }
        // As the phone tests ran (tools/phone/run_gpu.sh, bench_battle.sh): no FSR (its libraries call the
        // system Vulkan loader directly, not the driver's copy), no RCAS sharpening (4 ms on an Adreno 710).
        setenv("BB_UPSCALER", "none");
        setenv("BB_RCAS", "0");
        if (AppFiles.gpuStats(this)) {
            setenv("B4S_GPU_STATS", "1");  // the GPU side's per-second line
            setenv("BB_FRAME_STATS", "1"); // the frame stall diagnostics
        }
        // The graphics preset's patch file (AppFiles.patchName), before anything asks for the game's render size.
        AppFiles.installPatchFile(this);
        // B4S, 2026-12-07 (agent CHEAT, docs/research/cheats.md): the cheats switched on at the start, written by the loader
        // into the caves' flag bytes; only with AppFiles.CHEAT_PATCH in the patch file (the in-game menu switches them later).
        if (AppFiles.cheatsInForce(this)) setenv("B4S_CHEATS", AppFiles.cheatsAtStart(this));
        // B4S, 2026-12-09: "HUD minimal" at the start (b4s/loader.c setup_lite_hud; the in-game menu switches it later).
        setenv("B4S_LITE_HUD", AppFiles.liteHudAtStart(this));
        // The menus' background movie target at the game's resolution (AppFiles.prepareMenuTargetMod).
        if (AppFiles.menuTarget(this)) {
            final File mods = AppFiles.prepareMenuTargetMod(this);
            if (mods != null) setenv("BB_MODS_DIR", mods.getPath());
        }
        // B4S, 2026-12-02 (0.1.2): "Kunci 30 FPS" is the cap alone (the game's time step stays variable, so it
        // keeps its speed below 30 fps); the game's own 30 fps mode (a fixed step) only as its own setting.
        final Map<String, String> envFile = AppFiles.readEnvFile();
        if (AppFiles.gameFps30(this)) {
            setenv("B4S_FPS30", "1");       // the game's own 30 fps mode on every screen (b4s/loader.c)
        }
        startFps30 = AppFiles.gameFps30(this) || "1".equals(envFile.get("B4S_FPS30"));
        surfaceRateFixed = envFile.containsKey("B4S_FRAME_RATE");
        // B4S, 2026-12-07 (agent SHADOW, docs/research/shadows-60fps-720p.md): "Batas FPS" 30 or 60 (AppFiles.frameCap).
        // 60 is a cap too: presents paced to 16.7 ms on a panel mode 60 divides; the game keeps its own choice per scene
        // (60: title, menus, the battle; 29.97: the battle preparation screens), and nothing forces B4S_FPS30.
        // B4S, 2026-12-09 (custom FPS lock, FpsLock, docs/research/fps-lock-2026-12-09.md): any lock from 15 to 60.
        final int cap = AppFiles.frameCap(this);
        setenv("B4S_FRAME_CAP", String.valueOf(cap)); // flips held to the cap and presents paced (videoout driver, swapchain)
        // The surface asks the panel for a mode the cap divides evenly, when it has one (the system takes the lowest such
        // mode: 30 and 60 -> 60 Hz, 40 -> 120, 45 -> 90, 20 -> 60); B4S, 2026-12-02: for 30 and 60 a panel without one is
        // left alone; B4S, 2026-12-09: for another lock no mode divides, the fastest mode (FpsLock.surfaceRate).
        final float[] rates = AppFiles.panelRates(this);
        // B4S, 2026-12-10 (agent FPSRATA, docs/research/fps-rata-2026-12-10.md): "Otomatis" asks for the ladder's own mode
        // (FpsLock.autoHome: 120 Hz on a 60/90/120 panel, where 30, 24 and 20 are all even), so its steps change the cap only.
        autoCeiling = AppFiles.fpsAuto(this) ? cap : 0;
        if (autoCeiling > 0) setenv("B4S_FPS_AUTO", "1");
        final float surfaceRate = autoCeiling > 0 ? FpsLock.autoSurfaceRate(rates, cap) : FpsLock.surfaceRate(rates, cap);
        if (surfaceRate > 0f) setenv("B4S_FRAME_RATE", FpsLock.hzValue(surfaceRate));
        else Log.i(TAG, "no display mode at a multiple of " + cap + " Hz: the surface frame rate is left to the system");
        // The thermal governor's steps need the refresh before the display reports it (b4s/perf_android.c gov_refresh_hz).
        final float panel = autoCeiling > 0 ? FpsLock.autoHome(rates, cap) : FpsLock.panelMode(rates, cap);
        final float panelHz = panel > 0f ? panel : AppFiles.panelRateNow(this);
        if (panelHz > 0f) setenv("B4S_PANEL_HZ", FpsLock.hzValue(panelHz));
        // B4S, 2026-12-10 (B4S_FPS_AUTO, docs/research/fps-auto-2026-12-10.md): every refresh rate, so the automatic step
        // under a 60 lock can ask for a mode it divides (40 -> 120 Hz) while the panel runs at 60 Hz.
        final String modes = FpsLock.modesValue(rates);
        if (!modes.isEmpty()) setenv("B4S_PANEL_MODES", modes);
        fpsAuto = autoCeiling > 0 || "1".equals(envFile.get("B4S_FPS_AUTO"));
        // B4S, 2026-12-11 (tester, POCO F4 Adreno 650, 1.1.1-dev14): "Turunkan FPS saat HP panas" always as 1 or 0. Only 1 was
        // passed, so on an Adreno 6xx (the runtime's default: on) the switch turned off did nothing. env.txt's line wins.
        setenv("B4S_THERMAL_GOV", AppFiles.thermalGovernor(this) ? "1" : "0");
        // B4S FRAMEGEN (FrameGenSetting, docs/research/frame-generation.md): the player's Lossless.dll and the switch;
        // libbloodframe.so is loaded only then (runtime/gpu/shim/b4s_framegen.cpp). The surface asks for 60 Hz
        // (or a multiple): the generated frames need refreshes between the real ones (a "30 fps" panel mode would
        // show none of them).
        if (FrameGenSetting.on(this)) {
            if (FrameGenSetting.blockedGpu(AppFiles.prefs(this).getString("gpu_name", ""))) {
                Log.w(TAG, "frame generation is on, but this GPU is too weak for it (FrameGenSetting.blockedGpu): off");
            } else if (FrameGenSetting.dll(this).isFile()) {
                setenv("B4S_FRAMEGEN", "1");
                setenv("B4S_FRAMEGEN_DLL", FrameGenSetting.dll(this).getPath());
                if (displayDivisibleBy(60)) setenv("B4S_FRAME_RATE", "60");
                surfaceRateFixed = true; // the in-game lock leaves frame generation's rate alone
            } else {
                Log.w(TAG, "frame generation is on but there is no Lossless.dll: off");
            }
        }
        // B4S, 2026-12-07: Ringan and Super Ringan cap the game's own 16x anisotropic filtering at 4x (Poco X6, Super
        // Ringan at a 60 fps limit: ~1 ms of GPU a frame less, ~+1 fps; texture_cache/sampler.cpp). env.txt's line wins.
        if (AppFiles.anisoCap4(this)) setenv("B4S_MAX_ANISO", "4");
        // B4S, 2026-12-08 (docs/research/opt-plan-final-2026-12-08.md step 2): Ringan and Super Ringan without the draw-prep
        // workers. Poco X6: process CPU -11 %, Super Ringan at a 60 fps limit +3..+7.5 % fps, fewer uneven frames. Kualitas
        // keeps them until an A/B on a hot phone (its GPU command thread nears 33 ms at a 1.9 GHz cap). env.txt wins.
        if (AppFiles.anisoCap4(this)) setenv("BB_PREP_WORKERS", "0");
        // B4S, 2026-12-10 (agent LOWEND, docs/research/lowend-2026-12-10.md): Kentang also uploads the per-frame vertex pages
        // once per decoder window instead of once per draw (fewer copies on the GPU command thread, and on a tiler fewer render
        // pass begins), and on a Mali puts the uploads still needed inside a pass in front of it (mali-lowend-2026-12-08.md
        // §1: passes -60 %, the X7 Pro's sprite passes -36 % of GPU time). Off in every other preset. env.txt wins.
        // B4S, 2026-12-10 (owner's decision, lowend-2026-12-10.md §11): Kentang also turns the selection memo on: it has no
        // draw-prep workers, the case native-engine-2026-12-10.md §11.3 recommends it for (GPU command thread -21 % on a
        // Mali-G57, -34 % on an Adreno 618; 0 differed in every check session). env.txt's B4S_SELECT_MEMO=0 turns it off.
        if (AppFiles.potato(this)) {
            setenv("BB_TBR_UPLOAD_ONCE", "1");
            if (mali()) setenv("BB_TBR_PREPASS", "1");
            setenv("B4S_SELECT_MEMO", "1");
        }
        // Step 5: frames released on the display's vsync on Adreno (a 121 Hz panel held 1 frame in 22 for 5 refreshes;
        // neutral at a 60 fps limit on the Poco). Malis (PanVK FIFO with its present thread) not tried yet. env.txt wins.
        if (!mali()) setenv("B4S_PACE_VSYNC", "1");
        // "Penajam gambar": Snapdragon GSR 1 into the swapchain image instead of the blit (vk_presenter.cpp).
        if (AppFiles.imageSharpener(this)) setenv("B4S_UPSCALE", "gsr");
        // "Mode latensi rendah": at most one frame between the game's flip and the display (shim/b4s_pacing.h).
        // B4S, 2026-12-08: also on a 5th-generation Mali with 6+ cores (DeviceInfo.bigNewMali), with FIFO kept. POCO X7 Pro
        // (Mali-G720 MC7, JimVulkan r10), Seimbang + shadows in battle: flips queued 0.55 -> 0.00, flip to screen 73 -> 48 ms
        // (246 ms in menus), 30 fps either way, no hang entering two battles (20261208-x7-lat-*).
        setenv("B4S_LOW_LATENCY", lowLatencyInForce() ? "1" : "0");
        // B4S, 2026-12-10 (agent INPUTLAT, docs/research/input-latency-2026-12-10.md): the mode in parts. A Mali older than the
        // G720 MC6 now gets it too, without the swapchain part (minimum images, MAILBOX): the hangs entering battles were with
        // that part on PanVK (a G52 with faux123, a G615 with JimVulkan r10); the flip hold, BB_FRAMES_AHEAD 1 and no
        // display-time hold never touch the swapchain or the driver. The Infinix G57 testers ran without the mode: flip to
        // screen 129-226 ms. env.txt wins (B4S_LOW_LATENCY_OFF= empty: every part).
        if (!lowLatencyPartsOff().isEmpty()) setenv("B4S_LOW_LATENCY_OFF", lowLatencyPartsOff());
        // B4S, 2026-12-11 (1.1.1-dev17, POCO X3 NFC): the read timing (B4S_INPUT_JIT, a part of low latency mode in libmain
        // since dev17) off until it is fixed there: on phones it never waited (the X3's "Input latency:" lines: waited 0.0 ms a
        // read, max 0.0, the whole session), and the tester's frozen on-screen controls came in the session with it on, never
        // with B4S_INPUT_JIT=0 (FrameGate 2 is the other half). The runtime's start line says "B4S_INPUT_JIT off
        // (B4S_INPUT_JIT=0)". env.txt wins: B4S_INPUT_JIT=1 turns it on.
        setenv("B4S_INPUT_JIT", "0");
        // B4S, 2026-12-07: Malis with PanVK hung entering battles with MAILBOX and the low-latency image count (a G52 with
        // faux123, a G615 with JimVulkan r10). FIFO without it, pixel shaders without subgroup operations and the driver's
        // own present thread played: the G615 23 minutes, 22-29 fps. env.txt wins.
        if (mali()) {
            setenv("B4S_PRESENT_MODE", "fifo");
            setenv("B4S_FRAG_SUBGROUP", "off");
            setenv("PANVK_ANDROID_PRESENT_THREAD", "1");
        }
        // B4S, 2026-12-07: Mesa's own shader cache in the app's cache folder. Without it Turnip and PanVK printed "Failed to
        // create /data/.cache for shader cache (Permission denied)---disabling": every start compiled the driver's shaders
        // again. env.txt wins.
        final File mesaCache = new File(getCacheDir(), "mesa_shader_cache");
        if (mesaCache.isDirectory() || mesaCache.mkdirs()) {
            setenv("MESA_SHADER_CACHE_DIR", mesaCache.getPath());
            setenv("MESA_SHADER_CACHE_MAX_SIZE", "512M");
        }
        // "Kualitas tekstur": the low-memory texture mode (video_core/texture_cache/tex_mem.h; env.txt's line wins).
        setenv("B4S_TEX_MEM", AppFiles.TEX_MEM_KEYS[AppFiles.texMemChoice(this)]);
        if (AppFiles.hud(this)) setenv("B4S_HUD", "1");
        // B4S, 2026-12-08 (quick win 3, GamepadButtons): the gamepad's buttons are pad.* lines in basara.ini, which the
        // runtime only reads through BB_CONFIG (runtime_pad.c load_bindings). The renderer's settings read the same file
        // either way (bbport_settings.cpp: the working folder's basara.ini). env.txt's line wins.
        if (AppFiles.configFile().isFile()) setenv("BB_CONFIG", AppFiles.configFile().getPath());
        // B4S, 2026-12-10 (ShaderPrepare, optimize plan M2-1): env.txt B4S_SHADER_PREPARE=1 puts the recipe made from the
        // player's own cache in force (the renderer's folder of this start: env.txt's BB_GPU_USER_DIR for a test); it is
        // refreshed from this driver's cache in the background once the game has loaded it (onCreate).
        if (ShaderPrepare.on(envFile)) {
            final String userDir = envFile.containsKey("BB_GPU_USER_DIR") ? envFile.get("BB_GPU_USER_DIR") : gpuDir.getPath();
            shaderRecipe = ShaderPrepare.applyEnv(this, new File(userDir), GameActivity::setenv);
            shaderGpuDir = gpuDir;
        }
        // B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" (AppFiles.touchPort; runtime/pcport/runtime_pad.c touch_port),
        // always as 0, 1 or 2. env.txt's line wins, and this activity follows it too (touchPort).
        setenv("B4S_TOUCH_PORT", String.valueOf(AppFiles.touchPort(this)));
        final int envTouchPort = AppFiles.touchPortFromEnv();
        touchPortFromEnv = envTouchPort >= 0;
        touchPort = touchPortFromEnv ? envTouchPort : AppFiles.touchPort(this);
        setenv("B4S_DEVICE_INFO", deviceInfo());
        for (Map.Entry<String, String> e : AppFiles.readEnvFile().entrySet()) {
            Log.i(TAG, "env.txt: " + e.getKey() + "=" + e.getValue());
            setenv(e.getKey(), e.getValue());
        }
        lockInForce = cap;
        try {
            if (envFile.containsKey("B4S_FRAME_CAP")) lockInForce = Integer.parseInt(envFile.get("B4S_FRAME_CAP").trim());
        } catch (NumberFormatException ignored) {
            // the runtime reads it as 0 then (no cap); the menu shows the launcher's
        }
    }

    /**
     * B4S, 2026-12-08 (quick win 5, SaveData.startBackup): the save backed up before the runtime starts, so the game is not
     * writing it; skipped when it did not change since the last such backup. It never stops the game from starting.
     */
    private void backUpSave() {
        if (!AppFiles.hasFileAccess()) return;
        final long start = android.os.SystemClock.uptimeMillis();
        try {
            final SaveData.Backup b = SaveData.startBackup();
            Log.i(TAG, b != null ? "save backed up to " + b.zip + " in " + (android.os.SystemClock.uptimeMillis() - start) + " ms"
                    : "save backup: none or unchanged");
        } catch (Exception e) {
            Log.w(TAG, "save backup before the start failed", e);
            SaveData.log("START-BACKUP FAILED " + e);
        }
    }

    /** The display offers a refresh rate that `fps` divides evenly (within 0.5 Hz). */
    private boolean displayDivisibleBy(int fps) {
        try {
            for (android.view.Display.Mode m : getDisplay().getSupportedModes()) {
                final float hz = m.getRefreshRate();
                final float n = Math.round(hz / fps);
                if (n >= 1 && Math.abs(hz - n * fps) < 0.5f) return true;
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "display modes: " + e);
        }
        return false;
    }

    /**
     * The game read straight from its .pkg files (GameSource read mode): the index the launcher made and the
     * packages opened through their picker grants, as descriptors this process keeps for the native reader
     * (base first, then the update: the index's order). The launcher checked them before starting; when one
     * cannot be opened the native side says so in the log and stops.
     */
    private void openPackages() {
        final GameSource source = GameSource.load(this);
        // B4S, 2026-12-11 (mixed source): game.log's line naming the source layout (b4s/pkgfs.c prints it), in every mode.
        setenv("B4S_GAME_SOURCE", source.layoutForLog());
        final boolean mixed = source.kind() == GameSource.Kind.MIXED;
        if (!mixed && (source.kind() != GameSource.Kind.PACKAGES || source.mode != io.github.dezer04.b4s.pkg.GamePreparer.MODE_READ)) {
            return;
        }
        final StringBuilder fds = new StringBuilder();
        // B4S, 2026-12-11 (mixed source): a side that is an extracted folder goes in as its path (the index's folder layer).
        final File[] folders = {source.baseLayerFolder(), source.updateLayerFolder()};
        final GameSource.Pkg[] pkgs = {source.base(), source.update()};
        for (int i = 0; i < 2; i++) {
            final GameSource.Pkg p = pkgs[i];
            if (p == null) {
                if (mixed && folders[i] != null) {
                    if (fds.length() > 0) fds.append(',');
                    fds.append(GameSource.sourcePath(folders[i]));
                }
                continue;
            }
            try {
                final android.os.ParcelFileDescriptor pfd = p.open(this);
                if (fds.length() > 0) fds.append(',');
                fds.append(pfd.detachFd());
            } catch (java.io.IOException e) {
                Log.e(TAG, "cannot open " + p.name, e);
                Toast.makeText(this, Lang.t(R.string.game_pkg_open_failed, p.name, e.getMessage()), Toast.LENGTH_LONG).show();
            }
        }
        setenv("B4S_PKG_INDEX", AppFiles.pkgIndex(this).getPath());
        setenv("B4S_PKG_FDS", fds.toString());
        // PKGFAST: Pengaturan › Data game › Cache data game (B4S_PKG_DISK_CACHE, _MB; docs/research/pkg-fast-read.md).
        GameCacheSetting.apply(this, GameActivity::setenv);
        Log.i(TAG, "game from its packages: index " + AppFiles.pkgIndex(this) + ", descriptors " + fds);
    }

    /**
     * What this phone offers for sustained performance, for the game log (b4s/app_android.c prints
     * B4S_DEVICE_INFO): the Android game mode, sustained performance mode, cores reserved for the
     * foreground app, the thermal status, the display's refresh rates.
     */
    private boolean mali() {
        return DeviceInfo.isMali(AppFiles.prefs(this).getString("gpu_name", null));
    }

    /**
     * "Mode latensi rendah" as the game gets it: the player's switch. B4S, 2026-12-10: on every GPU (before, off on every Mali
     * older than the G720 MC6); such a Mali leaves out the swapchain part (lowLatencyPartsOff).
     */
    private boolean lowLatencyInForce() {
        return AppFiles.lowLatency(this);
    }

    /** B4S, 2026-12-10: B4S_LOW_LATENCY_OFF's parts for this GPU: "swapchain" on a Mali older than the G720 MC6, else none. */
    private String lowLatencyPartsOff() {
        return AppFiles.lowLatencyPartsOff(AppFiles.prefs(this).getString("gpu_name", ""));
    }

    private String deviceInfo() {
        final StringBuilder s = new StringBuilder();
        s.append(android.os.Build.MANUFACTURER).append(' ').append(android.os.Build.MODEL)
                .append(", Android API ").append(android.os.Build.VERSION.SDK_INT)
                .append("; app ").append(BuildConfig.VERSION_NAME).append(" (").append(BuildConfig.VERSION_CODE).append(')')
                .append(BuildConfig.CPU_V80 ? ", ARMv8.0 build" : "") // B4S, 2026-12-10 (docs/research/armv80-2026-12-10.md)
                .append("; GPU driver: ").append(AppFiles.driverDescription(this))
                .append("; frame rate: ").append(AppFiles.frameRateDescription(this))
                .append("; thermal governor: ").append(AppFiles.thermalGovernorDescription(this)) // B4S, 2026-12-11
                .append("; graphics preset: ").append(AppFiles.presetDescription(this))
                .append("; cheats: ").append(AppFiles.cheatDescription(this))
                .append("; HUD minimal: ").append(AppFiles.liteHud(this) ? "on" : "off")
                .append("; texture quality: ").append(AppFiles.texMemDescription(this))
                .append("; anisotropy: ").append(AppFiles.anisoCap4(this) ? "4x cap (Ringan / Super Ringan)" : "the game's own")
                // B4S, 2026-12-10 (agent LOWEND): Kentang's renderer switches as set before env.txt (which wins)
                .append(AppFiles.potato(this) ? "; Kentang: BB_TBR_UPLOAD_ONCE=1" + (mali() ? ", BB_TBR_PREPASS=1" : "")
                        + ", B4S_SELECT_MEMO=1, BB_PREP_WORKERS=0" : "")
                .append("; image sharpener (Snapdragon GSR): ").append(AppFiles.imageSharpener(this) ? "on" : "off")
                .append("; 2 players (touch + gamepad): ") // B4S, 2026-12-11 (owner)
                .append(AppFiles.twoPlayerDescription(touchPort, touchPortFromEnv))
                .append("; low latency mode: ").append(lowLatencyInForce() ? "on" : "off")
                .append(lowLatencyInForce() && !lowLatencyPartsOff().isEmpty() ? " (without its " + lowLatencyPartsOff() + " part)" : "")
                .append(mali() ? " (Mali: FIFO, pixel shaders without subgroups, PanVK present thread)" : "")
                // B4S, 2026-12-11: the read timing off by the launcher until its fix (prepareEnvironment); env.txt's line wins
                .append("; read timing (B4S_INPUT_JIT): ").append(AppFiles.readEnvFile().containsKey("B4S_INPUT_JIT")
                        ? "env.txt B4S_INPUT_JIT=" + AppFiles.readEnvFile().get("B4S_INPUT_JIT")
                        : "off (B4S_INPUT_JIT=0, the launcher's until its fix)")
                .append("; frame generation: ").append(FrameGenSetting.description(this))
                .append("; surface: ").append(Lang.indonesian(AppFiles.DISPLAY_NAMES[AppFiles.display(this)])).append(surfaceNote());
        try {
            if (android.os.Build.VERSION.SDK_INT >= 31) {
                final android.app.GameManager gm = getSystemService(android.app.GameManager.class);
                final int mode = gm != null ? gm.getGameMode() : -1;
                final String[] names = {"unsupported", "standard", "performance", "battery", "custom"};
                s.append("; game mode ").append(mode >= 0 && mode < names.length ? names[mode] : String.valueOf(mode));
            }
        } catch (RuntimeException e) {
            s.append("; game mode ?");
        }
        try {
            final android.os.PowerManager pm = getSystemService(android.os.PowerManager.class);
            if (pm != null) {
                s.append("; sustained performance mode ").append(pm.isSustainedPerformanceModeSupported() ? "supported" : "no");
                s.append("; thermal status ").append(pm.getCurrentThermalStatus());
            }
        } catch (RuntimeException e) {
            s.append("; power manager ?");
        }
        try {
            s.append("; exclusive cores ").append(java.util.Arrays.toString(Process.getExclusiveCores()));
        } catch (RuntimeException e) {
            s.append("; exclusive cores none");
        }
        try {
            final android.view.Display d = getWindowManager().getDefaultDisplay();
            s.append("; display ").append(Math.round(d.getRefreshRate())).append(" Hz (modes");
            for (android.view.Display.Mode m : d.getSupportedModes()) {
                s.append(' ').append(m.getPhysicalWidth()).append('x').append(m.getPhysicalHeight())
                        .append('@').append(Math.round(m.getRefreshRate()));
            }
            s.append(')');
        } catch (RuntimeException e) {
            s.append("; display ?");
        }
        return s.toString();
    }

    /** B4S, 2026-12-10 (agent I18N): the launcher's language for this screen's texts (Lang). */
    @Override
    protected void attachBaseContext(android.content.Context base) {
        super.attachBaseContext(Lang.wrap(base));
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        prepareEnvironment();
        super.onCreate(savedInstanceState);
        org.libsdl.app.SDLSurface.b4sLog("onCreate (" + (savedInstanceState != null ? "recreated by Android" : "new") + ")");
        startWatchdog();
        nativeReady = !SDLActivity.mBrokenLibraries;
        if (nativeReady && shaderGpuDir != null) ShaderPrepare.start(this, AppFiles.app0Dir(this), shaderGpuDir, shaderRecipe);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // env.txt B4S_SUSTAINED=1 (A/B): the system's sustained performance mode, where the phone
        // supports it (flat clocks for long sessions instead of peaks that throttle).
        if ("1".equals(AppFiles.readEnvFile().get("B4S_SUSTAINED"))) {
            getWindow().setSustainedPerformanceMode(true);
            Log.i(TAG, "sustained performance mode requested");
        }
        applyDisplayResolution();
        // B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" has the on-screen controls whatever "Tombol sentuh di layar" says.
        if (AppFiles.touchControls(this) || touchPort > 0) addTouchControls();
        watchPads();
        padUnbufferedStart();
    }

    // --- B4S, 2026-12-11 (docs/research/input-latency-2026-12-11.md): a gamepad's moves at once -------------------------

    private boolean padUnbuffered;

    /**
     * A gamepad's sticks, analog triggers and hat (the D-pad of most Bluetooth and USB pads) reach the app as MotionEvent
     * moves of the joystick source, which Android batches like a finger's moves: ViewRootImpl hands them over at the next
     * display frame's input callback, up to one refresh (16.7 ms at 60 Hz, 8.3 ms at 120 Hz) after they arrived.
     * Unbuffered dispatch for the joystick source class (View.requestUnbufferedDispatch(int), API 30, the app's minimum)
     * on the view with the focus (SDL's surface, where those moves go; Android takes a non-pointer class from the focused
     * chain) and on the window's root: every move goes through SDL into the pad state the game reads as it arrives. Buttons
     * are key events, never batched: no change there. Again whenever the focus moves (a dialog's return). env.txt
     * B4S_PAD_UNBUFFERED=0: batched as before.
     */
    private void padUnbufferedStart() {
        padUnbuffered = !"0".equals(AppFiles.readEnvFile().get("B4S_PAD_UNBUFFERED"));
        org.libsdl.app.SDLSurface.b4sLog("gamepad moves: " + (padUnbuffered
                ? "unbuffered (each stick, trigger and hat move at once; env.txt B4S_PAD_UNBUFFERED=0: batched)"
                : "batched to the display frame (B4S_PAD_UNBUFFERED=0)"));
        if (!padUnbuffered) return;
        final View root = getWindow().getDecorView();
        root.getViewTreeObserver().addOnGlobalFocusChangeListener((oldFocus, newFocus) -> padUnbufferedApply());
        padUnbufferedApply();
    }

    private void padUnbufferedApply() {
        if (!padUnbuffered) return;
        final View root = getWindow().getDecorView();
        final View focus = root.findFocus();
        if (mSurface != null) mSurface.requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_JOYSTICK);
        if (focus != null && focus != mSurface) focus.requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_JOYSTICK);
        root.requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_JOYSTICK);
    }

    /** The on-screen controls over the game (B4S, 2026-12-11: from onCreate, or when the in-game menu turns "2 pemain" on). */
    private void addTouchControls() {
        if (mLayout == null || touch != null) return;
        touch = new TouchControlsView(this, this);
        touch.setSwapConfirm(AppFiles.swapConfirm(this));
        // B4S, 2026-12-07: the player's layout (Pengaturan › Kontrol › Edit layout tombol); none: every control as before.
        touch.setLayout(TouchLayout.load(this));
        // B4S, 2026-12-10: moves at once, not once a display frame (env.txt B4S_TOUCH_UNBUFFERED=0: as before).
        touch.setUnbufferedDispatch(!"0".equals(AppFiles.readEnvFile().get("B4S_TOUCH_UNBUFFERED")));
        applyTouchComfort();
        mLayout.addView(touch, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
    }

    // --- B4S, 2026-12-10 (agent GAMEPAD, docs/research/gamepad-otg-2026-12-10.md): gamepads connecting -----------------

    private android.hardware.input.InputManager.InputDeviceListener padWatch;
    /** The gamepads and joysticks seen, by device id: name, vendor and product, for the line and the notice when one goes. */
    private final java.util.HashMap<Integer, Object[]> pads = new java.util.HashMap<>();

    /**
     * Every gamepad or joystick Android knows, in the game's log as it connects and goes (with what SDL and the runtime's
     * mapping need: vendor and product, sources, standard or numbered keys, axes), and a short notice for a pad plugged in or
     * taken away while playing. The runtime's own line ("Runtime: controller connected") says how SDL mapped it.
     */
    private void watchPads() {
        final android.hardware.input.InputManager im = getSystemService(android.hardware.input.InputManager.class);
        if (im == null) return;
        for (int id : im.getInputDeviceIds()) padAdded(im.getInputDevice(id), false);
        padWatch = new android.hardware.input.InputManager.InputDeviceListener() {
            @Override
            public void onInputDeviceAdded(int deviceId) {
                padAdded(im.getInputDevice(deviceId), true);
            }

            @Override
            public void onInputDeviceRemoved(int deviceId) {
                final Object[] pad = pads.remove(deviceId);
                if (pad == null) return;
                // A USB pad SDL's HIDAPI driver opens (env.txt SDL_JOYSTICK_HIDAPI=1: Xbox, PlayStation, Switch pads, once
                // the player allowed the USB access) leaves Android's input devices while it stays plugged in: no
                // "disconnected" notice for it. Checked a little later, when an unplugged device has left the USB list too.
                menuPoll.postDelayed(() -> {
                    final boolean stillPlugged = usbAttached((Integer) pad[1], (Integer) pad[2]);
                    org.libsdl.app.SDLSurface.b4sLog("gamepad disconnected: \"" + pad[0] + "\" (device " + deviceId + ")"
                            + (stillPlugged ? "; the USB device is still attached (SDL's HIDAPI driver took it over)" : ""));
                    if (!stillPlugged && !leaving && !isFinishing()) {
                        Toast.makeText(GameActivity.this, Lang.t(R.string.game_pad_disconnected, (String) pad[0]),
                                Toast.LENGTH_SHORT).show();
                    }
                }, 700);
            }

            @Override
            public void onInputDeviceChanged(int deviceId) {
                if (!pads.containsKey(deviceId)) padAdded(im.getInputDevice(deviceId), true);
            }
        };
        im.registerInputDeviceListener(padWatch, menuPoll);
    }

    private void padAdded(InputDevice d, boolean whilePlaying) {
        if (d == null || d.isVirtual() || !fromGamepad(d.getSources()) || pads.containsKey(d.getId())) return;
        pads.put(d.getId(), new Object[] {d.getName(), d.getVendorId(), d.getProductId()});
        org.libsdl.app.SDLSurface.b4sLog("gamepad " + (whilePlaying ? "connected: " : "present at the start: ") + describePad(d)
                + (touchPort > 0 ? "; " + twoPlayerLine() : ""));
        if (!d.isExternal() || leaving || isFinishing()) return;
        if (touchPort > 0 && (whilePlaying || !startPadNotice)) {
            // B4S, 2026-12-11 (owner): "2 pemain": which player the pad plays, for one connected now or the first at the start.
            // With other pads known, the one pressed first plays (runtime_pad.c current_gamepad).
            startPadNotice = true;
            Toast.makeText(this, Lang.t(pads.size() > 1 ? R.string.game_pad_player_one : R.string.game_pad_player,
                    3 - touchPort), Toast.LENGTH_SHORT).show();
        } else if (whilePlaying) {
            Toast.makeText(this, Lang.t(R.string.game_pad_connected, d.getName()), Toast.LENGTH_SHORT).show();
        }
    }

    /** B4S, 2026-12-11 (owner): "2 pemain" in game.log: the user of each input (the runtime's line names the pad it took). */
    private String twoPlayerLine() {
        return "2 players (touch + gamepad): " + AppFiles.twoPlayerDescription(touchPort, false)
                + (pads.size() > 1 ? "; " + pads.size() + " pads known: one plays, the one pressed first" : "");
    }

    /** A USB device with this vendor and product is attached (UsbManager's list needs no permission). */
    private boolean usbAttached(int vendor, int product) {
        if (vendor == 0 && product == 0) return false;
        try {
            final android.hardware.usb.UsbManager usb = getSystemService(android.hardware.usb.UsbManager.class);
            if (usb == null) return false;
            for (android.hardware.usb.UsbDevice u : usb.getDeviceList().values()) {
                if (u.getVendorId() == vendor && u.getProductId() == product) return true;
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "USB device list", e);
        }
        return false;
    }

    /**
     * One pad for the log: "name" (vendor, product, external or built in, its sources; keys: A/B/X/Y or numbered
     * BUTTON_n, L2/R2 keys; its joystick axes; controller number). A pad without A/B/X/Y but with numbered keys is the
     * generic USB kind SDL has no mapping for (runtime/pcport/pad_automap.h).
     */
    private static String describePad(InputDevice d) {
        final StringBuilder s = new StringBuilder();
        final int src = d.getSources();
        s.append('"').append(d.getName()).append('"').append(String.format(java.util.Locale.ROOT, " (vendor 0x%04x, product 0x%04x",
                d.getVendorId(), d.getProductId())).append(d.isExternal() ? ", external" : ", built in").append("; sources");
        if ((src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD) s.append(" gamepad");
        if ((src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) s.append(" joystick");
        if ((src & InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD) s.append(" dpad");
        if ((src & InputDevice.SOURCE_KEYBOARD) == InputDevice.SOURCE_KEYBOARD) s.append(" keyboard");
        final int[] keys = {KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_BUTTON_B, KeyEvent.KEYCODE_BUTTON_X,
                KeyEvent.KEYCODE_BUTTON_Y, KeyEvent.KEYCODE_BUTTON_L2, KeyEvent.KEYCODE_BUTTON_R2, KeyEvent.KEYCODE_BUTTON_1,
                KeyEvent.KEYCODE_BUTTON_2, KeyEvent.KEYCODE_BUTTON_3, KeyEvent.KEYCODE_BUTTON_4, KeyEvent.KEYCODE_BUTTON_5,
                KeyEvent.KEYCODE_BUTTON_6, KeyEvent.KEYCODE_BUTTON_7, KeyEvent.KEYCODE_BUTTON_8, KeyEvent.KEYCODE_BUTTON_9,
                KeyEvent.KEYCODE_BUTTON_10, KeyEvent.KEYCODE_BUTTON_11, KeyEvent.KEYCODE_BUTTON_12, KeyEvent.KEYCODE_BUTTON_13,
                KeyEvent.KEYCODE_BUTTON_14, KeyEvent.KEYCODE_BUTTON_15, KeyEvent.KEYCODE_BUTTON_16};
        final boolean[] has = d.hasKeys(keys);
        int numbered = 0;
        for (int i = 6; i < keys.length; i++) if (has[i]) numbered++;
        s.append("; keys: ").append(has[0] || has[1] || has[2] || has[3] ? "A/B/X/Y" : "no A/B/X/Y");
        if (numbered > 0) s.append(", numbered BUTTON_n x").append(numbered);
        if (has[4] || has[5]) s.append(", L2/R2 keys");
        s.append("; axes");
        final java.util.ArrayList<Integer> seen = new java.util.ArrayList<>();
        for (InputDevice.MotionRange r : d.getMotionRanges()) {
            if ((r.getSource() & InputDevice.SOURCE_CLASS_JOYSTICK) == 0 || seen.contains(r.getAxis())) continue;
            seen.add(r.getAxis());
            s.append(' ').append(MotionEvent.axisToString(r.getAxis()).replace("AXIS_", ""));
        }
        if (seen.isEmpty()) s.append(" none");
        return s.append("; controller ").append(d.getControllerNumber()).append("; device ").append(d.getId()).append(')').toString();
    }

    // --- B4S, 2026-12-08 (quick win 1): the touch controls' opacity, size and buzz ---------------------------------------

    /** The saved ones (TouchLayout.OPACITY_KEY, SCALE_KEY, HAPTICS_KEY) onto the controls. */
    private void applyTouchComfort() {
        if (touch == null) return;
        touch.setOpacity(TouchLayout.opacity(this) / 100f);
        touch.setScale(TouchLayout.scale(this) / 100f);
        touch.setHaptics(TouchLayout.haptics(this));
        touch.setCameraSwipe(TouchLayout.cameraSwipe(this));
        setTouchFloatNow(TouchLayout.floatStick(this));
    }

    /**
     * B4S, 2026-12-11: "Stik kiri mengambang" in force (-1 before the first) and whether game.log has said so: the controls
     * are made in onCreate, before the native side has the log (a line then reaches logcat only), so the first line waits
     * for the surface view's first layout (noteTouchFloat); a change after that is logged at once.
     */
    private int floatInForce = -1;
    private boolean floatNoted;

    private void setTouchFloatNow(boolean on) {
        if (touch == null) return;
        touch.setFloatStick(on);
        final int now = on ? 1 : 0;
        if (floatInForce == now) return;
        floatInForce = now;
        if (floatNoted) org.libsdl.app.SDLSurface.b4sLog("touch: floating left stick " + (on ? "on" : "off"));
    }

    private void noteTouchFloat() {
        if (floatNoted || floatInForce < 0) return;
        floatNoted = true;
        org.libsdl.app.SDLSurface.b4sLog("touch: floating left stick " + (floatInForce == 1 ? "on" : "off"));
    }

    /** B4S, 2026-12-11: "Stik kiri mengambang" from the in-game menu's Kontrol, at once and for the next start. */
    void setTouchFloat(boolean on) {
        setTouchFloatNow(on);
        AppFiles.freshPrefs(this).edit().putBoolean(TouchLayout.FLOAT_KEY, on).commit();
    }

    /** The in-game menu's Kontrol, while a slider moves: the controls follow; `save`: written for the next start too. */
    void setTouchOpacity(int percent, boolean save) {
        if (touch != null) touch.setOpacity(percent / 100f);
        if (save) AppFiles.freshPrefs(this).edit().putInt(TouchLayout.OPACITY_KEY, percent).commit();
    }

    void setTouchScale(int percent, boolean save) {
        if (touch != null) touch.setScale(percent / 100f);
        if (save) AppFiles.freshPrefs(this).edit().putInt(TouchLayout.SCALE_KEY, percent).commit();
    }

    void setTouchHaptics(boolean on) {
        if (touch != null) touch.setHaptics(on);
        AppFiles.freshPrefs(this).edit().putBoolean(TouchLayout.HAPTICS_KEY, on).commit();
    }

    /** B4S, 2026-12-08: "Geser layar untuk kamera" from the in-game menu's Kontrol. */
    void setTouchCamera(boolean on) {
        if (touch != null) touch.setCameraSwipe(on);
        AppFiles.freshPrefs(this).edit().putBoolean(TouchLayout.CAMERA_KEY, on).commit();
    }

    /**
     * Display Resolution: the surface gets that many lines and the compositor stretches it to the
     * screen for free, so the swapchain and the presenter's passes cost less GPU time (the renderer
     * draws the game at its own resolution, set by the resolution patch).
     * B4S, 2026-12-09 (docs/research/fit-stretch-2026-12-09.md): the view always fills the window, as SDL made it; only the
     * buffer's shape differs (surfaceSize). "Pas": the screen's shape, the presenter letterboxes the 16:9 frame in the
     * middle of it (vk_presenter.cpp FitImage) and the compositor scales the whole buffer evenly. "Regang penuh": 16:9, the
     * frame fills it and the compositor stretches it to the screen. Before, "Sama dengan game" sized the view itself to the
     * game's shape, centred in the window (RelativeLayout CENTER_IN_PARENT): the one layout that depended on the window's
     * size and position, and an owner's POCO X6 (B4S Lite 1.1.0, started from a portrait launcher) showed the picture off
     * centre ("mojok"). A full-window view leaves the centring to the buffer.
     */
    private void applyDisplayResolution() {
        if (mSurface == null) return;
        final int lines = AppFiles.surfaceLines(this); // env.txt's B4S_DISPLAY wins (phone tests); 2K: the game's size
        final int[] screen = screenSides();
        final boolean stretch = AppFiles.stretch(this); // env.txt's B4S_FIT wins
        mSurface.setLayoutParams(new android.widget.RelativeLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
        final int[] size = surfaceSize(lines, screen[0], screen[1], stretch);
        if (size != null) mSurface.getHolder().setFixedSize(size[0], size[1]);
        surfaceLine = surfaceDescription(lines, screen[0], screen[1], stretch, size);
        Log.i(TAG, "display resolution " + surfaceLine);
        // Where the view sits after each layout (the rotation from a portrait launcher, a configuration change), in the
        // game's log: the picture's place on the screen without a screenshot.
        mSurface.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
            if (l == ol && t == ot && r == or && b == ob) return;
            final View parent = (View) v.getParent();
            org.libsdl.app.SDLSurface.b4sLog("surface view at " + l + "," + t + " " + (r - l) + "x" + (b - t) + " in a "
                    + (parent != null ? parent.getWidth() + "x" + parent.getHeight() : "?") + " window; " + surfaceLine);
            noteTouchFloat(); // B4S, 2026-12-11: the first line game.log can take from the UI thread
        });
    }

    /** The screen's {long side, short side} (the real display, the same in either orientation). */
    private int[] screenSides() {
        final android.util.DisplayMetrics m = new android.util.DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(m);
        return new int[] {Math.max(m.widthPixels, m.heightPixels), Math.min(m.widthPixels, m.heightPixels)};
    }

    /** applyDisplayResolution's line (logcat and the view's layout lines in game.log). */
    private String surfaceLine = "";

    /**
     * B4S, 2026-12-09 (docs/research/fit-stretch-2026-12-09.md): the surface's fixed size {width, height} for the "Resolusi
     * layar" choice of `lines` (AppFiles.DISPLAY_LINES) and "Isi layar", or null where the surface follows the window (the
     * screen's own size). Pure: the game log's device line asks it too.
     * - The game's size (lines < 0): Pas: the game's frame in a buffer of the screen's shape at the game's height (POCO X6,
     *   640x360 game: 800x360; the presenter's blit stays 1:1, the bars are cleared black). Regang: the game's size.
     * - A Mali (maliFixedSurface: "Resolusi layar HP", or a choice the screen would take as its own): Pas: as before, at
     *   most 1080 lines of the screen's shape, width a multiple of 16. Regang: the frame's shape at those lines
     *   (1920x1080).
     * - "Resolusi layar HP" elsewhere, or a choice within 5 % of the screen: Pas: the window. Regang: the frame's shape
     *   at the screen's short side (X6: 2160x1215).
     * - 720p, 540p, 1080p: Pas: the screen's shape at those lines, as before. Regang: the frame's shape at those lines.
     */
    private int[] surfaceSize(int lines, int longSide, int shortSide, boolean stretch) {
        if (shortSide <= 0) return null;
        if (lines < 0) {
            final int[] game = AppFiles.gameRenderSize(this);
            final boolean maliGuard = mali() && !AppFiles.maliNativeSurface(this);
            // B4S, 2026-12-10 (agent RES2K, docs/research/res-2k-2026-12-10.md): a game frame of more than 1080 lines (2K) on a
            // guarded Mali gets the Mali rule's surface (at most 1080 lines), the size the renderer's backstop
            // (b4s_mali_surface.h) would give the swapchain anyway; the presenter scales the frame down into it. Frames of
            // 1080 lines or fewer, every preset before 2K, take the branch below as before.
            if (maliGuard && game[1] > AppFiles.MALI_SURFACE_MAX_LINES) {
                final int[] capped = maliCappedSurface(longSide, shortSide);
                return stretch ? stretchedSize(capped[1]) : capped;
            }
            return stretch ? game : screenShaped(game, longSide, shortSide, maliGuard);
        }
        // B4S, 2026-12-09 (docs/research/mali-0x88-native-surface-2026-12-09.md): on a Mali the surface never follows the
        // window. JimVulkan r10 lost the device (kbase exception 0x88, GPU_SHAREABILITY_FAULT) in every session where it did
        // ("Resolusi layar HP": 6 of 6, G615, G720 and G925, within 3 minutes) and in none at a fixed size of 1080 lines or
        // fewer (42 sessions, 382 minutes; the POCO X7 Pro 17 minutes of battle at 1080p). So "Resolusi layar HP", and a
        // choice the screen would take as its own size, get a fixed surface of at most 1080 lines, width a multiple of 16
        // (the X7 Pro's 2712x1220 screen: 2400x1080, the size its 1080p ran at). env.txt B4S_MALI_SURFACE=native: as before.
        final int[] maliFixed = maliFixedSurface(lines, longSide, shortSide);
        if (maliFixed != null) return stretch ? stretchedSize(maliFixed[1]) : maliFixed;
        if (lines <= 0 || lines >= shortSide * 0.95f) return stretch ? stretchedSize(shortSide) : null;
        return stretch ? stretchedSize(lines) : new int[] {Math.round(longSide * (float) lines / shortSide) & ~1, lines};
    }

    /**
     * B4S, 2026-12-09: "Regang penuh"'s buffer: the game frame's own shape (16:9; the 480p and 270p presets' 860x480 and
     * 500x280 a little wider) with at most `lines` lines, width a multiple of 16. The presenter's frame fills it (no bars,
     * at most a line of rounding) and the compositor stretches it to the screen. A 16:9 frame: 1080 -> 1920x1080, 720 ->
     * 1280x720, 1220 -> 2160x1215.
     */
    private int[] stretchedSize(int lines) {
        final int[] frame = AppFiles.gameRenderSize(this);
        int width = Math.max(16, (int) ((long) lines * frame[0] / frame[1]) & ~15);
        int height = Math.round(width * (float) frame[1] / frame[0]);
        while (height > lines && width > 16) {
            width -= 16;
            height = Math.round(width * (float) frame[1] / frame[0]);
        }
        return new int[] {width, height};
    }

    /**
     * B4S, 2026-12-09: "Pas" at the game's size: the smallest buffer of the screen's shape that holds the frame at 1:1 (the
     * presenter centres it, FitImage). A frame within 1 % of the screen's shape (Layar lebar) keeps its own size: no bars
     * to clear, and the compositor's stretch of under 1 % is not seen. `mali`: width a multiple of 16 (the Mali rule).
     */
    private static int[] screenShaped(int[] frame, int longSide, int shortSide, boolean mali) {
        int w = frame[0], h = frame[1];
        if ((long) frame[0] * shortSide < (long) frame[1] * longSide) { // narrower than the screen: bars at the sides
            w = Math.max(frame[0], Math.round(frame[1] * (float) longSide / shortSide) & ~1);
        } else { // wider than the screen (or as wide): bars over and under
            h = Math.max(frame[1], Math.round(frame[0] * (float) shortSide / longSide) & ~1);
        }
        if (w - frame[0] <= frame[0] / 100 && h - frame[1] <= frame[1] / 100) return frame;
        if (mali && w > frame[0]) w = (w + 15) & ~15;
        return new int[] {w, h};
    }

    /**
     * B4S, 2026-12-09: the fixed surface a Mali gets instead of the screen's own size ({width, height}), or null where the
     * choice is kept: not a Mali, env.txt B4S_MALI_SURFACE=native, the game's size (lines < 0) or a choice well under the
     * screen (it is fixed already). At most 1080 lines, the screen's shape, width rounded to a multiple of 16.
     */
    private int[] maliFixedSurface(int lines, int longSide, int shortSide) {
        if (!mali() || AppFiles.maliNativeSurface(this) || shortSide <= 0 || lines < 0) return null;
        if (lines > 0 && lines < shortSide * 0.95f) return null;
        return maliCappedSurface(longSide, shortSide);
    }

    /** The Mali rule's surface: the screen's shape at its short side or 1080 lines, whichever is less, width a multiple of 16. */
    private static int[] maliCappedSurface(int longSide, int shortSide) {
        final int fixedLines = Math.min(shortSide, AppFiles.MALI_SURFACE_MAX_LINES) & ~1;
        final int fixedWidth = Math.max(16, (Math.round(longSide * (float) fixedLines / shortSide) + 8) / 16 * 16);
        return new int[] {fixedWidth, fixedLines};
    }

    /**
     * B4S, 2026-12-09: the surface in words: "800x360 on a 2712x1220 screen, the game's 640x360, Pas: 16:9 in the middle
     * with black bars, view the whole window". For logcat, the view's layout lines and game.log's device line.
     */
    private String surfaceDescription(int lines, int longSide, int shortSide, boolean stretch, int[] size) {
        final StringBuilder s = new StringBuilder();
        s.append(size != null ? size[0] + "x" + size[1] : "the window's size").append(" on a ").append(longSide).append('x')
                .append(shortSide).append(" screen");
        if (lines < 0) {
            final int[] game = AppFiles.gameRenderSize(this);
            s.append(", the game's ").append(game[0]).append('x').append(game[1]);
            // B4S, 2026-12-10 (agent RES2K): 2K overrides "Resolusi layar"; on a guarded Mali it is shown at 1080 lines.
            if (AppFiles.surfaceFollowsGame(this)) {
                s.append(" (2K: the game's size whatever Resolusi layar says");
                if (mali() && !AppFiles.maliNativeSurface(this) && game[1] > AppFiles.MALI_SURFACE_MAX_LINES) {
                    s.append("; Mali: at most ").append(AppFiles.MALI_SURFACE_MAX_LINES).append(" lines, the frame scaled down");
                }
                s.append(')');
            }
        }
        if (stretch) {
            s.append(", Regang penuh: stretched to the whole screen");
        } else {
            final boolean bars = AppFiles.widerThan16x9(longSide, shortSide) && AppFiles.wideSize(this) == null;
            s.append(bars ? ", Pas: 16:9 in the middle with black bars" : ", Pas");
        }
        return s.append(", view the whole window").toString();
    }

    /** For the game log's device line: the surface's size and Isi layar (surfaceDescription), and the Mali note. */
    private String surfaceNote() {
        try {
            final int[] screen = screenSides();
            final int lines = AppFiles.surfaceLines(this);
            final boolean stretch = AppFiles.stretch(this);
            return " (" + surfaceDescription(lines, screen[0], screen[1], stretch, surfaceSize(lines, screen[0], screen[1], stretch))
                    + ")" + maliSurfaceNote() + "; fit: " + AppFiles.fitDescription(this);
        } catch (RuntimeException e) {
            Log.w(TAG, "surface note", e);
            return "";
        }
    }

    /** For the game log's device line: " (Mali: fixed WxH ...)" when maliFixedSurface applies, else "". */
    private String maliSurfaceNote() {
        try {
            final int[] screen = screenSides();
            final int[] fixed = maliFixedSurface(AppFiles.surfaceLines(this), screen[0], screen[1]);
            if (fixed != null) {
                return " (Mali: fixed " + fixed[0] + "x" + fixed[1] + ", at most " + AppFiles.MALI_SURFACE_MAX_LINES
                        + " lines; B4S_MALI_SURFACE=native for the screen's size)";
            }
            if (mali() && AppFiles.maliNativeSurface(this)) return AppFiles.readEnvFile().containsKey("B4S_MALI_SURFACE") ? " (B4S_MALI_SURFACE=native)" : " (Mali: the screen's size, PanVK G925 driver)";
        } catch (RuntimeException e) {
            Log.w(TAG, "Mali surface note", e);
        }
        return "";
    }

    @Override
    public void onTouchState(int buttons, int lx, int ly, int rx, int ry, long eventNs) {
        if (!nativeReady) return;
        if (eventNs != 0) noteInputTime(eventNs);
        try {
            nativeSetTouchState(buttons, lx, ly, rx, ry);
        } catch (UnsatisfiedLinkError e) {
            nativeReady = false;
            Log.e(TAG, "nativeSetTouchState missing from libmain.so", e);
        }
    }

    @Override
    public void onMenuButton() {
        openMenu(false);
    }

    /**
     * B4S, 2026-12-11 (FrameGate; tester ANRs on a PowerVR BXM-8-256 and a Mali-G52 MC2 while the GPU stalled 7-15 s): the
     * game window's draws wait while HWUI has not finished its last frame: the controls' redraws (TouchControlsView), the
     * in-game menu and the leave question (openMenu, confirmLeave), the controls hidden or shown (gamepadUsed,
     * dispatchTouchEvent). The touches still go to the game at once.
     * B4S, 2026-12-11 (FrameGate 2): env.txt B4S_FRAME_GATE=0 turns it off (A/B); game.log's "frame gate:" lines say which
     * rules are in force on this phone.
     */
    private FrameGate frameGate;

    @Override
    public FrameGate frameGate() {
        if (frameGate == null) {
            frameGate = new FrameGate(getWindow(), !"0".equals(AppFiles.readEnvFile().get("B4S_FRAME_GATE")));
        }
        return frameGate;
    }

    // --- B4S, 2026-12-07: the in-game menu (PauseMenu) -----------------------------------------------------------------

    /**
     * Opens the menu over the game, which stands still until it closes: from "≡ MENU" (`fromKeys` false), or L3+R3 on a
     * gamepad or Insert on a keyboard (pollMenuRequest; the focus then starts in the menu, ready for the D-pad).
     */
    private void openMenu(boolean fromKeys) {
        if (leaving || isFinishing() || editingLayout || (pauseMenu != null && pauseMenu.isShowing())) return;
        // B4S, 2026-12-11 (FrameGate): a new window waits on HWUI's RenderThread as it is made and drawn; while the GPU has not
        // finished the last frame the menu opens once it has (the UI thread would wait for the GPU: ANR).
        if (frameGate().defer(() -> openMenu(fromKeys))) return;
        if (touch != null) touch.releaseAll(); // nothing the thumbs held stays pressed in the game
        setMenuPause(true);
        pauseMenu = new PauseMenu(this);
        pauseMenu.show(fromKeys);
    }

    /** The menu closed by Lanjutkan, Back, B or a tap beside it: the game carries on. */
    void menuClosed() {
        pauseMenu = null;
        setMenuPause(false);
        hideSystemBars();
    }

    private void setMenuPause(boolean paused) {
        if (!nativeReady || paused == menuPaused) return;
        try {
            nativeSetMenuPause(paused);
            menuPaused = paused;
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "menu pause missing from libmain.so", e);
        }
    }

    /** L3+R3 or Insert ask through the native side (gpu/shim/bbport_overlay.cpp), polled while the game is on screen. */
    private final Runnable pollMenuRequest = new Runnable() {
        @Override
        public void run() {
            if (!nativeReady) return;
            try {
                if (nativeTakeMenuRequest()) openMenu(true);
            } catch (UnsatisfiedLinkError e) {
                Log.e(TAG, "menu request missing from libmain.so", e);
                return; // an older libmain.so: no more polling
            }
            menuPoll.postDelayed(this, 100);
        }
    };

    /**
     * The cheats' modes, two bits each in AppFiles.CHEAT_KEYS' order (cheatMode reads one), bit CHEATS_TRIGGER when the
     * file has the Trigger mode, bit CHEATS_INVINCIBLE when it has Kebal (and libmain knows it), or -1 when their file is
     * not in force.
     */
    int cheats() {
        if (!nativeReady) return -1;
        try {
            return nativeCheats();
        } catch (UnsatisfiedLinkError e) {
            return -1;
        }
    }

    static final int CHEATS_TRIGGER = 1 << 8;
    /** B4S, 2026-12-11: the session has Kebal (AppFiles.CHEAT_INVINCIBLE): this patches-cheats.bin and this libmain. */
    static final int CHEATS_INVINCIBLE = 1 << 9;

    /** One cheat's mode in cheats()' value (AppFiles.CHEAT_OFF, CHEAT_UNLIMITED, CHEAT_TRIGGER). */
    static int cheatMode(int cheats, int which) {
        return cheats < 0 ? AppFiles.CHEAT_OFF : cheats >> (2 * which) & 3;
    }

    /** B4S, 2026-12-09: sets one cheat's mode (the runtime clamps it to what the cheat and its file have). */
    void setCheat(int which, int mode) {
        if (!nativeReady) return;
        try {
            nativeSetCheat(which, mode);
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "cheat switch missing from libmain.so", e);
        }
    }

    /** B4S, 2026-12-09: "HUD minimal"'s flag bits now (0 = off), or -1 when its file is not in force. */
    int liteHud() {
        if (!nativeReady) return -1;
        try {
            return nativeLiteHud();
        } catch (UnsatisfiedLinkError e) {
            return -1;
        }
    }

    void setLiteHud(boolean on) {
        if (!nativeReady) return;
        try {
            nativeSetLiteHud(on);
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "HUD minimal switch missing from libmain.so", e);
        }
    }

    boolean hudOn() {
        if (!nativeReady) return false;
        try {
            return nativeHudOn();
        } catch (UnsatisfiedLinkError e) {
            return false;
        }
    }

    void setHud(boolean on) {
        if (!nativeReady) return;
        try {
            nativeSetHud(on);
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "overlay switch missing from libmain.so", e);
        }
    }

    /** B4S, 2026-12-09 (custom FPS lock): the frame cap in force now (the lock, or the thermal governor's step), -1 unknown. */
    int frameCapNow() {
        if (!nativeReady) return -1;
        try {
            return nativeFrameCap();
        } catch (UnsatisfiedLinkError e) {
            return -1;
        }
    }

    /** The game started in its own 30 fps mode (B4S_FPS30): the lock stays 30 (AppFiles.frameCap). */
    boolean startedInFps30() {
        return startFps30;
    }

    /** The player's lock in force (B4S_FRAME_CAP at the start, then the in-game menu's): the menu's active choice. */
    int lockInForce() {
        return lockInForce;
    }

    /** B4S, 2026-12-10 (agent FPSRATA): "Otomatis" in force, its ceiling; 0: a fixed lock. */
    int autoCeiling() {
        return autoCeiling;
    }

    /** B4S, 2026-12-10: why the cap in force is under the lock, for the in-game menu. */
    String capLoweredBy() {
        return Lang.t(fpsAuto ? R.string.game_cap_lowered_auto : R.string.game_cap_lowered_heat);
    }

    /**
     * B4S, 2026-12-09 (custom FPS lock): a new lock while playing, at once (the renderer reads the cap every frame) and
     * saved for the next start; the panel asked for a mode it divides, as at the start (FpsLock.surfaceRate), unless frame
     * generation or env.txt set the surface's rate. False when this libmain has no such switch (only saved then).
     */
    boolean setFrameCap(int fps) {
        final int lock = FpsLock.clamp(fps);
        AppFiles.setFpsLock(this, lock);
        if (!nativeReady) return false;
        final float rate = surfaceRateFixed ? -1f : FpsLock.surfaceRate(AppFiles.panelRates(this), lock);
        try {
            if (autoCeiling > 0) { // B4S, 2026-12-10 (agent FPSRATA): a fixed lock ends Otomatis first
                try {
                    nativeSetFpsAuto(0, -1f);
                } catch (UnsatisfiedLinkError e) {
                    Log.w(TAG, "no Otomatis switch in libmain.so", e);
                }
                autoCeiling = 0;
                fpsAuto = false;
            }
            nativeSetFrameCap(lock, rate);
            lockInForce = lock;
            return true;
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "frame cap switch missing from libmain.so", e);
            return false;
        }
    }

    /**
     * B4S, 2026-12-10 (agent FPSRATA, docs/research/fps-rata-2026-12-10.md): "Otomatis (maks `ceiling`)" while playing: the
     * cap at the ceiling and the surface asked for the ladder's mode (nativeSetFrameCap), then the controller on
     * (nativeSetFpsAuto); saved for the next start. False when this libmain has no such switch (only saved then).
     */
    boolean setFpsAuto(int ceiling) {
        final int top = ceiling >= 60 ? 60 : 30;
        AppFiles.setFpsAuto(this, top);
        if (!nativeReady || startFps30) return false;
        final float rate = surfaceRateFixed ? -1f : FpsLock.autoSurfaceRate(AppFiles.panelRates(this), top);
        try {
            nativeSetFrameCap(top, rate);
            nativeSetFpsAuto(top, rate);
            lockInForce = top;
            autoCeiling = top;
            fpsAuto = true;
            return true;
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "Otomatis switch missing from libmain.so", e);
            return false;
        }
    }

    /** B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" in force in this game: 0 off, else the touch player (1 or 2). */
    int touchPort() {
        return touchPort;
    }

    /**
     * B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" from the in-game menu (or the launcher's change taken in onResume):
     * saved for the next start, and at once in this game: the runtime's routing (nativeSetTouchPort, from the game's next pad
     * read), the on-screen controls kept on screen (made if "Tombol sentuh di layar" is off; taken away again when the mode
     * goes off). False when this libmain has no such switch: only saved then, this game keeps what it started with.
     */
    boolean setTwoPlayer(boolean on, int touchPlayer) {
        final int player = touchPlayer == 2 ? 2 : 1;
        AppFiles.freshPrefs(this).edit().putBoolean(AppFiles.TWO_PLAYER_KEY, on).putInt(AppFiles.TWO_PLAYER_TOUCH_KEY, player)
                .commit();
        final int port = on ? player : 0;
        if (port == touchPort) return true;
        if (!nativeReady || !touchPortSwitch) return false;
        try {
            nativeSetTouchPort(port);
        } catch (UnsatisfiedLinkError e) {
            touchPortSwitch = false;
            Log.w(TAG, "nativeSetTouchPort missing from libmain.so: 2 players (touch + gamepad) applies at the next start", e);
            return false;
        }
        touchPort = port;
        org.libsdl.app.SDLSurface.b4sLog("2 players (touch + gamepad) changed while playing: "
                + AppFiles.twoPlayerDescription(port, false));
        if (port > 0) {
            addTouchControls();
            if (touch != null) touch.setVisibility(View.VISIBLE);
        } else if (touch != null && !AppFiles.touchControls(this) && mLayout != null) {
            touch.releaseAll();
            mLayout.removeView(touch);
            touch = null;
        }
        return true;
    }

    void rescanPads() {
        if (!nativeReady) return;
        try {
            nativeRescanPads();
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "controller rescan missing from libmain.so", e);
        }
    }

    /** The on-screen controls' layout in use, or null when they are off. */
    TouchLayout touchLayout() {
        return touch != null ? touch.layout() : null;
    }

    /** The menu's "Driver GPU": the driver this game started with, as the launcher names it. */
    String driverName() {
        if (AppFiles.DRIVER_SYSTEM.equals(driverInUse)) return Lang.t(R.string.game_driver_system);
        if (AppFiles.DRIVER_BUNDLED.equals(driverInUse) || driverInUse == null) return Lang.t(R.string.game_driver_bundled);
        final DriverManager.Installed d = DriverManager.find(driverInUse);
        return d != null ? d.label() : driverInUse;
    }

    /**
     * The menu's "Edit layout tombol": the launcher's layout editor over the game, which stays held until it is back
     * (onActivityResult); a saved layout is then taken at once.
     */
    void editTouchLayout() {
        editingLayout = true;
        try {
            startActivityForResult(new android.content.Intent(this, LayoutEditorActivity.class)
                    .putExtra(LayoutEditorActivity.EXTRA_IN_GAME, true), REQUEST_TOUCH_LAYOUT);
        } catch (RuntimeException e) {
            Log.e(TAG, "cannot open the layout editor", e);
            editingLayout = false;
            menuClosed();
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, android.content.Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQUEST_TOUCH_LAYOUT) return;
        editingLayout = false;
        if (resultCode == RESULT_OK && touch != null) {
            // The editor wrote the preference from the launcher's process; this one's copy is read again (later writes
            // from here would put the old layout back), and the layout comes with the result as well.
            //noinspection deprecation
            getSharedPreferences(AppFiles.PREFS, MODE_MULTI_PROCESS);
            final String saved = data != null ? data.getStringExtra(LayoutEditorActivity.EXTRA_LAYOUT) : null;
            touch.setLayout(saved != null ? TouchLayout.parse(saved) : TouchLayout.load(this));
            applyTouchComfort(); // B4S, 2026-12-08: the editor's opacity, size and buzz (the file was read again above)
            org.libsdl.app.SDLSurface.b4sLog("touch layout changed from the in-game menu");
        }
        menuClosed();
    }

    /**
     * B4S, 2026-12-07: a key let go over the menu still reaches the game's controller state (SDL), as it would without
     * the menu: a button or key held as the menu opened (L3 and R3 that opened it) is not left pressed in the game.
     */
    void keyToGame(KeyEvent e) {
        if (!nativeReady || e.getAction() != KeyEvent.ACTION_UP || e.getKeyCode() == KeyEvent.KEYCODE_BACK) return;
        try {
            SDLActivity.handleKeyEvent(null, e.getKeyCode(), e, null);
        } catch (UnsatisfiedLinkError ignored) {
            // no SDL: nothing to release
        }
    }

    /** The same for the sticks and the d-pad's hat: centred over the menu, centred in the game. */
    void motionToGame(MotionEvent e) {
        if (!nativeReady || !fromGamepad(e.getSource())) return;
        try {
            org.libsdl.app.SDLControllerManager.handleJoystickMotionEvent(e);
        } catch (UnsatisfiedLinkError ignored) {
            // no SDL
        }
    }

    private static boolean fromGamepad(int source) {
        return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    /**
     * B4S, 2026-12-10 (agent GAMEPAD, docs/research/gamepad-otg-2026-12-10.md): an event from a gamepad: by its source, or by
     * its device's (cheap USB pads send their keys with the keyboard source, as SDLActivity.handleKeyEvent notes; their
     * presses did not hide the on-screen controls, and their Back asked to leave the game instead of reaching it).
     */
    private static boolean fromGamepad(android.view.InputEvent e) {
        if (fromGamepad(e.getSource())) return true;
        final InputDevice d = e.getDevice();
        return d != null && !d.isVirtual() && fromGamepad(d.getSources());
    }

    /**
     * B4S, 2026-12-10 (agent GAMEPAD): the left stick, the D-pad's hat or a trigger moved for real, not a resting stick's
     * noise (a pad on the table hid the on-screen controls with its first jitter). Not Z/RZ/RX/RY: on a generic pad they can
     * be triggers resting at -1 (Android centres those axes), always "pushed".
     */
    private static boolean padMoved(MotionEvent e) {
        final int[] axes = {MotionEvent.AXIS_X, MotionEvent.AXIS_Y, MotionEvent.AXIS_HAT_X, MotionEvent.AXIS_HAT_Y,
                MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_BRAKE, MotionEvent.AXIS_GAS};
        for (int axis : axes) {
            if (Math.abs(e.getAxisValue(axis)) > 0.5f) return true;
        }
        return false;
    }

    /**
     * A gamepad in use hides the on-screen controls; touching the screen brings them back. B4S, 2026-12-11 (owner): not in
     * "2 pemain: sentuh + gamepad" (touchPort), where the touch player keeps them while the other player uses the pad.
     */
    private void gamepadUsed() {
        if (touchPort > 0) return;
        if (touch != null && touch.getVisibility() == View.VISIBLE) {
            if (frameGate().busy()) return; // B4S, 2026-12-11 (FrameGate): hidden at a later press, not while the GPU is behind
            touch.releaseAll();
            touch.setVisibility(View.INVISIBLE);
        }
    }

    /** B4S, 2026-12-10: the event time for the native side (nativeNoteInputTime); a libmain without it is left alone. */
    private void noteInputTime(long eventNs) {
        if (!nativeReady || !inputTimeReady) return;
        try {
            nativeNoteInputTime(eventNs);
        } catch (UnsatisfiedLinkError e) {
            inputTimeReady = false;
            Log.w(TAG, "nativeNoteInputTime missing from libmain.so: input latency counted from the runtime");
        }
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        // B4S, 2026-12-10 (agent GAMEPAD): the device's sources count too (fromGamepad(InputEvent)); a press hides the
        // on-screen controls, not the release of a key held over the menu.
        final boolean pad = fromGamepad(event);
        if (pad && event.getAction() == KeyEvent.ACTION_DOWN && event.getKeyCode() != KeyEvent.KEYCODE_BACK) gamepadUsed();
        // B4S, 2026-12-10: the key's time, for the press SDL passes on next on this thread (b4s/input_latency.h).
        if (event.getRepeatCount() == 0) noteInputTime(event.getEventTime() * 1_000_000L); // KeyEvent: ms only
        if (event.getKeyCode() == KeyEvent.KEYCODE_BACK && !pad) {
            if (event.getAction() == KeyEvent.ACTION_UP) confirmLeave(false);
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (fromGamepad(event.getSource())) {
            if (padMoved(event)) gamepadUsed(); // B4S, 2026-12-10 (agent GAMEPAD): not on a resting stick's noise
            // B4S, 2026-12-10: a trigger or hat moving is a press too (b4s/input_latency.h).
            noteInputTime(android.os.Build.VERSION.SDK_INT >= 34 ? event.getEventTimeNanos() : event.getEventTime() * 1_000_000L);
        }
        return super.dispatchGenericMotionEvent(event);
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent event) {
        if (touch != null && touch.getVisibility() != View.VISIBLE && event.getActionMasked() == MotionEvent.ACTION_DOWN) {
            // B4S, 2026-12-11 (FrameGate): not while the GPU is behind (showing them draws); a touch after it does.
            if (!frameGate().busy()) touch.setVisibility(View.VISIBLE);
        }
        return super.dispatchTouchEvent(event);
    }

    @Override
    public void onBackPressed() {
        confirmLeave(false);
    }

    /**
     * Leaving the game asks first (Back, or the in-game menu's "Keluar game", `fromMenu`: Batal goes back to the menu).
     * B4S, 2026-12-07: a sheet in the launcher's look (it was the system's dialog); Keluar ends the game as before.
     */
    void confirmLeave(boolean fromMenu) {
        if (leaving) return;
        if (frameGate().defer(() -> confirmLeave(fromMenu))) return; // B4S, 2026-12-11: as openMenu (FrameGate)
        new Sheet(this, Lang.t(R.string.game_leave_title), Lang.t(R.string.game_leave_about))
                .action(Lang.t(R.string.game_leave_quit), null, true, false, () -> {
                    leaving = true;
                    if (pauseMenu != null) pauseMenu.hide(); // the game stays held until the process ends
                    finish();
                })
                .action(Lang.t(fromMenu ? R.string.common_cancel : R.string.game_leave_keep_playing), null, false, false, null)
                .inGame()
                .show();
    }

    @Override
    protected void onDestroy() {
        final boolean finishing = isFinishing();
        org.libsdl.app.SDLSurface.b4sLog("onDestroy (finishing " + finishing + ", changing configurations "
                + isChangingConfigurations() + ")");
        // B4S, 2026-12-02 (0.1.2): Android destroying the game without its leave (a configuration change the
        // manifest does not take, the system reclaiming it): the game cannot carry on in a new activity (SDL's
        // quit ends it), so say why for the launcher's notice (CrashReport) instead of vanishing.
        if (!finishing) CrashReport.destroyedByAndroid(this, Process.myPid(), isChangingConfigurations());
        watchdogStop = true;
        if (padWatch != null) { // B4S, 2026-12-10 (agent GAMEPAD)
            final android.hardware.input.InputManager im = getSystemService(android.hardware.input.InputManager.class);
            if (im != null) im.unregisterInputDeviceListener(padWatch);
            padWatch = null;
        }
        GameSessionService.stop(this); // B4S, 2026-12-08: the game ends, and its notification with it
        super.onDestroy();
        // The runtime starts once per process; the next game start gets a fresh one. Noted first, so the
        // launcher does not take this kill for a crash (CrashReport).
        if (finishing) {
            CrashReport.leavingOnPurpose(this, Process.myPid());
            releaseMedia(); // B4S, 2026-12-09: usually done already by SDL's quit (gpu/shim/bbgpu.cpp)
            Process.killProcess(Process.myPid());
        }
    }

    // --- B4S, 2026-12-02 (0.1.2): what Android does to the game, in its log -------------------------------

    @Override
    protected void onPause() {
        org.libsdl.app.SDLSurface.b4sLog("onPause");
        menuPoll.removeCallbacks(pollMenuRequest); // B4S, 2026-12-07: the menu's requests, while on screen only
        super.onPause();
    }

    @Override
    protected void onResume() {
        org.libsdl.app.SDLSurface.b4sLog("onResume");
        super.onResume();
        // B4S, 2026-12-08 (quick win 2): the session service from the first resume (a start from the background is refused),
        // so a game left for another app stays in memory.
        if (!sessionService) {
            sessionService = true;
            GameSessionService.start(this);
        }
        // B4S, 2026-12-08 (quick win 1): the touch settings again, as Pengaturan may have changed them meanwhile (the
        // launcher's process writes the file; this one's copy is read again).
        if (touch != null) {
            AppFiles.freshPrefs(this);
            applyTouchComfort();
        }
        // B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" changed in the launcher's Pengaturan meanwhile: taken at once,
        // as from the in-game menu (not while env.txt's B4S_TOUCH_PORT decides this game's).
        if (!touchPortFromEnv) {
            AppFiles.freshPrefs(this);
            if (AppFiles.touchPort(this) != touchPort) setTwoPlayer(AppFiles.twoPlayer(this), AppFiles.twoPlayerTouch(this));
        }
        // B4S, 2026-12-07: L3+R3 / Insert polled for the menu; a hold the menu left behind (none open, no editor) let go.
        if (!editingLayout && (pauseMenu == null || !pauseMenu.isShowing()) && menuPaused) setMenuPause(false);
        menuPoll.removeCallbacks(pollMenuRequest);
        menuPoll.postDelayed(pollMenuRequest, 100);
    }

    @Override
    protected void onStop() {
        org.libsdl.app.SDLSurface.b4sLog("onStop");
        super.onStop();
    }

    @Override
    protected void onStart() {
        org.libsdl.app.SDLSurface.b4sLog("onStart");
        super.onStart();
    }

    @Override
    protected void onNewIntent(android.content.Intent intent) {
        org.libsdl.app.SDLSurface.b4sLog("onNewIntent (back to the running game)");
        super.onNewIntent(intent);
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        org.libsdl.app.SDLSurface.b4sLog("window focus " + hasFocus);
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemBars();
        if (hasFocus) padUnbufferedApply(); // B4S, 2026-12-11: SDL may have moved the focus to its surface meanwhile
    }

    /**
     * B4S, 2026-12-07: the status and navigation bars hidden again whenever the game gets the focus back. A tester's
     * status bar stayed after the notification shade was pulled down: SDL only sets its immersive flags when its
     * fullscreen mode changes. A swipe from the edge still shows them for a moment.
     */
    private void hideSystemBars() {
        final android.view.Window w = getWindow();
        if (android.os.Build.VERSION.SDK_INT >= 30) {
            final android.view.WindowInsetsController c = w.getInsetsController();
            if (c == null) return;
            c.setSystemBarsBehavior(android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            c.hide(android.view.WindowInsets.Type.statusBars() | android.view.WindowInsets.Type.navigationBars());
        } else {
            //noinspection deprecation
            w.getDecorView().setSystemUiVisibility(android.view.View.SYSTEM_UI_FLAG_FULLSCREEN
                    | android.view.View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | android.view.View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                    | android.view.View.SYSTEM_UI_FLAG_LAYOUT_STABLE | android.view.View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                    | android.view.View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        }
    }

    @Override
    public void onConfigurationChanged(android.content.res.Configuration config) {
        org.libsdl.app.SDLSurface.b4sLog("configuration changed: " + config);
        super.onConfigurationChanged(config);
    }

    @Override
    public void onTrimMemory(int level) {
        org.libsdl.app.SDLSurface.b4sLog("onTrimMemory " + level);
        super.onTrimMemory(level);
    }

    private volatile boolean watchdogStop;
    private volatile long uiAlive;

    /**
     * The UI thread watchdog: Android ends a game whose UI thread does not take input for 5 s (ANR). Every
     * second a ping goes to the UI thread; when it has not run for 3 s, the UI thread's Java stack goes to the
     * game log (once per stall), so a stuck call (a JNI call that waits for the game) is named.
     */
    private void startWatchdog() {
        final android.os.Handler ui = new android.os.Handler(android.os.Looper.getMainLooper());
        uiAlive = android.os.SystemClock.uptimeMillis();
        final Thread t = new Thread(() -> {
            boolean reported = false;
            while (!watchdogStop) {
                ui.post(() -> uiAlive = android.os.SystemClock.uptimeMillis());
                try {
                    Thread.sleep(1000);
                } catch (InterruptedException e) {
                    return;
                }
                final long stuck = android.os.SystemClock.uptimeMillis() - uiAlive;
                if (stuck > 3000 && !reported) {
                    reported = true;
                    final StringBuilder sb = new StringBuilder("UI thread stuck for " + stuck + " ms at:");
                    for (StackTraceElement e : android.os.Looper.getMainLooper().getThread().getStackTrace()) {
                        sb.append("\n    ").append(e);
                    }
                    org.libsdl.app.SDLSurface.b4sLog(sb.toString());
                } else if (stuck < 1500 && reported) {
                    reported = false;
                    org.libsdl.app.SDLSurface.b4sLog("UI thread answers again");
                }
            }
        }, "b4s:ui-watchdog");
        t.setDaemon(true);
        t.start();
    }
}
