package io.github.dezer04.b4s;

import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLongArray;
import java.util.function.Consumer;

/**
 * B4S, 2026-12-11 (FrameGate 2): FrameGate's rules without Android classes, so that tools/app/check_frame_gate.py runs them on
 * the PC (tools/app/gatetest/FrameGateCoreTest.java). Times in ms: `now` from SystemClock.uptimeMillis, a frame's time from
 * View.getDrawingTime (the controls' draw) and FrameMetrics.VSYNC_TIMESTAMP / 1e6 (a frame of the window on screen), which
 * are the same Choreographer frame time in AOSP. metrics() runs on FrameGate's metrics thread, everything else on the UI
 * thread.
 *
 * Why the second version (1.1.1-dev17, POCO X3 NFC, Android 12 custom ROM): the first one held the controls' redraws
 * whenever their last frame had no FrameMetrics 100 ms after its draw, trusting the metrics once any had come. After an app
 * switch the window got a new surface and Android 12 sent no metrics for its frames any more (its FrameMetrics filter
 * compares frame numbers, which start again on a new surface), so the controls froze, the in-game menu waited 30 s, and
 * game.log showed "held for 30028 ms ... given up after 30 s" with the GPU at 29 fps and no stall. Now:
 * - RENDER_THREAD: a redraw waits while HWUI's RenderThread has not finished the controls' last frame (its frame commit
 *   callback has not come). This is the rule that keeps the UI thread out of syncAndDrawFrame while the RenderThread is
 *   stuck behind the GPU (the PowerVR BXM-8-256 and Mali-G52 MC2 ANRs of 1.1.1-dev14). It holds only once a commit
 *   callback has been seen on this phone, a frame of ours that the window never drew is forgotten after NOT_DRAWN_MS, and a
 *   hold is given up after GIVE_UP_MS.
 * - NOT_SHOWN: a redraw waits while the controls' last frame is not on screen BEHIND_MS after its draw, only while
 *   FrameMetrics match the controls' own frames (MATCHES_LIVE of them, counted again from zero whenever the window is
 *   hidden or shown: a new surface), and never for longer than NOT_SHOWN_MAX_MS: then the rule rests until the metrics
 *   match again. It keeps the RenderThread free when the GPU stalls and nobody is touching.
 * game.log: one line as the gate starts (on or off, B4S_FRAME_GATE), one when this window's metrics match the controls'
 * frames or have not after FRAMES_TO_DECIDE of them, one when NOT_SHOWN rests, and a line for every hold of LOG_MIN_MS or
 * more (at most one every LOG_EVERY_MS; the others counted in the next).
 */
final class FrameGateCore {
    static final int NONE = 0, RENDER_THREAD = 1, NOT_SHOWN = 2;
    /** The controls' last frame not on screen this long after its draw: the GPU is behind (normal: 1-3 refreshes). */
    static final long BEHIND_MS = 250;
    /** NOT_SHOWN holds at most this long (it starts BEHIND_MS after the draw), then rests until the metrics match again. */
    static final long NOT_SHOWN_MAX_MS = 2000;
    /** A commit callback asked for whose frame the window never drew (the view was not drawn after all): forgotten. */
    static final long NOT_DRAWN_MS = 500;
    /** Any hold ends after this long (a GPU that never comes back: the game is lost either way). */
    static final long GIVE_UP_MS = 30000;
    static final long LOG_MIN_MS = 200;
    static final long LOG_EVERY_MS = 5000;
    /** View.getDrawingTime and VSYNC_TIMESTAMP / 1e6 are the same number; frames are 4 ms or more apart (240 Hz). */
    static final long SAME_FRAME_MS = 2;
    /** The controls' frames that must be found in the window's metrics (since the window was last shown) for NOT_SHOWN. */
    static final int MATCHES_LIVE = 2;
    /** Without a match after this many of the controls' frames, game.log says that NOT_SHOWN stays off. */
    static final int FRAMES_TO_DECIDE = 30;
    private static final int RING = 8;
    private static final int LINES = 24; // the gate's own lines (not holds) in one session at most

    private final boolean on;
    private final Consumer<String> log;

