package io.github.dezer04.b4s;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;

/**
 * A DualShock 4 on the screen, for playing without a gamepad: two sticks, the d-pad, the four face
 * buttons, L1/L2/R1/R2, L3/R3, Options and the touchpad button (the title screen and the tips
 * want the touchpad; the Japanese release confirms with Circle and backs out with Cross).
 *
 * Every change goes to the runtime as one state (GameActivity.nativeSetTouchState): PS4 button
 * bits, and each stick as 0..255 or -1 while it is not touched (the gamepad's stick then counts).
 * Fingers slide between buttons (a thumb rolling from Cross to Circle presses Circle).
 */
final class TouchControlsView extends View {
    interface Listener {
        void onTouchState(int buttons, int lx, int ly, int rx, int ry);
    }

    // OrbisPadData button bits (pcport/runtime_pad.c).
    static final int L3 = 0x2, R3 = 0x4, OPTIONS = 0x8, UP = 0x10, RIGHT = 0x20, DOWN = 0x40, LEFT = 0x80,
            L2 = 0x100, R2 = 0x200, L1 = 0x400, R1 = 0x800, TRIANGLE = 0x1000, CIRCLE = 0x2000,
            CROSS = 0x4000, SQUARE = 0x8000, TOUCHPAD = 0x100000;

    /** A round or pill-shaped button: centre and size in multiples of the screen's short side. */
    private static final class Button {
        final int bit;
        final String label;
        final int color;
        final float fx, fy, fw, fh; // fx from the left (or, when negative, from the right edge)
        final RectF rect = new RectF();

