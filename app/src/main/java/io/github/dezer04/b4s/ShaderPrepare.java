package io.github.dezer04.b4s;

import android.content.Context;
import android.os.Process;
import android.os.SystemClock;
import android.util.Log;

import java.io.File;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.BiConsumer;

/**
 * B4S, 2026-12-10 (docs/research/optimize-plan-2026-12-09.md M2-1, docs/research/compile-hitch-2026-12-10.md): shader
 * recipes from the player's own pipeline cache (docs/research/shader-offline.md "Prepare helper"), behind env.txt
 * B4S_SHADER_PREPARE=1, off until the phone A/B. Nothing of the game is shipped: files/shaders is made on the phone.
 * - At the start, before libmain loads (GameActivity.prepareEnvironment): when files/shaders holds a recipe and its GCN
 *   pack, BB_SHADER_RECIPE and BB_GCN_SHADERS point at them and BB_WARMUP_THREADS is 4 (env.txt's lines come later and
 *   win). The renderer's PrebuildFromRecipe then fills a new cache (after an update, a driver change, a fresh test
 *   folder) once, at the start, instead of the battle compiling those shaders. A start that died while loading the cache
 *   (the renderer's warmup.inprogress, gpu/shim/bbport_cache_guard.h) sets the recipe aside first: it may be the cause,
 *   and the cache it rebuilt is set aside too.
 * - While the game runs: one thread waits until the renderer has loaded its cache (nativeCacheReady, up to 3 minutes),
 *   then nativePrepare (b4s/shader_prepare.c) refreshes files/shaders from the driver's own cache folder for the next
 *   start: recipe.zip and the GCN code of its programs from the game's packages, at background priority, one scanning
 *   thread, a 4-minute budget. An env.txt BB_GPU_USER_DIR (a test's fresh folder) is not read. Its errors only go to the
 *   game log; it never holds or stops the game.
 */
final class ShaderPrepare {
    private static final String TAG = "B4S";
    static final String ENV = "B4S_SHADER_PREPARE";
    /** b4s/shader_prepare.h: B4S_SHADER_PREPARE_ONE_THREAD, and B4S_SHADER_PREPARE_BUDGET(seconds) in bits 16-31. */
    private static final int ONE_THREAD = 4, BUDGET_S = 240;
    private static final long READY_WAIT_MS = 180_000, READY_POLL_MS = 1000;
    /** Once a process: an activity Android recreates must not start a second writer of the same files. */
    private static final AtomicBoolean started = new AtomicBoolean();

    /** One-line summary, "error: ..." on failure. Seconds of work: off the UI thread. */
    static native String nativePrepare(String gameRoot, String pkgIndex, String pkgSources, String cacheDir, String outDir,
                                       int flags);

    /** The renderer has loaded its shader cache at this start (warm-up, recipe prebuild, driver cache). */
    static native boolean nativeCacheReady();

    private ShaderPrepare() {
    }

    static boolean on(Map<String, String> env) {
        return "1".equals(env.get(ENV));
    }

    /** files/shaders: recipe.zip, recipe.programs, gcn_shaders.bin and its stamp (Reset & Bersihkan clears it). */
    static File dir(Context c) {
        return new File(c.getFilesDir(), "shaders");
    }

    /**
     * Before libmain loads: the recipe for the renderer when files/shaders has one. `userDir`: the renderer's folder this
     * start (BB_GPU_USER_DIR, env.txt's included). Returns what it did, for the game log.
     */
    static String applyEnv(Context c, File userDir, BiConsumer<String, String> setenv) {
        final File recipe = new File(dir(c), "recipe.zip"), gcn = new File(dir(c), "gcn_shaders.bin");
        // (Not in an activity Android recreates: that process's renderer may be loading the cache right now.)
        if (!started.get() && new File(new File(userDir, "cache"), "warmup.inprogress").isFile() && recipe.isFile()) {
            final File bad = new File(dir(c), "recipe.zip.bad");
            if (bad.exists() && !bad.delete()) Log.w(TAG, "cannot remove " + bad);
            if (!recipe.renameTo(bad) && !recipe.delete()) Log.w(TAG, "cannot set the recipe aside");
            return "recipe set aside (the last start died or was closed while loading the shader cache)";
        }
        if (!recipe.isFile() || !gcn.isFile()) return "no recipe yet";
        setenv.accept("BB_SHADER_RECIPE", recipe.getPath());
        setenv.accept("BB_GCN_SHADERS", gcn.getPath());
        setenv.accept("BB_WARMUP_THREADS", "4");
        return String.format(Locale.ROOT, "recipe in force (%.1f MB, GCN pack %.1f MB; BB_WARMUP_THREADS=4)",
                recipe.length() / 1e6, gcn.length() / 1e6);
    }

    /** The cache folder this driver's renderer wrote last (files/gpu[-system]/cache/<serial>[suffix]), or null. */
    static File sourceCache(File gpuDir) {
        final File[] dirs = new File(gpuDir, "cache").listFiles(f -> f.isDirectory() && !f.getName().endsWith(".bad"));
        File newest = null;
        if (dirs != null) {
            for (File d : dirs) {
                if (newest == null || d.lastModified() > newest.lastModified()) newest = d;
            }
        }
        return newest;
    }

    /** With libmain loaded: files/shaders refreshed from `gpuDir`'s cache in the background, for the next start. */
    static void start(Context c, File gameRoot, File gpuDir, String state) {
        if (started.getAndSet(true)) return;
        final File out = dir(c);
        final Thread t = new Thread(() -> {
            try {
                Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND);
                final File cache = sourceCache(gpuDir);
                log("Shaders: " + ENV + "=1: " + state + "; refreshed from "
                        + (cache != null ? cache.getPath() : "(no cache yet)") + " once the shader cache is loaded");
                if (cache == null) return;
                final long begin = SystemClock.uptimeMillis();
                while (!nativeCacheReady()) {
                    if (SystemClock.uptimeMillis() - begin > READY_WAIT_MS) {
                        log("Shaders: prepare skipped: the shader cache was not loaded within "
                                + READY_WAIT_MS / 1000 + " s");
                        return;
                    }
                    Thread.sleep(READY_POLL_MS);
                }
                final long t0 = SystemClock.uptimeMillis();
                final String summary = nativePrepare(gameRoot.getPath(), "", "", cache.getPath(), out.getPath(),
                        ONE_THREAD | BUDGET_S << 16);
                log(String.format(Locale.ROOT, "Shaders: prepare in %.1f s (after %.0f s waiting for the cache): %s",
                        (SystemClock.uptimeMillis() - t0) / 1000.0, (t0 - begin) / 1000.0, summary));
            } catch (Throwable e) {
                log("Shaders: prepare failed: " + e);
            }
        }, "b4s:ShaderPrep");
        t.setDaemon(true);
        t.start();
    }

    private static void log(String line) {
        org.libsdl.app.SDLSurface.b4sLog(line);
    }
}
