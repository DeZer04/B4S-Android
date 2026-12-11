package io.github.dezer04.b4s;

import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.FrameMetrics;
import android.view.View;
import android.view.Window;

/**
 * B4S, 2026-12-11 (tester logs, 1.1.1-dev14: PowerVR BXM-8-256 and Mali-G52 MC2, "ANR (6)"): the game window's own views,
 * the on-screen controls (TouchControlsView), are drawn by HWUI on the GPU the game uses. A submission of the game kept
 * the GPU for 7-15 s ("GPU macet"); HWUI's RenderThread got stuck behind it (a buffer the GPU had not finished, then the
 * driver's wait), a touch redrew the controls, the UI thread waited in ThreadedRenderer.syncAndDrawFrame for the
 * RenderThread, input was no longer dispatched, and Android closed the game after 5 s ("Input dispatching timed out ...
 * MotionEvent(action=MOVE)").
 *
 * The gate keeps the controls' frames from piling up behind such a GPU, so the UI thread never hands HWUI a frame while
 * the RenderThread still works on an earlier one:
 * - redraw (the controls' invalidate) is held while the RenderThread has not finished the controls' last frame (a frame
 *   commit callback, ViewTreeObserver.registerFrameCommitCallback), while their last two frames are not on screen yet, or
 *   while the last one is not on screen 100 ms after it was drawn. "On screen": the window's FrameMetrics
 *   (Window.addOnFrameMetricsAvailableListener, on a thread of its own) came for that frame's vsync (View.getDrawingTime
 *   and FrameMetrics.VSYNC_TIMESTAMP are the same Choreographer frame time); from Android 12 they come once SurfaceFlinger
 *   took the buffer, i.e. once the GPU finished it. Two frames on their way and the one on screen are the three buffers
 *   HWUI has: the RenderThread never waits for a free one.
 * - a held redraw is done once (the latest state) when that frame is through: at its commit, at a frame's metrics, or at
 *   a check every 150 ms while something is held;
 * - GameActivity holds the in-game menu and the leave question the same way (defer: a new window waits on the RenderThread
 *   as it is made and as it draws), and does not hide or show the controls meanwhile (busy: a visibility change draws).
 * The touches reach the game at once all the same (TouchControlsView.send is not drawing), and so does the buzz. In normal
 * play a frame is through in a few ms, before the next refresh: nothing changes. game.log gets one line when a hold of
 * 500 ms or more ends ("B4S UI: overlay redraw held for N ms ..."), at most one every 5 s. A hold is given up after 30 s (a
 * GPU that never comes back: the game is lost either way, and a frozen overlay would hide that). The layout editor (no
 * game, no Listener) has no gate: TouchControlsView invalidates as before.
 */
final class FrameGate implements Window.OnFrameMetricsAvailableListener {
    private static final String TAG = "B4S";
    /** The controls' last frame not on screen this long after its draw: the GPU is behind (normal: 1-2 refreshes). */
    private static final long BEHIND_MS = 100;
    /** Something held is looked at again this often (besides each commit and each frame's metrics). */
    private static final long RECHECK_MS = 150;
    /** A commit callback whose frame never came (the view was not drawn after all): forgotten after this long. */
    private static final long NOT_DRAWN_MS = 500;
    /** Shorter holds are the normal pacing (a frame still on the RenderThread): not logged. */
    private static final long LOG_MIN_MS = 500;
    private static final long LOG_EVERY_MS = 5000;
    private static final long GIVE_UP_MS = 30000;
    /** View.getDrawingTime and VSYNC_TIMESTAMP / 1e6 are the same number; frames are 4 ms or more apart (240 Hz). */
    private static final long SAME_FRAME_MS = 2;

    private static HandlerThread metricsThread;

    private final Handler main = new Handler(Looper.getMainLooper());
    private final Runnable check = this::check;

    // Written on the metrics thread, read on the UI thread.
    /** The vsync (ms) of the window's latest frame on screen. */
    private volatile long shownVsync;
    /** FrameMetrics arrive in this window (else only the commit counts). */
    private volatile boolean metricsSeen;
    /** Something is held: a frame's metrics look again at once. */
    private volatile boolean waiting;

    // UI thread only.
    /** The controls' last two frames (vsync, ms; 0: none) and when the last one was drawn. */
    private long lastVsync, prevVsync, lastDrawnAt;
    /** A commit callback asked for (armGen), and whether its frame was drawn, since armedAt. */
    private boolean commitWaiting, armedDrawn;
    private long armedAt;
    private int armGen;
    /** A redraw held (of pendingView), and an action held (the latest wins). */
    private boolean pending;
    private View pendingView;
    private Runnable deferred;
    /** When this hold began (0: none), whether an action waited in it, and whether it was given up. */
    private long heldSince;
    private boolean actionHeld, gaveUp, checkPosted;
    private long lastLogAt = -LOG_EVERY_MS;
    private int notLogged;

