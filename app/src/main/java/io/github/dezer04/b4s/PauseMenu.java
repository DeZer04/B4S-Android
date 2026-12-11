package io.github.dezer04.b4s;

import android.app.Dialog;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.text.TextUtils;
import android.util.DisplayMetrics;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

/**
 * B4S, 2026-12-07: the in-game menu, an Android window over the dimmed game in place of the ImGui one drawn into the
 * frame (gpu/shim/bbport_overlay.cpp Menu, which stays the PC build's), laid out as the sibling port's (U3Wii-Android
 * GameActivity.PauseMenu, same author) in the launcher's look: a title bar, the sections down the left (icon and name;
 * the icons alone in portrait), the open section's settings as cards on the right, and the footer's actions with
 * Lanjutkan last. GameActivity opens it from "≡ MENU", L3+R3 or Insert; the game stands still while it is open
 * (nativeSetMenuPause). A tap beside the window, Back or a gamepad's B resumes; the D-pad moves the focus and A presses.
 * Only what acts while playing on a phone is here (the cheats, the performance overlay, a controller rescan, the touch
 * layout; B4S, 2026-12-09: the FPS lock, read by the renderer every frame): the launcher keeps the settings the game
 * reads at its start.
 * B4S, 2026-12-08: Kontrol also has the touch controls' opacity, size and buzz (live), and the Player 2 hint; Umum the
 * "Panduan game" page.
 */
final class PauseMenu {
    private static final int CHEATS = 0, PERFORMANCE = 1, CONTROLS = 2, GENERAL = 3;
    // B4S, 2026-12-10 (agent I18N): string resources (Lang), read when drawn.
    private static final int[] NAMES = {R.string.ingame_section_cheats, R.string.nav_section_performance,
            R.string.nav_section_controls, R.string.ingame_section_general};
    private static final int[] ICONS = {R.drawable.ic_cheats, R.drawable.ic_performance, R.drawable.ic_controls,
            R.drawable.ic_info};
    /** A line over each section's cards, as the launcher's Pengaturan (SettingsMenu.ABOUT). */
    private static final int[] ABOUT = {R.string.ingame_applies_now, R.string.ingame_applies_now,
            R.string.ingame_section_controls_about, R.string.ingame_section_general_about};
    /** The section open last: the menu opens there again (the process lives as long as the game). */
    private static int lastSection = CHEATS;

    /** A switch's change: sets `on` and returns what is in force now (read back from the game). */
    private interface Change {
        boolean set(boolean on);
    }

    private final GameActivity a;
    private final Dialog dialog;
    private final LinearLayout tabs;
    private final LinearLayout rows;
    private final ScrollView rowsScroll;
    private final TextView about;
    /** Portrait: the window is narrow, so the section list shows its icons only (the game turns to landscape). */
    private final boolean iconTabs;
    private int section = -1;
    /** A gamepad's L3 and R3 held over the menu: both at once close it, as they opened it. */
    private boolean thumbL, thumbR;
    /** B4S, 2026-12-11 (TesterMark): when the menu opened, so the game stood still (a mark names this moment). */
    private final long openedAt = System.currentTimeMillis();

