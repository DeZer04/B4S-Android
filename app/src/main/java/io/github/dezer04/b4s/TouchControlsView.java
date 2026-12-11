package io.github.dezer04.b4s;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;

/**
 * A DualShock 4 on the screen, for playing without a gamepad: two sticks, the d-pad, the four face
 * buttons, L1/L2/R1/R2, L3/R3, Options and the touchpad button (the title screen and the tips
 * want the touchpad; the Japanese release confirms with Circle and backs out with Cross).
 *
 * Every change goes to the runtime as one state (GameActivity.nativeSetTouchState): PS4 button
 * bits, and each stick as 0..255 or -1 while it is not touched (the gamepad's stick then counts).
 * Fingers slide between buttons (a thumb rolling from Cross to Circle presses Circle).
 *
 * B4S, 2026-12-07: the player's layout (TouchLayout) moves, resizes or hides each control; without one every control
 * sits where it always did. The layout editor (LayoutEditorActivity) shows the same view in edit mode: a tap picks a
 * control, a drag moves it, two fingers pinch its size, and nothing reaches the game.
 */
final class TouchControlsView extends View {
    interface Listener {
        /**
         * B4S, 2026-12-10 (docs/research/input-latency-2026-12-10.md): `eventNs` is when the touch that made this state
         * happened (MotionEvent event time, SystemClock.uptimeNanos' clock = CLOCK_MONOTONIC), 0 when no touch did
         * (released by the view itself, the camera's idle tick): the runtime's "Input latency:" line counts from it.
         */
        void onTouchState(int buttons, int lx, int ly, int rx, int ry, long eventNs);

        /**
         * B4S, 2026-12-07: the "MENU" button: the in-game menu (PauseMenu; L3+R3 on a gamepad). It is a window of its own
         * over the game, so the touches go to it while it is open, not to these controls.
         */
        void onMenuButton();

        /**
         * B4S, 2026-12-11 (FrameGate): the game window's gate, which holds a redraw while the GPU has not finished the
         * last frame (a draw then waited for it on the UI thread: ANR); null: invalidate at once.
         */
        default FrameGate frameGate() {
            return null;
        }
    }

    /** B4S, 2026-12-07: the layout editor: the selection or the layout changed; `moving`: a drag or a pinch goes on. */
    interface EditListener {
        void onEditChanged(boolean moving);
    }

    // OrbisPadData button bits (pcport/runtime_pad.c).
    static final int L3 = 0x2, R3 = 0x4, OPTIONS = 0x8, UP = 0x10, RIGHT = 0x20, DOWN = 0x40, LEFT = 0x80,
            L2 = 0x100, R2 = 0x200, L1 = 0x400, R1 = 0x800, TRIANGLE = 0x1000, CIRCLE = 0x2000,
            CROSS = 0x4000, SQUARE = 0x8000, TOUCHPAD = 0x100000;
    // B4S, 2026-12-07: not a pad button: the in-game menu (Listener.onMenuButton); never sent to the game.
    static final int MENU = 0x40000000;
    // B4S, 2026-12-07: the round controls' names in the saved layout (TouchLayout); a button's is Button.id.
    static final String ID_LSTICK = "lstick", ID_RSTICK = "rstick", ID_DPAD = "dpad", ID_MENU = "menu";

    /** A round or pill-shaped button: centre and size in multiples of the screen's short side. */
    private static final class Button {
        final int bit;
        final String id; // its name in the saved layout (TouchLayout)
        final String label;
        final int color;
        final float fx, fy, fw, fh; // fx from the left (or, when negative, from the right edge)
        final RectF rect = new RectF();
        float size = 1f; // the player's layout: a size, hidden (place)
        boolean hidden;

        Button(int bit, String id, String label, int color, float fx, float fy, float fw, float fh) {
            this.bit = bit;
            this.id = id;
            this.label = label;
            this.color = color;
            this.fx = fx;
            this.fy = fy;
            this.fw = fw;
            this.fh = fh;
        }
    }

    private static final int WHITE = 0xFFFFFFFF;
    private final Button[] buttons = {
            // Face buttons (right), PlayStation colours.
            new Button(TRIANGLE, "triangle", "△", 0xFF4ADE80, -0.24f, 0.36f, 0.13f, 0.13f),
            new Button(CIRCLE, "circle", "○", 0xFFF87171, -0.12f, 0.50f, 0.13f, 0.13f),
            new Button(CROSS, "cross", "×", 0xFF60A5FA, -0.24f, 0.64f, 0.13f, 0.13f),
            new Button(SQUARE, "square", "□", 0xFFF0ABFC, -0.36f, 0.50f, 0.13f, 0.13f),
            // Shoulders.
            new Button(L2, "l2", "L2", WHITE, 0.10f, 0.08f, 0.17f, 0.10f),
            new Button(L1, "l1", "L1", WHITE, 0.10f, 0.20f, 0.17f, 0.10f),
            new Button(R2, "r2", "R2", WHITE, -0.10f, 0.08f, 0.17f, 0.10f),
            new Button(R1, "r1", "R1", WHITE, -0.10f, 0.20f, 0.17f, 0.10f),
            // Middle row: the touchpad (wide), Options.
            new Button(TOUCHPAD, "touchpad", "TOUCHPAD", WHITE, 0f, 0.08f, 0.42f, 0.10f),
            new Button(OPTIONS, "options", "OPTIONS", WHITE, 0.33f, 0.20f, 0.20f, 0.08f),
            // The in-game menu, mirroring Options left of the touchpad.
            new Button(MENU, ID_MENU, "≡ MENU", WHITE, -0.33f, 0.20f, 0.20f, 0.08f),
            // Stick clicks, beside the sticks.
            new Button(L3, "l3", "L3", WHITE, 0.70f, 0.92f, 0.11f, 0.09f),
            new Button(R3, "r3", "R3", WHITE, -0.70f, 0.92f, 0.11f, 0.09f),
    };

