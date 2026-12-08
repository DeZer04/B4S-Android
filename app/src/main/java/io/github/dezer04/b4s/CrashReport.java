package io.github.dezer04.b4s;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.content.SharedPreferences;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * How the last game run ended (the ":game" process, ApplicationExitInfo): a crash, an error exit of the
 * loader (exit 1 after "ERROR: ..."), or Android ending it for memory. Written to last_crash.txt (and the
 * native crash's tombstone) in the app's files, which "Kirim log" includes; the launcher shows a notice once.
 * The game leaving on purpose (Keluar, the end of SDL) is told apart by the pid it stores first.
 */
final class CrashReport {
    private static final String TAG = "B4S/app";

    private CrashReport() {}

    /** A marker: the next game run turns GPU breadcrumbs on (BB_BREADCRUMBS=1, GameActivity). */
    static final String BREADCRUMBS_NEXT_RUN = "breadcrumbs_next_run";

    static File dir(Context c) {
        final File d = new File(c.getFilesDir(), "crash");
        if (!d.isDirectory() && !d.mkdirs()) Log.w(TAG, "cannot create " + d);
        return d;
    }

    /**
     * GameActivity, before it ends its own process: that exit is not a crash. A file, not the settings: the
     * launcher's process keeps its own copy of those and would not see the game process's write.
     */
    static void leavingOnPurpose(Context c, int pid) {
        try {
            AppFiles.writeText(new File(dir(c), "left_pid"), String.valueOf(pid));
        } catch (IOException e) {
            Log.w(TAG, "cannot note the leave", e);
        }
    }

    private static int leftPid(Context c) {
        final String text = AppFiles.readText(new File(dir(c), "left_pid"));
        try {
            return text != null ? Integer.parseInt(text.trim()) : -1;
        } catch (NumberFormatException e) {
            return -1;
        }
    }

    /** How the last run ended, for the launcher's notice. */
    static final class Report {
        /** The abnormal end (Indonesian), or null when it ended normally but stalled. */
        String what;
        /** The run's GPU stall note (b4s/gpu_stall.c): its driver kind ("turnip", "custom", "system"), or null. */
        String stallDriver;
        double stallSeconds;
        int stallCount;
        /** It ended with a crash or an error (the other driver is worth a try). */
        boolean failed;
        /** A native crash (a signal in the game's or the port's code): the only end Mode aman can help with. */
        boolean nativeCrash;
        /** The driver in use had no Vulkan 1.3 ("Vulkan 1.3 is required" in the log): only Turnip helps. */
        boolean vulkanTooOld;
    }

    /**
     * GameActivity, destroyed by Android without its leave (a configuration change, the system reclaiming it):
     * the game ends with it (SDL's quit), so the launcher says why (a file: see leavingOnPurpose).
     */
    static void destroyedByAndroid(Context c, int pid, boolean changingConfigurations) {
        try {
            AppFiles.writeText(new File(dir(c), "destroyed"), pid + "\n" + changingConfigurations + "\n");
        } catch (IOException e) {
            Log.w(TAG, "cannot note the destroy", e);
        }
    }

    /** The destroy note of the run with this pid, removed: "config" or "system", or null. */
    private static String destroyedNote(Context c, int pid) {
        final File f = new File(dir(c), "destroyed");
        final String text = AppFiles.readText(f);
        if (text == null) return null;
        //noinspection ResultOfMethodCallIgnored
        f.delete();
        final String[] lines = text.split("\n");
        try {
            if (Integer.parseInt(lines[0].trim()) != pid) return null;
        } catch (NumberFormatException e) {
            return null;
        }
        return lines.length > 1 && lines[1].trim().equals("true") ? "config" : "system";
    }

    /** The run's end when it was abnormal or the GPU stalled, and not shown yet; else null. */
    static Report checkLastGameExit(Context c) {
        try {
            final ActivityManager am = c.getSystemService(ActivityManager.class);
            if (am == null) return null;
            final List<ApplicationExitInfo> exits = am.getHistoricalProcessExitReasons(c.getPackageName(), 0, 10);
            ApplicationExitInfo newest = null;
            for (ApplicationExitInfo e : exits) {
                final String process = e.getProcessName();
                if (process == null || !process.endsWith(":game")) continue;
                if (newest == null || e.getTimestamp() > newest.getTimestamp()) newest = e;
            }
            final SharedPreferences prefs = AppFiles.prefs(c);
            if (newest == null || newest.getTimestamp() <= prefs.getLong("crash_seen_ms", 0)) return null;
            prefs.edit().putLong("crash_seen_ms", newest.getTimestamp()).apply();
            final Report r = new Report();
            final String hint = logHint();
            r.vulkanTooOld = hint != null && hint.startsWith(VULKAN_TOO_OLD);
            r.what = describe(newest, leftPid(c), hint);
            // Android destroyed the game's activity (0.1.1 lost games this way after a trip to the background):
            // its exit looks normal (SDL's quit, exit 0), so the note says what happened.
            final String destroyed = destroyedNote(c, newest.getPid());
            if (destroyed != null && r.what == null) {
                r.what = destroyed.equals("config")
                        ? "Android membuat ulang layar game (perubahan konfigurasi), dan game ikut berhenti. Kirim log supaya bisa diperbaiki."
                        : "Android menutup layar game saat di latar belakang, dan game ikut berhenti. Kirim log supaya bisa diperbaiki.";
            }
            // B4S, 2026-12-07: a kill by the system (SIGKILL, low memory) is not the game's code failing, so the
            // notice does not offer Mode aman for it. A Helio G99 tester took it after a SIGKILL at 2.1 GB PSS and
            // then ran every function under FEX (10-15 fps in battle).
            r.failed = r.what != null && !killedBySystem(newest);
            // B4S, 2026-12-07: Mode aman takes the recompiled code away; it cannot help a GPU error (exit 23: device
            // lost, a driver refusing something). A Mali-G615 tester took it after every device lost and played under
            // FEX for hours (slower, the cutscene sound crackling) while the overlay was what failed.
            r.nativeCrash = r.failed && newest.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE;
            readStall(c, newest.getPid(), r);
            // B4S, 2026-12-09: a damaged game .pkg (a Helio G81 Ultra tester: block 422896 of the base package inflated to
            // -1, game_common.arc unreadable): the game waits at a black screen for good and the player closes it, a
            // normal exit. Said here so it isn't taken for a GPU or driver problem.
            if (r.what == null) {
                final String damaged = damagedPackage();
                if (damaged != null) r.what = damaged;
            }
            if (r.what == null && r.stallDriver == null) return null;
            final File d = dir(c);
            final StringBuilder text = new StringBuilder();
            text.append("game ended: ").append(stamp(newest.getTimestamp())).append('\n')
                    .append("reason: ").append(reasonName(newest.getReason())).append(" (").append(newest.getReason()).append(")\n")
                    .append("status: ").append(newest.getStatus()).append('\n')
                    .append("description: ").append(newest.getDescription()).append('\n')
                    .append("importance: ").append(newest.getImportance()).append('\n')
                    .append("pss: ").append(newest.getPss() / 1024).append(" MB, rss: ").append(newest.getRss() / 1024).append(" MB\n")
                    .append("launcher text: ").append(r.what).append('\n');
            if (r.stallDriver != null) {
                text.append("gpu stall: ").append(r.stallCount).append(" times, up to ").append(r.stallSeconds)
                        .append(" s, driver ").append(r.stallDriver).append('\n');
            }
            try (InputStream trace = newest.getTraceInputStream()) {
                if (trace != null) {
                    final File out = new File(d, newest.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE
                            ? "last_crash_tombstone.pb" : "last_crash_trace.txt");
                    try (OutputStream o = new FileOutputStream(out)) {
                        final byte[] buf = new byte[1 << 16];
                        int n;
                        while ((n = trace.read(buf)) > 0) o.write(buf, 0, n);
                    }
                    text.append("trace: ").append(out.getName()).append('\n');
                }
            } catch (IOException e) {
                text.append("trace: unreadable (").append(e).append(")\n");
            }
            try (OutputStream o = new FileOutputStream(new File(d, "last_crash.txt"))) {
                o.write(text.toString().getBytes(StandardCharsets.UTF_8));
            }
            return r;
        } catch (Throwable e) {
            Log.w(TAG, "could not read the game's last exit", e);
            return null;
        }
    }

    /**
     * The game process's stall note (files/gpu_stall.txt, written by b4s/gpu_stall.c) when it is this run's
     * (same pid): into the report, kept as crash/last_gpu_stall.txt for "Kirim log", and removed.
     */
    private static void readStall(Context c, int pid, Report r) {
        final File f = new File(c.getFilesDir(), "gpu_stall.txt");
        final String text = AppFiles.readText(f);
        if (text == null) return;
        final java.util.Map<String, String> v = new java.util.HashMap<>();
        for (String line : text.split("\n")) {
            final int eq = line.indexOf('=');
            if (eq > 0) v.put(line.substring(0, eq).trim(), line.substring(eq + 1).trim());
        }
        try {
            if (Integer.parseInt(v.getOrDefault("pid", "-1")) == pid) {
                r.stallDriver = v.getOrDefault("driver", "?");
                r.stallSeconds = Double.parseDouble(v.getOrDefault("seconds", "0"));
                r.stallCount = Integer.parseInt(v.getOrDefault("count", "1"));
                AppFiles.writeText(new File(dir(c), "last_gpu_stall.txt"), text);
                // B4S, 2026-12-02: the next run records GPU breadcrumbs (GameActivity), which say which
                // draw a hang stopped at; they cost every draw, so they are on only then (when off).
                AppFiles.writeText(new File(dir(c), BREADCRUMBS_NEXT_RUN), "stall\n");
            }
        } catch (NumberFormatException | IOException e) {
            Log.w(TAG, "GPU stall note: " + e);
        }
        if (!f.delete()) Log.w(TAG, "cannot delete " + f);
    }

    /**
     * What the end of game.log says about an error exit, for the player; null when nothing known is there.
     * The run's log is still game.log here (GameActivity rotates it at the next start).
     */
    static final String VULKAN_TOO_OLD = "Driver GPU yang dipakai hanya";

    /** The player-facing note when the last game.log has pkgfs read failures (runtime/b4s/pkgfs.c), else null. */
    static String damagedPackage() {
        if (!AppFiles.hasFileAccess()) return null;
        final File log = AppFiles.gameLog();
        if (!log.isFile()) return null;
        // The first 8 MB: game_common.arc and the boot files are read at the start.
        try (java.io.BufferedReader in = new java.io.BufferedReader(new java.io.InputStreamReader(
                new java.io.FileInputStream(log), StandardCharsets.UTF_8), 1 << 16)) {
            long read = 0;
            for (String line; (line = in.readLine()) != null && read < (8L << 20); ) {
                read += line.length() + 1;
                if (line.startsWith("pkgfs: ") && (line.contains(" inflates to -1") || (line.contains("failed at")
                        && line.contains("I/O error")))) {
                    return "File game (.pkg) rusak: sebagian isinya tidak bisa dibaca, jadi game tertahan di layar hitam. "
                            + "Biasanya karena unduhan atau salinan belum selesai. Unduh atau salin ulang file .pkg game "
                            + "dasar (cocokkan hash-nya kalau ada), lalu pilih lagi di Pengaturan > Data game.";
                }
            }
        } catch (IOException e) {
            return null;
        }
        return null;
    }

    private static String logHint() {
        if (!AppFiles.hasFileAccess()) return null;
        final String tail = AppFiles.logTail(80);
        if (tail == null) return null;
        // "Vulkan 1.3 is required, but only 1.1 is supported by device!" (vk_instance.cpp)
        final java.util.regex.Matcher vk = java.util.regex.Pattern.compile("Vulkan 1\\.3 is required, but only ([0-9.]+)").matcher(tail);
        if (vk.find()) {
            return VULKAN_TOO_OLD + " Vulkan " + vk.group(1) + "; game butuh Vulkan 1.3. Pakai driver custom (Pengaturan > "
                    + "Driver GPU): Turnip untuk Adreno, PanVK untuk Mali.";
        }
        // B4S, 2026-12-07: the phone's own Mali driver (r44, Vulkan 1.3) has no VK_KHR_push_descriptor (Mali-G615 tester).
        final java.util.regex.Matcher ext = java.util.regex.Pattern.compile("Required Vulkan extension unavailable: ([A-Za-z0-9_]+)").matcher(tail);
        if (ext.find()) {
            return "Driver GPU yang dipakai tidak punya ekstensi Vulkan yang dibutuhkan game (" + ext.group(1) + "). Pakai "
                    + "driver custom: PanVK untuk Mali, Turnip untuk Adreno (Pengaturan > Driver GPU).";
        }
        // B4S, 2026-12-07 (vk_instance.cpp, vk_swapchain.cpp): a driver that cannot make the device or any swapchain.
        if (tail.contains("Failed to create the Vulkan device")) {
            return "Driver GPU ini tidak mendukung fitur Vulkan yang dibutuhkan game. Coba driver GPU lain (Pengaturan > "
                    + "Driver GPU).";
        }
        if (tail.contains("cannot create a swapchain")) {
            return "Driver GPU ini tidak bisa menampilkan gambar ke layar (Vulkan swapchain ditolak). Coba driver GPU lain "
                    + "(Pengaturan > Driver GPU).";
        }
        if (tail.contains("ErrorSurfaceLostKHR") || tail.contains("Failed to create swapchain")
                || tail.contains("Swapchain presentation failed")) {
            return "Layar game hilang saat pindah aplikasi dan renderer (Vulkan swapchain) berhenti. Versi ini mestinya "
                    + "sudah tahan; kalau masih terjadi, kirim log.";
        }
        if (tail.contains("ErrorDeviceLost") || tail.contains("Device lost")) {
            return "GPU berhenti merespons (Vulkan device lost). Coba driver GPU yang lain.";
        }
        if (tail.contains("ErrorOutOfHostMemory") || tail.contains("ErrorOutOfDeviceMemory")) {
            return "Driver GPU menolak permintaan memori (Vulkan out of memory). Coba driver GPU yang lain.";
        }
        if (tail.contains("cannot read the game from its .pkg")) {
            return "File .pkg tidak bisa dibaca saat game mulai. Siapkan ulang game di tab Game.";
        }
        if (tail.contains("STOP: GPU library assertion")) return "Renderer (Vulkan) berhenti karena error.";
        if (tail.contains("debug exception")) return "Game memicu error internal.";
        return null;
    }

    /** SIGKILL or Android's low-memory kill: the system ended the game, its code did not fail. */
    private static boolean killedBySystem(ApplicationExitInfo e) {
        return e.getReason() == ApplicationExitInfo.REASON_LOW_MEMORY
                || (e.getReason() == ApplicationExitInfo.REASON_SIGNALED && e.getStatus() == 9);
    }

    /** For the player (Indonesian), or null when the exit was normal. */
    private static String describe(ApplicationExitInfo e, int leftPid, String hint) {
        switch (e.getReason()) {
            case ApplicationExitInfo.REASON_CRASH_NATIVE:
                return "Game crash (native, sinyal " + e.getStatus() + ").";
            case ApplicationExitInfo.REASON_CRASH:
                return "Game crash (Java).";
            case ApplicationExitInfo.REASON_ANR:
                return "Game tidak merespons (ANR) dan ditutup Android.";
            case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE:
                return "Game gagal dimulai.";
            case ApplicationExitInfo.REASON_EXIT_SELF: {
                if (e.getStatus() == 0) return null;
                final String why = hint != null ? hint : e.getStatus() == 1 ? "Game gagal dimulai."
                        : e.getStatus() == 21 ? "Game memakai fungsi PS4 yang belum didukung."
                        : e.getStatus() == 22 ? "Game memanggil fungsi PS4 yang belum ada di port ini."
                        : e.getStatus() == 23 ? "Renderer atau game berhenti karena error."
                        : "Game berhenti dengan error.";
                return why + " (kode " + e.getStatus() + ")";
            }
            case ApplicationExitInfo.REASON_SIGNALED:
                if (e.getPid() == leftPid) return null;
                return e.getStatus() == 9
                        ? "Game dihentikan paksa oleh sistem (sinyal 9), biasanya karena memori HP penuh atau aplikasi "
                                + "pembersih/penghemat baterai. Tutup aplikasi lain, pakai preset Ringan, lalu coba lagi."
                        : "Game dihentikan oleh sinyal " + e.getStatus() + ".";
            case ApplicationExitInfo.REASON_LOW_MEMORY:
                return e.getImportance() > ActivityManager.RunningAppProcessInfo.IMPORTANCE_VISIBLE ? null
                        : "Android menutup game karena memori HP penuh. Tutup aplikasi lain lalu coba lagi.";
            case ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE:
                return "Android menutup game karena memakai terlalu banyak sumber daya.";
            case ApplicationExitInfo.REASON_OTHER: {
                final String d = String.valueOf(e.getDescription()).toLowerCase(Locale.ROOT);
                // HyperOS/MIUI: swiped out of Recents or a clean-up button
                return d.contains("swipe") || d.contains("clean") || d.contains("remove task") || d.contains("recent") ? null
                        : "Game ditutup oleh sistem (" + e.getDescription() + ").";
            }
            default:
                return null; // user requested, package updated, permission change, dependency died
        }
    }

    private static String reasonName(int reason) {
        switch (reason) {
            case ApplicationExitInfo.REASON_ANR: return "ANR";
            case ApplicationExitInfo.REASON_CRASH: return "Java crash";
            case ApplicationExitInfo.REASON_CRASH_NATIVE: return "native crash";
            case ApplicationExitInfo.REASON_EXIT_SELF: return "exit";
            case ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE: return "excessive resource usage";
            case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE: return "initialization failure";
            case ApplicationExitInfo.REASON_LOW_MEMORY: return "low memory";
            case ApplicationExitInfo.REASON_SIGNALED: return "signaled";
            case ApplicationExitInfo.REASON_OTHER: return "other";
            default: return "reason " + reason;
        }
    }

    private static String stamp(long ms) {
        return new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT).format(new Date(ms));
    }
}