    PauseMenu(GameActivity activity) {
        a = activity;
        iconTabs = a.getResources().getConfiguration().orientation == Configuration.ORIENTATION_PORTRAIT;
        final LinearLayout window = new LinearLayout(a);
        window.setOrientation(LinearLayout.VERTICAL);
        window.setBackground(Ui.box(a, Ui.WINDOW, Ui.BORDER, Ui.RADIUS_WINDOW));
        window.setClipToOutline(true);
        window.setElevation(dp(12));
        window.addView(Ui.titleBar(a, Lang.t(R.string.ingame_title), Lang.t(R.string.app_name)), Ui.matchWidth(0));

        // The sections down the left (icon and name), their settings as cards on the right.
        final LinearLayout body = new LinearLayout(a);
        body.setPadding(dp(12), 0, dp(12), 0);
        window.addView(body, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        tabs = new LinearLayout(a);
        tabs.setOrientation(LinearLayout.VERTICAL);
        final ScrollView navScroll = new ScrollView(a);
        navScroll.setVerticalScrollBarEnabled(false);
        navScroll.setVerticalFadingEdgeEnabled(true); // a list still too long fades out at its edge
        navScroll.setFadingEdgeLength(dp(20));
        navScroll.addView(tabs);
        body.addView(navScroll, new LinearLayout.LayoutParams(iconTabs ? dp(50) : dp(176), ViewGroup.LayoutParams.MATCH_PARENT));

        rows = new LinearLayout(a);
        rows.setOrientation(LinearLayout.VERTICAL);
        about = Ui.text(a, "", 12.5f, Ui.MUTED);
        about.setPadding(dp(4), 0, dp(4), dp(8));
        final LinearLayout column = new LinearLayout(a);
        column.setOrientation(LinearLayout.VERTICAL);
        column.addView(about, Ui.matchWidth(0));
        column.addView(rows, Ui.matchWidth(0));
        rowsScroll = new ScrollView(a);
        rowsScroll.setScrollBarStyle(View.SCROLLBARS_OUTSIDE_OVERLAY);
        rowsScroll.setPadding(0, 0, dp(6), 0);
        rowsScroll.setClipToPadding(false);
        rowsScroll.addView(column);
        final LinearLayout.LayoutParams rowsParams = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f);
        rowsParams.leftMargin = dp(12);
        body.addView(rowsScroll, rowsParams);

        // The footer: a line on the left, then the actions with Lanjutkan last (the bright one).
        final LinearLayout footer = new LinearLayout(a);
        footer.setGravity(Gravity.CENTER_VERTICAL);
        footer.setPadding(dp(18), dp(10), dp(14), dp(12));
        final TextView note = Ui.text(a, Lang.t(R.string.ingame_paused_note), 11, Ui.MUTED);
        note.setMaxLines(2);
        note.setEllipsize(TextUtils.TruncateAt.END);
        footer.addView(note, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        footer.addView(action(Lang.t(R.string.ingame_quit), false, v -> a.confirmLeave(true)), actionParams());
        footer.addView(action(Lang.t(R.string.ingame_resume), true, v -> close()), actionParams());
        window.addView(Ui.line(a));
        window.addView(footer, Ui.matchWidth(0));

        // The game shows dimmed around the window, which takes most of the screen.
        final FrameLayout backdrop = new FrameLayout(a);
        backdrop.setBackgroundColor(Color.argb(166, 0, 0, 0));
        final DisplayMetrics screen = a.getResources().getDisplayMetrics();
        final int width = Math.min(dp(920), Math.round(screen.widthPixels * 0.9f));
        final int height = Math.round(screen.heightPixels * 0.92f);
        backdrop.addView(window, new FrameLayout.LayoutParams(width, height, Gravity.CENTER));
        backdrop.setOnClickListener(v -> close()); // a tap beside the window resumes
        backdrop.setFocusable(false); // clickable, but not a stop for the D-pad
        window.setClickable(true);
        window.setFocusable(false);

        dialog = new Dialog(a, android.R.style.Theme_DeviceDefault_NoActionBar_Fullscreen) {
            @Override
            public boolean dispatchKeyEvent(KeyEvent e) {
                a.keyToGame(e);
                return gamepadKey(e) || super.dispatchKeyEvent(e);
            }

            @Override
            public boolean dispatchGenericMotionEvent(MotionEvent e) {
                a.motionToGame(e);
                return super.dispatchGenericMotionEvent(e); // unhandled, Android turns the sticks into D-pad moves
            }
        };
        dialog.setContentView(backdrop);
        final Window w = dialog.getWindow();
        if (w != null) {
            w.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
            w.setLayout(WindowManager.LayoutParams.MATCH_PARENT, WindowManager.LayoutParams.MATCH_PARENT);
            final WindowManager.LayoutParams lp = w.getAttributes();
            lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES; // as the game
            w.setAttributes(lp);
        }
        dialog.setOnShowListener(d -> Ui.hideBars(w));
        dialog.setOnCancelListener(d -> a.menuClosed()); // Back
        select(lastSection);
    }

    /** `fromKeys`: opened with a gamepad or a keyboard: the focus starts on the open section, ready for the D-pad. */
    void show(boolean fromKeys) {
        dialog.show();
        if (fromKeys) tabs.post(this::focusOpenSection);
    }

    boolean isShowing() {
        return dialog.isShowing();
    }

    /** Lanjutkan, a tap beside the window, B: the menu goes and the game carries on. */
    void close() {
        if (!dialog.isShowing()) return;
        dialog.dismiss();
        a.menuClosed();
    }

    /** The window goes and the game stays held (Keluar game, the layout editor). */
    void hide() {
        try {
            dialog.dismiss();
        } catch (RuntimeException ignored) {
            // the screen went away meanwhile
        }
    }

    private void focusOpenSection() {
        final View open = tabs.getChildAt(section);
        if (open != null && dialog.isShowing()) open.requestFocusFromTouch();
    }

    /**
     * A gamepad over the menu (what Android's fallbacks would do, said here: some pads have no fallback keys): B and the
     * keyboard's Insert or Esc resume, A presses what has the focus (the first press out of touch mode shows the focus),
     * L3+R3 close it again. The D-pad and the sticks move the focus through Android's own navigation.
     */
    private boolean gamepadKey(KeyEvent e) {
        final boolean up = e.getAction() == KeyEvent.ACTION_UP;
        final int code = GamepadButtons.standardKey(e.getKeyCode()); // B4S, 2026-12-10 (agent GAMEPAD): numbered keys too
        switch (code) {
            case KeyEvent.KEYCODE_BUTTON_B:
            case KeyEvent.KEYCODE_INSERT:
            case KeyEvent.KEYCODE_ESCAPE:
                if (up) close();
                return true;
            case KeyEvent.KEYCODE_BUTTON_A: {
                final View focused = dialog.getCurrentFocus();
                if (up && focused != null) focused.post(focused::performClick); // after this key's dispatch (a section redraws its list)
                else if (up) focusOpenSection();
                return true;
            }
            case KeyEvent.KEYCODE_BUTTON_THUMBL:
            case KeyEvent.KEYCODE_BUTTON_THUMBR:
                if (code == KeyEvent.KEYCODE_BUTTON_THUMBL) thumbL = !up;
                else thumbR = !up;
                if (!up && thumbL && thumbR) close();
                return true;
            default:
                return false;
        }
    }

    // --- the sections ---------------------------------------------------------------------------------------------

    /** Opens section `which`: its cards drawn, the list marked; a focus on the list stays on the open section. */
    private void select(int which) {
        final boolean listFocused = tabs.hasFocus();
        section = which;
        lastSection = which;
        about.setText(Lang.t(ABOUT[which]));
        rows.removeAllViews();
        switch (which) {
            case PERFORMANCE:
                performanceRows();
                break;
            case CONTROLS:
                controlRows();
                break;
            case GENERAL:
                generalRows();
                break;
            default:
                cheatRows();
        }
        rowsScroll.scrollTo(0, 0);
        drawTabs();
        if (listFocused) tabs.getChildAt(which).requestFocus();
    }

    /**
     * The three cheats of patches-cheats.bin, switched at once in the caves' flag bytes (b4s/loader.c; the launcher lays the
     * file over every preset since dev42). Not saved: the launcher's "Cheat saat game dimulai" decides at the next start.
     * B4S, 2026-12-09: BASARA and Sengoku Drive pick a mode, Mati / Unlimited / Trigger (AppFiles.CHEAT_MODES), when the
     * file has the Trigger mode; 1 Hit Kill stays a switch.
     * B4S, 2026-12-11: Kebal, a switch, when the session has it (GameActivity.CHEATS_INVINCIBLE: the file and libmain).
     */
    private void cheatRows() {
        final int flags = a.cheats();
        if (flags < 0) {
            notice(Lang.t(R.string.ingame_cheats_missing));
            return;
        }
        warning(Lang.t(R.string.ingame_cheats_warning_title), Lang.t(R.string.ingame_cheats_warning_about));
        final boolean modes = (flags & GameActivity.CHEATS_TRIGGER) != 0;
        for (int k = 0; k < AppFiles.CHEAT_NAMES.length; k++) {
            final int which = k;
            if (k == AppFiles.CHEAT_INVINCIBLE && (flags & GameActivity.CHEATS_INVINCIBLE) == 0) continue;
            if (modes && AppFiles.CHEAT_HAS_MODES[k]) {
                choiceRow(Lang.t(AppFiles.CHEAT_NAMES[k]), Lang.t(AppFiles.CHEAT_ABOUT[k]), Lang.texts(AppFiles.CHEAT_MODES),
                        GameActivity.cheatMode(flags, k), mode -> {
                            a.setCheat(which, mode);
                            return GameActivity.cheatMode(a.cheats(), which);
                        });
                continue;
            }
            toggleRow(Lang.t(AppFiles.CHEAT_NAMES[k]), Lang.t(AppFiles.CHEAT_ABOUT[k]), GameActivity.cheatMode(flags, k) != 0, on -> {
                a.setCheat(which, on ? AppFiles.CHEAT_UNLIMITED : AppFiles.CHEAT_OFF);
                return GameActivity.cheatMode(a.cheats(), which) != 0;
            });
        }
    }

    /**
     * B4S, 2026-12-09: a card with a few choices (the cheats' Mati / Unlimited / Trigger): its name and what it does, then
     * one pill per choice, the one in force in the accent. A tap sets it through `pick` (which returns what is in force
     * now) and redraws the pills in place; a gamepad's D-pad moves along them and keeps its place.
     */
    private void choiceRow(String title, String about, String[] labels, int active,
                           java.util.function.IntUnaryOperator pick) {
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(14), dp(11), dp(14), dp(11));
        box.setBackground(Ui.box(a, Ui.CARD, 0, Ui.RADIUS_CARD));
        final LinearLayout head = new LinearLayout(a);
        words(head, title, null, about, 0);
        box.addView(head, Ui.matchWidth(0));
        final LinearLayout pills = new LinearLayout(a);
        box.addView(pills, Ui.matchWidth(dp(10)));
        drawChoices(pills, labels, active, pick);
        rows.addView(box, cardParams());
    }