    // Sticks and d-pad, in multiples of the short side (x negative: from the right edge).
    private static final float LSTICK_X = 0.40f, LSTICK_Y = 0.74f, RSTICK_X = -0.48f, RSTICK_Y = 0.80f;
    private static final float STICK_R = 0.13f;
    private static final float DPAD_X = 0.20f, DPAD_Y = 0.46f, DPAD_R = 0.14f;
    private static final float MIDDLE_ROW_FROM_CENTRE = 0f; // the touchpad sits in the middle

    private final Listener listener;
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint text = new Paint(Paint.ANTI_ALIAS_FLAG);
    private float unit; // the short side in pixels
    // B4S, 2026-12-07: each stick has its own radius (lsr, rsr), and the d-pad's follows its size too (TouchLayout).
    private float lsx, lsy, rsx, rsy, dpx, dpy, lsr, rsr, dpadR;
    private boolean lsHidden, rsHidden, dpadHidden;
    private TouchLayout layout = new TouchLayout();

    // Which control each finger holds: a button index, STICK_L/STICK_R, DPAD, or NONE.
    private static final int NONE = -1, STICK_L = -2, STICK_RIGHT = -3, DPAD = -4, CAMERA = -5;
    private static final int MAX_POINTERS = 10;
    private final int[] owner = new int[MAX_POINTERS];
    private final int[] pointerId = new int[MAX_POINTERS];
    private final int[] pointerButtons = new int[MAX_POINTERS];
    private float lkx, lky, rkx, rky; // knob offsets, -1..1
    private boolean leftHeld, rightHeld;

    private int sentButtons = -1, sentLx = -2, sentLy = -2, sentRx = -2, sentRy = -2;
    // What the last onDraw showed (held buttons, knobs in steps of 1/KNOB_STEPS of the radius): a held
    // thumb sends a move event at the touch rate, and redrawing for each one kept HWUI's RenderThread and
    // the UI thread at ~1/4 of a big core in battle (2026-12-02 profile).
    private static final float KNOB_STEPS = 24f;
    private long drawnState = -1;
    private boolean swapConfirm;
    // B4S, 2026-12-08 (TouchLayout.OPACITY_KEY, HAPTICS_KEY, SCALE_KEY): the player's opacity (0: nothing drawn, every
    // control still works), the buzz at a press, and one size for every control on top of each one's own.
    private float opacity = TouchLayout.OPACITY_DEFAULT / 100f;
    private boolean haptics = true;
    private float scale = 1f;
    // B4S, 2026-12-10 (docs/research/input-latency-2026-12-10.md): the touch being handled (its event time for send()),
    // and whether each finger's moves come at once instead of once a display frame (requestUnbufferedDispatch).
    private long eventNs;
    private boolean unbuffered = true;

    // B4S, 2026-12-08 ("Geser layar untuk kamera", TouchLayout.CAMERA_KEY): a finger that lands on empty screen in the right
    // 60 % turns the camera as the right stick does, by how fast it slides (a resting finger stops the camera). The
    // deflection starts at CAMERA_MIN so that a slow slide still gets past the game's stick dead zone; a slide of
    // CAMERA_FULL short sides per second is full deflection.
    private static final float CAMERA_MIN = 0.25f, CAMERA_FULL = 1.2f, CAMERA_LEFT_EDGE = 0.4f;
    private static final long CAMERA_IDLE_MS = 50, CAMERA_TICK_MS = 16;
    private boolean cameraSwipe = true, cameraHeld;
    private float camX, camY, camVx, camVy, ckx, cky; // last place, smoothed speed (px/s), deflection -1..1
    private long camT, camMoveT;
    private final Runnable cameraTick = new Runnable() {
        @Override
        public void run() {
            if (!cameraHeld) return;
            // No move event for a moment: the finger rests, so the camera stops.
            if (android.os.SystemClock.uptimeMillis() - camMoveT > CAMERA_IDLE_MS && (ckx != 0 || cky != 0)) {
                camVx = camVy = 0;
                ckx = cky = 0;
                send();
            }
            postDelayed(this, CAMERA_TICK_MS);
        }
    };

    // B4S, 2026-12-11 (docs/research/next-features-2026-12-11.md, feature 1; TouchLayout.FLOAT_KEY, "Stik kiri mengambang"):
    // a finger that lands on empty screen in the lower left (left of FLOAT_RIGHT_EDGE of the width, below FLOAT_TOP of the
    // height, not on a button or the d-pad) takes the left stick there: the stick's base moves under the thumb, so the
    // deflection starts at zero wherever the thumb lands, and the base goes back to its own place (lsHomeX, lsHomeY) when
    // the finger lifts. A touch on the stick's own circle floats too. Off: the stick stays where the layout puts it.
    private static final float FLOAT_RIGHT_EDGE = 0.4f, FLOAT_TOP = 0.3f;
    private boolean floatStick, floatHeld;
    private float lsHomeX, lsHomeY;

    TouchControlsView(Context context, Listener listener) {
        this(context, listener, null);
    }

