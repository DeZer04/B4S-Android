package io.github.dezer04.b4s;

import android.app.Activity;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

/**
 * B4S, 2026-12-07: "Edit layout tombol" (Pengaturan › Kontrol): the on-screen controls on a plain background in
 * TouchControlsView's edit mode (a tap picks a control, a drag moves it, two fingers pinch its size), with a small panel:
 * − / + for the size, Sembunyikan, Reset (the picked control), Reset semua, Batal and Simpan. Simpan writes TouchLayout's
 * preference, which the game reads at its next start. Landscape and full screen like the game, so every control sits
 * where it will in the game. It runs in the launcher's process (the game's own reads the preferences file afresh).
 * B4S, 2026-12-08 (quick win 1): under the picked control's buttons, what goes for every control (TouchLayout.OPACITY_KEY,
 * SCALE_KEY, HAPTICS_KEY): "Ukuran semua" and "Opasitas" sliders and "Getar saat sentuh", saved with the layout by Simpan.
 */
public final class LayoutEditorActivity extends Activity implements TouchControlsView.EditListener {
    /** − and +: a tenth of the control's own size. */
    private static final float STEP = 0.1f;
    /**
     * B4S, 2026-12-07: opened from the in-game menu (GameActivity.editTouchLayout, over the held game): Simpan also gives
     * the layout back with the result (EXTRA_LAYOUT, TouchLayout.toString), which the running game takes at once.
     */
    static final String EXTRA_IN_GAME = "in_game", EXTRA_LAYOUT = "layout";

    private TouchControlsView touch;
    /** The layout as it was opened (TouchLayout.toString): Batal asks when the one on the screen differs. */
    private String saved;
    private LinearLayout bar;
    private TextView name, hint, smaller, bigger, hide, reset, resetAll;
    /** B4S, 2026-12-08: every control's size and opacity in percent, the buzz; `savedComfort` as opened (dirty). */
    private int scale, opacity;
    private boolean haptics;
    private String savedComfort;
    private LinearLayout scaleSlider, hapticsRow;
    private TextView scaleValue, opacityValue;
    private boolean barFaded;
    private float barGrabX, barGrabY;

