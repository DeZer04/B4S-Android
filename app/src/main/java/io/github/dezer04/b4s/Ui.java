package io.github.dezer04.b4s;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * The launcher's look: dark rounded cards, pill buttons and switches with Basara's crimson as the accent,
 * the same tokens as the sibling port's start screen (U3Wii-Android, Ui.java, by the same author). Every view
 * is built in code from these pieces.
 * B4S, 2026-12-09 (B4S Lite, BuildConfig.LITE): the lite flavor takes the gold of its icon's LITE badge (#FBBF24) as the
 * accent, with dark text on it (ON_ACCENT: white on gold does not read), its tints, and an orange for PENDING so a
 * warning still stands apart from the gold. The normal app's values are the ones before; javac puts the constants in
 * place, so its code is the same.
 */
final class Ui {
    private Ui() {}

    static final int BG = 0xFF0C0D11;
    static final int WINDOW = 0xF5121318;
    static final int CARD = 0xFF1A1C23;
    static final int RAISED = 0xFF242731;
    static final int HOVER = 0xFF2E3240;
    static final int BORDER = 0xFF2C2F3A;
    static final int BORDER_STRONG = 0xFF3A3E4C;
    static final int ACCENT = BuildConfig.LITE ? 0xFFFBBF24 : 0xFFE5484D;
    static final int ACCENT_PRESSED = BuildConfig.LITE ? 0xFFFCD34D : 0xFFFF6369;
    static final int ACCENT_SUBTLE = BuildConfig.LITE ? 0x33FBBF24 : 0x33E5484D;
    /** Text and marks on an ACCENT fill (buttons, the open tab, a switch's knob); a softer one for a line under a name. */
    static final int ON_ACCENT = BuildConfig.LITE ? 0xFF1F1405 : Color.WHITE;
    static final int ON_ACCENT_SOFT = BuildConfig.LITE ? 0xD21F1405 : 0xD2FFFFFF;
    /** A tap's ripple, the accent at 70/255. */
    static final int RIPPLE = BuildConfig.LITE ? 0x46FBBF24 : 0x46FF6369;
    /** The launcher's backdrop (top of its gradient) and the stand-in art's glow (GameArt): crimson, gold in B4S Lite. */
    static final int BG_TOP = BuildConfig.LITE ? 0xFF281E0A : 0xFF2A1114;
    static final int GLOW = BuildConfig.LITE ? 0xFF4A360E : 0xFF4A1418;
    static final int GLOW_DEEP = BuildConfig.LITE ? 0xFF221A0A : 0xFF22100F;
    static final int TEXT = 0xFFF2F3F5;
    static final int SECONDARY = 0xFFB4B8C2;
    static final int MUTED = 0xFF7D8290;
    static final int SUCCESS = 0xFF46C37B;
    static final int PENDING = BuildConfig.LITE ? 0xFFFB923C : 0xFFF5B942;
    static final int DANGER_TEXT = 0xFFFF7A7F;
    static final int PENDING_BG = BuildConfig.LITE ? 0x26FB923C : 0x26F5B942;

    static final float RADIUS_WINDOW = 18, RADIUS_CARD = 12, RADIUS_CONTROL = 10, RADIUS_PILL = 999;
    static final Typeface MEDIUM = Typeface.create("sans-serif-medium", Typeface.NORMAL);
    static final int PLAIN = 0, PRIMARY = 1, DANGER = 2;

    static int dp(Context c, float v) {
        return Math.round(v * c.getResources().getDisplayMetrics().density);
    }

    static GradientDrawable box(Context c, int fill, int border, float radiusDp) {
        final GradientDrawable shape = new GradientDrawable();
        shape.setColor(fill);
        if (border != 0) shape.setStroke(Math.max(1, dp(c, 1)), border);
        if (radiusDp > 0) shape.setCornerRadius(dp(c, radiusDp));
        return shape;
    }

    static Drawable touchBox(Context c, int fill, int border, float radiusDp) {
        return new RippleDrawable(ColorStateList.valueOf(RIPPLE), box(c, fill, border, radiusDp),
                box(c, Color.WHITE, 0, radiusDp));
    }

