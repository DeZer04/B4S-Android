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
 * The gate holds the controls' redraw (redraw) while their last frame is not through, and does it once (the latest state)
 * when it is: at its frame commit, at a frame's metrics, or at a check every 150 ms while something is held. The rules are
 * FrameGateCore's (RENDER_THREAD: the RenderThread has not finished the last frame; NOT_SHOWN: it is not on screen 250 ms
 * after its draw, only while this window's FrameMetrics match the controls' frames, at most 2 s). GameActivity holds the
 * in-game menu and the leave question the same way (defer: a new window waits on the RenderThread as it is made and as it
 * draws), and does not hide or show the controls meanwhile (busy: a visibility change draws). The touches reach the game at
 * once all the same (TouchControlsView.send is not drawing), and so does the buzz. In normal play a frame is through in a
 * few ms, before the next refresh: nothing changes. env.txt B4S_FRAME_GATE=0 turns the gate off (GameActivity.frameGate).
 * The layout editor (no game, no Listener) has no gate: TouchControlsView invalidates as before.
 * B4S, 2026-12-11 (FrameGate 2, 1.1.1-dev17 POCO X3 NFC): the on-screen rule only while the metrics are seen to match,
 * counted again whenever the window is hidden or shown (TouchControlsView.onWindowVisibilityChanged -> windowShown).
 */
final class FrameGate implements Window.OnFrameMetricsAvailableListener {
    private static final String TAG = "B4S";
    /** Something held is looked at again this often (besides each commit and each frame's metrics). */
    private static final long RECHECK_MS = 150;

    private static HandlerThread metricsThread;

    private final FrameGateCore core;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Runnable check = this::check;
    /** Something is held: a frame's metrics look again at once (read on the metrics thread). */
    private volatile boolean waiting;

    // UI thread only.
    /** A redraw held (of pendingView), and an action held (the latest wins). */
    private boolean pending, checkPosted;
    private View pendingView;
    private Runnable deferred;

    FrameGate(Window window, boolean on) {
        core = new FrameGateCore(on, org.libsdl.app.SDLSurface::b4sLog);
        if (!on) return;
        try {
            synchronized (FrameGate.class) {
                if (metricsThread == null) {
                    metricsThread = new HandlerThread("b4s:frame-gate", android.os.Process.THREAD_PRIORITY_DISPLAY);
                    metricsThread.start();
                }
            }
            window.addOnFrameMetricsAvailableListener(this, new Handler(metricsThread.getLooper()));
        } catch (RuntimeException e) {
            Log.w(TAG, "no frame metrics for the game window", e);
            org.libsdl.app.SDLSurface.b4sLog("frame gate: no FrameMetrics for the game window (" + e
                    + "): the RenderThread rule only");
        }
    }

    /** Metrics thread: a frame of the game window is on screen. */
    @Override
    public void onFrameMetricsAvailable(Window window, FrameMetrics metrics, int dropCountSinceLastInvocation) {
        core.metrics(metrics.getMetric(FrameMetrics.VSYNC_TIMESTAMP) / 1_000_000L);
        if (waiting) main.post(check);
    }

    /** The view's invalidate, or held (done once later) while busy. */
    void redraw(View v) {
        final long now = SystemClock.uptimeMillis();
        if (core.busy(now)) {
            pending = true;
            pendingView = v;
            hold(now, false);
            return;
        }
        // A frame comes only for a view on screen (an invisible one's invalidate does nothing), and a commit callback only
        // with HWUI.
        if (core.on() && v.isShown() && v.getWindowVisibility() == View.VISIBLE && v.isHardwareAccelerated()) arm(v, now);
        v.invalidate();
    }

    /** From the view's onDraw, when it draws something (an empty frame shows nothing and reports no metrics). */
    void drawn(View v) {
        core.drawn(v.getDrawingTime(), SystemClock.uptimeMillis());
        pending = false; // this frame shows the latest state
    }

    /** The game window was hidden or shown (its surface goes or comes): what was in flight no longer counts. */
    void windowShown(boolean shown) {
        core.windowShown(shown);
        if (waiting) check();
    }

    /**
     * Holds `action` while busy (true: it runs once the frame is through; a later one replaces it), else false: the caller
     * goes on now.
     */
    boolean defer(Runnable action) {
        final long now = SystemClock.uptimeMillis();
        if (!core.busy(now)) return false;
        deferred = action;
        hold(now, true);
        return true;
    }

    /** The game window's last frame is not through: a draw now could wait for the GPU on the UI thread. */
    boolean busy() {
        return core.busy(SystemClock.uptimeMillis());
    }

    /** The next frame's commit callback (the window's next draw takes it, with this view's redraw). */
    private void arm(View v, long now) {
        final int gen = core.arm(now);
        try {
            v.getViewTreeObserver().registerFrameCommitCallback(() -> committed(gen));
        } catch (RuntimeException e) {
            core.disarm(gen); // the view left its window meanwhile: no frame to wait for
        }
    }

    private void committed(int gen) {
        core.committed(gen);
        if (waiting) check();
    }

    private void hold(long now, boolean action) {
        core.hold(now, action);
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
        final long now = SystemClock.uptimeMillis();
        if (!pending && deferred == null) {
            waiting = false;
            core.endHold(now);
            return;
        }
        if (core.busy(now)) {
            checkPosted = true;
            main.postDelayed(check, RECHECK_MS);
            return;
        }
        waiting = false;
        core.endHold(now);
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
}
