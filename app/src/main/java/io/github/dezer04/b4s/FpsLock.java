package io.github.dezer04.b4s;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;

/**
 * B4S, 2026-12-09 (owner: "buatkan custom lock fps saja"; docs/research/fps-lock-2026-12-09.md): the player's FPS lock,
 * any whole number from MIN to MAX (presets 20, 25, 30, 40, 45, 50, 60), in place of the automatic 60 -> 40/30 cap the
 * optimisation plan proposed (optimize-plan-2026-12-09.md Q2).
 *
 * A lock is even when the panel's refresh is a whole multiple of it: every frame then stays on screen for the same
 * number of refreshes (40 at 120 Hz: 3, 45 at 90 Hz: 2, 30 at 60 Hz: 2). The surface asks the panel for such a mode
 * (B4S_FRAME_RATE, gpu/shim/window.cpp ANativeWindow_setFrameRate: the system takes the lowest mode the rate divides),
 * the renderer paces the cap on whole refresh periods (gpu/shim/b4s_pacing.cpp), and the thermal governor steps down
 * along rates that are whole periods too (b4s/perf_android.c). A lock no mode divides is paced at 1/fps: uneven, never
 * faster than the lock; the surface then asks for the fastest mode (the finest steps between frames).
 *
 * Plain Java on the panel's refresh rates (AppFiles.panelRates reads them from Display.getSupportedModes), so the
 * launcher's sheet, GameActivity's start, the in-game menu and the logs all decide the same way.
 */
final class FpsLock {
    static final int MIN = 15, MAX = 60, DEFAULT = 30;
    static final int[] PRESETS = {20, 25, 30, 40, 45, 50, 60};
    /** A mode's refresh within this of n × fps counts as a multiple (59.94 Hz for 30, as displayDivisibleBy did). */
    private static final float TOLERANCE_HZ = 0.5f;

    private FpsLock() {
    }

    static int clamp(int fps) {
        return Math.max(MIN, Math.min(MAX, fps));
    }

    /** Refreshes per frame when `hz` is a whole multiple of `fps`, else 0. */
    static int periods(float hz, int fps) {
        if (fps <= 0 || hz <= 0f) return 0;
        final int n = Math.round(hz / fps);
        return n >= 1 && Math.abs(hz - n * fps) < TOLERANCE_HZ ? n : 0;
    }

    /** The refresh rates, ascending, one per rate (modes of other sizes at the same rate are one). */
    static float[] distinct(float[] rates) {
        final float[] sorted = rates == null ? new float[0] : rates.clone();
        Arrays.sort(sorted);
        final float[] out = new float[sorted.length];
        int n = 0;
        for (float r : sorted) {
            if (r <= 0f) continue;
            if (n == 0 || r - out[n - 1] >= TOLERANCE_HZ) out[n++] = r;
        }
        return Arrays.copyOf(out, n);
    }

    /** The lowest refresh that is a whole multiple of `fps` (the mode the system picks for a request of `fps`), or 0. */
    static float lowestMultiple(float[] rates, int fps) {
        for (float r : distinct(rates)) {
            if (periods(r, fps) > 0) return r;
        }
        return 0f;
    }

    /**
     * The panel mode for lock `fps`: the lowest refresh that is at least twice the lock and a whole multiple of it (40 ->
     * 120 Hz, 45 -> 90, 50 -> 100 or 150, 25 -> 50/75/100, 20 -> 60, 30 -> 60): a frame that misses its slot then shows
     * one refresh longer, not a whole frame longer. 60 keeps 60 Hz (as before), and a lock only the same rate divides
     * gets that mode (50 on a panel with a 50 Hz mode and no 100/150). 0 when no mode is a multiple.
     */
    static float evenMode(float[] rates, int fps) {
        if (fps == 60) return lowestMultiple(rates, fps);
        for (float r : distinct(rates)) {
            if (periods(r, fps) >= 2) return r;
        }
        return lowestMultiple(rates, fps);
    }

    static boolean even(float[] rates, int fps) {
        return evenMode(rates, fps) > 0f;
    }

    /**
     * B4S_FRAME_RATE for lock `fps` (0: no request, the system decides). With an even mode: the lock itself where the
     * system's own pick for it (the lowest multiple) is that mode, as 30 and 60 always did, else the mode's refresh (50
     * with a 50 Hz mode asks for 100). For 30 and 60 with no such mode nothing, as before. For another lock with no such
     * mode the fastest mode, where its uneven frames take the finest steps (50 on a 60/90/120 Hz panel: 120 Hz, 16.7 or
     * 25 ms a frame instead of 16.7 or 33.3 at 60 Hz).
     */
    static float surfaceRate(float[] rates, int fps) {
        if (fps <= 0) return 0f;
        final float mode = evenMode(rates, fps);
        if (mode > 0f) return Math.abs(lowestMultiple(rates, fps) - mode) < TOLERANCE_HZ ? fps : mode;
        if (fps == 30 || fps == 60) return 0f;
        final float[] all = distinct(rates);
        return all.length > 0 ? all[all.length - 1] : 0f;
    }