    // The metrics thread writes these (the UI thread clears them when the window is hidden or shown).
    private volatile long shownVsync;
    private final AtomicInteger metricsSeen = new AtomicInteger(), matches = new AtomicInteger();
    /** The controls' last frames (frame time, ms; 0: none), for the metrics thread to match. */
    private final AtomicLongArray drawn = new AtomicLongArray(RING);

    // UI thread only.
    private int ringPos, armGen, drawnSinceShown, shownCount, linesLeft = LINES;
    private boolean commitSeen, commitWaiting, armedDrawn;
    private long armedAt, lastVsync, lastDrawnAt;
    /** What game.log was told about this window's metrics since it was shown: 0 nothing, 1 they match, 2 they do not. */
    private int metricsState;
    private int rule;
    private long heldSince;
    private int heldBy;
    private boolean actionHeld, gaveUp;
    private long lastLogAt = -LOG_EVERY_MS;
    private int notLogged;

    FrameGateCore(boolean on, Consumer<String> log) {
        this.on = on;
        this.log = log;
        log.accept(on ? "frame gate: on (env.txt B4S_FRAME_GATE=0 turns it off): a redraw of the on-screen controls waits while"
                + " HWUI's RenderThread has not finished their last frame (frame commit), and, while this window's FrameMetrics"
                + " match their frames, while the last one is not on screen " + BEHIND_MS + " ms after its draw (at most "
                + NOT_SHOWN_MAX_MS / 1000 + " s); the in-game menu and the leave question wait the same way"
                : "frame gate: off (env.txt B4S_FRAME_GATE=0): the on-screen controls redraw at once, the menu opens at once");
    }

    boolean on() {
        return on;
    }

    /** Metrics thread: a frame of the window (its frame time) is on screen. */
    void metrics(long vsync) {
        if (!on || vsync <= 0) return;
        if (vsync > shownVsync) shownVsync = vsync;
        metricsSeen.incrementAndGet();
        for (int i = 0; i < RING; ++i) {
            final long d = drawn.get(i);
            if (d != 0 && Math.abs(vsync - d) <= SAME_FRAME_MS) {
                matches.incrementAndGet();
                return;
            }
        }
    }

    /** The window's FrameMetrics match the controls' frames since it was last shown: NOT_SHOWN may hold. */
    boolean metricsLive() {
        return on && matches.get() >= MATCHES_LIVE;
    }

    /** A commit callback is asked for with the controls' next redraw; its generation for committed(). */
    int arm(long now) {
        commitWaiting = true;
        armedDrawn = false;
        armedAt = now;
        return ++armGen;
    }

    /** The commit callback could not be registered after all. */
    void disarm(int gen) {
        if (gen == armGen) commitWaiting = false;
    }

    /** A commit callback ran: the RenderThread finished that frame. True: the one waited for. */
    boolean committed(int gen) {
        commitSeen = true;
        if (gen != armGen) return false;
        commitWaiting = false;
        return true;
    }

    /** The controls drew a frame with content (their onDraw) for the Choreographer frame time `vsync`. */
    void drawn(long vsync, long now) {
        if (!on || vsync <= 0) return;
        if (vsync != lastVsync) {
            lastVsync = vsync;
            drawn.set(ringPos++ & (RING - 1), vsync);
            ++drawnSinceShown;
        }
        lastDrawnAt = now;
        if (commitWaiting) armedDrawn = true;
        tellMetrics();
    }

    /** The window was hidden or shown (a new surface): what was in flight is moot, the metrics must match again. */
    void windowShown(boolean shown) {
        commitWaiting = armedDrawn = false;
        lastVsync = lastDrawnAt = 0;
        for (int i = 0; i < RING; ++i) drawn.set(i, 0);
        matches.set(0);
        metricsSeen.set(0);
        drawnSinceShown = 0;
        metricsState = 0;
        if (shown) ++shownCount;
    }

    private boolean onScreen(long vsync) {
        return vsync == 0 || shownVsync + SAME_FRAME_MS >= vsync;
    }