    /** B4S, 2026-12-07: the layout editor's controls (LayoutEditorActivity): touches pick, move and size them. */
    TouchControlsView(Context context, EditListener editor) {
        this(context, null, editor);
    }

    private TouchControlsView(Context context, Listener listener, EditListener editor) {
        super(context);
        this.listener = listener;
        this.editor = editor;
        for (int i = 0; i < MAX_POINTERS; ++i) {
            owner[i] = NONE;
            pointerId[i] = -1;
        }
        stroke.setStyle(Paint.Style.STROKE);
        text.setTextAlign(Paint.Align.CENTER);
        text.setTypeface(Typeface.DEFAULT_BOLD);
        setHapticFeedbackEnabled(true);
        slop = ViewConfiguration.get(context).getScaledTouchSlop();
    }

    void setSwapConfirm(boolean swap) {
        swapConfirm = swap;
    }

    /** B4S, 2026-12-08: 0..1; at 0 nothing is drawn and the controls still answer (screen recordings). */
    void setOpacity(float opacity) {
        this.opacity = Math.max(0f, Math.min(1f, opacity));
        redraw();
    }

    /** B4S, 2026-12-11: the game's controls through its FrameGate (held while the GPU is behind); the editor's at once. */
    private void redraw() {
        final FrameGate gate = gate();
        if (gate != null) gate.redraw(this);
        else invalidate();
    }

    private FrameGate gate() {
        return listener != null ? listener.frameGate() : null;
    }

    /**
     * B4S, 2026-12-11 (FrameGate 2): the game window hidden or shown (an app switch: its surface goes, a new one comes): the
     * frames in flight no longer count, and the window's FrameMetrics must match the controls' frames again (Android 12
     * sent none for a new surface, and the old gate held the controls 30 s on a POCO X3 NFC).
     */
    @Override
    protected void onWindowVisibilityChanged(int visibility) {
        super.onWindowVisibilityChanged(visibility);
        final FrameGate gate = gate();
        if (gate != null) gate.windowShown(visibility == VISIBLE);
    }

    /**
     * B4S, 2026-12-10: a finger's moves at once (View.requestUnbufferedDispatch at its ACTION_DOWN) instead of batched to
     * the next display frame: up to a refresh (8-17 ms) sooner for the sticks, the d-pad and a thumb sliding onto another
     * button. Redraws stay once a frame (invalidate). env.txt B4S_TOUCH_UNBUFFERED=0 turns it off.
     */
    void setUnbufferedDispatch(boolean on) {
        unbuffered = on;
    }

    /** B4S, 2026-12-08: the buzz at a press ("Getar saat sentuh"). */
    void setHaptics(boolean on) {
        haptics = on;
    }

    /** B4S, 2026-12-08: "Geser layar untuk kamera" (CAMERA). */
    void setCameraSwipe(boolean on) {
        cameraSwipe = on;
        if (!on && cameraHeld) {
            for (int i = 0; i < MAX_POINTERS; ++i) if (owner[i] == CAMERA) releaseSlot(i);
            send();
        }
    }

    /** B4S, 2026-12-11: "Stik kiri mengambang" (floatStick); turned off while a thumb floats the stick, it lets go. */
    void setFloatStick(boolean on) {
        floatStick = on;
        if (!on && floatHeld) {
            for (int i = 0; i < MAX_POINTERS; ++i) if (owner[i] == STICK_L) releaseSlot(i);
            send();
            redraw();
        }
    }

    /** B4S, 2026-12-08: every control's size times `scale` ("Ukuran semua tombol", 0.5..1.5), placed again at once. */
    void setScale(float scale) {
        this.scale = TouchLayout.clamp(scale, TouchLayout.SCALE_MIN / 100f, TouchLayout.SCALE_MAX / 100f);
        place(getWidth(), getHeight());
        redraw();
    }

    /** B4S, 2026-12-07: the player's layout (TouchLayout.load), placed at once when the view has its size. */
    void setLayout(TouchLayout layout) {
        this.layout = layout;
        place(getWidth(), getHeight());
        redraw();
    }

    /** Lets go of everything (the view is hidden, or a gamepad took over). */
    void releaseAll() {
        for (int i = 0; i < MAX_POINTERS; ++i) {
            owner[i] = NONE;
            pointerId[i] = -1;
            pointerButtons[i] = 0;
        }
        leftHeld = rightHeld = false;
        lkx = lky = rkx = rky = 0;
        if (floatHeld) { // B4S, 2026-12-11: a floating stick back to its own place
            floatHeld = false;
            lsx = lsHomeX;
            lsy = lsHomeY;
        }
        cameraHeld = false;
        ckx = cky = 0;
        send();
        redraw();
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        place(w, h);
    }