    /**
     * B4S, 2026-12-10 (owner's decision, docs/research/lowend-2026-12-10.md §11): the hint "Batas FPS 24" under the lock for
     * the weakest GPUs (DeviceInfo.potatoGpu: Bifrost Malis, the G57 MC1/MC2, Adreno below 630), which sit at 20 fps with a
     * 30 lock (a frame of 33-50 ms shows for 3 refreshes at 60 Hz): with the lock at 30 and a panel mode 24 divides (120 Hz:
     * 5 refreshes a frame), that mode's refresh, else 0. The launcher has no measured fps of its own, so the GPU decides.
     */
    static float hint24(float[] rates, int lock, String gpu) {
        if (lock != 30 || !DeviceInfo.potatoGpu(gpu)) return 0f;
        return evenMode(rates, 24);
    }

    /** The panel mode that request aims at (Hz), 0 when the system decides. */
    static float panelMode(float[] rates, int fps) {
        final float even = evenMode(rates, fps);
        return even > 0f ? even : surfaceRate(rates, fps);
    }

    /** The presets that are even on this panel, ascending. */
    static List<Integer> evenPresets(float[] rates) {
        final List<Integer> out = new ArrayList<>();
        for (int p : PRESETS) {
            if (even(rates, p)) out.add(p);
        }
        return out;
    }

    /** The even presets nearest under and over `fps` ("40 atau 60"), for a lock that is not even; "" when none. */
    static String evenNeighbours(float[] rates, int fps) {
        int below = 0, above = 0;
        for (int p : evenPresets(rates)) {
            if (p < fps) below = p;
            if (p > fps && above == 0) above = p;
        }
        if (below > 0 && above > 0) return below + " atau " + above;
        if (below > 0) return String.valueOf(below);
        if (above > 0) return String.valueOf(above);
        return "";
    }

    /** "60, 90, 120 Hz" (rounded), or "" when the rates are unknown. */
    static String hzList(float[] rates) {
        final StringBuilder s = new StringBuilder();
        for (float r : distinct(rates)) {
            if (s.length() > 0) s.append(", ");
            s.append(Math.round(r));
        }
        return s.length() > 0 ? s + " Hz" : "";
    }

    // --- the thermal governor's steps (a mirror of b4s/perf_android.c gov_rung / gov_down, for the launcher's line) --

    /** B4S_GOV_MIN_FPS's default (b4s/perf_android.c). */
    static final int GOVERNOR_FLOOR = 20;

    /** hz / n as a whole fps within 1.5 % (a whole number of refresh periods), else 0. */
    static int governorRung(double hz, int n) {
        final double r = hz / n;
        final int whole = (int) (r + 0.5);
        return whole > 0 && Math.abs(r - whole) <= 0.015 * whole ? whole : 0;
    }

    /** One step down from `cap`: the highest rung at least 10 % under it, at or above `floor`; else the floor, else `cap`. */
    static int governorDown(double hz, int cap, int floor) {
        final int top = cap > 0 ? cap : 61;
        for (int n = 1; n <= 64; n++) {
            final int r = governorRung(hz, n);
            if (r == 0 || r * 10 > top * 9) continue;
            if (r >= floor) return r;
            break;
        }
        return floor < top ? floor : cap;
    }

    /** The lock, then each step the governor takes down to the floor when the phone stays hot. */
    static List<Integer> governorSteps(double hz, int lock, int floor) {
        final List<Integer> out = new ArrayList<>();
        out.add(lock);
        int cap = lock;
        for (int i = 0; i < 12; i++) {
            final int next = governorDown(hz, cap, floor);
            if (next == cap || next == 0) break;
            out.add(next);
            cap = next;
        }
        return out;
    }

    // --- the launcher's words (Indonesian) ----------------------------------------------------------------------

    /** The line under "Batas FPS": the panel's rates, what is even on it, and whether the lock is. */
    static String note(float[] rates, int fps) {
        final String hz = hzList(rates);
        if (hz.isEmpty()) return "Refresh rate layar tidak terbaca: batas tetap dipakai, kerataannya tidak bisa dicek.";
        final StringBuilder s = new StringBuilder("Layar HP ini: ").append(hz).append('.');
        final List<Integer> even = evenPresets(rates);
        if (!even.isEmpty()) s.append(" Paling rata: ").append(join(even)).append(" FPS.");
        s.append('\n').append(lockLine(rates, fps));
        return s.toString();
    }