    /** The rule that holds a draw now (NONE, RENDER_THREAD, NOT_SHOWN). */
    int rule(long now) {
        if (!on) return NONE;
        if (commitWaiting && (armedDrawn ? metricsLive() && onScreen(lastVsync) : now - armedAt > NOT_DRAWN_MS)) {
            commitWaiting = false; // on screen already, or no frame took it: nothing left to wait for
        }
        if (commitWaiting && commitSeen) return RENDER_THREAD;
        if (lastVsync != 0 && metricsLive() && !onScreen(lastVsync)) {
            final long late = now - lastDrawnAt;
            if (late > BEHIND_MS + NOT_SHOWN_MAX_MS) {
                rest(late);
                return NONE;
            }
            if (late > BEHIND_MS) return NOT_SHOWN;
        }
        return NONE;
    }

    /** The game window's last frame is not through: a draw now could wait for the GPU on the UI thread. */
    boolean busy(long now) {
        rule = rule(now);
        if (rule == NONE) return false;
        if (heldSince != 0 && now - heldSince > GIVE_UP_MS) {
            gaveUp = true;
            return false;
        }
        return true;
    }

    /** NOT_SHOWN held its longest: the metrics may have stopped for this window. It rests until they match again. */
    private void rest(long late) {
        matches.set(0);
        for (int i = 0; i < RING; ++i) drawn.set(i, 0);
        drawnSinceShown = 0;
        metricsState = 2;
        line("frame gate: the controls' last frame is not on screen " + late + " ms after its draw (FrameMetrics stopped,"
                + " or the GPU is stuck): the on-screen rule rests until the metrics match their frames again; the RenderThread"
                + " rule stays");
    }

    /** What is held now (busy() was true): a redraw, or an action (`action`: the menu or the leave question). */
    void hold(long now, boolean action) {
        if (heldSince == 0) heldSince = now;
        heldBy |= rule;
        actionHeld |= action;
    }

    boolean holding() {
        return heldSince != 0;
    }

    /** The hold ends (what was held goes on): its line in game.log when it lasted LOG_MIN_MS or more. */
    void endHold(long now) {
        if (heldSince == 0) return;
        final long held = now - heldSince;
        final int by = heldBy;
        final boolean action = actionHeld, gaveUpNow = gaveUp;
        heldSince = 0;
        heldBy = 0;
        actionHeld = gaveUp = false;
        if (held < LOG_MIN_MS) return;
        if (now - lastLogAt < LOG_EVERY_MS) {
            ++notLogged;
            return;
        }
        lastLogAt = now;
        final String why = (by & RENDER_THREAD) != 0 && (by & NOT_SHOWN) != 0
                ? "HWUI's RenderThread had not finished the previous frame, and it was not on screen"
                : (by & RENDER_THREAD) != 0 ? "HWUI's RenderThread had not finished the previous frame"
                : "the previous frame was not on screen " + BEHIND_MS + " ms after its draw";
        log.accept("overlay redraw held for " + held + " ms (the GPU did not finish the previous frame: " + why + ")"
                + (action ? "; the in-game menu or the leave question waited for it" : "")
                + (gaveUpNow ? "; given up after " + GIVE_UP_MS / 1000 + " s" : "")
                + (notLogged > 0 ? "; " + notLogged + " more held 200 ms or longer since the last such line" : ""));
        notLogged = 0;
    }

    /** game.log, once per window shown: whether the window's FrameMetrics match the controls' frames. */
    private void tellMetrics() {
        if (metricsLive()) {
            if (metricsState == 1) return;
            metricsState = 1;
            line("frame gate: FrameMetrics match the controls' frames" + (shownCount > 1 ? " again (the window was shown again)"
                    : "") + ": the on-screen rule is on; frame commits " + (commitSeen ? "seen" : "not seen yet"));
        } else if (metricsState == 0 && drawnSinceShown >= FRAMES_TO_DECIDE) {
            metricsState = 2;
            line("frame gate: no FrameMetrics matched the controls' last " + drawnSinceShown + " frames" + (shownCount > 1
                    ? " since the window was shown again" : "") + " (" + metricsSeen.get() + " metrics in the window, latest"
                    + " frame shown " + shownVsync + ", latest drawn " + lastVsync + "): the on-screen rule stays off, the"
                    + " RenderThread rule only; frame commits " + (commitSeen ? "seen" : "not seen"));
        }
    }

    private void line(String s) {
        if (linesLeft <= 0) return;
        --linesLeft;
        log.accept(s);
    }
}
