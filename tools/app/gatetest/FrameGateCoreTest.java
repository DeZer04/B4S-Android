package io.github.dezer04.b4s;

import java.util.ArrayList;
import java.util.List;

/**
 * B4S, 2026-12-11 (FrameGate 2): FrameGateCore's rules on the PC (tools/app/check_frame_gate.py compiles FrameGateCore.java
 * with this file; no Android classes). Each case drives the core as FrameGate does on the UI thread (a redraw asks busy,
 * then arms a commit callback and draws; commits and FrameMetrics come later) with explicit times in ms. Covers normal play,
 * the 1.1.1-dev17 POCO X3 NFC regression (no metrics for a new surface after an app switch on Android 12), metrics that
 * stop or never match, the 1.1.1-dev14 PowerVR/Mali-G52 case (the RenderThread stuck behind a stalled GPU), the limits
 * (NOT_SHOWN at most 2 s, 30 s give-up, a commit no frame took), the switch off, and the hold lines. Exit status 1 on a
 * failure.
 */
public final class FrameGateCoreTest {
    private static int failures, checks;

    private static void check(boolean ok, String what) {
        ++checks;
        if (!ok) {
            ++failures;
            System.out.println("FAIL " + what);
        }
    }

    /** The core and its game.log lines. */
    private static final class Gate {
        final List<String> log = new ArrayList<>();
        final FrameGateCore core;

        Gate(boolean on) {
            core = new FrameGateCore(on, log::add);
            core.windowShown(true); // as TouchControlsView's onWindowVisibilityChanged at its attach
        }

        int count(String part) {
            int n = 0;
            for (String s : log) if (s.contains(part)) ++n;
            return n;
        }

        String last(String part) {
            for (int i = log.size() - 1; i >= 0; --i) if (log.get(i).contains(part)) return log.get(i);
            return "";
        }

        /** A redraw at `t`: false when held (busy), else armed and drawn at frame time `t` (its commit not yet come). */
        int lastGen;

        boolean redraw(long t) {
            if (core.busy(t)) {
                core.hold(t, false);
                return false;
            }
            lastGen = core.arm(t);
            core.drawn(t, t + 1);
            return true;
        }
    }

    /** Normal play at 60 Hz: commits 4 ms after the draw, metrics two frames later; nothing held 200 ms, the rule on. */
    private static Gate normal(long until) {
        final Gate g = new Gate(true);
        for (long t = 0; t < until; t += 16) {
            if (t >= 32) g.core.metrics(t - 32);
            check(g.redraw(t), "normal play: redraw at " + t + " not held");
            if (t > 0) check(g.core.busy(t + 2), "normal play: busy between the draw and its commit (RenderThread) at " + (t + 2));
            g.core.committed(g.lastGen);
            check(!g.core.busy(t + 5), "normal play: free after the commit at " + (t + 5));
        }
        return g;
    }