    /**
     * Where each control goes at this size: its own place, or (B4S, 2026-12-07) the player's from the layout: a centre
     * as fractions of the width and height, a size, hidden; a control the layout names is kept on the screen.
     */
    private void place(int w, int h) {
        if (w <= 0 || h <= 0) return;
        unit = Math.min(w, h);
        for (Button b : buttons) {
            final float cx = b.fx == 0f && b.bit == TOUCHPAD ? w / 2f + MIDDLE_ROW_FROM_CENTRE * unit
                    : b.bit == OPTIONS || b.bit == MENU ? w / 2f + b.fx * unit
                    : b.fx < 0 ? w + b.fx * unit : b.fx * unit;
            final float cy = b.fy * unit;
            final TouchLayout.Place p = layout.get(b.id);
            b.size = (p != null ? p.size : 1f) * scale; // B4S, 2026-12-08: times "Ukuran semua tombol"
            b.hidden = p != null && p.hidden && b.bit != MENU; // "MENU" always shows: the way into the in-game menu
            final float hw = b.fw * b.size * unit / 2, hh = b.fh * b.size * unit / 2;
            final float x = at(p, true, cx, hw, w), y = at(p, false, cy, hh, h);
            b.rect.set(x - hw, y - hh, x + hw, y + hh);
        }
        TouchLayout.Place p = layout.get(ID_LSTICK);
        lsr = STICK_R * unit * (p != null ? p.size : 1f) * scale;
        lsHomeX = at(p, true, LSTICK_X * unit, lsr, w);
        lsHomeY = at(p, false, LSTICK_Y * h, lsr, h);
        if (!floatHeld) { // B4S, 2026-12-11: a floating stick stays under the thumb until it lifts
            lsx = lsHomeX;
            lsy = lsHomeY;
        }
        lsHidden = p != null && p.hidden;
        p = layout.get(ID_RSTICK);
        rsr = STICK_R * unit * (p != null ? p.size : 1f) * scale;
        rsx = at(p, true, w + RSTICK_X * unit, rsr, w);
        rsy = at(p, false, RSTICK_Y * h, rsr, h);
        rsHidden = p != null && p.hidden;
        p = layout.get(ID_DPAD);
        dpadR = DPAD_R * unit * (p != null ? p.size : 1f) * scale;
        dpx = at(p, true, DPAD_X * unit, dpadR, w);
        dpy = at(p, false, DPAD_Y * h, dpadR, h);
        dpadHidden = p != null && p.hidden;
        text.setTextSize(unit * 0.045f);
        stroke.setStrokeWidth(Math.max(2f, unit * 0.004f));
    }

    /** One coordinate of a control's centre: its own, or the layout's (`p`, a fraction of `extent`), kept on the screen. */
    private static float at(TouchLayout.Place p, boolean x, float own, float half, int extent) {
        if (p == null) return own;
        final float v = p.moved() ? (x ? p.x : p.y) * extent : own;
        return Math.max(half, Math.min(extent - half, v));
    }

    private int heldButtons() {
        int bits = 0;
        for (int i = 0; i < MAX_POINTERS; ++i) bits |= pointerButtons[i];
        return bits;
    }

    private static int axis(float v) {
        return Math.max(0, Math.min(255, Math.round(128f + v * 127f)));
    }

    private void send() {
        if (editor != null) return; // the layout editor: nothing goes to a game
        int bits = heldButtons();
        if (swapConfirm) {
            final boolean cross = (bits & CROSS) != 0, circle = (bits & CIRCLE) != 0;
            bits &= ~(CROSS | CIRCLE);
            if (cross) bits |= CIRCLE;
            if (circle) bits |= CROSS;
        }
        final int lx = leftHeld ? axis(lkx) : -1, ly = leftHeld ? axis(lky) : -1;
        // The right stick, else a camera slide (CAMERA), else nothing (a gamepad's stick counts).
        final int rx = rightHeld ? axis(rkx) : cameraHeld ? axis(ckx) : -1;
        final int ry = rightHeld ? axis(rky) : cameraHeld ? axis(cky) : -1;
        if (bits == sentButtons && lx == sentLx && ly == sentLy && rx == sentRx && ry == sentRy) return;
        final boolean pressed = (bits & ~sentButtons) != 0 && sentButtons >= 0;
        sentButtons = bits;
        sentLx = lx;
        sentLy = ly;
        sentRx = rx;
        sentRy = ry;
        // The game first, the buzz after: the haptic call goes to the system (a binder call) and used to delay
        // every press (docs/research/input-path.md).
        listener.onTouchState(bits, lx, ly, rx, ry, eventNs);
        if (pressed && haptics) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
    }

    private int buttonAt(float x, float y) {
        for (int i = 0; i < buttons.length; ++i) {
            if (buttons[i].hidden) continue;
            final RectF r = buttons[i].rect;
            // A little slack around each button: thumbs are wide.
            final float slack = unit * 0.015f;
            if (x >= r.left - slack && x <= r.right + slack && y >= r.top - slack && y <= r.bottom + slack) return i;
        }
        return NONE;
    }

    private static float dist(float x0, float y0, float x1, float y1) {
        return (float) Math.hypot(x1 - x0, y1 - y0);
    }

    private int dpadBits(float x, float y) {
        final float dx = x - dpx, dy = y - dpy;
        if (Math.hypot(dx, dy) < dpadR * 0.2f) return 0;
        final double angle = Math.toDegrees(Math.atan2(dy, dx)); // 0 = right, 90 = down
        int bits = 0;
        if (angle > -67.5 && angle < 67.5) bits |= RIGHT;
        if (angle > 22.5 && angle < 157.5) bits |= DOWN;
        if (angle > 112.5 || angle < -112.5) bits |= LEFT;
        if (angle > -157.5 && angle < -22.5) bits |= UP;
        return bits;
    }

