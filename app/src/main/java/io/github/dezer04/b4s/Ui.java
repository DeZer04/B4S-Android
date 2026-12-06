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
    static final int ACCENT = 0xFFE5484D;
    static final int ACCENT_PRESSED = 0xFFFF6369;
    static final int ACCENT_SUBTLE = 0x33E5484D;
    static final int TEXT = 0xFFF2F3F5;
    static final int SECONDARY = 0xFFB4B8C2;
    static final int MUTED = 0xFF7D8290;
    static final int SUCCESS = 0xFF46C37B;
    static final int PENDING = 0xFFF5B942;
    static final int DANGER_TEXT = 0xFFFF7A7F;
    static final int PENDING_BG = 0x26F5B942;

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
        return new RippleDrawable(ColorStateList.valueOf(Color.argb(70, 255, 99, 105)), box(c, fill, border, radiusDp),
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
        final int color = style == DANGER ? DANGER_TEXT : style == PRIMARY ? Color.WHITE : TEXT;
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
                paint.setColor(on ? Color.WHITE : SECONDARY);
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
            final TextView item = text(c, labels[i], 13, i == active ? Color.WHITE : SECONDARY);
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

    static LinearLayout.LayoutParams matchWidth(int topMarginPx) {
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        p.topMargin = topMarginPx;
        return p;
    }
}
