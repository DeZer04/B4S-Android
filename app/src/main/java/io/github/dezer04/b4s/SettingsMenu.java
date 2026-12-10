package io.github.dezer04.b4s;

import android.content.Context;
import android.content.pm.PackageInfo;
import android.graphics.Bitmap;
import android.graphics.drawable.GradientDrawable;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import io.github.dezer04.b4s.art.ArtStore;

/**
 * Pengaturan.
 *
 * <p>B4S, 2026-12-10 (dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §2, §10.5), two levels under one
 * header band (a frame of the game's menu movie, ArtStore.SLOT_BAND_SETTINGS, else a red lacquer gradient; the title and
 * the Dasar | Lanjutan switch on it):
 * <ul>
 *   <li><b>Dasar</b> (new installs): one list of what changes the game you see (SettingsPage.basicRows); its rows that
 *       lead further (Driver GPU, Data game & save, Diagnostik) open as a page of their own with a back arrow;</li>
 *   <li><b>Lanjutan</b> (an update keeps it: every setting as before): the sections with their icons (a 3-column grid in
 *       portrait, a list down the left in landscape) and the open section's rows; Diagnostik is a section of its own now
 *       (Mode aman, env.txt, logs: not in Lanjutan's rows any more).</li>
 * </ul>
 * The level is saved as "ui_level" (a new key: 0 Dasar, 1 Lanjutan; an install updated from an older APK starts at
 * Lanjutan). The rows are SettingsPage's (the same builders, keys and sheets as before), so every setting keeps working and
 * keeps its saved value.
 */
final class SettingsMenu {
    static final int GRAPHICS = 0, PERFORMANCE = 1, CONTROLS = 2, DRIVER = 3, DATA = 4, ADVANCED = 5, DIAGNOSTICS = 6;
    /** Dasar's own list (SettingsPage.basicRows), not a section of Lanjutan's grid. */
    static final int BASIC = 7;
    static final String LEVEL_KEY = "ui_level";
    static final int LEVEL_BASIC = 0, LEVEL_ADVANCED = 1;
    // B4S, 2026-12-10 (agent I18N): string resources (Lang), read when drawn, so a language change shows at once.
    private static final int[] NAMES = {R.string.nav_section_graphics, R.string.nav_section_performance,
            R.string.nav_section_controls, R.string.nav_section_driver, R.string.nav_section_data, R.string.nav_section_advanced,
            R.string.nav_section_diag};
    private static final int[] ICONS = {R.drawable.ic_graphics, R.drawable.ic_performance, R.drawable.ic_controls,
            R.drawable.ic_gpu, R.drawable.ic_folder, R.drawable.ic_tool, R.drawable.ic_search};
    /** A line over each section's rows: what is in it. */
    private static final int[] ABOUT = {R.string.nav_section_graphics_about, R.string.nav_section_performance_about,
            R.string.nav_section_controls_about, R.string.nav_section_driver_about, R.string.nav_section_data_about,
            R.string.nav_section_advanced_about, R.string.nav_section_diag_about};

    private final LauncherActivity a;
    private final SettingsPage page;
    private final LinearLayout nav;
    private final TextView about;
    private int section = GRAPHICS;
    /** Dasar: the page open over the list (DRIVER, DATA, DIAGNOSTICS...), -1 for the list itself. */
    private int sub = -1;
    private boolean landscape;
    private ScrollView rowsScroll;
    /** The header bands' pictures (ArtStore.SLOT_BAND_SETTINGS / SLOT_BAND_DRIVER), once looked for. */
    private Bitmap bandSettings, bandDriver;
    /** ArtStore.stamp when the bands were looked for (new art: looked for again). */
    private long bandsStamp = Long.MIN_VALUE;
    private boolean bandsBusy;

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

    // --- the level ------------------------------------------------------------------------------------------------------