    private void claim(int slot, float x, float y) {
        if (floatStick && !lsHidden && !leftHeld && floatZone(x, y)) { // B4S, 2026-12-11: "Stik kiri mengambang"
            final int w = getWidth(), h = getHeight();
            owner[slot] = STICK_L;
            leftHeld = true;
            floatHeld = true;
            lsx = Math.max(lsr, Math.min(w - lsr, x));
            lsy = Math.max(lsr, Math.min(h - lsr, y));
            moveStick(slot, x, y);
            return;
        }
        if (!lsHidden && dist(x, y, lsx, lsy) < lsr * 1.6f && !leftHeld) {
            owner[slot] = STICK_L;
            leftHeld = true;
            moveStick(slot, x, y);
            return;
        }
        if (!rsHidden && dist(x, y, rsx, rsy) < rsr * 1.6f && !rightHeld) {
            owner[slot] = STICK_RIGHT;
            rightHeld = true;
            moveStick(slot, x, y);
            return;
        }
        if (!dpadHidden && dist(x, y, dpx, dpy) < dpadR * 1.25f) {
            owner[slot] = DPAD;
            pointerButtons[slot] = dpadBits(x, y);
            return;
        }
        final int b = buttonAt(x, y);
        if (b == NONE && cameraSwipe && !cameraHeld && !rightHeld && x >= getWidth() * CAMERA_LEFT_EDGE) {
            owner[slot] = CAMERA;
            cameraHeld = true;
            camX = x;
            camY = y;
            camT = camMoveT = android.os.SystemClock.uptimeMillis();
            camVx = camVy = 0;
            ckx = cky = 0;
            removeCallbacks(cameraTick);
            postDelayed(cameraTick, CAMERA_TICK_MS);
            return;
        }
        owner[slot] = b;
        pointerButtons[slot] = b >= 0 ? buttons[b].bit : 0;
        if (b >= 0 && buttons[b].bit == MENU) {
            pointerButtons[slot] = 0; // not a pad button
            if (haptics) performHapticFeedback(android.view.HapticFeedbackConstants.VIRTUAL_KEY);
            listener.onMenuButton();
        }
    }

    /**
     * B4S, 2026-12-11: where a finger floats the left stick: the lower left of the screen, or the stick's own circle (it may
     * have been moved elsewhere), but never a button or the d-pad, which keep their touches.
     */
    private boolean floatZone(float x, float y) {
        final boolean area = x < getWidth() * FLOAT_RIGHT_EDGE && y > getHeight() * FLOAT_TOP;
        if (!area && dist(x, y, lsHomeX, lsHomeY) >= lsr * 1.6f) return false;
        if (!dpadHidden && dist(x, y, dpx, dpy) < dpadR * 1.25f) return false;
        if (!rsHidden && dist(x, y, rsx, rsy) < rsr * 1.6f) return false; // a right stick the player moved to the left
        return buttonAt(x, y) == NONE;
    }

    private void moveStick(int slot, float x, float y) {
        final boolean left = owner[slot] == STICK_L;
        final float r = left ? lsr : rsr;
        float dx = (x - (left ? lsx : rsx)) / r, dy = (y - (left ? lsy : rsy)) / r;
        final float len = (float) Math.hypot(dx, dy);
        if (len > 1f) {
            dx /= len;
            dy /= len;
        }
        if (left) {
            lkx = dx;
            lky = dy;
        } else {
            rkx = dx;
            rky = dy;
        }
    }

    private void moveSlot(int slot, float x, float y) {
        switch (owner[slot]) {
            case STICK_L:
            case STICK_RIGHT:
                moveStick(slot, x, y);
                break;
            case DPAD:
                pointerButtons[slot] = dpadBits(x, y);
                break;
            case CAMERA:
                moveCamera(x, y);
                break;
            default: {
                // Slide between buttons; off every button the finger presses nothing.
                final int b = buttonAt(x, y);
                owner[slot] = b;
                pointerButtons[slot] = b >= 0 ? buttons[b].bit : 0;
            }
        }
    }

    /** CAMERA: the slide's speed, smoothed over two events, as the right stick's deflection. */
    private void moveCamera(float x, float y) {
        final long now = android.os.SystemClock.uptimeMillis();
        final float dt = Math.max(4, now - camT) / 1000f;
        if (x == camX && y == camY) return; // a repeat of the last place: the idle tick decides
        camVx = 0.5f * camVx + 0.5f * (x - camX) / dt;
        camVy = 0.5f * camVy + 0.5f * (y - camY) / dt;
        camX = x;
        camY = y;
        camT = camMoveT = now;
        ckx = cameraAxis(camVx);
        cky = cameraAxis(camVy);
    }

    private float cameraAxis(float speed) {
        final float full = unit * CAMERA_FULL;
        if (full <= 0 || Math.abs(speed) < unit * 0.02f) return 0; // under 2 % of the short side per second: resting
        final float v = Math.min(1f, Math.abs(speed) / full);
        return Math.copySign(CAMERA_MIN + (1f - CAMERA_MIN) * v, speed);
    }

    private void releaseSlot(int slot) {
        if (owner[slot] == CAMERA) {
            cameraHeld = false;
            ckx = cky = 0;
            removeCallbacks(cameraTick);
        }
        if (owner[slot] == STICK_L) {
            leftHeld = false;
            lkx = lky = 0;
            if (floatHeld) { // B4S, 2026-12-11: the floating stick goes back to its own place
                floatHeld = false;
                lsx = lsHomeX;
                lsy = lsHomeY;
            }
        } else if (owner[slot] == STICK_RIGHT) {
            rightHeld = false;
            rkx = rky = 0;
        }
        owner[slot] = NONE;
        pointerId[slot] = -1;
        pointerButtons[slot] = 0;
    }