    /** B4S, 2026-12-10 (agent I18N): the launcher's language for this screen's texts (Lang). */
    @Override
    protected void attachBaseContext(android.content.Context base) {
        super.attachBaseContext(Lang.wrap(base));
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().setDecorFitsSystemWindows(false); // the whole screen, as the game's controls get it
        // B4S, 2026-12-08: the preferences as the game's process may have written them (the in-game menu's Kontrol).
        AppFiles.freshPrefs(this);
        // Android recreating the editor (the system reclaimed it) keeps the unsaved layout.
        saved = savedInstanceState != null ? savedInstanceState.getString("saved", "") : TouchLayout.load(this).toString();
        final TouchLayout layout = TouchLayout.parse(savedInstanceState != null ? savedInstanceState.getString("layout", saved) : saved);
        final FrameLayout root = new FrameLayout(this);
        root.setBackground(new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, new int[] {0xFF22252E, Ui.BG}));
        // B4S, 2026-12-08: the look for every control, as opened or as left before Android recreated the editor.
        savedComfort = savedInstanceState != null ? savedInstanceState.getString("savedComfort", "")
                : comfort(TouchLayout.scale(this), TouchLayout.opacity(this), TouchLayout.haptics(this));
        scale = savedInstanceState != null ? savedInstanceState.getInt("scale", TouchLayout.SCALE_DEFAULT) : TouchLayout.scale(this);
        opacity = savedInstanceState != null ? savedInstanceState.getInt("opacity", TouchLayout.OPACITY_DEFAULT)
                : TouchLayout.opacity(this);
        haptics = savedInstanceState != null ? savedInstanceState.getBoolean("haptics", true) : TouchLayout.haptics(this);
        touch = new TouchControlsView(this, this);
        touch.setLayout(layout);
        touch.setScale(scale / 100f);
        touch.setOpacity(opacity / 100f);
        root.addView(touch, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        root.addView(panel(), new FrameLayout.LayoutParams(dp(360), ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        setContentView(root);
        refreshPanel();
    }

    @Override
    protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        out.putString("saved", saved);
        out.putString("layout", touch.layout().toString());
        out.putString("savedComfort", savedComfort);
        out.putInt("scale", scale);
        out.putInt("opacity", opacity);
        out.putBoolean("haptics", haptics);
    }

    /** B4S, 2026-12-08: the look for every control as one string, to tell a change (dirty). */
    private static String comfort(int scale, int opacity, boolean haptics) {
        return scale + "," + opacity + "," + haptics;
    }

    /**
     * The panel in the middle: a grip and the picked control (dragging them moves the panel off the controls under it),
     * then the buttons in the launcher's look (Sheet's).
     */
    private View panel() {
        bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.VERTICAL);
        bar.setBackground(Ui.box(this, Ui.WINDOW, Ui.BORDER, Ui.RADIUS_WINDOW));
        bar.setPadding(dp(12), dp(8), dp(12), dp(12));
        final LinearLayout header = new LinearLayout(this);
        header.setOrientation(LinearLayout.VERTICAL);
        header.setGravity(Gravity.CENTER_HORIZONTAL);
        final View grip = new View(this);
        grip.setBackground(Ui.box(this, Ui.BORDER_STRONG, 0, Ui.RADIUS_PILL));
        header.addView(grip, new LinearLayout.LayoutParams(dp(36), dp(4)));
        name = Ui.text(this, "", 14, Ui.TEXT);
        name.setTypeface(Ui.MEDIUM);
        name.setGravity(Gravity.CENTER);
        name.setSingleLine(true);
        name.setEllipsize(TextUtils.TruncateAt.END);
        header.addView(name, Ui.matchWidth(dp(8)));
        hint = Ui.text(this, "", 11.5f, Ui.MUTED);
        hint.setGravity(Gravity.CENTER);
        header.addView(hint, Ui.matchWidth(dp(2)));
        header.setOnTouchListener((v, e) -> dragPanel(e));
        bar.addView(header, Ui.matchWidth(0));

        final LinearLayout edit = row();
        smaller = tool(edit, "−", Ui.PLAIN, dp(46), v -> touch.resizeSelected(touch.selectedSize() - STEP));
        bigger = tool(edit, "+", Ui.PLAIN, dp(46), v -> touch.resizeSelected(touch.selectedSize() + STEP));
        smaller.setTextSize(18);
        bigger.setTextSize(18);
        hide = tool(edit, Lang.t(R.string.layout_hide), Ui.PLAIN, dp(112), v -> {
            if (!touch.selectedCanHide()) {
                Toast.makeText(this, Lang.t(R.string.layout_menu_cannot_hide), Toast.LENGTH_LONG).show();
                return;
            }
            touch.hideSelected(!touch.selectedHidden());
        });
        reset = tool(edit, Lang.t(R.string.layout_reset), Ui.PLAIN, dp(80), v -> touch.resetSelected());
        bar.addView(edit, Ui.matchWidth(dp(10)));

        // B4S, 2026-12-08: every control at once: size, opacity (shown at 35 % or more here), the buzz.
        scaleValue = Ui.text(this, "", 12, Ui.TEXT);
        scaleSlider = Ui.slider(this, TouchLayout.SCALE_MIN, TouchLayout.SCALE_MAX, TouchLayout.PERCENT_STEP, scale, v -> {
            scale = v;
            touch.setScale(v / 100f);
            refreshPanel();
        }, v -> { });
        bar.addView(sliderRow(Lang.t(R.string.layout_scale_all), scaleSlider, scaleValue), Ui.matchWidth(dp(8)));
        opacityValue = Ui.text(this, "", 12, Ui.TEXT);
        final LinearLayout opacitySlider = Ui.slider(this, 0, 100, TouchLayout.PERCENT_STEP, opacity, v -> {
            opacity = v;
            touch.setOpacity(v / 100f);
            refreshPanel();
        }, v -> { });
        bar.addView(sliderRow(Lang.t(R.string.layout_opacity), opacitySlider, opacityValue), Ui.matchWidth(dp(2)));
        hapticsRow = new LinearLayout(this);
        bar.addView(hapticsRow, Ui.matchWidth(dp(4)));
        drawHaptics();

        final LinearLayout end = row();
        resetAll = tool(end, Lang.t(R.string.layout_reset_all), Ui.DANGER, dp(80), v -> confirmResetAll());
        tool(end, Lang.t(R.string.common_cancel), Ui.PLAIN, dp(80), v -> cancel());
        tool(end, Lang.t(R.string.common_save), Ui.PRIMARY, dp(80), v -> save());
        bar.addView(end, Ui.matchWidth(dp(8)));
        return bar;
    }