    /**
     * Dasar or Lanjutan ("ui_level"). Unset: an install updated from an older APK (its first install older than its last
     * update) gets Lanjutan, the full list it knows; a new install Dasar (owner's decision, §9 q3). Written once.
     */
    static int level(Context c) {
        final android.content.SharedPreferences p = AppFiles.prefs(c);
        if (p.contains(LEVEL_KEY)) return p.getInt(LEVEL_KEY, LEVEL_BASIC) == LEVEL_ADVANCED ? LEVEL_ADVANCED : LEVEL_BASIC;
        int level = LEVEL_BASIC;
        try {
            final PackageInfo info = c.getPackageManager().getPackageInfo(c.getPackageName(), 0);
            if (info.firstInstallTime != info.lastUpdateTime) level = LEVEL_ADVANCED;
        } catch (Exception ignored) {
            // a new install
        }
        p.edit().putInt(LEVEL_KEY, level).apply();
        return level;
    }

    /** Dasar ↔ Lanjutan (the header's switch, Lanjutan's row, the gamepad's Select). */
    void setLevel(int level) {
        AppFiles.prefs(a).edit().putInt(LEVEL_KEY, level).apply();
        sub = -1;
        a.showTab(LauncherActivity.TAB_SETTINGS);
    }

    void toggleLevel() {
        setLevel(level(a) == LEVEL_BASIC ? LEVEL_ADVANCED : LEVEL_BASIC);
    }

    // --- the page ---------------------------------------------------------------------------------------------------------