    public static void main(String[] args) {
        // 1. Normal play: the on-screen rule turns on, no hold line.
        Gate g = normal(2000);
        check(g.count("frame gate: on") == 1, "start line once");
        check(g.count("FrameMetrics match the controls' frames") == 1, "metrics match line once");
        check(g.core.metricsLive(), "metrics live in normal play");
        check(g.count("overlay redraw held") == 0, "no hold line in normal play");

        // 2. The X3 NFC regression: an app switch (window hidden and shown), then Android 12 sends no metrics for the new
        // surface. Redraws after pauses of every length must never be held past the commit.
        g.core.windowShown(false);
        g.core.windowShown(true);
        check(!g.core.metricsLive(), "after the window was shown again the metrics must match again");
        long t = 10_000;
        for (int i = 0; i < 40; ++i, t += (i % 5 == 0 ? 700 : 16)) { // pauses of 700 ms now and then
            check(g.redraw(t), "new surface without metrics: redraw at " + t + " not held");
            g.core.committed(g.lastGen);
        }
        check(g.count("no FrameMetrics matched the controls' last 30 frames since the window was shown again") == 1,
                "the no-match line after 30 frames on the new surface: " + g.log);
        // A touch 5 s after the last frame (the old gate held here until its 30 s give-up).
        check(g.redraw(t + 5000), "new surface without metrics: a touch after 5 s is not held");
        g.core.committed(g.lastGen);
        check(g.count("overlay redraw held") == 0, "no hold line on the new surface");
        // The metrics come back (frame numbers caught up): the rule turns on again.
        long t2 = t + 6000;
        for (int i = 0; i < 6; ++i, t2 += 16) {
            g.redraw(t2);
            g.core.committed(g.lastGen);
            g.core.metrics(t2);
        }
        g.redraw(t2);
        g.core.committed(g.lastGen);
        check(g.core.metricsLive() && g.count("match the controls' frames again") == 1, "metrics match again: " + g.log);

        // 3. Metrics stop in the middle of a surface (no window change): NOT_SHOWN holds at most 2 s after the draw, then
        // rests until they match again.
        g = normal(1000);
        g.redraw(1000);
        g.core.committed(g.lastGen); // the frame drawn at 1000 never shows
        check(!g.core.busy(1200), "not shown 200 ms after the draw: not held yet");
        check(g.core.busy(1300), "not shown 300 ms after the draw: held (NOT_SHOWN)");
        g.core.hold(1300, false);
        check(g.core.busy(3200), "still held 2.2 s after the draw");
        check(!g.core.busy(3300), "NOT_SHOWN rests 2.25 s after the draw");
        g.core.endHold(3300);
        check(g.count("the on-screen rule rests") == 1, "the rest line");
        check(g.last("overlay redraw held").contains("held for 2000 ms") && g.last("overlay redraw held").contains("not on screen"),
                "the hold line names NOT_SHOWN: " + g.last("overlay redraw held"));
        check(!g.core.metricsLive(), "not live after the rest");
        check(g.redraw(3400), "redraws go on after the rest");
        g.core.committed(g.lastGen);
        check(!g.core.busy(6000), "no NOT_SHOWN hold while resting, however late");

        // 4. Metrics that never match (a ROM with other frame times), and 5. no metrics at all: never NOT_SHOWN.
        for (int kind = 0; kind < 2; ++kind) {
            g = new Gate(true);
            for (t = 0; t < 1500; t += 16) {
                if (kind == 0 && t >= 32) g.core.metrics(t - 32 - 7); // 7 ms off
                check(g.redraw(t), (kind == 0 ? "mismatched" : "no") + " metrics: redraw at " + t + " not held");
                g.core.committed(g.lastGen);
            }
            check(g.redraw(t + 3000), (kind == 0 ? "mismatched" : "no") + " metrics: a touch after 3 s not held");
            check(!g.core.metricsLive(), (kind == 0 ? "mismatched" : "no") + " metrics: never live");
            check(g.count("no FrameMetrics matched the controls' last 30 frames (") == 1,
                    (kind == 0 ? "mismatched" : "no") + " metrics: the no-match line: " + g.log);
        }

        // 6. The PowerVR / Mali-G52 case: the GPU stalls 12 s and the RenderThread is stuck in the controls' frame (no
        // commit, no metrics). Every touch in the stall is held; the hold ends at the commit and is logged.
        g = normal(1000);
        check(g.redraw(1000), "the frame before the stall");
        for (t = 1016; t < 13_000; t += 16) {
            check(g.core.busy(t), "stall: held at " + t + " (RenderThread)");
            g.core.hold(t, t == 5000);
        }
        g.core.committed(g.lastGen);
        check(!g.core.busy(13_000), "stall over at the commit");
        g.core.endHold(13_000);
        final String stall = g.last("overlay redraw held");
        check(stall.contains("held for 11984 ms") && stall.contains("RenderThread") && stall.contains("menu")
                && !stall.contains("given up"), "the stall's hold line: " + stall);

        // 7. A commit that never comes: given up after 30 s.
        g = normal(500);
        g.redraw(500);
        g.core.hold(600, false);
        check(g.core.busy(30_500), "held 29.9 s");
        check(!g.core.busy(30_700), "given up after 30 s");
        g.core.endHold(30_700);
        check(g.last("overlay redraw held").contains("given up after 30 s"), "the give-up line");

        // 8. A phone whose commit callbacks never come: the RenderThread rule never holds.
        g = new Gate(true);
        for (t = 0; t < 1000; t += 16) {
            check(g.redraw(t), "no commit callbacks: redraw at " + t + " not held");
        }

        // 9. B4S_FRAME_GATE=0.
        g = new Gate(false);
        check(g.count("frame gate: off") == 1, "the off line");
        g.core.arm(0);
        g.core.drawn(0, 1);
        g.core.committed(1);
        g.core.arm(16);
        check(!g.core.busy(5000), "off: never busy");

        // 10. A commit asked for whose frame never came (the view was not drawn): forgotten after 500 ms.
        g = normal(500);
        g.core.metrics(480);
        g.core.metrics(496);
        g.core.arm(600); // no drawn()
        check(g.core.busy(700), "armed, not drawn yet: held");
        check(!g.core.busy(1200), "armed 600 ms ago and never drawn: forgotten");

        // 11. The stall with the RenderThread free and nobody touching: NOT_SHOWN holds from 250 ms until the metrics come.
        g = normal(1000);
        g.redraw(1000);
        g.core.committed(g.lastGen);
        check(g.core.busy(1300), "GPU behind: held");
        g.core.hold(1300, true);
        g.core.metrics(1000);
        check(!g.core.busy(1700), "the frame is on screen: free");
        g.core.endHold(1700);
        check(g.last("overlay redraw held").contains("held for 400 ms"), "the 400 ms hold line: " + g.last("overlay redraw held"));

        // 12. Hold lines: under 200 ms none; at most one every 5 s, the others counted.
        g = normal(1000);
        final int before = g.count("overlay redraw held");
        g.core.hold(2000, false);
        g.core.endHold(2150);
        check(g.count("overlay redraw held") == before, "a 150 ms hold is not logged");
        g.core.hold(3000, false);
        g.core.endHold(3300);
        check(g.count("overlay redraw held") == before + 1, "a 300 ms hold is logged");
        g.core.hold(4000, false);
        g.core.endHold(4300);
        check(g.count("overlay redraw held") == before + 1, "the second 300 ms hold within 5 s is not logged");
        g.core.hold(9000, false);
        g.core.endHold(9300);
        check(g.count("overlay redraw held") == before + 2 && g.last("overlay redraw held").contains("1 more held"),
                "the next line counts it: " + g.last("overlay redraw held"));

        System.out.println(failures == 0 ? "FrameGateCoreTest: " + checks + " checks OK" : "FrameGateCoreTest: " + failures
                + " of " + checks + " checks FAILED");
        System.exit(failures == 0 ? 0 : 1);
    }
}
