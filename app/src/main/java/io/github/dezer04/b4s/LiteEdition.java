package io.github.dezer04.b4s;

import android.graphics.Typeface;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.util.List;

/**
 * B4S, 2026-12-09 (owner; docs/research/lite-edition-2026-12-09.md): B4S Lite's own launcher pieces, used only in the lite
 * flavor (BuildConfig.LITE): the normal app never makes one of these.
 *
 * Beranda for weak phones (HomePage hands its views over): the header with a gold LITE pill, Main, a short status
 * (LauncherActivity.refresh's line and one line with the driver, the preset and the frame cap), the update notice while
 * there is one, Saweria, and a tips card that can be hidden: the driver for this GPU (DriverManager.recommended, with
 * "Unduh driver"), Lite's suggested settings, closing other apps (with the RAM free now) and the 30 fps limit. The normal
 * Beranda's status block (files, driver, preset, RAM, version) is in Pengaturan and Tentang.
 *
 * Also Lite's "Setelan disarankan" sheet (AppFiles.litePreset: one step lighter than the normal app's, no shadows, 30 fps,
 * HUD minimal) and its shorter "Resolusi layar" list, for SettingsPage.
 */
final class LiteEdition {
    /** The tips card on Beranda: shown (the default), or hidden with its ×; Pengaturan › Lanjutan › Tampilan launcher. */
    static final String TIPS_KEY = "lite_tips";
    /** "Resolusi layar" in B4S Lite, fastest first: Sama dengan game, 540p, 720p (AppFiles.liteDisplayShown). */
    static final int[] DISPLAY_ORDER = {AppFiles.DISPLAY_GAME, 1, 0};

    private final LauncherActivity a;
    /** HomePage's views (made once, moved between the layouts). */
    private final View art, author, primary, restart, support, status, log;
    /** The second status line (driver, preset, frame cap), the update notice and the tips card. */
    private final TextView detail;
    private final LinearLayout update;
    private final TextView updateTitle;
    private final TextView pgo;
    private final LinearLayout tips;

