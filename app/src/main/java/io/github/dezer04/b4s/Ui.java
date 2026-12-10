package io.github.dezer04.b4s;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.graphics.drawable.BitmapDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.graphics.drawable.StateListDrawable;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * The launcher's look. Every view is built in code from these pieces.
 *
 * <p>B4S, 2026-12-10 (dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §6, §7, §10.8): direction B "Zirah
 * Emas": black lacquer, blood red and gold, a serif display face (Shippori Mincho B1 ExtraBold) and M PLUS 2 for the
 * text (res/font, SIL OFL 1.1, subset: tools/app/make_fonts.py). B4S Lite is B's gold variant: the gold takes the red's
 * place on Main and the switches, with dark text on it (ON_ACCENT), and an orange for PENDING. The rules:
 * <ul>
 *   <li>panels and list rows are told apart by fill and spacing only: no outline on cards, rows, chips, warnings
 *       (§10.8; {@link #card}, {@link #panelTouch}); buttons, tags, segment controls and the focus ring keep theirs;</li>
 *   <li>every control gets a focused state ({@link #focusBox}, {@link #panelTouch}, {@link #plate}): its fill one step
 *       lighter and a 2 dp gold ring (Lite: white around a gold fill), so a gamepad's focus is never colour alone;</li>
 *   <li>static drawables only (Shapes): no blur, no looping animation, no bitmaps.</li>
 * </ul>
 * The names of the tokens are the ones from before (ACCENT is the red, ACCENT_PRESSED the gold text...), so the in-game
 * menu (PauseMenu) and the other screens built on them take the theme without changes.
 */
final class Ui {
    private Ui() {}

    // --- tokens -----------------------------------------------------------------------------------------------------

    /** The page (lacquer black), its top glow (BG_TOP: red, gold in Lite), a window over it, the panels' two fills. */
    static final int BG = 0xFF0C0A0B;
    static final int BG2 = 0xFF141012;
    static final int WINDOW = 0xF7141012;
    static final int PANEL_TOP = 0xFF1C1618, PANEL_BOTTOM = 0xFF151113;
    static final int CARD = 0xFF181315;
    static final int RAISED = 0xFF221A1C;
    static final int HOVER = 0xFF2C2225;
    /** A line where one is still drawn (buttons, segment controls, the tab bar's edge, an input field). */
    static final int BORDER = BuildConfig.LITE ? 0xFF3D3320 : 0xFF3A2D25;
    static final int BORDER_STRONG = 0xFF4A3A2C;
    /** The primary fill: blood red (Lite: gold), its lighter top and darker foot for the plates' gradient. */
    static final int ACCENT = BuildConfig.LITE ? 0xFFD9A62C : 0xFF9E1B22;
    static final int ACCENT_HI = BuildConfig.LITE ? 0xFFF0C24E : 0xFFC4272E;
    static final int ACCENT_DEEP = BuildConfig.LITE ? 0xFFA87A17 : 0xFF6E1016;
    /** Gold: the lines, marks and captions (GOLD), and the accent as text (ACCENT_PRESSED, the brighter gold). */
    static final int GOLD = BuildConfig.LITE ? 0xFFF0CF7A : 0xFFCFA954;
    static final int ACCENT_PRESSED = BuildConfig.LITE ? 0xFFF7DC96 : 0xFFECD089;
    static final int GOLD2 = ACCENT_PRESSED;
    /** A selected row's tint. */
    static final int ACCENT_SUBTLE = BuildConfig.LITE ? 0x33D9A62C : 0x479E1B22;
    /** Text and marks on an ACCENT fill (Main, the open tab, a switch's knob); a softer one for a line under a name. */
    static final int ON_ACCENT = BuildConfig.LITE ? 0xFF1E1406 : 0xFFF8ECD2;
    static final int ON_ACCENT_SOFT = BuildConfig.LITE ? 0xD21E1406 : 0xD2F8ECD2;
    /** A tap's ripple: gold, faint. */
    static final int RIPPLE = BuildConfig.LITE ? 0x40F0CF7A : 0x40CFA954;
    /** The launcher's backdrop glow and the stand-in art's (GameArt): red, gold in B4S Lite. */
    static final int BG_TOP = BuildConfig.LITE ? 0xFF2E2209 : 0xFF2B0D11;
    static final int GLOW = BuildConfig.LITE ? 0xFF3A2C0C : 0xFF3A1116;
    static final int GLOW_DEEP = BuildConfig.LITE ? 0xFF1C1609 : 0xFF1A0C0E;
    /** The kozane band's and the lace's colours (Shapes). */
    static final int SCALE = BuildConfig.LITE ? 0xFF7A5A14 : 0xFF6B141A;
    static final int SCALE_SEAM = BuildConfig.LITE ? 0xFF2B2008 : 0xFF2A0A0D;
    static final int SCALE_FOOT = BuildConfig.LITE ? 0xFF3D2E0C : 0xFF3D0D11;
    /** Ivory text, a softer one, a dim one. */
    static final int TEXT = 0xFFF3EBDC;
    static final int SECONDARY = 0xFFC9BBA8;
    static final int MUTED = 0xFFA99A8A;
    static final int SUCCESS = 0xFF8FBD7F;
    static final int PENDING = BuildConfig.LITE ? 0xFFF08A3C : 0xFFE3A54C;
    static final int DANGER_TEXT = 0xFFE2584F;
    /** The tinted fills of a warning line, a good-news bar and an error box (no outline: §10.8). */
    static final int PENDING_BG = BuildConfig.LITE ? 0x24F08A3C : 0x24E3A54C;
    static final int SUCCESS_BG = 0x1F8FBD7F;
    static final int DANGER_BG = 0x24E2584F;

    static final float RADIUS_WINDOW = 8, RADIUS_CARD = 4, RADIUS_CONTROL = 4, RADIUS_PILL = 999;
    /** The corner cut of the plates (Main 14 dp, buttons 7 dp). */
    static final float CUT_MAIN = 14, CUT_BUTTON = 7;
    static final int PLAIN = 0, PRIMARY = 1, DANGER = 2;

    // --- fonts --------------------------------------------------------------------------------------------------------

    /**
     * The faces: M PLUS 2 400 / 500 / 700 for the text and Shippori Mincho B1 ExtraBold for titles (res/font). The system's
     * until fonts(Context) has run; Ui.text runs it, so any screen (the game's process too) gets them on its first text.
     */
    static Typeface REGULAR = Typeface.DEFAULT;
    static Typeface MEDIUM = Typeface.create("sans-serif-medium", Typeface.NORMAL);
    static Typeface BOLD = Typeface.DEFAULT_BOLD;
    static Typeface DISPLAY = Typeface.create(Typeface.SERIF, Typeface.BOLD);
    private static volatile boolean fontsLoaded;

    /** Loads the faces from res/font once per process (a few ms); a face that fails keeps the system's. */
    static void fonts(Context c) {
        if (fontsLoaded) return;
        synchronized (Ui.class) {
            if (fontsLoaded) return;
            REGULAR = font(c, R.font.b4s_body, REGULAR);
            MEDIUM = font(c, R.font.b4s_body_medium, MEDIUM);
            BOLD = font(c, R.font.b4s_body_bold, BOLD);
            DISPLAY = font(c, R.font.b4s_display, DISPLAY);
            fontsLoaded = true;
        }
    }

    private static Typeface font(Context c, int id, Typeface fallback) {
        try {
            final Typeface t = c.getResources().getFont(id);
            return t != null ? t : fallback;
        } catch (RuntimeException e) {
            return fallback;
        }
    }

    static int dp(Context c, float v) {
        return Math.round(v * c.getResources().getDisplayMetrics().density);
    }

    // --- fills and states ----------------------------------------------------------------------------------------------

    static GradientDrawable box(Context c, int fill, int border, float radiusDp) {
        final GradientDrawable shape = new GradientDrawable();
        shape.setColor(fill);
        if (border != 0) shape.setStroke(Math.max(1, dp(c, 1)), border);
        if (radiusDp > 0) shape.setCornerRadius(dp(c, radiusDp));
        return shape;
    }

    /** The lacquer panel: a fill-only top-to-bottom gradient (§10.8: no outline). */
    static GradientDrawable panel(Context c, float radiusDp) {
        final GradientDrawable shape = new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, new int[] {PANEL_TOP, PANEL_BOTTOM});
        if (radiusDp > 0) shape.setCornerRadius(dp(c, radiusDp));
        return shape;
    }

    /** A colour one step lighter (a focused fill): 9 % toward white; a clear fill becomes a faint lift. */
    static int lighter(int color) {
        final int a = color >>> 24;
        if (a == 0) return 0x1FFFFFFF;
        final int r = (color >> 16) & 0xFF, g = (color >> 8) & 0xFF, b = color & 0xFF;
        return (Math.max(a, 0xE0) << 24) | ((r + (255 - r) * 9 / 100) << 16) | ((g + (255 - g) * 9 / 100) << 8) | (b + (255 - b) * 9 / 100);
    }

    /** The focus ring's colour: gold, white around a gold (Lite) fill. */
    static int ringFor(int fill) {
        return fill == ACCENT && BuildConfig.LITE ? Color.WHITE : GOLD2;
    }

    static Drawable touchBox(Context c, int fill, int border, float radiusDp) {
        return focusBox(c, fill, border, radiusDp);
    }

    /**
     * A fill with a ripple and a focused state: the fill one step lighter with a 2 dp ring (gold; white around a gold Lite
     * fill). The gamepad's D-pad moves the focus through the launcher (GamepadNav) and the in-game menu (PauseMenu).
     */
    static Drawable focusBox(Context c, int fill, int border, float radiusDp) {
        final GradientDrawable ring = box(c, lighter(fill), 0, radiusDp);
        ring.setStroke(dp(c, 2), ringFor(fill));
        final StateListDrawable states = new StateListDrawable();
        states.addState(new int[] {android.R.attr.state_focused}, ring);
        states.addState(new int[0], box(c, fill, border, radiusDp));
        return new RippleDrawable(ColorStateList.valueOf(RIPPLE), states, box(c, Color.WHITE, 0, radiusDp));
    }

    /** A panel row or card that can be tapped and focused: the lacquer fill, lighter with the gold ring when focused. */
    static Drawable panelTouch(Context c, float radiusDp) {
        final GradientDrawable ring = box(c, lighter(CARD), 0, radiusDp);
        ring.setStroke(dp(c, 2), GOLD2);
        final StateListDrawable states = new StateListDrawable();
        states.addState(new int[] {android.R.attr.state_focused}, ring);
        states.addState(new int[0], panel(c, radiusDp));
        return new RippleDrawable(ColorStateList.valueOf(RIPPLE), states, box(c, Color.WHITE, 0, radiusDp));
    }

    /**
     * A cut-corner plate for a button (Shapes.Plate): PRIMARY the accent's gradient with a gold edge (the red Main plate,
     * Lite's gold one), PLAIN / DANGER dark lacquer with a bronze edge; focused, a gold ring around it.
     * `main`: the big Main plate (a wider cut and the second inner line).
     */
    static Drawable plate(Context c, int style, boolean main) {
        final float cut = dp(c, main ? CUT_MAIN : CUT_BUTTON);
        final float line = Math.max(1f, dp(c, 1));
        final boolean primary = style == PRIMARY;
        final int[] colors = primary ? new int[] {ACCENT_HI, ACCENT, ACCENT_DEEP} : new int[] {0xFF221A1C, 0xFF1A1416};
        final float[] stops = primary ? new float[] {0f, 0.55f, 1f} : null;
        final int edge = primary ? (BuildConfig.LITE ? 0xFFFFF1C4 : GOLD2) : BORDER_STRONG;
        final int inner = primary && main ? (GOLD2 & 0x00FFFFFF | 0x99000000) : 0;
        final Shapes.Plate normal = new Shapes.Plate(colors, stops, cut, edge, inner, line, 0, 0);
        final int[] lit = primary ? colors : new int[] {lighter(0xFF221A1C), lighter(0xFF1A1416)};
        final Shapes.Plate focused = new Shapes.Plate(lit, stops, cut, edge, inner, line,
                primary && BuildConfig.LITE ? Color.WHITE : GOLD2, dp(c, 2));
        final StateListDrawable states = new StateListDrawable();
        states.addState(new int[] {android.R.attr.state_focused}, focused);
        states.addState(new int[0], normal);
        final Shapes.Plate mask = new Shapes.Plate(new int[] {Color.WHITE}, null, cut, 0, 0, line, 0, 0);
        return new RippleDrawable(ColorStateList.valueOf(primary ? 0x40FFFFFF : RIPPLE), states, mask);
    }

    /** The launcher's backdrop: the page's black with a glow from the top centre (red, Lite gold). */
    static Drawable backdrop(Context c) {
        final GradientDrawable glow = new GradientDrawable();
        glow.setGradientType(GradientDrawable.RADIAL_GRADIENT);
        glow.setColors(new int[] {BG_TOP, BG});
        glow.setGradientCenter(0.5f, 0f);
        glow.setGradientRadius(Math.max(c.getResources().getDisplayMetrics().widthPixels,
                c.getResources().getDisplayMetrics().heightPixels) * 0.55f);
        return glow;
    }

    /** A top-to-bottom scrim (colours of the page's black at the given alphas, 0-255). */
    static GradientDrawable scrim(int... alphas) {
        final int[] colors = new int[alphas.length];
        for (int i = 0; i < alphas.length; i++) colors[i] = (alphas[i] << 24) | (BG & 0xFFFFFF);
        return new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, colors);
    }

    /** The same from left to right. */
    static GradientDrawable scrimAcross(int... alphas) {
        final int[] colors = new int[alphas.length];
        for (int i = 0; i < alphas.length; i++) colors[i] = (alphas[i] << 24) | (BG & 0xFFFFFF);
        return new GradientDrawable(GradientDrawable.Orientation.LEFT_RIGHT, colors);
    }

    /** The armour-scale band (Shapes.Kozane). */
    static Drawable kozane(Context c) {
        return new Shapes.Kozane(c, SCALE, SCALE_SEAM, GOLD & 0x00FFFFFF | 0xA6000000, BuildConfig.LITE ? 0xFFFBE3A2 : GOLD);
    }

    /** The lace along a lower edge (Shapes.Lace). */
    static Drawable lace(Context c) {
        return new Shapes.Lace(c, SCALE, SCALE_FOOT, BuildConfig.LITE ? 0xFFFBE3A2 : GOLD);
    }

    // --- text ------------------------------------------------------------------------------------------------------

    static TextView text(Context c, String value, float sp, int color) {
        fonts(c);
        final TextView v = new TextView(c);
        v.setText(value);
        v.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        v.setTextColor(color);
        v.setTypeface(REGULAR);
        v.setIncludeFontPadding(true);
        return v;
    }

    /** A title in the display face (Shippori Mincho B1 ExtraBold). */
    static TextView display(Context c, String value, float sp, int color) {
        final TextView v = text(c, value, sp, color);
        v.setTypeface(DISPLAY);
        return v;
    }

    /**
     * B4S, 2026-12-11 (owner: the app is now "Basara 4 Sumeragi"): a title kept on one line that takes a smaller size,
     * down to `minSp`, where its row is narrower than it at `maxSp` (landscape on a 16:9 phone, a large system font
     * size), instead of wrapping or being cut. The parent sets its width (MATCH_PARENT or a weight). maxLines, not
     * singleLine: TextView's autosize never shrinks a horizontally scrolling line.
     */
    static TextView oneLine(TextView v, int minSp, int maxSp) {
        v.setMaxLines(1);
        v.setAutoSizeTextTypeUniformWithConfiguration(minSp, maxSp, 1, TypedValue.COMPLEX_UNIT_SP);
        return v;
    }

    /** A section heading: small spaced capitals in gold. */
    static TextView caption(Context c, String value) {
        final TextView v = text(c, value.toUpperCase(java.util.Locale.ROOT), 11, GOLD);
        v.setTypeface(BOLD);
        v.setLetterSpacing(0.14f);
        v.setPadding(0, dp(c, 14), 0, dp(c, 6));
        return v;
    }

    /**
     * A tag (Disarankan, Dipakai, BARU, LITE): small capitals in a thin-edged box (tags keep their edge, §10.8): `fill`
     * (0: clear), `edge` (0: none) and the text's `color`.
     */
    static TextView tag(Context c, String label, int fill, int edge, int color) {
        final TextView t = text(c, label.toUpperCase(java.util.Locale.ROOT), 9.5f, color);
        t.setTypeface(BOLD);
        t.setLetterSpacing(0.1f);
        t.setSingleLine(true);
        t.setPadding(dp(c, 6), dp(c, 1), dp(c, 6), dp(c, 1));
        final GradientDrawable box = box(c, fill, edge, 2);
        t.setBackground(box);
        return t;
    }

    // --- containers and controls ------------------------------------------------------------------------------------

    /** A card: a lacquer panel holding rows (fill only, §10.8). */
    static LinearLayout card(Context c) {
        final LinearLayout card = new LinearLayout(c);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(panel(c, RADIUS_CARD));
        card.setPadding(dp(c, 14), dp(c, 12), dp(c, 14), dp(c, 14));
        return card;
    }

    /** A button: primary (the accent's plate), plain (dark lacquer), or danger (red text). */
    static LinearLayout button(Context c, String label, int style, View.OnClickListener onClick) {
        return button(c, 0, label, style, onClick);
    }

    /** The same with a line icon before its name (`iconRes` 0: none). */
    static LinearLayout button(Context c, int iconRes, String label, int style, View.OnClickListener onClick) {
        final LinearLayout row = new LinearLayout(c);
        row.setGravity(Gravity.CENTER);
        row.setPadding(dp(c, 18), dp(c, 10), dp(c, 18), dp(c, 10));
        row.setMinimumHeight(dp(c, 46));
        row.setBackground(plate(c, style, false));
        final int color = style == DANGER ? DANGER_TEXT : style == PRIMARY ? ON_ACCENT : TEXT;
        if (iconRes != 0) row.addView(icon(c, iconRes, color, 18));
        final TextView name = text(c, label, 14.5f, color);
        name.setTypeface(BOLD);
        name.setGravity(Gravity.CENTER);
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        p.leftMargin = iconRes != 0 ? dp(c, 9) : 0;
        row.addView(name, p);
        row.setClickable(true);
        row.setFocusable(true);
        row.setOnClickListener(onClick);
        return row;
    }

    /** A line icon (res/drawable ic_*) tinted `tint`, `sizeDp` square. */
    static ImageView icon(Context c, int drawable, int tint, float sizeDp) {
        final ImageView v = new ImageView(c);
        v.setImageResource(drawable);
        v.setImageTintList(ColorStateList.valueOf(tint));
        v.setLayoutParams(new LinearLayout.LayoutParams(dp(c, sizeDp), dp(c, sizeDp)));
        return v;
    }

    /**
     * The B4S crest (res/drawable/b4s_crest.xml, drawn for this project) tinted `tint`: the stand-in for the game-art slots
     * (the roster's tiles, the wizard's watermark). B4S, 2026-12-11: the app's own mark is {@link #emblem}.
     */
    static ImageView crest(Context c, int tint, float sizeDp) {
        final ImageView v = icon(c, R.drawable.b4s_crest, tint, sizeDp);
        v.setScaleType(ImageView.ScaleType.FIT_CENTER);
        return v;
    }

    /**
     * B4S, 2026-12-11 (agent LOGO): the app's emblem, the owner's kabuto from the launcher icon (B4S Lite's with its "lite"
     * banner), untinted, `sizeDp` square: res/drawable-xxhdpi, -xxxhdpi b4s_emblem.webp (tools/app/make_icons.py), square
     * around the emblem's smallest enclosing circle, so it fits a circle `sizeDp` across (Beranda's medallion). Where the
     * crest stood for the app itself: Beranda's hero without art, Tentang's header, the landscape rail.
     */
    static ImageView emblem(Context c, float sizeDp) {
        final ImageView v = new ImageView(c);
        v.setImageResource(R.drawable.b4s_emblem);
        v.setScaleType(ImageView.ScaleType.FIT_CENTER);
        v.setLayoutParams(new LinearLayout.LayoutParams(dp(c, sizeDp), dp(c, sizeDp)));
        // One 84 dp bitmap drawn from 40 to 84 dp: mipmaps keep the smaller sizes smooth.
        if (v.getDrawable() instanceof BitmapDrawable) ((BitmapDrawable) v.getDrawable()).getBitmap().setHasMipMap(true);
        return v;
    }

    /** The label of a button made by {@link #button} (after its icon, when it has one). */
    static TextView label(LinearLayout button) {
        for (int i = 0; i < button.getChildCount(); i++) {
            if (button.getChildAt(i) instanceof TextView) return (TextView) button.getChildAt(i);
        }
        return null;
    }

    /** A switch: a lacquer track with a bronze edge (off) or the accent with a gold edge and a gold knob (on). */
    static View toggle(Context c, boolean on) {
        final View knob = new View(c) {
            private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

            @Override
            protected void onDraw(Canvas canvas) {
                final float w = getWidth(), h = getHeight(), r = h / 2f;
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(on ? ACCENT : 0xFF2D2420);
                canvas.drawRoundRect(0, 0, w, h, r, r, paint);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(Math.max(1, dp(c, 1)));
                paint.setColor(on ? GOLD : BORDER_STRONG);
                canvas.drawRoundRect(0.5f, 0.5f, w - 0.5f, h - 0.5f, r, r, paint);
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(on ? (BuildConfig.LITE ? ON_ACCENT : GOLD2) : SECONDARY);
                canvas.drawCircle(on ? w - r : r, r, r - dp(c, 4), paint);
            }
        };
        knob.setLayoutParams(new LinearLayout.LayoutParams(dp(c, 46), dp(c, 26)));
        return knob;
    }

    /** A row of labels side by side (a segment control), `active` filled with the accent; a tap on another runs `pick`. */
    static LinearLayout segments(Context c, String[] labels, int active, java.util.function.IntConsumer pick) {
        final LinearLayout bar = new LinearLayout(c);
        for (int i = 0; i < labels.length; ++i) {
            final int index = i;
            final boolean on = i == active;
            final TextView item = text(c, labels[i], 13, on ? ON_ACCENT : SECONDARY);
            item.setGravity(Gravity.CENTER);
            item.setSingleLine(true);
            item.setTypeface(on ? BOLD : MEDIUM);
            item.setPadding(dp(c, 8), dp(c, 6), dp(c, 8), dp(c, 6));
            item.setMinHeight(dp(c, 40));
            item.setBackground(on ? focusBox(c, ACCENT, GOLD, 3) : focusBox(c, 0xFF120E10, 0xFF33281F, 3));
            item.setFocusable(true);
            item.setOnClickListener(v -> {
                if (index != active) pick.accept(index);
            });
            final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) p.leftMargin = dp(c, 4);
            bar.addView(item, p);
        }
        return bar;
    }

    /** A gap between groups of rows (§10.8: spacing, not a line). */
    static View line(Context c) {
        final View gap = new View(c);
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(c, 1));
        p.setMargins(0, dp(c, 5), 0, dp(c, 5));
        gap.setLayoutParams(p);
        return gap;
    }

    /** A panel's header: a gold mark and the title in the display face. */
    static LinearLayout titleBar(Context c, String title) {
        final LinearLayout bar = new LinearLayout(c);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setPadding(dp(c, 18), dp(c, 14), dp(c, 18), dp(c, 10));
        final View mark = new View(c);
        mark.setBackground(box(c, GOLD, 0, 1));
        mark.setRotation(45f);
        final LinearLayout.LayoutParams markParams = new LinearLayout.LayoutParams(dp(c, 7), dp(c, 7));
        markParams.rightMargin = dp(c, 11);
        bar.addView(mark, markParams);
        final TextView name = display(c, title, 18, TEXT);
        bar.addView(name, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        return bar;
    }

    /** B4S, 2026-12-07: the same with `right` (small, dim) at its end, as the sibling port's in-game menu (PauseMenu). */
    static LinearLayout titleBar(Context c, String title, String right) {
        final LinearLayout bar = titleBar(c, title);
        if (right != null) bar.addView(text(c, right, 11, MUTED));
        return bar;
    }

    /** B4S, 2026-12-07: a pill button (the sibling port's chip): the primary one filled with the accent, the others lacquer. */
    static TextView chip(Context c, String label, boolean primary, View.OnClickListener onClick) {
        final TextView chip = text(c, label, 13, primary ? ON_ACCENT : TEXT);
        chip.setGravity(Gravity.CENTER);
        chip.setSingleLine(true);
        chip.setTypeface(BOLD);
        chip.setPadding(dp(c, 14), dp(c, 6), dp(c, 14), dp(c, 6));
        chip.setMinWidth(dp(c, 36));
        chip.setMinHeight(dp(c, 36));
        chip.setBackground(plate(c, primary ? PRIMARY : PLAIN, false));
        chip.setFocusable(true);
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
        bar.setProgressTintList(ColorStateList.valueOf(BuildConfig.LITE ? ACCENT : ACCENT_HI));
        bar.setThumbTintList(ColorStateList.valueOf(GOLD2));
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
        row.addView(stepButton(c, "−", bar, -1, min, step, live, done), new LinearLayout.LayoutParams(dp(c, 36), dp(c, 36)));
        row.addView(bar, new LinearLayout.LayoutParams(0, dp(c, 36), 1f));
        row.addView(stepButton(c, "+", bar, 1, min, step, live, done), new LinearLayout.LayoutParams(dp(c, 36), dp(c, 36)));
        return row;
    }

    private static TextView stepButton(Context c, String sign, android.widget.SeekBar bar, int direction, int min, int step,
                                       java.util.function.IntConsumer live, java.util.function.IntConsumer done) {
        final TextView b = text(c, sign, 16, TEXT);
        b.setGravity(Gravity.CENTER);
        b.setTypeface(BOLD);
        b.setBackground(plate(c, PLAIN, false));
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