    /** B4S, 2026-12-08: a slider with its name on the left and its value on the right. */
    private LinearLayout sliderRow(String label, LinearLayout slider, TextView value) {
        final LinearLayout row = new LinearLayout(this);
        row.setGravity(Gravity.CENTER_VERTICAL);
        final TextView name = Ui.text(this, label, 12, Ui.SECONDARY);
        name.setSingleLine(true);
        row.addView(name, new LinearLayout.LayoutParams(dp(84), ViewGroup.LayoutParams.WRAP_CONTENT));
        row.addView(slider, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        value.setGravity(Gravity.END);
        value.setTypeface(Ui.MEDIUM);
        row.addView(value, new LinearLayout.LayoutParams(dp(42), ViewGroup.LayoutParams.WRAP_CONTENT));
        return row;
    }

    /** B4S, 2026-12-08: "Getar saat sentuh" with its switch; a tap turns it (saved with Simpan). */
    private void drawHaptics() {
        hapticsRow.removeAllViews();
        hapticsRow.setGravity(Gravity.CENTER_VERTICAL);
        hapticsRow.setPadding(0, dp(2), 0, dp(2));
        hapticsRow.setBackground(Ui.touchBox(this, 0, 0, Ui.RADIUS_CONTROL));
        hapticsRow.addView(Ui.text(this, Lang.t(R.string.touch_vibrate_title), 12.5f, Ui.TEXT),
                new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        hapticsRow.addView(Ui.toggle(this, haptics));
        hapticsRow.setOnClickListener(v -> {
            haptics = !haptics;
            if (haptics) v.performHapticFeedback(android.view.HapticFeedbackConstants.VIRTUAL_KEY);
            drawHaptics();
            refreshPanel();
        });
    }

    private LinearLayout row() {
        final LinearLayout row = new LinearLayout(this);
        row.setGravity(Gravity.CENTER);
        return row;
    }

    /** A compact button as the sheets' (Sheet.button): Ui.PRIMARY in the accent, Ui.DANGER in red text. */
    private TextView tool(LinearLayout row, String label, int style, int minWidth, View.OnClickListener onClick) {
        final TextView b = Ui.text(this, label, 13.5f, style == Ui.DANGER ? Ui.DANGER_TEXT : style == Ui.PRIMARY ? Ui.ON_ACCENT : Ui.TEXT);
        b.setTypeface(Ui.MEDIUM);
        b.setGravity(Gravity.CENTER);
        b.setSingleLine(true);
        b.setMinWidth(minWidth);
        b.setPadding(dp(12), 0, dp(12), 0);
        b.setBackground(Ui.touchBox(this, style == Ui.PRIMARY ? Ui.ACCENT : Ui.HOVER, 0, Ui.RADIUS_CONTROL));
        b.setClickable(true);
        b.setOnClickListener(onClick);
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(36));
        if (row.getChildCount() > 0) p.leftMargin = dp(6);
        row.addView(b, p);
        return b;
    }

    /** The panel's header dragged: the panel follows the finger, kept on the screen. */
    private boolean dragPanel(MotionEvent e) {
        final View root = (View) bar.getParent();
        if (e.getActionMasked() == MotionEvent.ACTION_DOWN) {
            barGrabX = e.getRawX() - bar.getTranslationX();
            barGrabY = e.getRawY() - bar.getTranslationY();
        } else if (e.getActionMasked() == MotionEvent.ACTION_MOVE && root != null) {
            bar.setTranslationX(TouchLayout.clamp(e.getRawX() - barGrabX, -bar.getLeft(), root.getWidth() - bar.getRight()));
            bar.setTranslationY(TouchLayout.clamp(e.getRawY() - barGrabY, -bar.getTop(), root.getHeight() - bar.getBottom()));
        }
        return true;
    }

    /** The picked control, its size and the buttons that need one. */
    private void refreshPanel() {
        final String picked = touch.selectedName();
        final float size = touch.selectedSize();
        final boolean hidden = touch.selectedHidden();
        name.setText(picked == null ? Lang.t(R.string.layout_pick_hint)
                : picked + "  ·  " + Math.round(size * 100) + "%" + (hidden ? "  ·  " + Lang.t(R.string.layout_hidden) : ""));
        enable(smaller, picked != null && size > TouchLayout.MIN_SIZE + 0.001f);
        enable(bigger, picked != null && size < TouchLayout.MAX_SIZE - 0.001f);
        enable(hide, picked != null);
        enable(reset, picked != null);
        enable(resetAll, touch.layout().changed() > 0 || scale != TouchLayout.SCALE_DEFAULT);
        hide.setText(Lang.t(hidden ? R.string.layout_show : R.string.layout_hide));
        // B4S, 2026-12-08: every control's look.
        scaleValue.setText(scale + "%");
        opacityValue.setText(opacity + "%");
        hint.setText(Lang.t(opacity == 0 ? R.string.layout_hint_invisible : R.string.layout_hint_gestures));
    }

    private static void enable(View v, boolean on) {
        v.setEnabled(on);
        v.setAlpha(on ? 1f : 0.4f);
    }

    @Override
    public void onEditChanged(boolean moving) {
        refreshPanel();
        // The panel nearly vanishes while a control moves under it.
        if (moving != barFaded) {
            barFaded = moving;
            bar.animate().alpha(moving ? 0.15f : 1f).setDuration(120).start();
        }
    }

    private boolean dirty() {
        return !touch.layout().toString().equals(saved) || !comfort(scale, opacity, haptics).equals(savedComfort);
    }

    private void confirmResetAll() {
        new Sheet(this, Lang.t(R.string.layout_reset_all_title), Lang.t(R.string.layout_reset_all_about))
                .action(Lang.t(R.string.layout_reset_all), null, false, true, () -> {
                    // B4S, 2026-12-08: "Ukuran semua" back to 100 % too.
                    scale = TouchLayout.SCALE_DEFAULT;
                    touch.setScale(1f);
                    ((android.widget.SeekBar) scaleSlider.getChildAt(1))
                            .setProgress((scale - TouchLayout.SCALE_MIN) / TouchLayout.PERCENT_STEP);
                    touch.resetAll();
                })
                .action(Lang.t(R.string.common_cancel), null, false, false, null).show();
    }

    private void save() {
        final boolean changed = dirty();
        touch.layout().save(this);
        TouchLayout.saveComfort(this, opacity, haptics, scale); // B4S, 2026-12-08
        // RESULT_OK: the launcher offers to close a game still running with the old layout (settingChangedNeedsRestart).
        // B4S, 2026-12-07: from the in-game menu, the game takes the layout at once (EXTRA_LAYOUT).
        // B4S, 2026-12-08: the opacity, size and buzz alone need no restart (a game in the background reads them again when
        // it comes back), so from the launcher only a changed layout says RESULT_OK; in the game any change does.
        final boolean inGame = getIntent().getBooleanExtra(EXTRA_IN_GAME, false);
        final boolean layoutChanged = !touch.layout().toString().equals(saved);
        setResult((inGame ? changed : layoutChanged) ? RESULT_OK : RESULT_CANCELED,
                inGame ? new android.content.Intent().putExtra(EXTRA_LAYOUT, touch.layout().toString()) : null);
        Toast.makeText(this, Lang.t(inGame ? R.string.layout_saved_in_game : R.string.layout_saved_next_start),
                Toast.LENGTH_SHORT).show();
        finish();
    }

    /** Batal (and Back): leaves at once, or asks first when the layout was changed. */
    private void cancel() {
        if (!dirty()) {
            finish();
            return;
        }
        new Sheet(this, Lang.t(R.string.layout_unsaved_title), Lang.t(R.string.layout_unsaved_about))
                .action(Lang.t(R.string.common_save), null, true, false, this::save)
                .action(Lang.t(R.string.layout_discard), null, false, true, this::finish)
                .action(Lang.t(R.string.layout_keep_editing), null, false, false, null).show();
    }

    @Override
    public void onBackPressed() {
        cancel();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemBars();
    }

    /** The status and navigation bars hidden, as in the game (GameActivity.hideSystemBars); a swipe shows them a moment. */
    private void hideSystemBars() {
        final WindowInsetsController c = getWindow().getInsetsController();
        if (c == null) return;
        c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        c.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
    }

    private int dp(int v) {
        return Ui.dp(this, v);
    }
}
