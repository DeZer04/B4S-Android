package io.github.dezer04.b4s;

import android.app.Activity;
import android.app.Dialog;
import android.graphics.Color;
import android.graphics.drawable.ColorDrawable;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * A dialog in the launcher's look (after U3Wii-Android's Sheet, same author): a title bar, text and content,
 * then the buttons. Short buttons sit side by side at the bottom right (the first one added on the right); a
 * button with a line under its name gets a full-width row of its own.
 */
final class Sheet {
    private final Activity activity;
    private final Dialog dialog;
    private final LinearLayout body;
    private final LinearLayout actions;
    private LinearLayout bar;
    /** B4S, 2026-12-10 (dev14): the chosen option, focused when the sheet opens (a gamepad starts there). */
    private View selectedOption;
    /** False while work runs (cancelable(false)): the gamepad's B leaves the sheet open, as Back does. */
    private boolean cancelable = true;

    Sheet(Activity activity, String title, String subtitle) {
        this.activity = activity;
        body = new LinearLayout(activity);
        body.setOrientation(LinearLayout.VERTICAL);
        if (subtitle != null) body.addView(Ui.text(activity, subtitle, 13.5f, Ui.SECONDARY));
        actions = new LinearLayout(activity);
        actions.setOrientation(LinearLayout.VERTICAL);
        final LinearLayout inner = new LinearLayout(activity);
        inner.setOrientation(LinearLayout.VERTICAL);
        inner.setPadding(dp(18), dp(4), dp(18), dp(16));
        inner.addView(body);
        inner.addView(actions, Ui.matchWidth(0));
        final ScrollView scroll = new ScrollView(activity);
        scroll.setVerticalScrollBarEnabled(false);
        scroll.addView(inner);
        final LinearLayout window = new LinearLayout(activity);
        window.setOrientation(LinearLayout.VERTICAL);
        // B4S, 2026-12-10 (dev14, direction B): a lacquer window, fill only (§10.8), the page's glow at its top.
        window.setBackground(new android.graphics.drawable.GradientDrawable(android.graphics.drawable.GradientDrawable.Orientation.TOP_BOTTOM,
                new int[] {Ui.PANEL_TOP, Ui.BG2}));
        ((android.graphics.drawable.GradientDrawable) window.getBackground()).setCornerRadius(Ui.dp(activity, Ui.RADIUS_WINDOW));
        window.setClipToOutline(true);
        window.addView(Ui.titleBar(activity, title), Ui.matchWidth(0));
        window.addView(scroll, Ui.matchWidth(0));
        dialog = new Dialog(activity);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        dialog.setContentView(window);
        final Window w = dialog.getWindow();
        if (w != null) {
            w.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
            w.addFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND);
            w.setDimAmount(0.65f);
            final android.util.DisplayMetrics m = activity.getResources().getDisplayMetrics();
            // B4S, 2026-12-10 (dev14; docs/research/launcher-ux-2026-12-10.md §5): in the launcher, landscape or a screen 600 dp
            // wide gets a side panel at the right, full height, about 45 % wide, instead of a short centred window (a 7-option
            // sheet on a 360 dp tall phone). The in-game menu's sheets (GameActivity) keep the centred window.
            final boolean side = activity instanceof LauncherActivity && (m.widthPixels > m.heightPixels || m.widthPixels >= dp(600));
            if (side) {
                final int width = Math.max(Math.min(dp(520), Math.round(m.widthPixels * 0.45f)), Math.min(dp(360), m.widthPixels));
                w.setLayout(width, WindowManager.LayoutParams.MATCH_PARENT);
                w.setGravity(Gravity.END | Gravity.FILL_VERTICAL);
                final android.graphics.drawable.GradientDrawable panel = new android.graphics.drawable.GradientDrawable(
                        android.graphics.drawable.GradientDrawable.Orientation.TOP_BOTTOM, new int[] {Ui.PANEL_TOP, Ui.BG2});
                final float r = Ui.dp(activity, Ui.RADIUS_WINDOW);
                panel.setCornerRadii(new float[] {r, r, 0, 0, 0, 0, r, r});
                window.setBackground(panel);
            } else {
                final int width = Math.min(dp(520), Math.round(m.widthPixels * 0.92f));
                w.setLayout(width, WindowManager.LayoutParams.WRAP_CONTENT);
            }
        }
        // B4S, 2026-12-10 (dev14): a gamepad's A presses the focused control and B closes the sheet, in every launcher
        // sheet (numbered keys too: GamepadButtons.standardKey); inGame() and onGamepad() put their own listener.
        dialog.setOnKeyListener((d, rawCode, e) -> {
            final int code = GamepadButtons.standardKey(rawCode);
            if (code == android.view.KeyEvent.KEYCODE_BUTTON_B) {
                if (e.getAction() == android.view.KeyEvent.ACTION_UP && cancelable) dialog.cancel(); // work in progress: B leaves it open
                return true;
            }
            if (code == android.view.KeyEvent.KEYCODE_BUTTON_A) {
                final View focused = w != null ? w.getCurrentFocus() : null;
                if (e.getAction() == android.view.KeyEvent.ACTION_UP && focused != null) focused.performClick();
                return focused != null;
            }
            return false;
        });
    }

    /** A numbered step: its mark before a line, and text under it. */
    Sheet step(String mark, String title, String about) {
        final LinearLayout row = new LinearLayout(activity);
        row.setPadding(dp(12), dp(10), dp(12), dp(10));
        row.setBackground(Ui.panel(activity, Ui.RADIUS_CARD));
        final TextView badge = Ui.text(activity, mark, 12, Ui.ACCENT_PRESSED);
        badge.setGravity(Gravity.CENTER);
        badge.setTypeface(Ui.BOLD);
        badge.setBackground(Ui.box(activity, Ui.ACCENT_SUBTLE, 0, Ui.RADIUS_PILL));
        final LinearLayout.LayoutParams badgeParams = new LinearLayout.LayoutParams(dp(22), dp(22));
        badgeParams.rightMargin = dp(10);
        row.addView(badge, badgeParams);
        final LinearLayout words = new LinearLayout(activity);
        words.setOrientation(LinearLayout.VERTICAL);
        words.addView(Ui.text(activity, title, 13.5f, Ui.TEXT));
        if (about != null) words.addView(Ui.text(activity, about, 12, Ui.MUTED));
        row.addView(words, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        body.addView(row, Ui.matchWidth(dp(6)));
        return this;
    }

    /** A warning: red text in a frame. */
    Sheet warning(String title, String about) {
        final LinearLayout box = new LinearLayout(activity);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(12), dp(10), dp(12), dp(10));
        box.setBackground(Ui.box(activity, Ui.DANGER_BG, 0, Ui.RADIUS_CARD)); // B4S, 2026-12-10: tinted fill, no outline
        box.addView(Ui.text(activity, "! " + title, 13.5f, Ui.DANGER_TEXT));
        if (about != null) box.addView(Ui.text(activity, about, 12, Ui.SECONDARY));
        body.addView(box, Ui.matchWidth(dp(8)));
        return this;
    }

    /** Any view in the body (a progress bar, an editor). */
    Sheet view(View view) {
        body.addView(view, Ui.matchWidth(dp(8)));
        return this;
    }

    /** A wrapped paragraph. */
    Sheet paragraph(String value) {
        final TextView v = Ui.text(activity, value, 13.5f, Ui.TEXT);
        v.setPadding(0, dp(6), 0, 0);
        body.addView(v);
        return this;
    }

    /** Small dim text, selectable (paths, versions, error details). */
    Sheet note(String value) {
        final TextView v = Ui.text(activity, value, 11.5f, Ui.MUTED);
        v.setTextIsSelectable(true);
        v.setPadding(0, dp(8), 0, 0);
        body.addView(v);
        return this;
    }

    /** False: Back and taps outside do nothing (work in progress). */
    Sheet cancelable(boolean cancelable) {
        this.cancelable = cancelable;
        dialog.setCancelable(cancelable);
        dialog.setCanceledOnTouchOutside(cancelable);
        return this;
    }

    /** A button that closes the sheet and then runs `run` (may be null). `about`: a line under its name. */
    Sheet action(String label, String about, boolean primary, boolean danger, Runnable run) {
        final View.OnClickListener click = v -> {
            dialog.dismiss();
            if (run != null) run.run();
        };
        if (about == null) {
            final TextView button = button(label, primary, danger);
            button.setOnClickListener(click);
            addToBar(button);
            return this;
        }
        final LinearLayout button = new LinearLayout(activity);
        button.setOrientation(LinearLayout.VERTICAL);
        button.setPadding(dp(12), dp(8), dp(12), dp(8));
        button.setBackground(Ui.plate(activity, primary ? Ui.PRIMARY : Ui.PLAIN, false));
        button.setClickable(true);
        button.setFocusable(true);
        button.setOnClickListener(click);
        final TextView name = Ui.text(activity, label, 14, danger ? Ui.DANGER_TEXT : primary ? Ui.ON_ACCENT : Ui.TEXT);
        name.setTypeface(Ui.BOLD);
        button.addView(name);
        button.addView(Ui.text(activity, about, 11.5f, primary ? Ui.ON_ACCENT_SOFT : Ui.SECONDARY));
        actions.addView(button, bar == null ? actions.getChildCount() : actions.indexOfChild(bar), Ui.matchWidth(dp(6)));
        return this;
    }

    /** One choice of a list: a full-width row, marked when it is the current one; a tap closes and runs `run`. */
    Sheet option(String label, boolean selected, Runnable run) {
        return option(label, null, selected, run);
    }

    /** The same with a line under its name (`about`, may be null): what the choice does. */
    Sheet option(String label, String about, boolean selected, Runnable run) {
        final LinearLayout row = new LinearLayout(activity);
        row.setOrientation(LinearLayout.VERTICAL);
        // B4S, 2026-12-10 (dev14, direction B): the chosen one in gold on the accent's tint, the rest on lacquer; fill only.
        final TextView name = Ui.text(activity, (selected ? "●  " : "○  ") + label, 14, selected ? Ui.ACCENT_PRESSED : Ui.TEXT);
        name.setTypeface(selected ? Ui.BOLD : Ui.MEDIUM);
        row.addView(name);
        if (about != null) {
            final TextView line = Ui.text(activity, about, 12, selected ? Ui.SECONDARY : Ui.MUTED);
            line.setPadding(dp(20), dp(2), 0, 0); // under the name, past the mark
            row.addView(line);
        }
        row.setPadding(dp(12), dp(10), dp(12), dp(10));
        row.setMinimumHeight(dp(48));
        row.setBackground(selected ? Ui.focusBox(activity, Ui.ACCENT_SUBTLE, 0, Ui.RADIUS_CONTROL) : Ui.panelTouch(activity, Ui.RADIUS_CONTROL));
        row.setClickable(true);
        row.setFocusable(true);
        if (selected) selectedOption = row;
        row.setOnClickListener(v -> {
            dialog.dismiss();
            if (run != null) run.run();
        });
        body.addView(row, Ui.matchWidth(dp(6)));
        return this;
    }

    /** A button that keeps the sheet open: `run` gets its label (to say "Menghentikan…"). */
    TextView actionStay(String label, boolean danger, java.util.function.Consumer<TextView> run) {
        final TextView button = button(label, false, danger);
        button.setOnClickListener(v -> run.accept(button));
        addToBar(button);
        return button;
    }

    /** Back or a tap outside closes it as if this ran. */
    Sheet onCancel(Runnable run) {
        dialog.setOnCancelListener(d -> {
            if (run != null) run.run();
        });
        return this;
    }

    /**
     * B4S, 2026-12-08 (GamepadButtons, after the sibling port's Sheet.onGamepad): a gamepad's keys go to `keys` before the
     * sheet's buttons see them, its motion events (triggers that only report an axis, a D-pad that reports a hat) to
     * `motion` (true: taken).
     */
    Sheet onGamepad(android.content.DialogInterface.OnKeyListener keys, java.util.function.Predicate<android.view.MotionEvent> motion) {
        dialog.setOnKeyListener(keys);
        final Window window = dialog.getWindow();
        if (window != null && motion != null) {
            // A motion event only reaches a focused view, so it is taken at the window instead.
            final Window.Callback inner = window.getCallback();
            window.setCallback((Window.Callback) java.lang.reflect.Proxy.newProxyInstance(
                    Window.Callback.class.getClassLoader(), new Class<?>[] {Window.Callback.class},
                    (proxy, method, args) -> {
                        if (method.getName().equals("dispatchGenericMotionEvent")
                                && motion.test((android.view.MotionEvent) args[0])) {
                            return true;
                        }
                        try {
                            return method.invoke(inner, args);
                        } catch (java.lang.reflect.InvocationTargetException e) {
                            throw e.getCause();
                        }
                    }));
        }
        return this;
    }

    Sheet onDismiss(Runnable run) {
        dialog.setOnDismissListener(d -> {
            if (run != null) run.run();
        });
        return this;
    }

    /**
     * B4S, 2026-12-07: a sheet over the game (the in-game menu's PauseMenu, Back in the game): the status and navigation
     * bars stay hidden, and a gamepad's A presses the button with the focus (the D-pad moves it), B cancels.
     */
    Sheet inGame() {
        final Window w = dialog.getWindow();
        dialog.setOnShowListener(d -> Ui.hideBars(w));
        dialog.setOnKeyListener((d, rawCode, e) -> {
            final int code = GamepadButtons.standardKey(rawCode); // B4S, 2026-12-10 (agent GAMEPAD): numbered keys too
            if (code == android.view.KeyEvent.KEYCODE_BUTTON_B) {
                if (e.getAction() == android.view.KeyEvent.ACTION_UP) dialog.cancel();
                return true;
            }
            if (code == android.view.KeyEvent.KEYCODE_BUTTON_A) {
                final View focused = w != null ? w.getCurrentFocus() : null;
                if (e.getAction() == android.view.KeyEvent.ACTION_UP && focused != null) focused.performClick();
                return focused != null;
            }
            return false;
        });
        return this;
    }

    void show() {
        if (activity.isFinishing()) return;
        dialog.show();
        // B4S, 2026-12-10 (dev14): a gamepad starts on the chosen option (docs/research/launcher-ux-2026-12-10.md §5).
        if (selectedOption != null) selectedOption.post(selectedOption::requestFocus);
    }

    void dismiss() {
        try {
            dialog.dismiss();
        } catch (RuntimeException ignored) {
            // the screen went away meanwhile
        }
    }

    private void addToBar(View button) {
        if (bar == null) {
            actions.addView(Ui.line(activity));
            bar = new LinearLayout(activity);
            bar.setGravity(Gravity.END);
            actions.addView(bar, Ui.matchWidth(0));
        }
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, dp(40));
        p.leftMargin = dp(6);
        bar.addView(button, 0, p);
    }

    private TextView button(String label, boolean primary, boolean danger) {
        final TextView b = Ui.text(activity, label, 13.5f, danger ? Ui.DANGER_TEXT : primary ? Ui.ON_ACCENT : Ui.TEXT);
        b.setTypeface(Ui.BOLD);
        b.setGravity(Gravity.CENTER);
        b.setSingleLine(true);
        b.setMinWidth(dp(80));
        b.setPadding(dp(14), 0, dp(14), 0);
        // B4S, 2026-12-07: a ring while it has a gamepad's focus (inGame). B4S, 2026-12-10 (dev14): a cut-corner plate (Ui.plate).
        b.setBackground(Ui.plate(activity, primary ? Ui.PRIMARY : Ui.PLAIN, false));
        b.setClickable(true);
        b.setFocusable(true);
        return b;
    }

    private int dp(int v) {
        return Ui.dp(activity, v);
    }
}
