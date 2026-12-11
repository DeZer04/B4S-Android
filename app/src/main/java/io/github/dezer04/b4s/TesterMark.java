package io.github.dezer04.b4s;

import android.content.Context;

import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/**
 * B4S, 2026-12-11 (docs/research/next-features-2026-12-11.md, feature 2): "Tandai momen", for testers. With Pengaturan ›
 * Diagnostik › "Tandai momen di menu game" on, ≡ MENU › Umum has a card whose pills (Tersendat, Gambar, Suara, Kontrol,
 * Lainnya) each write one numbered line into game.log, right after the native side's "Menu: open (the game waits)", so the
 * developer finds the moment a tester means in a long log without asking for minutes and stage names:
 *
 *   B4S UI: TESTER MARK #2: picture; the menu opened at 23:18:39 (22 s ago), 3 min 19 s into this game
 *
 * The line is English whatever the launcher's language (the logs are read by the developer). Nothing else changes: the
 * game stays held by the menu as always. Off by default.
 */
final class TesterMark {
    static final String KEY = "tester_marks";

    /** The pills, in the launcher's language. */
    static final int[] KINDS = {R.string.mark_kind_stutter, R.string.mark_kind_picture, R.string.mark_kind_sound,
            R.string.mark_kind_controls, R.string.mark_kind_other};
    /** Their names in the log. */
    private static final String[] LOG_NAMES = {"stutter", "picture", "sound", "controls", "other"};

    /** The marks written in this game (the game's process lives as long as the game). */
    private static int count;

    private TesterMark() {
    }

    static boolean enabled(Context c) {
        return AppFiles.prefs(c).getBoolean(KEY, false);
    }

    static int count() {
        return count;
    }

    /**
     * Writes mark `kind` (an index of KINDS) for the moment the menu opened (`openedAtMs`, System.currentTimeMillis) and
     * returns its number.
     */
    static int write(int kind, long openedAtMs) {
        final int n = ++count;
        org.libsdl.app.SDLSurface.b4sLog(line(n, kind, openedAtMs, System.currentTimeMillis(),
                android.os.SystemClock.elapsedRealtime() - android.os.Process.getStartElapsedRealtime()));
        return n;
    }

    /** The log line (no "B4S UI: " prefix: the native side adds it). `uptimeMs`: how long this game's process has run. */
    static String line(int n, int kind, long openedAtMs, long nowMs, long uptimeMs) {
        final String name = kind >= 0 && kind < LOG_NAMES.length ? LOG_NAMES[kind] : "other";
        final long ago = Math.max(0, (nowMs - openedAtMs) / 1000);
        final long into = Math.max(0, (uptimeMs - (nowMs - openedAtMs)) / 1000);
        return String.format(Locale.ROOT, "TESTER MARK #%d: %s; the menu opened at %s (%d s ago), %d min %d s into this game",
                n, name, new SimpleDateFormat("HH:mm:ss", Locale.ROOT).format(new Date(openedAtMs)), ago, into / 60, into % 60);
    }
}