    FrameGate(Window window) {
        try {
            synchronized (FrameGate.class) {
                if (metricsThread == null) {
                    metricsThread = new HandlerThread("b4s:frame-gate", android.os.Process.THREAD_PRIORITY_DISPLAY);
                    metricsThread.start();
                }
            }
            window.addOnFrameMetricsAvailableListener(this, new Handler(metricsThread.getLooper()));
        } catch (RuntimeException e) {
            Log.w(TAG, "no frame metrics for the game window: the controls' redraws wait for the frame commit only", e);
        }
    }

    /** Metrics thread: a frame of the game window is on screen. */
    @Override
    public void onFrameMetricsAvailable(Window window, FrameMetrics metrics, int dropCountSinceLastInvocation) {
        final long vsync = metrics.getMetric(FrameMetrics.VSYNC_TIMESTAMP) / 1_000_000L;
        if (vsync <= 0) return;
        if (vsync > shownVsync) shownVsync = vsync;
        metricsSeen = true;
        if (waiting) main.post(check);
    }

    /** The view's invalidate, or held (done once later) while busy. */
    void redraw(View v) {
        if (busy()) {
            pending = true;
            pendingView = v;
            hold();
            return;
        }
        // A frame comes only for a view on screen (an invisible one's invalidate does nothing), and a commit callback only
        // with HWUI.
        if (v.isShown() && v.getWindowVisibility() == View.VISIBLE && v.isHardwareAccelerated()) arm(v);
        v.invalidate();
    }

    /** From the view's onDraw, when it draws something (an empty frame shows nothing and reports no metrics). */
    void drawn(View v) {
        final long vsync = v.getDrawingTime();
        if (vsync <= 0) return;
        if (vsync != lastVsync) {
            prevVsync = lastVsync;
            lastVsync = vsync;
        }
        lastDrawnAt = SystemClock.uptimeMillis();
        if (commitWaiting) armedDrawn = true;
        pending = false; // this frame shows the latest state
    }

    /**
     * Holds `action` while busy (true: it runs once the frame is through; a later one replaces it), else false: the caller
     * goes on now.
     */
    boolean defer(Runnable action) {
        if (!busy()) return false;
        deferred = action;
        actionHeld = true;
        hold();
        return true;
    }

    /** The game window's last frame is not through: a draw now could wait for the GPU on the UI thread. */
    boolean busy() {
        final long now = SystemClock.uptimeMillis();
        // A commit callback whose frame is on screen already, or that no frame took: nothing left to wait for.
        if (commitWaiting && (armedDrawn ? onScreen(lastVsync) : now - armedAt > NOT_DRAWN_MS)) commitWaiting = false;
        final boolean behind = commitWaiting || metricsSeen && (!onScreen(prevVsync)
                || !onScreen(lastVsync) && now - lastDrawnAt > BEHIND_MS);
        if (behind && heldSince != 0 && now - heldSince > GIVE_UP_MS) {
            gaveUp = true;
            return false;
        }
        return behind;
    }

    private boolean onScreen(long vsync) {
        return vsync == 0 || shownVsync + SAME_FRAME_MS >= vsync;
    }

    /** The next frame's commit callback (the window's next draw takes it, with this view's redraw). */
    private void arm(View v) {
        final int gen = ++armGen;
        try {
            v.getViewTreeObserver().registerFrameCommitCallback(() -> committed(gen));
        } catch (RuntimeException e) {
            return; // the view left its window meanwhile: no frame to wait for
        }
        commitWaiting = true;
        armedDrawn = false;
        armedAt = SystemClock.uptimeMillis();
    }

    private void committed(int gen) {
        if (gen != armGen) return; // an older frame's
        commitWaiting = false;
        if (waiting) check();
    }

    private void hold() {
        if (heldSince == 0) heldSince = SystemClock.uptimeMillis();
        waiting = true;
        if (!checkPosted) {
            checkPosted = true;
            main.postDelayed(check, RECHECK_MS);
        }
    }

    /** UI thread: what is held goes on once the frame is through. */
    private void check() {
        main.removeCallbacks(check);
        checkPosted = false;
        if (!pending && deferred == null) {
            endHold();
            return;
        }
        if (busy()) {
            checkPosted = true;
            main.postDelayed(check, RECHECK_MS);
            return;
        }
        endHold();
        final Runnable action = deferred;
        deferred = null;
        if (action != null) action.run();
        if (pending) {
            pending = false;
            final View v = pendingView;
            pendingView = null;
            if (v != null) redraw(v);
        }
    }

    private void endHold() {
        waiting = false;
        if (heldSince == 0) return;
        final long now = SystemClock.uptimeMillis(), held = now - heldSince;
        final boolean action = actionHeld, gaveUpNow = gaveUp;
        heldSince = 0;
        actionHeld = gaveUp = false;
        if (held < LOG_MIN_MS) return;
        if (now - lastLogAt < LOG_EVERY_MS) {
            ++notLogged;
            return;
        }
        lastLogAt = now;
        org.libsdl.app.SDLSurface.b4sLog("overlay redraw held for " + held + " ms (the GPU did not finish the previous frame)"
                + (action ? "; the in-game menu or the leave question waited for it" : "")
                + (gaveUpNow ? "; given up after " + GIVE_UP_MS / 1000 + " s" : "")
                + (notLogged > 0 ? "; " + notLogged + " more held since the last such line" : ""));
        notLogged = 0;
    }
}