        Button(int bit, String label, int color, float fx, float fy, float fw, float fh) {
            this.bit = bit;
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
            new Button(TRIANGLE, "△", 0xFF4ADE80, -0.24f, 0.36f, 0.13f, 0.13f),
            new Button(CIRCLE, "○", 0xFFF87171, -0.12f, 0.50f, 0.13f, 0.13f),
            new Button(CROSS, "×", 0xFF60A5FA, -0.24f, 0.64f, 0.13f, 0.13f),
            new Button(SQUARE, "□", 0xFFF0ABFC, -0.36f, 0.50f, 0.13f, 0.13f),
            // Shoulders.
            new Button(L2, "L2", WHITE, 0.10f, 0.08f, 0.17f, 0.10f),
            new Button(L1, "L1", WHITE, 0.10f, 0.20f, 0.17f, 0.10f),
            new Button(R2, "R2", WHITE, -0.10f, 0.08f, 0.17f, 0.10f),
            new Button(R1, "R1", WHITE, -0.10f, 0.20f, 0.17f, 0.10f),
            // Middle row: the touchpad (wide), Options.
            new Button(TOUCHPAD, "TOUCHPAD", WHITE, 0f, 0.08f, 0.42f, 0.10f),
            new Button(OPTIONS, "OPTIONS", WHITE, 0.33f, 0.20f, 0.20f, 0.08f),
            // Stick clicks, beside the sticks.
            new Button(L3, "L3", WHITE, 0.70f, 0.92f, 0.11f, 0.09f),
            new Button(R3, "R3", WHITE, -0.70f, 0.92f, 0.11f, 0.09f),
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
    private float lsx, lsy, rsx, rsy, dpx, dpy, stickR, dpadR;

    // Which control each finger holds: a button index, STICK_L/STICK_R, DPAD, or NONE.
    private static final int NONE = -1, STICK_L = -2, STICK_RIGHT = -3, DPAD = -4;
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
    private float opacity = 0.55f;

    TouchControlsView(Context context, Listener listener) {
        super(context);
        this.listener = listener;
        for (int i = 0; i < MAX_POINTERS; ++i) {
            owner[i] = NONE;
            pointerId[i] = -1;
        }
        stroke.setStyle(Paint.Style.STROKE);
        text.setTextAlign(Paint.Align.CENTER);
        text.setTypeface(Typeface.DEFAULT_BOLD);
        setHapticFeedbackEnabled(true);
    }

    void setSwapConfirm(boolean swap) {
        swapConfirm = swap;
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
        send();
        invalidate();
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        unit = Math.min(w, h);
        for (Button b : buttons) {
            final float cx = b.fx == 0f && b.bit == TOUCHPAD ? w / 2f + MIDDLE_ROW_FROM_CENTRE * unit
                    : b.bit == OPTIONS ? w / 2f + b.fx * unit
                    : b.fx < 0 ? w + b.fx * unit : b.fx * unit;
            final float cy = b.fy * unit;
            b.rect.set(cx - b.fw * unit / 2, cy - b.fh * unit / 2, cx + b.fw * unit / 2, cy + b.fh * unit / 2);
        }
        lsx = LSTICK_X * unit;
        lsy = LSTICK_Y * h;
        rsx = w + RSTICK_X * unit;
        rsy = RSTICK_Y * h;
        dpx = DPAD_X * unit;
        dpy = DPAD_Y * h;
        stickR = STICK_R * unit;
        dpadR = DPAD_R * unit;
        text.setTextSize(unit * 0.045f);
        stroke.setStrokeWidth(Math.max(2f, unit * 0.004f));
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
        int bits = heldButtons();
        if (swapConfirm) {
            final boolean cross = (bits & CROSS) != 0, circle = (bits & CIRCLE) != 0;
            bits &= ~(CROSS | CIRCLE);
            if (cross) bits |= CIRCLE;
            if (circle) bits |= CROSS;
        }
        final int lx = leftHeld ? axis(lkx) : -1, ly = leftHeld ? axis(lky) : -1;
        final int rx = rightHeld ? axis(rkx) : -1, ry = rightHeld ? axis(rky) : -1;
        if (bits == sentButtons && lx == sentLx && ly == sentLy && rx == sentRx && ry == sentRy) return;
        final boolean pressed = (bits & ~sentButtons) != 0 && sentButtons >= 0;
        sentButtons = bits;
        sentLx = lx;
        sentLy = ly;
        sentRx = rx;
        sentRy = ry;
        // The game first, the buzz after: the haptic call goes to the system (a binder call) and used to delay
        // every press (docs/research/input-path.md).
        listener.onTouchState(bits, lx, ly, rx, ry);
        if (pressed) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
    }

    private int buttonAt(float x, float y) {
        for (int i = 0; i < buttons.length; ++i) {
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
        if (dist(x, y, lsx, lsy) < stickR * 1.6f && !leftHeld) {
            owner[slot] = STICK_L;
            leftHeld = true;
            moveStick(slot, x, y);
            return;
        }
        if (dist(x, y, rsx, rsy) < stickR * 1.6f && !rightHeld) {
            owner[slot] = STICK_RIGHT;
            rightHeld = true;
            moveStick(slot, x, y);
            return;
        }
        if (dist(x, y, dpx, dpy) < dpadR * 1.25f) {
            owner[slot] = DPAD;
            pointerButtons[slot] = dpadBits(x, y);
            return;
        }
        final int b = buttonAt(x, y);
        owner[slot] = b;
        pointerButtons[slot] = b >= 0 ? buttons[b].bit : 0;
    }

    private void moveStick(int slot, float x, float y) {
        final boolean left = owner[slot] == STICK_L;
        float dx = (x - (left ? lsx : rsx)) / stickR, dy = (y - (left ? lsy : rsy)) / stickR;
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
            default: {
                // Slide between buttons; off every button the finger presses nothing.
                final int b = buttonAt(x, y);
                owner[slot] = b;
                pointerButtons[slot] = b >= 0 ? buttons[b].bit : 0;
            }
        }
    }

    private void releaseSlot(int slot) {
        if (owner[slot] == STICK_L) {
            leftHeld = false;
            lkx = lky = 0;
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
        final int action = e.getActionMasked();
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
        if (visualState() != drawnState) invalidate();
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
        drawnState = visualState();
        final int held = heldButtons();
        final int alpha = Math.round(255 * opacity);
        // Sticks: the base, and the knob where the thumb is.
        drawStick(canvas, lsx, lsy, leftHeld, lkx, lky, alpha);
        drawStick(canvas, rsx, rsy, rightHeld, rkx, rky, alpha);
        // D-pad: four arms.
        final float arm = dpadR * 0.62f, half = dpadR * 0.30f;
        drawArm(canvas, dpx, dpy - arm, half, (held & UP) != 0, "▲", alpha);
        drawArm(canvas, dpx, dpy + arm, half, (held & DOWN) != 0, "▼", alpha);
        drawArm(canvas, dpx - arm, dpy, half, (held & LEFT) != 0, "◀", alpha);
        drawArm(canvas, dpx + arm, dpy, half, (held & RIGHT) != 0, "▶", alpha);
        for (Button b : buttons) {
            final boolean down = (held & b.bit) != 0;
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
            if (round) text.setTextSize(b.rect.height() * 0.55f);
            canvas.drawText(b.label, b.rect.centerX(), b.rect.centerY() - (text.descent() + text.ascent()) / 2, text);
            text.setTextSize(size);
        }
    }

    private void drawStick(Canvas c, float x, float y, boolean held, float kx, float ky, int alpha) {
        fill.setColor(0xFF000000);
        fill.setAlpha(alpha / 3);
        stroke.setColor(WHITE);
        stroke.setAlpha(alpha / 2);
        c.drawCircle(x, y, stickR, fill);
        c.drawCircle(x, y, stickR, stroke);
        fill.setColor(held ? 0xFFFFFFFF : 0xFF9CA3AF);
        fill.setAlpha(held ? alpha : alpha * 2 / 3);
        c.drawCircle(x + kx * stickR, y + ky * stickR, stickR * 0.45f, fill);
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
}