    private void drawChoices(LinearLayout pills, String[] labels, int active, java.util.function.IntUnaryOperator pick) {
        final View focused = pills.findFocus();
        final int focus = focused == null ? -1 : pills.indexOfChild(focused);
        pills.removeAllViews();
        for (int i = 0; i < labels.length; i++) {
            final int choice = i;
            final TextView pill = Ui.chip(a, labels[i], i == active, v -> {
                if (choice != active) drawChoices(pills, labels, pick.applyAsInt(choice), pick);
            });
            pill.setFocusable(true);
            pill.setContentDescription(i == active ? Lang.t(R.string.ingame_active_desc, labels[i]) : labels[i]);
            final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, dp(36), 1f);
            if (i > 0) p.leftMargin = dp(8);
            pills.addView(pill, p);
        }
        if (focus >= 0 && focus < pills.getChildCount()) pills.getChildAt(focus).requestFocus();
    }

    /** The performance overlay (b4s/perf_android.c b4s_hud_set): the bar shows from its next second on. */
    private void performanceRows() {
        fpsLockRow();
        toggleRow(Lang.t(R.string.ingame_hud_title), Lang.t(R.string.ingame_hud_about), a.hudOn(), on -> {
            a.setHud(on);
            return a.hudOn();
        });
    }

    /**
     * B4S, 2026-12-09 (custom FPS lock, FpsLock, docs/research/fps-lock-2026-12-09.md): "Batas FPS" while playing, the
     * launcher's presets as pills and any whole number from 15 to 60 on a slider. The renderer reads the cap every frame,
     * so a new lock acts at once (GameActivity.setFrameCap -> b4s/app_android.c nativeSetFrameCap): the panel is asked for
     * a mode it divides as at the start, the thermal governor takes it as its top, and it is saved for the next start.
     * Not with the game's own 30 fps mode (the lock stays 30 there, AppFiles.frameCap).
     */
    private void fpsLockRow() {
        if (a.startedInFps30()) {
            notice(Lang.t(R.string.ingame_fps_fps30_on));
            return;
        }
        if (a.frameCapNow() < 0) {
            notice(Lang.t(R.string.ingame_fps_unsupported));
            return;
        }
        final float[] rates = AppFiles.panelRates(a);
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(14), dp(11), dp(14), dp(8));
        box.setBackground(Ui.box(a, Ui.CARD, 0, Ui.RADIUS_CARD));
        final LinearLayout head = new LinearLayout(a);
        head.setGravity(Gravity.CENTER_VERTICAL);
        final TextView t = Ui.text(a, Lang.t(R.string.ingame_fps_title), 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        head.addView(t, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final TextView value = Ui.text(a, "", 12.5f, Ui.ACCENT_PRESSED);
        value.setTypeface(Typeface.DEFAULT_BOLD);
        head.addView(value);
        box.addView(head);
        final TextView line = Ui.text(a, "", 12, Ui.SECONDARY);
        box.addView(line, Ui.matchWidth(dp(2)));
        // B4S, 2026-12-10 (agent FPSRATA, docs/research/fps-rata-2026-12-10.md): "Otomatis 30 / 60" above the fixed locks.
        final LinearLayout autoPills = new LinearLayout(a);
        box.addView(autoPills, Ui.matchWidth(dp(10)));
        final LinearLayout pills = new LinearLayout(a);
        box.addView(pills, Ui.matchWidth(dp(8)));
        final int[] shown = {a.lockInForce()};
        final int[] auto = {a.autoCeiling()};
        final android.widget.SeekBar[] bar = {null};
        final Runnable[] draw = {null};
        final java.util.function.IntConsumer apply = fps -> {
            if (!a.setFrameCap(fps)) {
                Toast.makeText(a, Lang.t(R.string.ingame_fps_saved_later), Toast.LENGTH_SHORT).show();
            }
            shown[0] = FpsLock.clamp(fps);
            auto[0] = 0;
            draw[0].run();
        };
        final java.util.function.IntConsumer applyAuto = ceiling -> {
            if (!a.setFpsAuto(ceiling)) {
                Toast.makeText(a, Lang.t(R.string.ingame_fps_saved_later), Toast.LENGTH_SHORT).show();
            }
            shown[0] = ceiling;
            auto[0] = ceiling;
            draw[0].run();
        };
        draw[0] = () -> {
            final int lock = shown[0];
            final int now = a.frameCapNow();
            String text;
            if (auto[0] > 0) {
                value.setText(FpsLock.autoLabel(auto[0]));
                final String steps = FpsLock.autoSteps(rates, auto[0]);
                text = steps.isEmpty() ? FpsLock.autoLine(rates, auto[0]) : Lang.t(R.string.ingame_fps_auto_line, steps);
                if (now > 0) text += "\n" + Lang.t(R.string.ingame_fps_auto_now, now);
            } else {
                value.setText(lock + " FPS");
                text = FpsLock.lockLine(rates, lock);
                if (now > 0 && now < lock) {
                    text += "\n" + Lang.t(R.string.ingame_fps_lowered, now, a.capLoweredBy());
                }
            }
            line.setText(text + "\n" + Lang.t(R.string.ingame_fps_applies));
            final View autoFocused = autoPills.findFocus();
            final int autoFocus = autoFocused == null ? -1 : autoPills.indexOfChild(autoFocused);
            autoPills.removeAllViews();
            for (int i = 0; i < FpsLock.AUTO_CEILINGS.length; i++) {
                final int ceiling = FpsLock.AUTO_CEILINGS[i];
                final String label = Lang.t(R.string.ingame_fps_auto_chip, ceiling);
                final TextView pill = Ui.chip(a, label, auto[0] == ceiling, v -> {
                    if (auto[0] != ceiling) applyAuto.accept(ceiling);
                });
                pill.setFocusable(true);
                pill.setContentDescription(auto[0] == ceiling ? Lang.t(R.string.ingame_active_desc, label) : label);
                final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, dp(36), 1f);
                if (i > 0) p.leftMargin = dp(6);
                autoPills.addView(pill, p);
            }
            if (autoFocus >= 0 && autoFocus < autoPills.getChildCount()) autoPills.getChildAt(autoFocus).requestFocus();
            final View focused = pills.findFocus();
            final int focus = focused == null ? -1 : pills.indexOfChild(focused);
            pills.removeAllViews();
            for (int i = 0; i < FpsLock.PRESETS.length; i++) {
                final int fps = FpsLock.PRESETS[i];
                final TextView pill = Ui.chip(a, String.valueOf(fps), auto[0] == 0 && fps == lock, v -> {
                    if (fps != shown[0] || auto[0] > 0) apply.accept(fps);
                });
                pill.setFocusable(true);
                pill.setPadding(dp(4), dp(6), dp(4), dp(6));
                pill.setContentDescription(auto[0] == 0 && fps == lock ? Lang.t(R.string.ingame_active_desc, fps + " FPS") : fps + " FPS");
                final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, dp(36), 1f);
                if (i > 0) p.leftMargin = dp(6);
                pills.addView(pill, p);
            }
            if (focus >= 0 && focus < pills.getChildCount()) pills.getChildAt(focus).requestFocus();
            if (bar[0] != null) bar[0].setProgress(Math.max(0, Math.min(bar[0].getMax(), lock - FpsLock.MIN)));
        };
        final LinearLayout slider = Ui.slider(a, FpsLock.MIN, FpsLock.MAX, 1, shown[0], now -> {
            value.setText(now + " FPS");
            line.setText(FpsLock.lockLine(rates, now));
        }, done -> {
            if (done != shown[0] || auto[0] > 0) apply.accept(done);
            else draw[0].run();
        });
        for (int i = 0; i < slider.getChildCount(); i++) {
            if (slider.getChildAt(i) instanceof android.widget.SeekBar) bar[0] = (android.widget.SeekBar) slider.getChildAt(i);
        }
        box.addView(Ui.text(a, Lang.t(R.string.ingame_fps_custom, FpsLock.MIN, FpsLock.MAX), 12, Ui.MUTED), Ui.matchWidth(dp(10)));
        box.addView(slider, Ui.matchWidth(dp(2)));
        draw[0].run();
        rows.addView(box, cardParams());
    }

    private void controlRows() {
        actionRow(Lang.t(R.string.ingame_rescan_title), Lang.t(R.string.ingame_rescan_about), () -> {
            a.rescanPads();
            Toast.makeText(a, Lang.t(R.string.ingame_rescan_done), Toast.LENGTH_SHORT).show();
        });
        // B4S, 2026-12-08 (quick win 3): how a second player joins (the gamepad's buttons are set in the launcher).
        words(card(false), Lang.t(R.string.ingame_player2_title), null, Lang.t(R.string.ingame_player2_about), 0);
        twoPlayerRows();
        final TouchLayout layout = a.touchLayout();
        if (layout == null) {
            notice(Lang.t(R.string.ingame_touch_off));
            return;
        }
        final int changed = layout.changed();
        actionRow(Lang.t(R.string.ingame_layout_title), Lang.t(R.string.ingame_layout_about) + " "
                + (changed > 0 ? Lang.t(R.string.ingame_layout_changed, changed) : Lang.t(R.string.ingame_layout_default)), () -> {
            hide();
            a.editTouchLayout();
        });
        // B4S, 2026-12-08 (quick win 1): every control's look, at once on the controls behind the menu and saved for the
        // next start (the launcher's Pengaturan › Kontrol has the same).
        sliderRow(Lang.t(R.string.touch_opacity_title), Lang.t(R.string.ingame_opacity_about), 0, 100,
                TouchLayout.opacity(a), v -> a.setTouchOpacity(v, false), v -> a.setTouchOpacity(v, true));
        sliderRow(Lang.t(R.string.touch_scale_title), Lang.t(R.string.ingame_scale_about),
                TouchLayout.SCALE_MIN, TouchLayout.SCALE_MAX, TouchLayout.scale(a), v -> a.setTouchScale(v, false),
                v -> a.setTouchScale(v, true));
        toggleRow(Lang.t(R.string.touch_vibrate_title), Lang.t(R.string.ingame_vibrate_about), TouchLayout.haptics(a), on -> {
            a.setTouchHaptics(on);
            return on;
        });
        toggleRow(Lang.t(R.string.touch_camera_title), Lang.t(R.string.ingame_camera_about), TouchLayout.cameraSwipe(a), on -> {
            a.setTouchCamera(on);
            return on;
        });
        // B4S, 2026-12-11 (docs/research/next-features-2026-12-11.md, feature 1): "Stik kiri mengambang", at once.
        toggleRow(Lang.t(R.string.set_ctrl_float_title), Lang.t(R.string.set_ctrl_float_about), TouchLayout.floatStick(a), on -> {
            a.setTouchFloat(on);
            return on;
        });
    }

    /**
     * B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" and the player the on-screen controls play, at once in this game
     * (GameActivity.setTwoPlayer: the runtime's routing from its next pad read) and saved for the next start. A libmain
     * without the switch only saves it, and says so. The layout rows below appear when the menu opens again.
     */
    private void twoPlayerRows() {
        final int inForce = a.touchPort();
        final boolean[] on = {inForce > 0};
        final int[] player = {inForce > 0 ? inForce : AppFiles.twoPlayerTouch(a)};
        toggleRow(Lang.t(R.string.set_ctrl_two_player_title), Lang.t(R.string.ingame_two_player_about), on[0], want -> {
            if (!a.setTwoPlayer(want, player[0])) Toast.makeText(a, Lang.t(R.string.ingame_two_player_saved), Toast.LENGTH_LONG).show();
            on[0] = want;
            return want;
        });
        choiceRow(Lang.t(R.string.set_ctrl_two_player_touch_title), Lang.t(R.string.ingame_two_player_touch_about),
                new String[] {Lang.t(R.string.two_player_p1), Lang.t(R.string.two_player_p2)}, player[0] - 1, pick -> {
                    player[0] = pick + 1;
                    if (!a.setTwoPlayer(on[0], player[0])) {
                        Toast.makeText(a, Lang.t(R.string.ingame_two_player_saved), Toast.LENGTH_LONG).show();
                    }
                    return pick;
                });
    }

    /**
     * B4S, 2026-12-08: a card with a percent slider (Ui.slider): its name, the value in the accent, what it does. `live`
     * while it moves, `done` where it stops (saved); a gamepad's D-pad moves it once it has the focus.
     */
    private void sliderRow(String title, String about, int min, int max, int value, java.util.function.IntConsumer live,
                           java.util.function.IntConsumer done) {
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(14), dp(11), dp(14), dp(6));
        box.setBackground(Ui.box(a, Ui.CARD, 0, Ui.RADIUS_CARD));
        final LinearLayout head = new LinearLayout(a);
        head.setGravity(Gravity.CENTER_VERTICAL);
        final TextView t = Ui.text(a, title, 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        head.addView(t, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final TextView v = Ui.text(a, value + " %", 12.5f, Ui.ACCENT_PRESSED);
        v.setTypeface(Typeface.DEFAULT_BOLD);
        head.addView(v);
        box.addView(head);
        box.addView(Ui.text(a, about, 12, Ui.SECONDARY), Ui.matchWidth(dp(2)));
        box.addView(Ui.slider(a, min, max, TouchLayout.PERCENT_STEP, value, now -> {
            v.setText(now + " %");
            live.accept(now);
        }, done), Ui.matchWidth(dp(4)));
        rows.addView(box, cardParams());
    }

    /** What this game runs with, read only (the launcher's choices at its start); "HUD minimal" first, switched at once. */
    private void generalRows() {
        if (TesterMark.enabled(a)) markRow(); // B4S, 2026-12-11: first, the one thing a tester opens the menu for
        liteHudRow();
        infoRow(Lang.t(R.string.ingame_version_title), BuildConfig.VERSION_NAME);
        final String preset = AppFiles.presetName(AppFiles.preset(a));
        infoRow(Lang.t(R.string.ingame_preset_title), AppFiles.shadows(a) ? preset : Lang.t(R.string.ingame_preset_no_shadows, preset));
        // B4S, 2026-12-09 (custom FPS lock): the lock in force (changed in Performa), and the governor's step under it.
        final int capNow = a.frameCapNow();
        final String lock = a.startedInFps30() ? Lang.t(R.string.ingame_fps_value_fps30) : a.lockInForce() + " FPS";
        if (a.autoCeiling() > 0 && !a.startedInFps30()) { // B4S, 2026-12-10 (agent FPSRATA): Otomatis and its rate now
            infoRow(Lang.t(R.string.ingame_fps_title), Lang.t(R.string.ingame_fps_value_auto, a.autoCeiling(),
                    capNow > 0 ? capNow : a.autoCeiling()));
        } else {
            infoRow(Lang.t(R.string.ingame_fps_title), capNow > 0 && capNow < a.lockInForce()
                    ? Lang.t(R.string.ingame_fps_value_lowered, lock, capNow, a.capLoweredBy()) : lock);
        }
        infoRow(Lang.t(R.string.nav_section_driver), a.driverName());
        // B4S, 2026-12-08 (quick win 4): the guide to the Japanese menus, over this menu (TextPage).
        actionRow(Lang.t(R.string.text_guide_title), Lang.t(R.string.ingame_guide_about),
                () -> TextPage.showGuide(a, true));
    }

    /**
     * B4S, 2026-12-11 (TesterMark, docs/research/next-features-2026-12-11.md, feature 2): "Tandai momen ini": one pill per
     * kind of problem; a tap writes a numbered mark for the moment the menu opened into game.log and says so. The pills are
     * never "on": each tap is one more mark.
     */
    private void markRow() {
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(14), dp(11), dp(14), dp(11));
        box.setBackground(Ui.box(a, Ui.CARD, 0, Ui.RADIUS_CARD));
        final LinearLayout head = new LinearLayout(a);
        head.setGravity(Gravity.CENTER_VERTICAL);
        final TextView t = Ui.text(a, Lang.t(R.string.ingame_mark_title), 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        head.addView(t, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final TextView value = Ui.text(a, "", 12.5f, Ui.ACCENT_PRESSED);
        value.setTypeface(Typeface.DEFAULT_BOLD);
        head.addView(value);
        box.addView(head);
        box.addView(Ui.text(a, Lang.t(R.string.ingame_mark_about), 12, Ui.SECONDARY), Ui.matchWidth(dp(2)));
        final Runnable count = () -> value.setText(TesterMark.count() > 0
                ? Lang.t(R.string.ingame_mark_count, TesterMark.count()) : Lang.t(R.string.ingame_mark_none));
        count.run();
        final LinearLayout pills = new LinearLayout(a);
        for (int i = 0; i < TesterMark.KINDS.length; i++) {
            final int kind = i;
            final String label = Lang.t(TesterMark.KINDS[i]);
            final TextView pill = Ui.chip(a, label, false, v -> {
                final int n = TesterMark.write(kind, openedAt);
                count.run();
                Toast.makeText(a, Lang.t(R.string.ingame_mark_done, n, label), Toast.LENGTH_SHORT).show();
            });
            pill.setFocusable(true);
            pill.setSingleLine(true);
            pill.setEllipsize(TextUtils.TruncateAt.END);
            pill.setPadding(dp(4), dp(6), dp(4), dp(6));
            pill.setContentDescription(Lang.t(R.string.ingame_mark_desc, label));
            final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, dp(36), 1f);
            if (i > 0) p.leftMargin = dp(6);
            pills.addView(pill, p);
        }
        box.addView(pills, Ui.matchWidth(dp(10)));
        rows.addView(box, cardParams());
    }

    /**
     * B4S, 2026-12-09: "HUD minimal" (AppFiles.LITE_HUD_PATCH), switched at once in its flag byte (b4s/loader.c; the launcher
     * lays the file over every preset). Not saved: the launcher's Pengaturan › Grafis › HUD minimal decides at the next start.
     */
    private void liteHudRow() {
        final int bits = a.liteHud();
        if (bits < 0) {
            notice(Lang.t(R.string.ingame_lite_hud_missing));
            return;
        }
        toggleRow(Lang.t(R.string.ingame_lite_hud_title), Lang.t(AppFiles.LITE_HUD_ABOUT) + " " + Lang.t(R.string.ingame_lite_hud_applies),
                bits != 0, on -> {
            a.setLiteHud(on);
            return a.liteHud() > 0;
        });
    }

    // --- the pieces (Pengaturan's cards: SettingsPage.cardRow, toggle, row, button) ----------------------------------

    /** The section list: icon and name, the open one lit in the accent. */
    private void drawTabs() {
        tabs.removeAllViews();
        for (int i = 0; i < NAMES.length; i++) {
            final int id = i;
            final boolean open = i == section;
            final LinearLayout item = new LinearLayout(a);
            item.setGravity(iconTabs ? Gravity.CENTER : Gravity.CENTER_VERTICAL);
            if (!iconTabs) item.setPadding(dp(12), 0, dp(10), 0);
            item.setBackground(Ui.focusBox(a, open ? Ui.ACCENT_SUBTLE : 0x00000000, 0, Ui.RADIUS_CONTROL));
            final int tint = open ? Ui.ACCENT_PRESSED : i == CHEATS ? Ui.DANGER_TEXT : Ui.SECONDARY;
            item.addView(Ui.icon(a, ICONS[i], tint, 18));
            if (!iconTabs) {
                final TextView name = Ui.text(a, Lang.t(NAMES[i]), 13.5f, open ? Ui.TEXT : Ui.SECONDARY);
                name.setTypeface(open ? Typeface.DEFAULT_BOLD : Ui.MEDIUM);
                name.setSingleLine(true);
                name.setEllipsize(TextUtils.TruncateAt.END);
                final LinearLayout.LayoutParams np = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
                np.leftMargin = dp(10);
                item.addView(name, np);
            }
            item.setContentDescription(Lang.t(NAMES[i]));
            item.setFocusable(true); // the open one too: the D-pad comes back to it
            if (!open) item.setOnClickListener(v -> select(id));
            final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(42));
            p.bottomMargin = dp(4);
            tabs.addView(item, p);
        }
    }

    /** A card: rounded, with a ripple and a focus ring when it does something, a gap under it. */
    private LinearLayout card(boolean active) {
        final LinearLayout row = new LinearLayout(a);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(14), dp(11), dp(14), dp(11));
        row.setMinimumHeight(dp(56));
        row.setBackground(active ? Ui.focusBox(a, Ui.CARD, 0, Ui.RADIUS_CARD) : Ui.box(a, Ui.CARD, 0, Ui.RADIUS_CARD));
        rows.addView(row, cardParams());
        return row;
    }

    private LinearLayout.LayoutParams cardParams() {
        final LinearLayout.LayoutParams p = Ui.matchWidth(0);
        p.bottomMargin = dp(8);
        return p;
    }

    /** The card's words: its name, a value in the accent under it (or null), what it does (or null). */
    private void words(LinearLayout row, String title, String value, String about, int gap) {
        final LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        final TextView t = Ui.text(a, title, 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        words.addView(t);
        if (value != null) {
            final TextView v = Ui.text(a, value, 12.5f, Ui.ACCENT_PRESSED);
            v.setTypeface(Typeface.DEFAULT_BOLD);
            words.addView(v, Ui.matchWidth(dp(1)));
        }
        if (about != null) words.addView(Ui.text(a, about, 12, Ui.SECONDARY), Ui.matchWidth(dp(2)));
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        p.rightMargin = gap;
        row.addView(words, p);
    }

    /** The whole card switches; the switch on the right shows what is in force (redrawn in place: the focus stays). */
    private void toggleRow(String title, String about, boolean on, Change change) {
        final LinearLayout row = card(true);
        words(row, title, null, about, dp(12));
        row.addView(Ui.toggle(a, on));
        final boolean[] now = {on};
        row.setOnClickListener(v -> {
            now[0] = change.set(!now[0]);
            row.removeViewAt(row.getChildCount() - 1);
            row.addView(Ui.toggle(a, now[0]));
        });
    }

    /** An action: its name, what it does under it, and "›". */
    private void actionRow(String title, String about, Runnable run) {
        final LinearLayout row = card(true);
        words(row, title, null, about, 0);
        final TextView chevron = Ui.text(a, "›", 20, Ui.MUTED);
        chevron.setPadding(dp(12), 0, 0, dp(2));
        row.addView(chevron);
        row.setOnClickListener(v -> run.run());
    }

    /** A value to read, not to change. */
    private void infoRow(String title, String value) {
        words(card(false), title, value, null, 0);
    }

    /** A warning: red text in a frame (Sheet.warning's). */
    private void warning(String title, String about) {
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(12), dp(10), dp(12), dp(10));
        box.setBackground(Ui.box(a, 0x1FFF6B6B, 0x66FF6B6B, Ui.RADIUS_CARD));
        box.addView(Ui.text(a, "! " + title, 13.5f, Ui.DANGER_TEXT));
        if (about != null) box.addView(Ui.text(a, about, 12, Ui.SECONDARY));
        rows.addView(box, cardParams());
    }

    /** Something missing in this session, in amber (SettingsPage.envNote's look). */
    private void notice(String text) {
        final TextView v = Ui.text(a, text, 12, Ui.PENDING);
        v.setBackground(Ui.box(a, Ui.PENDING_BG, 0, Ui.RADIUS_CONTROL));
        v.setPadding(dp(12), dp(8), dp(12), dp(8));
        rows.addView(v, cardParams());
    }

    /** A footer button: a pill, the primary one (Lanjutkan) filled in the accent. */
    private TextView action(String label, boolean primary, View.OnClickListener onClick) {
        final TextView button = Ui.chip(a, label, primary, onClick);
        button.setPadding(dp(16), 0, dp(16), 0);
        button.setMinWidth(dp(84));
        button.setContentDescription(label);
        return button;
    }

    private LinearLayout.LayoutParams actionParams() {
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(38));
        p.leftMargin = dp(8);
        return p;
    }

    private int dp(int v) {
        return Ui.dp(a, v);
    }
}