    /** One line on lock `fps`: even at which refresh, or a warning with the even choices near it. */
    static String lockLine(float[] rates, int fps) {
        final float mode = evenMode(rates, fps);
        if (mode > 0f) {
            return fps + " FPS rata di " + Math.round(mode) + " Hz: tiap frame tampil " + periods(mode, fps)
                    + " refresh. Layar diminta pindah ke " + Math.round(mode) + " Hz saat main.";
        }
        if (distinct(rates).length == 0) return fps + " FPS.";
        final String near = evenNeighbours(rates, fps);
        return "! " + fps + " FPS tidak membagi " + hzList(rates) + ": frame tampil bergantian lebih lama dan lebih "
                + "singkat, gerak kurang rata." + (near.isEmpty() ? "" : " Yang rata di HP ini: " + near + " FPS.");
    }

    /** A preset's line in the sheet: what it is for, and whether it is even here. */
    static String presetAbout(float[] rates, int fps) {
        final String use;
        switch (fps) {
            case 20:
                use = "Untuk HP yang tidak kuat 30 (Mali-G57 dan sejenisnya): 20 yang rata lebih enak dari 30 yang patah.";
                break;
            case 24: // B4S, 2026-12-10: offered in the sheet with hint24 only
                use = "Untuk HP yang battle-nya tertahan di 20 dengan batas 30.";
                break;
            case 25:
                use = "Di antara 20 dan 30.";
                break;
            case 30:
                use = "Disarankan. Stabil dan HP lebih dingin.";
                break;
            case 40:
                use = "Untuk HP yang kuat di atas 30 tapi tidak sampai 60 (panel 120 Hz).";
                break;
            case 45:
                use = "Untuk HP yang kuat di atas 30 tapi tidak sampai 60 (panel 90 Hz).";
                break;
            case 50:
                use = "Rata hanya di panel 100 atau 150 Hz.";
                break;
            case 60:
                use = "Untuk HP flagship (Snapdragon 8 Gen 2 ke atas). Layar persiapan battle tetap 30 (pilihan game). "
                        + "HP lebih cepat panas.";
                break;
            default:
                use = "";
        }
        final float mode = evenMode(rates, fps);
        final String here = distinct(rates).length == 0 ? ""
                : mode > 0f ? "Rata di " + Math.round(mode) + " Hz." : "Tidak rata di layar ini.";
        return (use + " " + here).trim();
    }

    /** For the logs (game.log's device line, device.txt): the panel and what the lock asks of it. */
    static String panelDescription(float[] rates, int fps) {
        final String hz = hzList(rates);
        if (hz.isEmpty()) return "panel modes unknown: the system decides the refresh";
        final float even = evenMode(rates, fps), asked = surfaceRate(rates, fps);
        final StringBuilder s = new StringBuilder("panel ").append(hz.replace(", ", "/"));
        if (even > 0f) {
            final int n = periods(even, fps);
            s.append(": asks for ").append(hzValue(asked)).append(" (B4S_FRAME_RATE=").append(hzValue(asked)).append(") -> the ")
                    .append(Math.round(even)).append(" Hz mode, ").append(n).append(n == 1 ? " refresh period" : " refresh periods")
                    .append(" a frame");
        } else if (asked > 0f) {
            s.append(": no mode at a multiple of ").append(fps).append(" fps (paced at 1/fps, uneven); asks for the fastest, ")
                    .append(Math.round(asked)).append(" Hz (B4S_FRAME_RATE=").append(Math.round(asked)).append(')');
        } else {
            s.append(": no mode at a multiple of ").append(fps).append(" fps; the system decides the refresh");
        }
        return s.toString();
    }

    private static String join(List<Integer> values) {
        final StringBuilder s = new StringBuilder();
        for (int i = 0; i < values.size(); i++) {
            if (i > 0) s.append(i == values.size() - 1 ? " dan " : ", ");
            s.append(values.get(i));
        }
        return s.toString();
    }

    /** B4S, 2026-12-10: B4S_PANEL_MODES, "60,90,120" (every rate once, ascending), or "" when unknown. */
    static String modesValue(float[] rates) {
        final StringBuilder s = new StringBuilder();
        for (float r : distinct(rates)) {
            if (s.length() > 0) s.append(',');
            s.append(hzValue(r));
        }
        return s.toString();
    }

    /** "%.0f" without the locale's separators, for env values. */
    static String hzValue(float hz) {
        return String.format(Locale.ROOT, "%.0f", hz);
    }
}
