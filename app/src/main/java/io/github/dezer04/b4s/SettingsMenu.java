package io.github.dezer04.b4s;

import android.graphics.Typeface;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * Pengaturan, laid out like the sibling port's settings menu (U3Wii-Android SettingsMenu and its section list):
 * the sections with their icons (a 3x2 grid in portrait, a list down the left in landscape) and the open
 * section's rows. The rows are SettingsPage's (the same builders, keys and sheets as before; SettingsPage.show
 * draws one section), so a setting keeps working and keeps its saved value.
 */
final class SettingsMenu {
    static final int GRAPHICS = 0, PERFORMANCE = 1, CONTROLS = 2, DRIVER = 3, DATA = 4, ADVANCED = 5;
    // B4S, 2026-12-10 (agent I18N): string resources (Lang), read when drawn, so a language change shows at once.
    private static final int[] NAMES = {R.string.nav_section_graphics, R.string.nav_section_performance,
            R.string.nav_section_controls, R.string.nav_section_driver, R.string.nav_section_data, R.string.nav_section_advanced};
    private static final int[] ICONS = {R.drawable.ic_graphics, R.drawable.ic_performance, R.drawable.ic_controls,
            R.drawable.ic_gpu, R.drawable.ic_folder, R.drawable.ic_tool};
    /** A line over each section's rows: what is in it. */
    private static final int[] ABOUT = {R.string.nav_section_graphics_about, R.string.nav_section_performance_about,
            R.string.nav_section_controls_about, R.string.nav_section_driver_about, R.string.nav_section_data_about,
            R.string.nav_section_advanced_about};

    private final LauncherActivity a;
    private final SettingsPage page;
    private final LinearLayout nav;
    private final TextView about;
    private int section = GRAPHICS;
    private boolean landscape;
    private ScrollView rowsScroll;

    SettingsMenu(LauncherActivity activity, SettingsPage page) {
        a = activity;
        this.page = page;
        nav = new LinearLayout(a);
        nav.setOrientation(LinearLayout.VERTICAL);
        about = Ui.text(a, "", 12.5f, Ui.MUTED);
        about.setPadding(a.dp(4), 0, a.dp(4), a.dp(8));
    }

    static String name(int section) {
        return Lang.t(NAMES[section]);
    }

    /**
     * The menu for the phone's shape. Portrait: the section grid, then the open section's rows, one scrolling
     * column. Landscape: the section list on the left and the rows beside it, each scrolling on its own.
     */
    View view(boolean landscape) {
        this.landscape = landscape;
        HomePage.detach(nav);
        HomePage.detach(about);
        HomePage.detach(page.view());
        drawNav();
        final LinearLayout rows = new LinearLayout(a);
        rows.setOrientation(LinearLayout.VERTICAL);
        rows.addView(about, Ui.matchWidth(0));
        rows.addView(page.view(), Ui.matchWidth(0));
        if (!landscape) {
            final LinearLayout column = new LinearLayout(a);
            column.setOrientation(LinearLayout.VERTICAL);
            column.setGravity(Gravity.CENTER_HORIZONTAL);
            final int w = Math.min(a.dp(560), a.getResources().getDisplayMetrics().widthPixels - a.dp(32));
            column.addView(nav, new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT));
            final LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT);
            rp.topMargin = a.dp(14);
            column.addView(rows, rp);
            rowsScroll = scroll(column);
            select(section, false);
            return rowsScroll;
        }
        final LinearLayout row = new LinearLayout(a);
        row.addView(scroll(nav), new LinearLayout.LayoutParams(a.dp(176), ViewGroup.LayoutParams.MATCH_PARENT));
        rowsScroll = scroll(rows);
        rowsScroll.setScrollBarStyle(View.SCROLLBARS_OUTSIDE_OVERLAY);
        final LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f);
        rp.leftMargin = a.dp(14);
        row.addView(rowsScroll, rp);
        select(section, false);
        return row;
    }

    /** Opens `which` (a tap in the list, a status row on Beranda): marked, its rows drawn and scrolled into view. */
    void show(int which) {
        select(which, true);
    }

    private void select(int which, boolean scrollToRows) {
        section = which;
        about.setText(Lang.t(ABOUT[which]));
        page.show(which);
        drawNav();
        if (rowsScroll == null) return;
        // Portrait: down to the rows, under the grid (not when the tab just opened); landscape: the rows' own top.
        final ScrollView s = rowsScroll;
        s.post(() -> {
            final View rows = (View) about.getParent();
            s.scrollTo(0, !landscape && scrollToRows && rows != null ? Math.max(0, rows.getTop() - a.dp(8)) : 0);
        });
    }

    int section() {
        return section;
    }

    /** The open section's rows again (a setting changed somewhere). */
    void refresh() {
        page.refresh();
    }

    /** Portrait: three tiles a row (icon over name); landscape: one row each (icon and name), as the in-game menu. */
    private void drawNav() {
        nav.removeAllViews();
        LinearLayout line = null;
        for (int i = 0; i < NAMES.length; i++) {
            final int id = i;
            final boolean open = i == section;
            final LinearLayout item = new LinearLayout(a);
            item.setOrientation(landscape ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
            item.setGravity(landscape ? Gravity.CENTER_VERTICAL : Gravity.CENTER);
            item.setBackground(open ? Ui.box(a, Ui.ACCENT_SUBTLE, Ui.ACCENT, Ui.RADIUS_CONTROL)
                    : Ui.touchBox(a, landscape ? 0 : Ui.CARD, landscape ? 0 : Ui.BORDER, Ui.RADIUS_CONTROL));
            item.addView(Ui.icon(a, ICONS[i], open ? Ui.ACCENT_PRESSED : Ui.SECONDARY, landscape ? 18 : 20));
            final TextView name = Ui.text(a, Lang.t(NAMES[i]), landscape ? 13.5f : 12.5f, open ? Ui.TEXT : Ui.SECONDARY);
            name.setTypeface(open ? Typeface.DEFAULT_BOLD : Ui.MEDIUM);
            name.setSingleLine(true);
            name.setEllipsize(TextUtils.TruncateAt.END);
            if (landscape) {
                item.setPadding(a.dp(12), 0, a.dp(10), 0);
                final LinearLayout.LayoutParams np = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
                np.leftMargin = a.dp(10);
                item.addView(name, np);
                final LinearLayout.LayoutParams ip = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(42));
                ip.bottomMargin = a.dp(4);
                nav.addView(item, ip);
            } else {
                item.setPadding(a.dp(6), a.dp(10), a.dp(6), a.dp(8));
                final LinearLayout.LayoutParams np = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT);
                np.topMargin = a.dp(5);
                item.addView(name, np);
                if (i % 3 == 0) {
                    line = new LinearLayout(a);
                    nav.addView(line, Ui.matchWidth(i == 0 ? 0 : a.dp(8)));
                }
                final LinearLayout.LayoutParams ip = new LinearLayout.LayoutParams(0, a.dp(64), 1f);
                if (i % 3 != 0) ip.leftMargin = a.dp(8);
                line.addView(item, ip);
            }
            item.setContentDescription(name.getText());
            if (!open) item.setOnClickListener(v -> show(id));
        }
    }

    private ScrollView scroll(View content) {
        final ScrollView s = new ScrollView(a);
        s.setFillViewport(true);
        s.setClipToPadding(false);
        s.setVerticalScrollBarEnabled(false);
        s.addView(content, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return s;
    }
}