    /** The menu for the phone's shape (see the class comment). */
    View view(boolean landscape) {
        this.landscape = landscape;
        loadBands();
        HomePage.detach(nav);
        HomePage.detach(about);
        HomePage.detach(page.view());
        final boolean basic = level(a) == LEVEL_BASIC;
        final boolean driver = basic ? sub == DRIVER : section == DRIVER;
        final View band = band(driver ? bandDriver : bandSettings, basic && sub >= 0 ? name(sub) : Lang.t(R.string.nav_tab_settings),
                basic && sub >= 0, basic);
        final int width = a.getResources().getDisplayMetrics().widthPixels;
        if (basic) {
            page.show(sub >= 0 ? sub : BASIC);
            about.setText(sub >= 0 ? Lang.t(ABOUT[sub]) : Lang.t(R.string.set_basic_about));
            final LinearLayout column = new LinearLayout(a);
            column.setOrientation(LinearLayout.VERTICAL);
            column.setGravity(Gravity.CENTER_HORIZONTAL);
            column.addView(band, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(landscape ? 72 : 92)));
            final int w = Math.min(a.dp(landscape ? 640 : 560), width - a.dp(landscape ? 140 : 32));
            final LinearLayout rows = new LinearLayout(a);
            rows.setOrientation(LinearLayout.VERTICAL);
            rows.addView(about, Ui.matchWidth(a.dp(10)));
            rows.addView(page.view(), Ui.matchWidth(0));
            column.addView(rows, new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT));
            rowsScroll = scroll(column);
            return rowsScroll;
        }
        drawNav();
        final LinearLayout rows = new LinearLayout(a);
        rows.setOrientation(LinearLayout.VERTICAL);
        rows.addView(about, Ui.matchWidth(0));
        rows.addView(page.view(), Ui.matchWidth(0));
        if (!landscape) {
            final LinearLayout column = new LinearLayout(a);
            column.setOrientation(LinearLayout.VERTICAL);
            column.setGravity(Gravity.CENTER_HORIZONTAL);
            column.addView(band, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(92)));
            final int w = Math.min(a.dp(560), width - a.dp(32));
            final LinearLayout.LayoutParams np = new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT);
            np.topMargin = a.dp(10);
            column.addView(nav, np);
            final LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT);
            rp.topMargin = a.dp(14);
            column.addView(rows, rp);
            rowsScroll = scroll(column);
            select(section, false);
            return rowsScroll;
        }
        final LinearLayout outer = new LinearLayout(a);
        outer.setOrientation(LinearLayout.VERTICAL);
        outer.addView(band, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(64)));
        final LinearLayout row = new LinearLayout(a);
        row.addView(scroll(nav), new LinearLayout.LayoutParams(a.dp(176), ViewGroup.LayoutParams.MATCH_PARENT));
        rowsScroll = scroll(rows);
        rowsScroll.setScrollBarStyle(View.SCROLLBARS_OUTSIDE_OVERLAY);
        final LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f);
        rp.leftMargin = a.dp(14);
        row.addView(rowsScroll, rp);
        final LinearLayout.LayoutParams wp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f);
        wp.topMargin = a.dp(8);
        outer.addView(row, wp);
        select(section, false);
        return outer;
    }

    /**
     * Opens `which` (a chip on Beranda, a row elsewhere). Lanjutan: that section, marked and scrolled into view. Dasar:
     * Grafis, Performa and Kontrol are its own list; the others open as a page with a back arrow.
     */
    void show(int which) {
        if (level(a) == LEVEL_BASIC) {
            sub = which == GRAPHICS || which == PERFORMANCE || which == CONTROLS || which == BASIC ? -1 : which;
            a.showTab(LauncherActivity.TAB_SETTINGS);
            return;
        }
        section = which == BASIC ? GRAPHICS : which;
        sub = -1;
        a.showTab(LauncherActivity.TAB_SETTINGS);
        select(section, true);
    }

    /** Back (the arrow, the system's Back, the gamepad's B): Dasar's page closes to its list. True when it did. */
    boolean back() {
        if (level(a) == LEVEL_BASIC && sub >= 0) {
            sub = -1;
            a.showTab(LauncherActivity.TAB_SETTINGS);
            return true;
        }
        return false;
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

    /** The section open in Lanjutan, or Dasar's page (BASIC for its list): kept across recreate(). */
    int section() {
        return level(a) == LEVEL_BASIC ? (sub >= 0 ? sub : BASIC) : section;
    }

    /** The open section's rows again (a setting changed somewhere). */
    void refresh() {
        page.refresh();
    }

    /** The next / previous section of Lanjutan's grid (the gamepad's R2 / L2); nothing in Dasar. */
    void step(int direction) {
        if (level(a) == LEVEL_BASIC) return;
        select((section + direction + NAMES.length) % NAMES.length, true);
    }

    // --- the header band ------------------------------------------------------------------------------------------------

    /**
     * The header band: the menu movie's frame under a left-to-right scrim (92 % → 35 %) and a fade into the page, or a red
     * lacquer gradient over faint scales; the lace along its foot; the title in the display face (a back arrow before it on
     * Dasar's pages) and Dasar | Lanjutan at the right.
     */
    private View band(Bitmap art, String title, boolean back, boolean basic) {
        final FrameLayout band = new FrameLayout(a);
        if (art != null) {
            final ArtView picture = new ArtView(a, 0.5f, 0.35f);
            picture.setImageBitmap(art);
            band.addView(picture, match());
            final View across = new View(a);
            across.setBackground(Ui.scrimAcross(0xEB, 0xB8, 0x59));
            band.addView(across, match());
            final View fade = new View(a);
            fade.setBackground(Ui.scrim(0x00, 0x00, 0xFF));
            band.addView(fade, match());
        } else {
            band.setBackground(new GradientDrawable(GradientDrawable.Orientation.TL_BR,
                    new int[] {Ui.ACCENT_DEEP & 0x00FFFFFF | 0xCC000000, Ui.GLOW_DEEP, Ui.BG}));
            final View scales = new View(a);
            scales.setBackground(Ui.kozane(a));
            scales.setAlpha(0.35f);
            band.addView(scales, match());
        }
        final View lace = new View(a);
        lace.setBackground(Ui.lace(a));
        band.addView(lace, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(5), Gravity.BOTTOM));
        final LinearLayout line = new LinearLayout(a);
        line.setGravity(Gravity.CENTER_VERTICAL);
        line.setPadding(a.dp(landscape ? 14 : 16), 0, a.dp(14), a.dp(12));
        if (back) {
            final ImageView arrow = Ui.icon(a, R.drawable.ic_back, Ui.TEXT, 22);
            arrow.setPadding(a.dp(6), a.dp(6), a.dp(6), a.dp(6));
            arrow.setBackground(Ui.focusBox(a, 0, 0, Ui.RADIUS_PILL));
            arrow.setFocusable(true);
            arrow.setContentDescription(Lang.t(R.string.set_back));
            arrow.setOnClickListener(v -> back());
            final LinearLayout.LayoutParams ap = new LinearLayout.LayoutParams(a.dp(40), a.dp(40));
            ap.rightMargin = a.dp(6);
            line.addView(arrow, ap);
        }
        final TextView t = Ui.display(a, title, landscape ? 20 : 22, Ui.TEXT);
        t.setShadowLayer(a.dp(6), 0, a.dp(2), 0xFF000000);
        t.setSingleLine(true);
        t.setEllipsize(TextUtils.TruncateAt.END);
        line.addView(t, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        if (!back) {
            final LinearLayout level = Ui.segments(a, new String[] {Lang.t(R.string.set_level_basic), Lang.t(R.string.set_level_advanced)},
                    basic ? 0 : 1, this::setLevel);
            line.addView(level, new LinearLayout.LayoutParams(a.dp(196), ViewGroup.LayoutParams.WRAP_CONTENT));
        }
        band.addView(line, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM));
        return band;
    }

    /** The bands' pictures, once per launcher (off the main thread); the page is drawn again when one is found. */
    private void loadBands() {
        final long stamp = ArtStore.stamp(a);
        if (stamp == bandsStamp || bandsBusy) return;
        bandsBusy = true;
        new Thread(() -> {
            final Bitmap s = ArtStore.get(a, ArtStore.SLOT_BAND_SETTINGS), d = ArtStore.get(a, ArtStore.SLOT_BAND_DRIVER);
            a.runOnUiThread(() -> {
                bandsBusy = false;
                bandsStamp = stamp;
                final boolean changed = s != bandSettings || d != bandDriver;
                bandSettings = s;
                bandDriver = d;
                if (changed && a.openTab() == LauncherActivity.TAB_SETTINGS) a.showTab(LauncherActivity.TAB_SETTINGS);
            });
        }, "b4s:bands").start();
    }

    // --- Lanjutan's sections ----------------------------------------------------------------------------------------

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
            // B4S, 2026-12-10 (dev14): fill only; the open one on the accent's tint (landscape: a banner with a gold mark).
            if (open) {
                item.setBackground(landscape ? new android.graphics.drawable.LayerDrawable(new android.graphics.drawable.Drawable[] {
                        new Shapes.Banner(a, Ui.ACCENT & 0x00FFFFFF | 0x52000000, Ui.GOLD), Ui.focusBox(a, 0, 0, Ui.RADIUS_CONTROL)})
                        : Ui.focusBox(a, Ui.ACCENT_SUBTLE, 0, Ui.RADIUS_CARD));
            } else {
                item.setBackground(landscape ? Ui.focusBox(a, 0, 0, Ui.RADIUS_CONTROL) : Ui.panelTouch(a, Ui.RADIUS_CARD));
            }
            item.addView(Ui.icon(a, ICONS[i], open ? Ui.GOLD2 : Ui.SECONDARY, landscape ? 18 : 20));
            final TextView name = Ui.text(a, Lang.t(NAMES[i]), landscape ? 13.5f : 12.5f, open ? Ui.GOLD2 : Ui.SECONDARY);
            name.setTypeface(open ? Ui.BOLD : Ui.MEDIUM);
            name.setSingleLine(true);
            name.setEllipsize(TextUtils.TruncateAt.END);
            if (landscape) {
                item.setPadding(a.dp(12), 0, a.dp(10), 0);
                final LinearLayout.LayoutParams np = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
                np.leftMargin = a.dp(10);
                item.addView(name, np);
                final LinearLayout.LayoutParams ip = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(44));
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
            item.setFocusable(true);
            item.setOnClickListener(v -> {
                if (id != section) select(id, true);
            });
        }
        // The last line of the grid keeps its tiles' width (empty cells after Diagnostik).
        if (!landscape && line != null) {
            for (int k = line.getChildCount(); k < 3; k++) {
                final LinearLayout.LayoutParams ep = new LinearLayout.LayoutParams(0, a.dp(64), 1f);
                ep.leftMargin = a.dp(8);
                line.addView(new View(a), ep);
            }
        }
    }

    private static FrameLayout.LayoutParams match() {
        return new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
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
