package io.github.dezer04.b4s;

import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * B4S, 2026-12-10 (dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §5, owner's decision 8): the launcher
 * with a gamepad (LauncherActivity.dispatchKeyEvent; the game's own pad handling is GameActivity's). Keycodes decide, not
 * the labels, so a Nintendo-layout pad's south button is still A; a generic pad's numbered keys go through
 * GamepadButtons.standardKey (3 = A, 2 = B, 1 = Y, 4 = X).
 * <pre>
 *   D-pad / left stick   move the focus (Android's focus search; every control has a focused state, Ui.focusBox)
 *   A                    activate the focused control
 *   B                    back: Dasar's page → its list → Beranda (LauncherActivity.back); never leaves the app
 *   Y                    Terapkan rekomendasi (Beranda, Pengaturan)
 *   L1 / R1              previous / next tab
 *   L2 / R2              previous / next section of Lanjutan
 *   Start                Main (from any tab; Beranda first)
 *   Select               Dasar ↔ Lanjutan
 * </pre>
 * The hint bar (A Pilih · B Kembali · L1/R1 Tab · Start Main) shows while the last input came from a gamepad and hides on
 * the first touch. Sheets take A and B themselves (Sheet's key listener).
 */
final class GamepadNav {
    private final LauncherActivity a;
    private final LinearLayout hint;
    private boolean padMode;

    GamepadNav(LauncherActivity activity) {
        a = activity;
        hint = new LinearLayout(a);
        hint.setGravity(Gravity.CENTER);
        hint.setPadding(a.dp(10), a.dp(5), a.dp(10), a.dp(5));
        hint.setBackground(Ui.box(a, 0xE6120E10, 0, Ui.RADIUS_PILL));
        hint.setVisibility(View.GONE);
        drawHint();
    }

    /** The hint bar (LauncherActivity lays it over the page, above the tab bar). */
    View hintBar() {
        return hint;
    }

    /** Whether the event comes from a gamepad or a joystick (a phone's own keys do not count). */
    static boolean fromPad(KeyEvent e) {
        final int s = e.getSource();
        return (s & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD || (s & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                || KeyEvent.isGamepadButton(e.getKeyCode());
    }

    /** A key from the activity's window: true when it was taken. */
    boolean onKey(KeyEvent e) {
        if (!fromPad(e)) return false;
        showHint(true);
        final int code = GamepadButtons.standardKey(e.getKeyCode());
        switch (code) {
            case KeyEvent.KEYCODE_BUTTON_A:
                if (e.getAction() == KeyEvent.ACTION_UP) {
                    final View f = a.getCurrentFocus();
                    if (f != null) f.performClick();
                    else focusStart();
                }
                return true;
            case KeyEvent.KEYCODE_BUTTON_B:
                if (e.getAction() == KeyEvent.ACTION_UP) a.back();
                return true;
            case KeyEvent.KEYCODE_BUTTON_Y:
                if (e.getAction() == KeyEvent.ACTION_UP) a.applyRecommendation();
                return true;
            case KeyEvent.KEYCODE_BUTTON_L1:
            case KeyEvent.KEYCODE_BUTTON_R1:
                if (e.getAction() == KeyEvent.ACTION_UP) a.stepTab(code == KeyEvent.KEYCODE_BUTTON_R1 ? 1 : -1);
                return true;
            case KeyEvent.KEYCODE_BUTTON_L2:
            case KeyEvent.KEYCODE_BUTTON_R2:
                if (e.getAction() == KeyEvent.ACTION_UP) a.stepSection(code == KeyEvent.KEYCODE_BUTTON_R2 ? 1 : -1);
                return true;
            case KeyEvent.KEYCODE_BUTTON_START:
                if (e.getAction() == KeyEvent.ACTION_UP) a.startFromPad();
                return true;
            case KeyEvent.KEYCODE_BUTTON_SELECT:
                if (e.getAction() == KeyEvent.ACTION_UP) a.toggleSettingsLevel();
                return true;
            default:
                // The D-pad and the stick: Android's own focus search. With nothing focused yet, the first press lands on Main.
                if (e.getAction() == KeyEvent.ACTION_DOWN && a.getCurrentFocus() == null && isDpad(e.getKeyCode())) {
                    focusStart();
                    return true;
                }
                return false;
        }
    }

    /** A touch: the hint bar goes. */
    void onTouch() {
        if (padMode) showHint(false);
    }

    private void showHint(boolean on) {
        padMode = on;
        hint.setVisibility(on ? View.VISIBLE : View.GONE);
    }

    /** Where the focus starts: Main on Beranda, the first control elsewhere. */
    void focusStart() {
        final View start = a.defaultFocus();
        if (start != null) start.requestFocusFromTouch(); // leaves touch mode (a gamepad button is no navigation key)
    }

    private static boolean isDpad(int code) {
        return code == KeyEvent.KEYCODE_DPAD_UP || code == KeyEvent.KEYCODE_DPAD_DOWN || code == KeyEvent.KEYCODE_DPAD_LEFT
                || code == KeyEvent.KEYCODE_DPAD_RIGHT;
    }

    /** The bar's keys: a gold keycap and the word. */
    void drawHint() {
        hint.removeAllViews();
        final String[][] items = {{"A", Lang.t(R.string.nav_pad_select)}, {"B", Lang.t(R.string.nav_pad_back)},
                {"Y", Lang.t(R.string.common_apply)}, {"L1 R1", Lang.t(R.string.nav_pad_tab)}, {"Start", Lang.t(R.string.home_play)}};
        for (String[] item : items) {
            final TextView key = Ui.text(a, item[0], 10, 0xFF1A1206);
            key.setTypeface(Ui.BOLD);
            key.setPadding(a.dp(5), 0, a.dp(5), 0);
            key.setBackground(Ui.box(a, Ui.GOLD, 0, Ui.RADIUS_PILL));
            final LinearLayout.LayoutParams kp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            kp.leftMargin = hint.getChildCount() > 0 ? a.dp(10) : 0;
            hint.addView(key, kp);
            final TextView word = Ui.text(a, item[1], 11, Ui.SECONDARY);
            final LinearLayout.LayoutParams wp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            wp.leftMargin = a.dp(4);
            hint.addView(word, wp);
        }
    }
}