    LiteEdition(LauncherActivity activity, View art, View author, View primary, View restart, View support, View status, View log) {
        a = activity;
        this.art = art;
        this.author = author;
        this.primary = primary;
        this.restart = restart;
        this.support = support;
        this.status = status;
        this.log = log;
        detail = Ui.text(a, "", 12.5f, Ui.SECONDARY);
        detail.setGravity(Gravity.CENTER);
        detail.setPadding(a.dp(8), a.dp(4), a.dp(8), a.dp(4));
        detail.setBackground(Ui.touchBox(a, 0, 0, Ui.RADIUS_CONTROL));
        detail.setOnClickListener(v -> {
            if (!a.busy()) a.openSettings(SettingsMenu.GRAPHICS);
        });
        // B4S, 2026-12-10: the PGO profiling build's note under the status (HomePage.pgoSheet on a tap).
        if (BuildConfig.PGO) {
            pgo = Ui.text(a, Lang.t(R.string.pgo_value) + "\n" + Lang.t(R.string.pgo_sub) + "  ›", 12, Ui.ACCENT_PRESSED);
            pgo.setGravity(Gravity.CENTER);
            pgo.setPadding(a.dp(8), a.dp(6), a.dp(8), a.dp(6));
            pgo.setBackground(Ui.touchBox(a, 0, 0, Ui.RADIUS_CONTROL));
            pgo.setOnClickListener(v -> {
                if (!a.busy()) HomePage.pgoSheet(a);
            });
        } else {
            pgo = null;
        }
        // The update notice: the accent's frame, so it is seen at once; a tap checks again and shows what is new.
        update = new LinearLayout(a);
        update.setGravity(Gravity.CENTER_VERTICAL);
        update.setPadding(a.dp(12), a.dp(9), a.dp(12), a.dp(9));
        update.setBackground(Ui.touchBox(a, Ui.ACCENT_SUBTLE, Ui.ACCENT, Ui.RADIUS_CONTROL));
        final LinearLayout.LayoutParams ip = new LinearLayout.LayoutParams(a.dp(18), a.dp(18));
        ip.rightMargin = a.dp(10);
        update.addView(Ui.icon(a, R.drawable.ic_download, Ui.ACCENT_PRESSED, 18), ip);
        final LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        updateTitle = Ui.text(a, "", 14, Ui.ACCENT_PRESSED);
        updateTitle.setTypeface(Typeface.DEFAULT_BOLD);
        words.addView(updateTitle);
        words.addView(Ui.text(a, Lang.t(R.string.home_update_sub), 12, Ui.SECONDARY));
        update.addView(words, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        update.addView(Ui.text(a, "›", 18, Ui.ACCENT_PRESSED));
        update.setOnClickListener(v -> {
            if (!a.busy()) a.updates().checkNow();
        });
        update.setVisibility(View.GONE);
        tips = Ui.card(a);
    }

    // --- Beranda -----------------------------------------------------------------------------------------

    /**
     * Portrait: one column (header, Main, the status lines, the update notice, Saweria, the tips, Kirim Log). Landscape: the
     * header, Main and the status on the left; Saweria, the update notice, the tips and Kirim Log on the right.
     */
    View view(boolean landscape) {
        for (View v : new View[] {detail, update, tips}) HomePage.detach(v);
        final int width = a.getResources().getDisplayMetrics().widthPixels;
        if (!landscape) {
            final LinearLayout column = column();
            final int w = Math.min(a.dp(520), width - a.dp(32));
            column.addView(art, new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT));
            addMain(column, w);
            addSide(column, w, false);
            return scroll(column);
        }
        final LinearLayout row = new LinearLayout(a);
        final LinearLayout left = column();
        left.addView(art, Ui.matchWidth(0));
        addMain(left, ViewGroup.LayoutParams.MATCH_PARENT);
        row.addView(scroll(left), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f));
        final LinearLayout right = column();
        addSide(right, ViewGroup.LayoutParams.MATCH_PARENT, true);
        final LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f);
        rp.leftMargin = a.dp(18);
        row.addView(scroll(right), rp);
        return row;
    }

    /** The author line, Main, Main Ulang (while a game runs in the background) and the two status lines. */
    private void addMain(LinearLayout column, int w) {
        add(column, author, w, 12);
        add(column, primary, w, 12);
        add(column, restart, w, 8);
        add(column, status, w, 10);
        add(column, detail, w, 2);
        if (pgo != null) add(column, pgo, w, 8);
    }

    /**
     * Portrait, under the status: the update notice, Saweria, the tips card and Kirim Log. Landscape, the right side: Saweria
     * first (level with the header), then the same. The update notice comes and goes (refresh) without a new layout.
     */
    private void addSide(LinearLayout column, int w, boolean landscape) {
        if (landscape) add(column, support, w, 0);
        add(column, update, w, landscape ? 10 : 12);
        if (!landscape) add(column, support, w, 10);
        add(column, tips, w, 14);
        add(column, log, w, 0);
    }

    private void add(LinearLayout column, View v, int w, int topDp) {
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT);
        p.topMargin = a.dp(topDp);
        column.addView(v, p);
    }

    /** The status line under LauncherActivity's, the update notice and the tips again (HomePage.refresh). */
    void refresh() {
        final int preset = AppFiles.preset(a);
        detail.setText(Lang.t(R.string.lite_detail_driver, driverWords(a)) + "  ·  " + AppFiles.presetName(preset)
                + (AppFiles.presetFromEnv() >= 0 ? " (env.txt)" : "") + "  ·  "
                + (AppFiles.fpsAuto(a) ? Lang.t(R.string.lite_detail_fps_auto) : AppFiles.frameCap(a) + " FPS") + "  ›");
        final String found = Updater.foundVersion(a);
        update.setVisibility(found == null ? View.GONE : View.VISIBLE);
        if (found != null) updateTitle.setText(Lang.t(R.string.lite_update_title, found));
        drawTips();
    }

    /** The driver in use in a few words: "Turnip bawaan", "bawaan HP" (the phone's own), a downloaded one's name. */
    private static String driverWords(LauncherActivity a) {
        if (gpu(a) == null && AppFiles.DRIVER_AUTO.equals(AppFiles.driverChoice(a))) return Lang.t(R.string.lite_driver_checking);
        final String used = AppFiles.effectiveDriver(a);
        if (AppFiles.DRIVER_BUNDLED.equals(used)) return Lang.t(R.string.lite_driver_bundled);
        if (AppFiles.DRIVER_SYSTEM.equals(used)) return Lang.t(R.string.lite_driver_system);
        final DriverManager.Installed d = AppFiles.hasFileAccess() ? DriverManager.find(used) : null;
        return d != null ? d.name : Lang.t(R.string.lite_driver_missing);
    }

    // --- the tips card -----------------------------------------------------------------------------------

    static boolean tipsShown(LauncherActivity a) {
        return AppFiles.prefs(a).getBoolean(TIPS_KEY, true);
    }

    private void drawTips() {
        tips.removeAllViews();
        tips.setVisibility(tipsShown(a) ? View.VISIBLE : View.GONE);
        if (!tipsShown(a)) return;
        final LinearLayout head = new LinearLayout(a);
        head.setGravity(Gravity.CENTER_VERTICAL);
        final TextView caption = Ui.caption(a, Lang.t(R.string.lite_tips_caption));
        caption.setPadding(0, 0, 0, 0);
        head.addView(caption, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final TextView close = Ui.text(a, "✕", 15, Ui.MUTED);
        close.setGravity(Gravity.CENTER);
        close.setBackground(Ui.touchBox(a, 0, 0, Ui.RADIUS_PILL));
        close.setContentDescription(Lang.t(R.string.lite_tips_hide));
        close.setOnClickListener(v -> {
            AppFiles.prefs(a).edit().putBoolean(TIPS_KEY, false).apply();
            Toast.makeText(a, Lang.t(R.string.lite_tips_hidden), Toast.LENGTH_LONG).show();
            a.showTab(LauncherActivity.TAB_HOME);
        });
        head.addView(close, new LinearLayout.LayoutParams(a.dp(32), a.dp(32)));
        tips.addView(head, Ui.matchWidth(0));
        final String gpu = gpu(a);
        driverTip(gpu);
        final String suggested = suggestionLine(a);
        if (suggested != null) {
            final boolean applied = suggestionApplied(a);
            tip(R.drawable.ic_graphics, Lang.t(R.string.lite_tip_suggested_title, gpu),
                    applied ? Lang.t(R.string.lite_tip_suggested_applied, suggested) : suggested,
                    applied ? Ui.SUCCESS : Ui.SECONDARY, applied ? null : Ui.chip(a, Lang.t(R.string.lite_tip_suggested_apply), true, v -> {
                        if (!a.busy()) suggestionSheet(a).run();
                    }));
        }
        final android.app.ActivityManager.MemoryInfo m = LauncherActivity.memoryInfo(a);
        final boolean low = m != null && LauncherActivity.memoryLow(m);
        tip(R.drawable.ic_info, Lang.t(R.string.lite_tip_close_apps_title), (m != null ? Lang.t(R.string.lite_tip_close_apps_ram,
                GameSource.gb(m.availMem), GameSource.gb(m.totalMem)) + " " : "") + Lang.t(R.string.lite_tip_close_apps_body),
                low ? Ui.PENDING : Ui.SECONDARY, null);
        // B4S, 2026-12-09 (custom FPS lock): 30 or under (20, 25: steady on phones that cannot hold 30) is fine here.
        final int lock = AppFiles.fpsLockSaved(a);
        final boolean fps30 = lock <= 30 && !AppFiles.gameFps30(a);
        tip(R.drawable.ic_performance, Lang.t(R.string.lite_tip_fps_title), Lang.t(R.string.lite_tip_fps_body)
                + (fps30 ? "" : "\n" + (AppFiles.gameFps30(a) ? Lang.t(R.string.lite_tip_fps_now_game30)
                        : Lang.t(R.string.lite_tip_fps_now, lock))),
                fps30 ? Ui.SECONDARY : Ui.PENDING, fps30 ? null : Ui.chip(a, Lang.t(R.string.lite_tip_fps_reset), true, v -> {
                    AppFiles.setFpsLock(a, 30);
                    AppFiles.prefs(a).edit().putBoolean("game_fps30", false).apply();
                    a.refresh();
                    a.settingChangedNeedsRestart(Lang.t(R.string.lite_setting_fps_limit));
                }));
    }

    /**
     * The driver for this GPU: on an Adreno 6xx/7xx the bundled Turnip ("Otomatis") and what to try when it stalls; elsewhere
     * the first of DriverManager.recommended (the builds the testers' phones ran), else DeviceInfo's PanVK hint for a Mali.
     */
    private void driverTip(String gpu) {
        if (gpu == null || gpu.isEmpty()) return; // the launcher asks the GPU's name at start (DeviceInfo.gpuName)
        final List<DriverManager.Remote> list = DriverManager.recommended(gpu);
        final String title, body;
        if (DeviceInfo.turnipVerified(gpu)) {
            title = Lang.t(R.string.lite_tip_driver_ok_title, gpu);
            body = list.isEmpty() ? Lang.t(R.string.lite_tip_driver_ok_none) : Lang.t(R.string.lite_tip_driver_ok_alt, list.get(0).release);
        } else if (!list.isEmpty()) {
            title = Lang.t(R.string.lite_tip_driver_title, gpu);
            body = list.get(0).release + " · " + list.get(0).file;
        } else if (DeviceInfo.isMali(gpu)) {
            title = Lang.t(R.string.lite_tip_driver_title, gpu);
            body = Lang.t(R.string.lite_tip_driver_mali);
        } else {
            return; // a GPU no tester has run: DeviceInfo.gpuProblem's notice before Main says so
        }
        tip(R.drawable.ic_gpu, title, body + "\n" + Lang.t(R.string.lite_tip_driver_in_use, driverWords(a)), Ui.SECONDARY,
                Ui.chip(a, Lang.t(R.string.lite_tip_driver_download), false, v -> {
                    if (!a.busy()) a.openDriverDownloads();
                }));
    }

    /** One tip: an icon, its title, a line or two under it (in `color`), and a button under them (may be null). */
    private void tip(int icon, String title, String body, int color, View action) {
        tips.addView(Ui.line(a));
        final LinearLayout row = new LinearLayout(a);
        row.setPadding(0, a.dp(4), 0, a.dp(4));
        final LinearLayout.LayoutParams ip = new LinearLayout.LayoutParams(a.dp(18), a.dp(18));
        ip.topMargin = a.dp(1);
        ip.rightMargin = a.dp(12);
        row.addView(Ui.icon(a, icon, Ui.SECONDARY, 18), ip);
        final LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        final TextView t = Ui.text(a, title, 13.5f, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        words.addView(t);
        words.addView(Ui.text(a, body, 12, color), Ui.matchWidth(a.dp(2)));
        if (action != null) {
            final LinearLayout.LayoutParams bp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            bp.topMargin = a.dp(8);
            words.addView(action, bp);
        }
        row.addView(words, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        tips.addView(row, Ui.matchWidth(0));
    }

    // --- Beranda's header --------------------------------------------------------------------------------

    /** The gold LITE pill over the game's name (HomePage), as the badge on the app's icon. */
    static TextView badge(LauncherActivity a) {
        final TextView pill = Ui.text(a, "LITE", 10.5f, Ui.ON_ACCENT);
        pill.setTypeface(Typeface.DEFAULT_BOLD);
        pill.setLetterSpacing(0.12f);
        pill.setPadding(a.dp(8), a.dp(1), a.dp(8), a.dp(1));
        pill.setBackground(Ui.box(a, Ui.ACCENT, 0, Ui.RADIUS_PILL));
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        p.bottomMargin = a.dp(4);
        pill.setLayoutParams(p);
        return pill;
    }

    // --- the suggested settings (Beranda's tips, Pengaturan › Grafis) ----------------------------------------

    private static String gpu(LauncherActivity a) {
        return AppFiles.prefs(a).getString("gpu_name", null);
    }

    /** "Super Ringan, tanpa bayangan, 30 FPS, HUD minimal" for this GPU (AppFiles.recommendedPreset), or null: none. */
    static String suggestionLine(LauncherActivity a) {
        final int preset = AppFiles.recommendedPreset(gpu(a));
        return preset < 0 ? null : Lang.t(R.string.lite_suggestion_line, AppFiles.presetName(preset));
    }

    static boolean suggestionApplied(LauncherActivity a) {
        return AppFiles.recommendedApplied(a, gpu(a));
    }

    /** What AppFiles.applyRecommended sets in B4S Lite, in a sheet; Terapkan applies it. */
    static Runnable suggestionSheet(LauncherActivity a) {
        return () -> {
            final String gpu = gpu(a);
            final int preset = AppFiles.recommendedPreset(gpu);
            if (preset < 0) return;
            // Low latency as the normal app has it: on (B4S, 2026-12-10: on every GPU, a Mali older than the G720 MC6 without
            // its swapchain part, AppFiles.lowLatencyPartsOff; before, off on those Malis and the line without it).
            new Sheet(a, Lang.t(R.string.home_recommended_title), Lang.t(R.string.lite_suggestion_sub, gpu))
                    .paragraph(Lang.t(R.string.home_recommended_item_preset_noshadows, AppFiles.presetName(preset))
                            + "\n" + Lang.t(R.string.home_recommended_item_fps)
                            + "\n" + Lang.t(R.string.lite_suggestion_item_hud)
                            + "\n" + Lang.t(R.string.lite_suggestion_item_tex_safe)
                            + "\n" + Lang.t(R.string.lite_suggestion_item_image_latency))
                    .paragraph(Lang.t(R.string.home_recommended_before_play))
                    .action(Lang.t(R.string.common_apply), null, true, false, () -> {
                        AppFiles.applyRecommended(a, gpu);
                        a.refresh();
                    })
                    .action(Lang.t(R.string.common_later), null, false, false, null).show();
        };
    }

    // --- Pengaturan › Grafis --------------------------------------------------------------------------------

    /** "Resolusi layar" in B4S Lite: DISPLAY_ORDER only (no 1080p, no screen-sized surface). */
    static View.OnClickListener displaySheet(LauncherActivity a, String about) {
        return v -> {
            final int selected = AppFiles.displayChoice(a);
            final Sheet s = new Sheet(a, Lang.t(R.string.lite_display_title), about);
            for (int i : DISPLAY_ORDER) {
                final int pick = i;
                s.option(Lang.t(AppFiles.DISPLAY_NAMES[i]), i == selected, () -> {
                    AppFiles.prefs(a).edit().putInt("display", pick).apply();
                    a.refresh();
                });
            }
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        };
    }

    // --- pieces -----------------------------------------------------------------------------------------------

    private LinearLayout column() {
        final LinearLayout c = new LinearLayout(a);
        c.setOrientation(LinearLayout.VERTICAL);
        c.setGravity(Gravity.CENTER_HORIZONTAL);
        return c;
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
