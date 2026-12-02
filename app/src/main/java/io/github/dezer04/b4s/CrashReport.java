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

    /** One line on the last run's end when it was abnormal and not shown yet, else null. */
    static String checkLastGameExit(Context c) {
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
            final String what = describe(newest, leftPid(c));
            if (what == null) return null;
            final File d = dir(c);
            final StringBuilder text = new StringBuilder();
            text.append("game ended: ").append(stamp(newest.getTimestamp())).append('\n')
                    .append("reason: ").append(reasonName(newest.getReason())).append(" (").append(newest.getReason()).append(")\n")
                    .append("status: ").append(newest.getStatus()).append('\n')
                    .append("description: ").append(newest.getDescription()).append('\n')
                    .append("importance: ").append(newest.getImportance()).append('\n')
                    .append("pss: ").append(newest.getPss() / 1024).append(" MB, rss: ").append(newest.getRss() / 1024).append(" MB\n")
                    .append("launcher text: ").append(what).append('\n');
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
            return what;
        } catch (Throwable e) {
            Log.w(TAG, "could not read the game's last exit", e);
            return null;
        }
    }

    /** For the player (Indonesian), or null when the exit was normal. */
    private static String describe(ApplicationExitInfo e, int leftPid) {
        switch (e.getReason()) {
            case ApplicationExitInfo.REASON_CRASH_NATIVE:
                return "Game crash (native, sinyal " + e.getStatus() + ").";
            case ApplicationExitInfo.REASON_CRASH:
                return "Game crash (Java).";
            case ApplicationExitInfo.REASON_ANR:
                return "Game tidak merespons (ANR) dan ditutup Android.";
            case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE:
                return "Game gagal dimulai.";
            case ApplicationExitInfo.REASON_EXIT_SELF:
                return e.getStatus() == 0 ? null : "Game berhenti dengan error (kode " + e.getStatus() + "). Baris terakhir log biasanya menyebut sebabnya.";
            case ApplicationExitInfo.REASON_SIGNALED:
                return e.getPid() == leftPid ? null : "Game dihentikan oleh sinyal " + e.getStatus() + ".";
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
