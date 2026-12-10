package io.github.dezer04.b4s;

import android.content.Context;
import android.graphics.Typeface;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * B4S, 2026-12-10 (dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §3): the first-run flow, a full page in
 * place of the tabs while the game is not ready on a new install. Its first page is the language (owner: the switch must
 * be easy to find): Otomatis, Bahasa Indonesia or English (Lang), chosen before anything else is read.
 *
 * <p>Saved as "onboarded" (a new key, an int): absent/0 the flow not started, 1 the language page passed, 2 finished or
 * skipped. A launcher whose game is ready marks it finished (an update over an installed, working game never sees it).
 * The page's step survives recreate() (a language picked here makes the screen again in it): LauncherActivity keeps it in
 * its saved state.
 */
final class FirstRunWizard {
    static final String KEY = "onboarded";
    static final int NONE = 0, LANGUAGE_DONE = 1, DONE = 2;
    /** The pages. */
    static final int STEP_LANGUAGE = 0;

    private final LauncherActivity a;
    private int step;

    FirstRunWizard(LauncherActivity activity, int step) {
        a = activity;
        this.step = step;
    }

    static int progress(Context c) {
        return AppFiles.prefs(c).getInt(KEY, NONE);
    }

    static void mark(Context c, int value) {
        if (progress(c) < value) AppFiles.prefs(c).edit().putInt(KEY, value).apply();
    }

    /**
     * Whether the flow opens now: not passed yet and the game not ready. A ready game marks it finished, so it never comes
     * back once the game ran (forgetting the game later does not bring it back either).
     */
    static boolean wanted(LauncherActivity a) {
        final int done = progress(a);
        if (done >= DONE) return false;
        if (a.state() == LauncherActivity.State.READY) {
            mark(a, DONE);
            return false;
        }
        return done < LANGUAGE_DONE;
    }

    int step() {
        return step;
    }

    /** The page for the phone's shape (a column, at most 560 dp wide). */
    View view(boolean landscape) {
        final ScrollView scroll = new ScrollView(a);
        scroll.setFillViewport(true);
        scroll.setVerticalScrollBarEnabled(false);
        final LinearLayout outer = new LinearLayout(a);
        outer.setOrientation(LinearLayout.VERTICAL);
        outer.setGravity(Gravity.CENTER_HORIZONTAL);
        final LinearLayout column = new LinearLayout(a);
        column.setOrientation(LinearLayout.VERTICAL);
        final int w = Math.min(a.dp(560), a.getResources().getDisplayMetrics().widthPixels - a.dp(32));
        outer.addView(column, new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT));
        languagePage(column, landscape);
        scroll.addView(outer, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return scroll;
    }

    // --- the language page -------------------------------------------------------------------------------

    private void languagePage(LinearLayout column, boolean landscape) {
        final ImageView mark = new ImageView(a);
        mark.setImageResource(R.drawable.ic_globe);
        mark.setImageTintList(android.content.res.ColorStateList.valueOf(Ui.ACCENT_PRESSED));
        final LinearLayout.LayoutParams mp = new LinearLayout.LayoutParams(a.dp(44), a.dp(44));
        mp.topMargin = a.dp(landscape ? 4 : 28);
        mp.gravity = Gravity.CENTER_HORIZONTAL;
        column.addView(mark, mp);
        final TextView title = Ui.text(a, Lang.t(R.string.set_adv_language_title), 22, Ui.TEXT);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setGravity(Gravity.CENTER);
        column.addView(title, Ui.matchWidth(a.dp(12)));
        final TextView lead = Ui.text(a, Lang.t(R.string.wizard_lang_lead), 13.5f, Ui.SECONDARY);
        lead.setGravity(Gravity.CENTER);
        column.addView(lead, Ui.matchWidth(a.dp(8)));
        final String now = Lang.choice(a);
        for (int i = 0; i < Lang.CHOICES.length; i++) {
            final String pick = Lang.CHOICES[i];
            final boolean auto = Lang.AUTO.equals(pick);
            final String name = auto ? Lang.t(R.string.wizard_lang_auto) : Lang.t(Lang.CHOICE_NAMES[i]);
            final String about = auto ? Lang.t(R.string.wizard_lang_auto_now,
                    Lang.t(Lang.resolvesToEnglish(Lang.AUTO) ? R.string.lang_choice_en : R.string.lang_choice_id)) : null;
            final View row = option(name, about, pick.equals(now));
            row.setOnClickListener(v -> {
                if (!pick.equals(now)) a.setLanguage(pick); // the screen is made again in it, on this page
            });
            column.addView(row, Ui.matchWidth(a.dp(i == 0 ? 18 : 8)));
        }
        final LinearLayout next = Ui.button(a, Lang.t(R.string.wizard_next), Ui.PRIMARY, v -> languageDone());
        next.setMinimumHeight(a.dp(52));
        final LinearLayout.LayoutParams np = Ui.matchWidth(a.dp(22));
        np.bottomMargin = a.dp(16);
        column.addView(next, np);
        next.requestFocus();
    }

    /** One language: a radio mark, its name, a line under it (may be null); the chosen one marked. */
    private View option(String name, String about, boolean selected) {
        final LinearLayout row = new LinearLayout(a);
        row.setOrientation(LinearLayout.VERTICAL);
        row.setPadding(a.dp(16), a.dp(12), a.dp(16), a.dp(12));
        row.setMinimumHeight(a.dp(52));
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setBackground(Ui.focusBox(a, selected ? Ui.ACCENT_SUBTLE : Ui.CARD, 0, Ui.RADIUS_CARD));
        row.setFocusable(true);
        row.setClickable(true);
        final TextView t = Ui.text(a, (selected ? "●  " : "○  ") + name, 15, Ui.TEXT);
        t.setTypeface(selected ? Typeface.DEFAULT_BOLD : Ui.MEDIUM);
        row.addView(t);
        if (about != null) {
            final TextView line = Ui.text(a, about, 12.5f, Ui.SECONDARY);
            line.setPadding(a.dp(22), a.dp(2), 0, 0);
            row.addView(line);
        }
        return row;
    }

    /** Lanjut (or Back) on the language page: the choice in force stays; the flow goes on (or closes). */
    void languageDone() {
        mark(a, LANGUAGE_DONE);
        a.closeWizard();
    }

    /** Back: the page counts as passed with the language in force. */
    void back() {
        if (step == STEP_LANGUAGE) languageDone();
    }
}