    private int slotOf(int id, boolean create) {
        for (int i = 0; i < MAX_POINTERS; ++i) if (pointerId[i] == id) return i;
        if (!create) return -1;
        for (int i = 0; i < MAX_POINTERS; ++i) {
            if (pointerId[i] < 0) {
                pointerId[i] = id;
                return i;
            }
        }
        return -1;
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        if (editor != null) return editTouch(e);
        final int action = e.getActionMasked();
        eventNs = android.os.Build.VERSION.SDK_INT >= 34 ? e.getEventTimeNanos() : e.getEventTime() * 1_000_000L;
        if (action == MotionEvent.ACTION_DOWN && unbuffered) requestUnbufferedDispatch(e);
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                final int i = e.getActionIndex();
                final int slot = slotOf(e.getPointerId(i), true);
                if (slot >= 0) claim(slot, e.getX(i), e.getY(i));
                break;
            }
            case MotionEvent.ACTION_MOVE:
                for (int i = 0; i < e.getPointerCount(); ++i) {
                    final int slot = slotOf(e.getPointerId(i), false);
                    if (slot >= 0) moveSlot(slot, e.getX(i), e.getY(i));
                }
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP: {
                final int slot = slotOf(e.getPointerId(e.getActionIndex()), false);
                if (slot >= 0) releaseSlot(slot);
                break;
            }
            case MotionEvent.ACTION_CANCEL:
                for (int i = 0; i < MAX_POINTERS; ++i) releaseSlot(i);
                break;
            default:
                break;
        }
        send();
        eventNs = 0;
        if (visualState() != drawnState) redraw(); // B4S, 2026-12-11: held while the GPU is behind (FrameGate)
        return true; // the game takes no screen touches: everything stays here
    }

    private static long knob(float v) {
        return Math.round(v * KNOB_STEPS) + (long) KNOB_STEPS; // 0..2*KNOB_STEPS
    }

    private long visualState() {
        long state = heldButtons() & 0xFFFFFFFFL;
        state = state * 64 + knob(lkx);
        state = state * 64 + knob(lky);
        state = state * 64 + knob(rkx);
        state = state * 64 + knob(rky);
        return state * 4 + (leftHeld ? 2 : 0) + (rightHeld ? 1 : 0);
    }

    @Override
    protected void onDraw(Canvas canvas) {
        if (editor != null) {
            drawEditor(canvas);
            return;
        }
        drawnState = visualState();
        final int alpha = Math.round(255 * opacity);
        if (alpha <= 0) return; // B4S, 2026-12-08: opacity 0 %: nothing to draw, the touches still count
        final FrameGate gate = gate();
        if (gate != null) gate.drawn(this); // B4S, 2026-12-11: this frame goes to HWUI now
        final int held = heldButtons();
        // Sticks: the base, and the knob where the thumb is.
        if (!lsHidden) drawStick(canvas, lsx, lsy, lsr, leftHeld, lkx, lky, alpha);
        if (!rsHidden) drawStick(canvas, rsx, rsy, rsr, rightHeld, rkx, rky, alpha);
        if (!dpadHidden) drawDpad(canvas, held, alpha);
        for (Button b : buttons) {
            if (!b.hidden) drawButton(canvas, b, (held & b.bit) != 0, alpha);
        }
    }

    /** D-pad: four arms. */
    private void drawDpad(Canvas canvas, int held, int alpha) {
        final float arm = dpadR * 0.62f, half = dpadR * 0.30f;
        drawArm(canvas, dpx, dpy - arm, half, (held & UP) != 0, "▲", alpha);
        drawArm(canvas, dpx, dpy + arm, half, (held & DOWN) != 0, "▼", alpha);
        drawArm(canvas, dpx - arm, dpy, half, (held & LEFT) != 0, "◀", alpha);
        drawArm(canvas, dpx + arm, dpy, half, (held & RIGHT) != 0, "▶", alpha);
    }

    private void drawButton(Canvas canvas, Button b, boolean down, int alpha) {
        fill.setColor(down ? 0xFFFFFFFF : 0xFF000000);
        fill.setAlpha(down ? alpha * 3 / 5 : alpha / 2);
        stroke.setColor(b.color);
        stroke.setAlpha(alpha);
        final boolean round = b.fw == b.fh;
        if (round) {
            canvas.drawOval(b.rect, fill);
            canvas.drawOval(b.rect, stroke);
        } else {
            final float r = b.rect.height() / 2;
            canvas.drawRoundRect(b.rect, r, r, fill);
            canvas.drawRoundRect(b.rect, r, r, stroke);
        }
        text.setColor(b.color);
        text.setAlpha(alpha);
        final float size = text.getTextSize();
        text.setTextSize(round ? b.rect.height() * 0.55f : size * b.size);
        canvas.drawText(b.label, b.rect.centerX(), b.rect.centerY() - (text.descent() + text.ascent()) / 2, text);
        text.setTextSize(size);
    }

    private void drawStick(Canvas c, float x, float y, float r, boolean held, float kx, float ky, int alpha) {
        fill.setColor(0xFF000000);
        fill.setAlpha(alpha / 3);
        stroke.setColor(WHITE);
        stroke.setAlpha(alpha / 2);
        c.drawCircle(x, y, r, fill);
        c.drawCircle(x, y, r, stroke);
        fill.setColor(held ? 0xFFFFFFFF : 0xFF9CA3AF);
        fill.setAlpha(held ? alpha : alpha * 2 / 3);
        c.drawCircle(x + kx * r, y + ky * r, r * 0.45f, fill);
    }

    private void drawArm(Canvas c, float x, float y, float half, boolean down, String glyph, int alpha) {
        fill.setColor(down ? 0xFFFFFFFF : 0xFF000000);
        fill.setAlpha(down ? alpha * 3 / 5 : alpha / 2);
        stroke.setColor(WHITE);
        stroke.setAlpha(alpha);
        c.drawRoundRect(x - half, y - half, x + half, y + half, half * 0.3f, half * 0.3f, fill);
        c.drawRoundRect(x - half, y - half, x + half, y + half, half * 0.3f, half * 0.3f, stroke);
        text.setColor(WHITE);
        text.setAlpha(alpha);
        final float size = text.getTextSize();
        text.setTextSize(half);
        c.drawText(glyph, x, y - (text.descent() + text.ascent()) / 2, text);
        text.setTextSize(size);
    }

    // --- B4S, 2026-12-07: the layout editor (LayoutEditorActivity) -------------------------------------------------

    private final EditListener editor;
    private final float slop; // how far a finger goes before a tap becomes a drag
    private final Paint mark = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF box = new RectF();
    private String selected; // the control picked, or null
    private int dragPointer = -1; // the finger moving it
    private float downX, downY, grabX, grabY; // where that finger came down; the control's centre from it
    private boolean dragging, pinching, tapOutside;
    private float pinchSpan, pinchSize;

    /** The layout being edited (LayoutEditorActivity saves it). */
    TouchLayout layout() {
        return layout;
    }

    /** The selected control's id, or null. */
    String selected() {
        return selected;
    }

    /** The selected control's name for the editor's bar, or null. */
    String selectedName() {
        if (selected == null) return null;
        if (ID_LSTICK.equals(selected)) return Lang.t(R.string.touch_left_stick);
        if (ID_RSTICK.equals(selected)) return Lang.t(R.string.touch_right_stick);
        if (ID_DPAD.equals(selected)) return "D-pad";
        for (Button b : buttons) {
            if (b.id.equals(selected)) return b.label;
        }
        return selected;
    }

    float selectedSize() {
        final TouchLayout.Place p = selected != null ? layout.get(selected) : null;
        return p != null ? p.size : 1f;
    }

    boolean selectedHidden() {
        final TouchLayout.Place p = selected != null ? layout.get(selected) : null;
        return p != null && p.hidden && selectedCanHide(); // "MENU" shows whatever the layout says (place)
    }

    /** "MENU" stays: without a gamepad it is the only way into the in-game menu. */
    boolean selectedCanHide() {
        return selected != null && !ID_MENU.equals(selected);
    }

    void resizeSelected(float size) {
        if (selected == null) return;
        layout.edit(selected).size = TouchLayout.clamp(Math.round(size * 100) / 100f, TouchLayout.MIN_SIZE, TouchLayout.MAX_SIZE);
        edited();
    }

    void hideSelected(boolean hide) {
        if (!selectedCanHide()) return;
        layout.edit(selected).hidden = hide;
        edited();
    }

    /** The selected control back to its own place and size, shown. */
    void resetSelected() {
        if (selected == null) return;
        layout.reset(selected);
        edited();
    }

    void resetAll() {
        layout.resetAll();
        edited();
    }

    private void edited() {
        place(getWidth(), getHeight());
        invalidate();
        editor.onEditChanged(dragging || pinching);
    }

    private void select(String id) {
        if (id != null && !id.equals(selected)) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
        selected = id;
        invalidate();
        editor.onEditChanged(false);
    }

    /** A control's box in pixels (for a round one, the square around it); false: no such control. */
    private boolean bounds(String id, RectF out) {
        if (id == null) return false;
        if (ID_LSTICK.equals(id)) {
            out.set(lsx - lsr, lsy - lsr, lsx + lsr, lsy + lsr);
        } else if (ID_RSTICK.equals(id)) {
            out.set(rsx - rsr, rsy - rsr, rsx + rsr, rsy + rsr);
        } else if (ID_DPAD.equals(id)) {
            out.set(dpx - dpadR, dpy - dpadR, dpx + dpadR, dpy + dpadR);
        } else {
            for (Button b : buttons) {
                if (b.id.equals(id)) {
                    out.set(b.rect);
                    return true;
                }
            }
            return false;
        }
        return true;
    }

    /** The control under the finger, hidden ones too; the selected one first (it can be pulled out from under another). */
    private String controlAt(float x, float y) {
        final float slack = unit * 0.015f;
        if (bounds(selected, box) && box.contains(x, y)) return selected;
        for (int i = buttons.length - 1; i >= 0; --i) { // the last drawn is on top
            final RectF r = buttons[i].rect;
            if (x >= r.left - slack && x <= r.right + slack && y >= r.top - slack && y <= r.bottom + slack) return buttons[i].id;
        }
        if (dist(x, y, dpx, dpy) < dpadR + slack) return ID_DPAD;
        if (dist(x, y, lsx, lsy) < lsr + slack) return ID_LSTICK;
        if (dist(x, y, rsx, rsy) < rsr + slack) return ID_RSTICK;
        return null;
    }

    /** The control's centre to (cx, cy), the whole control kept on the screen. */
    private void moveTo(String id, float cx, float cy) {
        final int w = getWidth(), h = getHeight();
        if (w <= 0 || h <= 0 || !bounds(id, box)) return;
        final float hw = box.width() / 2, hh = box.height() / 2;
        final TouchLayout.Place p = layout.edit(id);
        p.x = TouchLayout.clamp(Math.max(hw, Math.min(w - hw, cx)) / w, 0f, 1f);
        p.y = TouchLayout.clamp(Math.max(hh, Math.min(h - hh, cy)) / h, 0f, 1f);
        edited();
    }

    /** Finger `index` takes the selected control: where it is now, and the control's centre from it. */
    private void grab(MotionEvent e, int index) {
        if (!bounds(selected, box)) return;
        dragPointer = e.getPointerId(index);
        downX = e.getX(index);
        downY = e.getY(index);
        grabX = box.centerX() - downX;
        grabY = box.centerY() - downY;
    }

    private static float span(MotionEvent e) {
        return dist(e.getX(0), e.getY(0), e.getX(1), e.getY(1));
    }

    /**
     * Edit mode: a tap picks the control under it (on nothing: none), a drag moves the picked one, a second finger
     * anywhere pinches its size. Nothing reaches the game.
     */
    private boolean editTouch(MotionEvent e) {
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN: {
                final String id = controlAt(e.getX(), e.getY());
                dragging = pinching = false;
                dragPointer = -1;
                tapOutside = id == null; // lets go of the selection at the finger's lift, unless it turns into a pinch
                if (id != null) {
                    select(id);
                    grab(e, 0);
                }
                break;
            }
            case MotionEvent.ACTION_POINTER_DOWN:
                if (selected != null && !pinching && e.getPointerCount() == 2) {
                    pinchSpan = span(e);
                    pinchSize = selectedSize();
                    pinching = pinchSpan > 0;
                    dragPointer = -1;
                    tapOutside = false;
                    editor.onEditChanged(pinching);
                }
                break;
            case MotionEvent.ACTION_MOVE:
                if (pinching && e.getPointerCount() >= 2) {
                    resizeSelected(pinchSize * span(e) / pinchSpan);
                } else if (dragPointer >= 0 && selected != null) {
                    final int i = e.findPointerIndex(dragPointer);
                    if (i < 0) break;
                    final float x = e.getX(i), y = e.getY(i);
                    if (!dragging && dist(x, y, downX, downY) < slop) break;
                    dragging = true;
                    moveTo(selected, x + grabX, y + grabY);
                }
                break;
            case MotionEvent.ACTION_POINTER_UP: {
                final int up = e.getActionIndex();
                if (pinching) {
                    pinching = false;
                    // The finger still down carries on moving the control from where it is now.
                    if (selected != null && e.getPointerCount() == 2) {
                        grab(e, up == 0 ? 1 : 0);
                        dragging = true;
                    }
                    editor.onEditChanged(dragging);
                } else if (e.getPointerId(up) == dragPointer) {
                    dragPointer = -1;
                }
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL: {
                final boolean moved = dragging || pinching;
                dragPointer = -1;
                dragging = pinching = false;
                if (tapOutside && e.getActionMasked() == MotionEvent.ACTION_UP) select(null);
                else if (moved) editor.onEditChanged(false);
                tapOutside = false;
                break;
            }
            default:
                break;
        }
        return true;
    }

    /** Edit mode: a faint grid, every control (a hidden one dim and struck through), the selected one in the accent. */
    private void drawEditor(Canvas canvas) {
        final int w = getWidth(), h = getHeight();
        final float step = unit / 10f;
        mark.setStyle(Paint.Style.STROKE);
        mark.setStrokeWidth(1f);
        mark.setColor(0x14FFFFFF);
        if (step > 4f) {
            for (float x = (w / 2f) % step; x < w; x += step) canvas.drawLine(x, 0, x, h, mark);
            for (float y = (h / 2f) % step; y < h; y += step) canvas.drawLine(0, y, w, y, mark);
        }
        mark.setColor(0x33FFFFFF); // the middle lines
        canvas.drawLine(w / 2f, 0, w / 2f, h, mark);
        canvas.drawLine(0, h / 2f, w, h / 2f, mark);
        final float pad = unit * 0.012f;
        final boolean picked = bounds(selected, box);
        if (picked) {
            box.inset(-pad, -pad);
            mark.setStyle(Paint.Style.FILL);
            mark.setColor(Ui.ACCENT_SUBTLE);
            canvas.drawRoundRect(box, pad * 2, pad * 2, mark);
        }
        // B4S, 2026-12-08: the player's opacity, but never so faint that a control cannot be found (0 % shows at 35 %).
        final int alpha = Math.round(255 * (0.35f + 0.65f * opacity)), dim = alpha / 4;
        drawStick(canvas, lsx, lsy, lsr, false, 0, 0, lsHidden ? dim : alpha);
        drawStick(canvas, rsx, rsy, rsr, false, 0, 0, rsHidden ? dim : alpha);
        drawDpad(canvas, 0, dpadHidden ? dim : alpha);
        for (Button b : buttons) drawButton(canvas, b, false, b.hidden ? dim : alpha);
        mark.setStyle(Paint.Style.STROKE);
        mark.setStrokeWidth(Math.max(2f, unit * 0.004f));
        mark.setColor(0x99FFFFFF);
        if (lsHidden) strike(canvas, ID_LSTICK);
        if (rsHidden) strike(canvas, ID_RSTICK);
        if (dpadHidden) strike(canvas, ID_DPAD);
        for (Button b : buttons) {
            if (b.hidden) strike(canvas, b.id);
        }
        if (picked && bounds(selected, box)) {
            box.inset(-pad, -pad);
            mark.setStrokeWidth(Math.max(3f, unit * 0.006f));
            mark.setColor(Ui.ACCENT);
            canvas.drawRoundRect(box, pad * 2, pad * 2, mark);
        }
    }

    private void strike(Canvas canvas, String id) {
        if (bounds(id, box)) canvas.drawLine(box.left, box.bottom, box.right, box.top, mark);
    }
}