    static TextView text(Context c, String value, float sp, int color) {
        final TextView v = new TextView(c);
        v.setText(value);
        v.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        v.setTextColor(color);
        return v;
    }

    /** A section heading: small spaced capitals in the accent. */
    static TextView caption(Context c, String value) {
        final TextView v = text(c, value.toUpperCase(java.util.Locale.ROOT), 11.5f, ACCENT);
        v.setTypeface(MEDIUM);
        v.setLetterSpacing(0.08f);
        v.setPadding(0, dp(c, 14), 0, dp(c, 6));
        return v;
    }

    /** A card: a rounded panel holding rows. */
    static LinearLayout card(Context c) {
        final LinearLayout card = new LinearLayout(c);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(box(c, CARD, BORDER, RADIUS_WINDOW));
        card.setPadding(dp(c, 18), dp(c, 14), dp(c, 18), dp(c, 16));
        return card;
    }

    /** A rounded button: primary (accent fill), plain (raised), or danger (red text). */
    static LinearLayout button(Context c, String label, int style, View.OnClickListener onClick) {
        return button(c, 0, label, style, onClick);
    }

    /** The same with a line icon before its name (`iconRes` 0: none), as the sibling port's buttons. */
    static LinearLayout button(Context c, int iconRes, String label, int style, View.OnClickListener onClick) {
        final LinearLayout row = new LinearLayout(c);
        row.setGravity(Gravity.CENTER);
        row.setPadding(dp(c, 18), dp(c, 10), dp(c, 18), dp(c, 10));
        row.setMinimumHeight(dp(c, 46));
        row.setBackground(touchBox(c, style == PRIMARY ? ACCENT : RAISED, style == PRIMARY ? 0 : BORDER, RADIUS_CONTROL + 2));
        final int color = style == DANGER ? DANGER_TEXT : style == PRIMARY ? ON_ACCENT : TEXT;
        if (iconRes != 0) row.addView(icon(c, iconRes, color, 18));
        final TextView name = text(c, label, 14.5f, color);
        name.setTypeface(MEDIUM);
        name.setGravity(Gravity.CENTER);
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        p.leftMargin = iconRes != 0 ? dp(c, 9) : 0;
        row.addView(name, p);
        row.setClickable(true);
        row.setOnClickListener(onClick);
        return row;
    }

    /** A line icon (res/drawable ic_*, Feather's shapes) tinted `tint`, `sizeDp` square. */
    static ImageView icon(Context c, int drawable, int tint, float sizeDp) {
        final ImageView v = new ImageView(c);
        v.setImageResource(drawable);
        v.setImageTintList(ColorStateList.valueOf(tint));
        v.setLayoutParams(new LinearLayout.LayoutParams(dp(c, sizeDp), dp(c, sizeDp)));
        return v;
    }

    /** The label of a button made by {@link #button} (after its icon, when it has one). */
    static TextView label(LinearLayout button) {
        for (int i = 0; i < button.getChildCount(); i++) {
            if (button.getChildAt(i) instanceof TextView) return (TextView) button.getChildAt(i);
        }
        return null;
    }

    /** A switch drawn as a rounded track with a knob (the accent when on). */
    static View toggle(Context c, boolean on) {
        final View knob = new View(c) {
            private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

            @Override
            protected void onDraw(Canvas canvas) {
                final float w = getWidth(), h = getHeight(), r = h / 2f;
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(on ? ACCENT : HOVER);
                canvas.drawRoundRect(0, 0, w, h, r, r, paint);
                if (!on) {
                    paint.setStyle(Paint.Style.STROKE);
                    paint.setStrokeWidth(dp(c, 1));
                    paint.setColor(BORDER_STRONG);
                    canvas.drawRoundRect(0.5f, 0.5f, w - 0.5f, h - 0.5f, r, r, paint);
                    paint.setStyle(Paint.Style.FILL);
                }
                paint.setColor(on ? ON_ACCENT : SECONDARY);
                canvas.drawCircle(on ? w - r : r, r, r - dp(c, 3), paint);
            }
        };
        knob.setLayoutParams(new LinearLayout.LayoutParams(dp(c, 46), dp(c, 26)));
        return knob;
    }

