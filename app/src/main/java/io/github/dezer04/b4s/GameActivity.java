package io.github.dezer04.b4s;

import android.app.AlertDialog;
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
 */
public final class GameActivity extends SDLActivity implements TouchControlsView.Listener {
    private static final String TAG = "B4S";

    /** The on-screen controls (b4s/app_android.c -> pcport/runtime_pad.c): PS4 bits, sticks 0..255 or -1. */
    static native void nativeSetTouchState(int buttons, int lx, int ly, int rx, int ry);

    private TouchControlsView touch;
    private boolean nativeReady;
    private boolean leaving;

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
        final boolean systemDriver = AppFiles.DRIVER_SYSTEM.equals(AppFiles.effectiveDriver(this));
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
            Toast.makeText(this, "GPU driver: " + e.getMessage(), Toast.LENGTH_LONG).show();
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
        // The menus' background movie target at the game's resolution (AppFiles.prepareMenuTargetMod).
        if (AppFiles.menuTarget(this)) {
            final File mods = AppFiles.prepareMenuTargetMod(this);
            if (mods != null) setenv("BB_MODS_DIR", mods.getPath());
        }
        // B4S, 2026-12-02 (0.1.2): "Kunci 30 FPS" is the cap alone (the game's time step stays variable, so it
        // keeps its speed below 30 fps); the game's own 30 fps mode (a fixed step) only as its own setting.
        if (AppFiles.gameFps30(this)) {
            setenv("B4S_FPS30", "1");       // the game's own 30 fps mode on every screen (b4s/loader.c)
        }
        // B4S, 2026-12-07 (agent SHADOW, docs/research/shadows-60fps-720p.md): "Batas FPS" 30 or 60 (AppFiles.frameCap).
        // 60 is a cap too: presents paced to 16.7 ms on a panel mode 60 divides; the game keeps its own choice per scene
        // (60: title, menus, the battle; 29.97: the battle preparation screens), and nothing forces B4S_FPS30.
        final int cap = AppFiles.frameCap(this);
        setenv("B4S_FRAME_CAP", String.valueOf(cap)); // flips held to the cap and presents paced (videoout driver, swapchain)
        // The surface asks the panel for a mode the cap divides evenly, when it has one (60, 90 at worst is
        // left to the system); B4S, 2026-12-02: a panel without one is left alone.
        if (displayDivisibleBy(cap)) setenv("B4S_FRAME_RATE", String.valueOf(cap));
        else Log.i(TAG, "no display mode at a multiple of " + cap + " Hz: the surface frame rate is left to the system");
        if (AppFiles.thermalGovernor(this)) setenv("B4S_THERMAL_GOV", "1");
        // B4S FRAMEGEN (FrameGenSetting, docs/research/frame-generation.md): the player's Lossless.dll and the switch;
        // libbloodframe.so is loaded only then (runtime/gpu/shim/b4s_framegen.cpp). The surface asks for 60 Hz
        // (or a multiple): the generated frames need refreshes between the real ones (a "30 fps" panel mode would
        // show none of them).
        if (FrameGenSetting.on(this)) {
            if (FrameGenSetting.dll(this).isFile()) {
                setenv("B4S_FRAMEGEN", "1");
                setenv("B4S_FRAMEGEN_DLL", FrameGenSetting.dll(this).getPath());
                if (displayDivisibleBy(60)) setenv("B4S_FRAME_RATE", "60");
            } else {
                Log.w(TAG, "frame generation is on but there is no Lossless.dll: off");
            }
        }
        // B4S, 2026-12-07: Ringan and Super Ringan cap the game's own 16x anisotropic filtering at 4x (Poco X6, Super
        // Ringan at a 60 fps limit: ~1 ms of GPU a frame less, ~+1 fps; texture_cache/sampler.cpp). env.txt's line wins.
        if (AppFiles.anisoCap4(this)) setenv("B4S_MAX_ANISO", "4");
        // "Penajam gambar": Snapdragon GSR 1 into the swapchain image instead of the blit (vk_presenter.cpp).
        if (AppFiles.imageSharpener(this)) setenv("B4S_UPSCALE", "gsr");
        // "Mode latensi rendah": at most one frame between the game's flip and the display (shim/b4s_pacing.h).
        setenv("B4S_LOW_LATENCY", AppFiles.lowLatency(this) && !mali() ? "1" : "0");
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
        setenv("B4S_DEVICE_INFO", deviceInfo());
        for (Map.Entry<String, String> e : AppFiles.readEnvFile().entrySet()) {
            Log.i(TAG, "env.txt: " + e.getKey() + "=" + e.getValue());
            setenv(e.getKey(), e.getValue());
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
        if (source.kind() != GameSource.Kind.PACKAGES || source.mode != io.github.dezer04.b4s.pkg.GamePreparer.MODE_READ) return;
        final StringBuilder fds = new StringBuilder();
        for (GameSource.Pkg p : new GameSource.Pkg[] {source.base(), source.update()}) {
            if (p == null) continue;
            try {
                final android.os.ParcelFileDescriptor pfd = p.open(this);
                if (fds.length() > 0) fds.append(',');
                fds.append(pfd.detachFd());
            } catch (java.io.IOException e) {
                Log.e(TAG, "cannot open " + p.name, e);
                Toast.makeText(this, "Tidak bisa membuka " + p.name + ": " + e.getMessage(), Toast.LENGTH_LONG).show();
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

    private String deviceInfo() {
        final StringBuilder s = new StringBuilder();
        s.append(android.os.Build.MANUFACTURER).append(' ').append(android.os.Build.MODEL)
                .append(", Android API ").append(android.os.Build.VERSION.SDK_INT)
                .append("; app ").append(BuildConfig.VERSION_NAME).append(" (").append(BuildConfig.VERSION_CODE).append(')')
                .append("; GPU driver: ").append(AppFiles.driverDescription(this))
                .append("; frame rate: ").append(AppFiles.frameRateDescription(this))
                .append("; graphics preset: ").append(AppFiles.presetDescription(this))
                .append("; texture quality: ").append(AppFiles.texMemDescription(this))
                .append("; anisotropy: ").append(AppFiles.anisoCap4(this) ? "4x cap (Ringan / Super Ringan)" : "the game's own")
                .append("; image sharpener (Snapdragon GSR): ").append(AppFiles.imageSharpener(this) ? "on" : "off")
                .append("; low latency mode: ").append(AppFiles.lowLatency(this) && !mali() ? "on" : "off")
                .append(mali() ? " (Mali: FIFO, pixel shaders without subgroups, PanVK present thread)" : "")
                .append("; frame generation: ").append(FrameGenSetting.description(this))
                .append("; surface: ").append(AppFiles.DISPLAY_NAMES[AppFiles.display(this)]);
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

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        prepareEnvironment();
        super.onCreate(savedInstanceState);
        org.libsdl.app.SDLSurface.b4sLog("onCreate (" + (savedInstanceState != null ? "recreated by Android" : "new") + ")");
        startWatchdog();
        nativeReady = !SDLActivity.mBrokenLibraries;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // env.txt B4S_SUSTAINED=1 (A/B): the system's sustained performance mode, where the phone
        // supports it (flat clocks for long sessions instead of peaks that throttle).
        if ("1".equals(AppFiles.readEnvFile().get("B4S_SUSTAINED"))) {
            getWindow().setSustainedPerformanceMode(true);
            Log.i(TAG, "sustained performance mode requested");
        }
        applyDisplayResolution();
        if (mLayout != null && AppFiles.touchControls(this)) {
            touch = new TouchControlsView(this, this);
            touch.setSwapConfirm(AppFiles.swapConfirm(this));
            mLayout.addView(touch, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.MATCH_PARENT));
        }
    }

    /**
     * Display Resolution: the surface gets that many lines and the compositor stretches it to the
     * screen for free, so the swapchain and the presenter's passes cost less GPU time (the renderer
     * draws the game at its own resolution, set by the resolution patch).
     */
    private void applyDisplayResolution() {
        if (mSurface == null) return;
        final int lines = AppFiles.DISPLAY_LINES[AppFiles.display(this)]; // env.txt's B4S_DISPLAY wins (phone tests)
        final android.util.DisplayMetrics m = new android.util.DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(m);
        final int longSide = Math.max(m.widthPixels, m.heightPixels), shortSide = Math.min(m.widthPixels, m.heightPixels);
        if (lines < 0 && shortSide > 0) {
            // The game's own size, in a view of the game's shape centred on the screen (black bars
            // at the sides): the presenter's blit is 1:1 and the compositor scales the buffer up
            // without stretching it. The on-screen controls stay full-screen above it.
            final int[] size = AppFiles.gameRenderSize(this);
            mSurface.getHolder().setFixedSize(size[0], size[1]);
            final int viewWidth = Math.min(longSide, Math.round(shortSide * size[0] / (float) size[1]));
            final android.widget.RelativeLayout.LayoutParams lp =
                    new android.widget.RelativeLayout.LayoutParams(viewWidth, shortSide);
            lp.addRule(android.widget.RelativeLayout.CENTER_IN_PARENT);
            mSurface.setLayoutParams(lp);
            Log.i(TAG, "display resolution " + size[0] + "x" + size[1] + " (the game's), view " + viewWidth + "x"
                    + shortSide + " on a " + longSide + "x" + shortSide + " screen");
            return;
        }
        if (lines <= 0 || shortSide <= 0 || lines >= shortSide * 0.95f) return;
        final int width = Math.round(longSide * (float) lines / shortSide) & ~1;
        mSurface.getHolder().setFixedSize(width, lines);
        Log.i(TAG, "display resolution " + width + "x" + lines + " on a " + longSide + "x" + shortSide + " screen");
    }

    @Override
    public void onTouchState(int buttons, int lx, int ly, int rx, int ry) {
        if (!nativeReady) return;
        try {
            nativeSetTouchState(buttons, lx, ly, rx, ry);
        } catch (UnsatisfiedLinkError e) {
            nativeReady = false;
            Log.e(TAG, "nativeSetTouchState missing from libmain.so", e);
        }
    }

    private static boolean fromGamepad(int source) {
        return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    /** A gamepad in use hides the on-screen controls; touching the screen brings them back. */
    private void gamepadUsed() {
        if (touch != null && touch.getVisibility() == View.VISIBLE) {
            touch.releaseAll();
            touch.setVisibility(View.INVISIBLE);
        }
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (fromGamepad(event.getSource()) && event.getKeyCode() != KeyEvent.KEYCODE_BACK) gamepadUsed();
        if (event.getKeyCode() == KeyEvent.KEYCODE_BACK && !fromGamepad(event.getSource())) {
            if (event.getAction() == KeyEvent.ACTION_UP) confirmLeave();
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (fromGamepad(event.getSource())) gamepadUsed();
        return super.dispatchGenericMotionEvent(event);
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent event) {
        if (touch != null && touch.getVisibility() != View.VISIBLE && event.getActionMasked() == MotionEvent.ACTION_DOWN) {
            touch.setVisibility(View.VISIBLE);
        }
        return super.dispatchTouchEvent(event);
    }

    @Override
    public void onBackPressed() {
        confirmLeave();
    }

    private void confirmLeave() {
        if (leaving) return;
        new AlertDialog.Builder(this)
                .setTitle("Keluar dari game?")
                .setMessage("Progres sejak save terakhir akan hilang.")
                .setPositiveButton("Keluar", (d, w) -> {
                    leaving = true;
                    finish();
                })
                .setNegativeButton("Lanjut main", null)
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
        super.onDestroy();
        // The runtime starts once per process; the next game start gets a fresh one. Noted first, so the
        // launcher does not take this kill for a crash (CrashReport).
        if (finishing) {
            CrashReport.leavingOnPurpose(this, Process.myPid());
            Process.killProcess(Process.myPid());
        }
    }

    // --- B4S, 2026-12-02 (0.1.2): what Android does to the game, in its log -------------------------------

    @Override
    protected void onPause() {
        org.libsdl.app.SDLSurface.b4sLog("onPause");
        super.onPause();
    }

    @Override
    protected void onResume() {
        org.libsdl.app.SDLSurface.b4sLog("onResume");
        super.onResume();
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