    /** A row of labels on one rounded bar, `active` in the accent; a tap on another runs `pick`. */
    static LinearLayout segments(Context c, String[] labels, int active, java.util.function.IntConsumer pick) {
        final LinearLayout bar = new LinearLayout(c);
        bar.setBackground(box(c, RAISED, BORDER, RADIUS_PILL));
        bar.setPadding(dp(c, 3), dp(c, 3), dp(c, 3), dp(c, 3));
        for (int i = 0; i < labels.length; ++i) {
            final int index = i;
            final TextView item = text(c, labels[i], 13, i == active ? ON_ACCENT : SECONDARY);
            item.setGravity(Gravity.CENTER);
            item.setSingleLine(true);
            item.setTypeface(i == active ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
            item.setPadding(dp(c, 10), dp(c, 6), dp(c, 10), dp(c, 6));
            item.setMinHeight(dp(c, 34));
            item.setBackground(i == active ? box(c, ACCENT, 0, RADIUS_PILL) : touchBox(c, 0, 0, RADIUS_PILL));
            item.setOnClickListener(v -> {
                if (index != active) pick.accept(index);
            });
            bar.addView(item, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        }
        return bar;
    }

    /** A hairline divider across. */
    static View line(Context c) {
        final View rule = new View(c);
        rule.setBackgroundColor(BORDER);
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Math.max(1, dp(c, 1)));
        p.setMargins(0, dp(c, 6), 0, dp(c, 6));
        rule.setLayoutParams(p);
        return rule;
    }

    /** A panel's header: an accent bar and the title. */
    static LinearLayout titleBar(Context c, String title) {
        final LinearLayout bar = new LinearLayout(c);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setPadding(dp(c, 18), dp(c, 14), dp(c, 18), dp(c, 10));
        final View mark = new View(c);
        mark.setBackground(box(c, ACCENT, 0, RADIUS_PILL));
        final LinearLayout.LayoutParams markParams = new LinearLayout.LayoutParams(dp(c, 4), dp(c, 20));
        markParams.rightMargin = dp(c, 10);
        bar.addView(mark, markParams);
        final TextView name = text(c, title, 18, TEXT);
        name.setTypeface(Typeface.DEFAULT_BOLD);
        bar.addView(name, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        return bar;
    }

    /** B4S, 2026-12-07: the same with `right` (small, dim) at its end, as the sibling port's in-game menu (PauseMenu). */
    static LinearLayout titleBar(Context c, String title, String right) {
        final LinearLayout bar = titleBar(c, title);
        if (right != null) bar.addView(text(c, right, 11, MUTED));
        return bar;
    }

    /**
     * B4S, 2026-12-07: touchBox with a ring in the accent while it has the focus: a gamepad's D-pad moves the focus
     * through the in-game menu (PauseMenu), and the ring shows where it is.
     */
    static Drawable focusBox(Context c, int fill, int border, float radiusDp) {
        final GradientDrawable ring = box(c, fill, 0, radiusDp);
        ring.setStroke(dp(c, 2), fill == ACCENT ? Color.WHITE : ACCENT_PRESSED); // white around an accent button
        final android.graphics.drawable.StateListDrawable states = new android.graphics.drawable.StateListDrawable();
        states.addState(new int[] {android.R.attr.state_focused}, ring);
        states.addState(new int[0], box(c, fill, border, radiusDp));
        return new RippleDrawable(ColorStateList.valueOf(RIPPLE), states, box(c, Color.WHITE, 0, radiusDp));
    }

    /** B4S, 2026-12-07: a pill button (the sibling port's chip): the primary one filled in the accent, the others raised. */
    static TextView chip(Context c, String label, boolean primary, View.OnClickListener onClick) {
        final TextView chip = text(c, label, 13, primary ? ON_ACCENT : TEXT);
        chip.setGravity(Gravity.CENTER);
        chip.setSingleLine(true);
        chip.setTypeface(MEDIUM);
        chip.setPadding(dp(c, 14), dp(c, 6), dp(c, 14), dp(c, 6));
        chip.setMinWidth(dp(c, 36));
        chip.setMinHeight(dp(c, 32));
        chip.setBackground(focusBox(c, primary ? ACCENT : RAISED, primary ? 0 : BORDER, RADIUS_PILL));
        chip.setOnClickListener(onClick);
        return chip;
    }

    /** B4S, 2026-12-07: a window over the game (the in-game menu, its sheets) without the status and navigation bars. */
    static void hideBars(android.view.Window w) {
        if (w == null) return;
        w.setDecorFitsSystemWindows(false);
        final android.view.WindowInsetsController controller = w.getInsetsController();
        if (controller == null) return;
        // The behaviour before hide(), as the game's own window (GameActivity.hideSystemBars).
        controller.setSystemBarsBehavior(android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        controller.hide(android.view.WindowInsets.Type.statusBars() | android.view.WindowInsets.Type.navigationBars());
    }

    /**
     * B4S, 2026-12-08: a slider from `min` to `max` in steps of `step` (the touch controls' opacity and size), with a round
     * − and + beside it for exact steps without a steady finger (as the sibling port's layout editor). `live` gets every
     * value while it moves (the controls follow it); `done` the value it was let go at, a − / + tap or a D-pad step (a
     * gamepad in the in-game menu moves a focused slider with left and right): the one to save.
     */
    static LinearLayout slider(Context c, int min, int max, int step, int value, java.util.function.IntConsumer live,
                               java.util.function.IntConsumer done) {
        final android.widget.SeekBar bar = new android.widget.SeekBar(c);
        bar.setMax((max - min) / step);
        bar.setProgress(Math.max(0, Math.min(bar.getMax(), (value - min) / step)));
        bar.setKeyProgressIncrement(1);
        bar.setProgressTintList(ColorStateList.valueOf(ACCENT));
        bar.setThumbTintList(ColorStateList.valueOf(Color.WHITE));
        bar.setProgressBackgroundTintList(ColorStateList.valueOf(BORDER_STRONG));
        final boolean[] dragging = {false};
        bar.setOnSeekBarChangeListener(new android.widget.SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(android.widget.SeekBar b, int progress, boolean fromUser) {
                if (!fromUser) return;
                live.accept(min + progress * step);
                if (!dragging[0]) done.accept(min + progress * step); // a D-pad step
            }

            @Override
            public void onStartTrackingTouch(android.widget.SeekBar b) {
                dragging[0] = true;
            }

            @Override
            public void onStopTrackingTouch(android.widget.SeekBar b) {
                dragging[0] = false;
                done.accept(min + b.getProgress() * step);
            }
        });
        final LinearLayout row = new LinearLayout(c);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.addView(stepButton(c, "−", bar, -1, min, step, live, done), new LinearLayout.LayoutParams(dp(c, 32), dp(c, 32)));
        row.addView(bar, new LinearLayout.LayoutParams(0, dp(c, 36), 1f));
        row.addView(stepButton(c, "+", bar, 1, min, step, live, done), new LinearLayout.LayoutParams(dp(c, 32), dp(c, 32)));
        return row;
    }

    private static TextView stepButton(Context c, String sign, android.widget.SeekBar bar, int direction, int min, int step,
                                       java.util.function.IntConsumer live, java.util.function.IntConsumer done) {
        final TextView b = text(c, sign, 16, TEXT);
        b.setGravity(Gravity.CENTER);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setBackground(focusBox(c, RAISED, BORDER_STRONG, RADIUS_PILL));
        b.setFocusable(true);
        b.setContentDescription(sign);
        b.setOnClickListener(v -> {
            final int next = Math.max(0, Math.min(bar.getMax(), bar.getProgress() + direction));
            if (next == bar.getProgress()) return;
            bar.setProgress(next);
            live.accept(min + next * step);
            done.accept(min + next * step);
        });
        return b;
    }

    static LinearLayout.LayoutParams matchWidth(int topMarginPx) {
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        p.topMargin = topMarginPx;
        return p;
    }
}
