package io.github.dezer04.b4s;

import android.graphics.Bitmap;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.LayerDrawable;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.util.ArrayList;
import java.util.List;

import io.github.dezer04.b4s.art.ArtStore;

/**
 * Beranda, the launcher's first page.
 *
 * <p>B4S, 2026-12-10 (dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §2, §10.5, §10.8), direction B
 * "Zirah Emas", the same page in both editions (B4S Lite: gold, its tips in the Rekomendasi card):
 * <ul>
 *   <li>the hero: the player's own key art (ArtStore "hero", read at run time, never in the APK) cropped at 50 % / 28 %
 *       under a scrim (45 % at the top, clear from 20 % to 42 %, 78 % at 76 %, the page's black at the bottom), the logo
 *       (ArtStore "logo"; else the app's name, "BASARA 4" over "SUMERAGI", in the display face: wordmark), the ID / EN
 *       chip at the top right, the red lace along its lower edge; no frame. Without art: our emblem (the app icon's
 *       kabuto, B4S, 2026-12-11) in a gold-ringed medallion over the kozane band;</li>
 *   <li>Main (the red cut-corner plate), Main Ulang, the state line LauncherActivity.refresh writes;</li>
 *   <li>three readiness chips, Game · Driver · Setelan (green or amber, each opens its place);</li>
 *   <li>the roster strip: faces of the Sumeragi warlords (ArtStore.face(id), decoration only; the three new to
 *       Sumeragi tagged BARU), crest tiles until the game is prepared, hidden with "Gambar dari game" off;</li>
 *   <li>the Rekomendasi card while the settings or the driver differ from Recommendation's (Terapkan in one tap; hidden
 *       for this GPU with its ×: "rec_dismissed_gpu"); in Lite the tips card (driver, settings, other apps, 30 FPS);</li>
 *   <li>the table's warning for this GPU, the update notice, low RAM, env.txt in force (amber; opens Diagnostik), Kirim
 *       Log, Saweria and PayPal (side by side where both fit: LauncherActivity.supportButtons).</li>
 * </ul>
 * Portrait: one column under a full-width hero. Landscape: the hero on the left (45 %) with Main and the chips at its foot
 * over a 90 % scrim, the cards on the right (55 %). The views are made once and moved between the two (the state
 * LauncherActivity keeps in them survives a turn of the phone); the cards are drawn again on each refresh.
 */
final class HomePage {
    /** The roster strip's tiles: the first of ArtStore.ROSTER (Ashikaga Yoshiteru first; ArtStore.NEW_WARLORDS tagged BARU). */
    private static final int ROSTER_TILES = 7;
    /** Hidden for this GPU (its name): the Rekomendasi card's × (a new key, dev14). */
    static final String REC_DISMISSED_KEY = "rec_dismissed_gpu";

    private final LauncherActivity a;
    final LinearLayout primary, restart;
    final TextView status;
    private final FrameLayout hero;
    private final ArtView heroArt;
    private final View heroFallback, heroScrim, lace;
    private final ImageView logo;
    private final LinearLayout wordmark;
    private final View langChip;
    private final TextView litePill;
    private final LinearLayout heroFoot;
    private final LinearLayout chips, roster, cards;
    private final View support;
    private final TextView author, log;
    private boolean landscape;
    /** What the pictures were last looked for with; null: not yet. */
    private String artKey;
    private boolean artBusy;
    private Bitmap[] faces = new Bitmap[ROSTER_TILES];
    /** The hero's scrim where the text sits (ArtStore.scrim: measured on this player's art, 0.78 at least). */
    private float heroScrimAlpha = 0.78f;

    HomePage(LauncherActivity activity) {
        a = activity;
        hero = new FrameLayout(a);
        hero.setClipChildren(true);
        heroFallback = fallbackHero();
        hero.addView(heroFallback, matchParent());
        heroArt = new ArtView(a, 0.5f, 0.28f);
        heroArt.setVisibility(View.GONE);
        hero.addView(heroArt, matchParent());
        heroScrim = new View(a);
        heroScrim.setVisibility(View.GONE);
        hero.addView(heroScrim, matchParent());
        logo = new ImageView(a);
        logo.setScaleType(ImageView.ScaleType.FIT_CENTER);
        logo.setVisibility(View.GONE);
        hero.addView(logo);
        wordmark = wordmark(false);
        wordmark.setVisibility(View.GONE);
        hero.addView(wordmark);
        lace = new View(a);
        lace.setBackground(Ui.lace(a));
        hero.addView(lace, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(7), Gravity.BOTTOM));
        litePill = BuildConfig.LITE ? LiteEdition.badge(a) : null;
        if (litePill != null) {
            final FrameLayout.LayoutParams pp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.START);
            pp.topMargin = a.dp(20);
            pp.leftMargin = a.dp(16);
            hero.addView(litePill, pp);
        }
        // B4S, 2026-12-10 (dev14, owner: the language within reach): ID / EN at the hero's top right, both editions.
        langChip = languageChip(a);
        final FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.END);
        lp.topMargin = a.dp(12);
        lp.rightMargin = a.dp(12);
        hero.addView(langChip, lp);
        heroFoot = column();
        heroFoot.setGravity(Gravity.NO_GRAVITY);
        heroFoot.setPadding(a.dp(14), 0, a.dp(14), a.dp(16));

        // Main: the big red plate (its label and what it does follow the state: LauncherActivity.refresh, onPrimary).
        primary = new LinearLayout(a);
        primary.setGravity(Gravity.CENTER);
        primary.setMinimumHeight(a.dp(64));
        primary.setPadding(a.dp(18), a.dp(8), a.dp(18), a.dp(8));
        primary.setBackground(Ui.plate(a, Ui.PRIMARY, true));
        primary.addView(Ui.icon(a, R.drawable.ic_play, Ui.ON_ACCENT, 22));
        final TextView label = Ui.display(a, Lang.t(R.string.home_play), 24, Ui.ON_ACCENT);
        label.setLetterSpacing(0.06f);
        label.setSingleLine(true);
        final LinearLayout.LayoutParams labelParams = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        labelParams.leftMargin = a.dp(10);
        primary.addView(label, labelParams);
        primary.setFocusable(true);
        primary.setFocusedByDefault(true); // a gamepad's first D-pad press lands on Main (§5)
        primary.setClickable(true);
        primary.setOnClickListener(v -> a.onPrimary());
        restart = Ui.button(a, Lang.t(R.string.home_restart), Ui.PLAIN, v -> a.confirmRestart());
        restart.setVisibility(View.GONE);
        status = Ui.text(a, "", 12.5f, Ui.SECONDARY);
        status.setGravity(Gravity.CENTER);
        chips = new LinearLayout(a);
        roster = column();
        roster.setGravity(Gravity.NO_GRAVITY);
        cards = column();
        cards.setGravity(Gravity.NO_GRAVITY);
        support = LauncherActivity.supportButtons(a); // B4S, 2026-12-11 (owner): Saweria and PayPal
        author = Ui.text(a, Lang.t(R.string.home_author), 12, Ui.MUTED);
        author.setGravity(Gravity.CENTER);
        author.setPadding(0, a.dp(8), 0, a.dp(2));
        author.setOnClickListener(v -> a.showTab(LauncherActivity.TAB_ABOUT));
        log = Ui.text(a, Lang.t(R.string.home_send_log), 12.5f, Ui.MUTED);
        log.setGravity(Gravity.CENTER);
        log.setPadding(0, a.dp(6), 0, a.dp(10));
        log.setBackground(Ui.focusBox(a, 0, 0, Ui.RADIUS_CONTROL));
        log.setFocusable(true);
        log.setOnClickListener(v -> LogShare.share(a));
    }

    // --- layout ----------------------------------------------------------------------------------------------------

    /** The page for the phone's shape (see the class comment). */
    View view(boolean landscape) {
        this.landscape = landscape;
        for (View v : new View[] {hero, primary, restart, status, chips, roster, cards, support, author, log, heroFoot}) detach(v);
        heroFoot.removeAllViews();
        final int width = a.getResources().getDisplayMetrics().widthPixels;
        final int height = a.getResources().getDisplayMetrics().heightPixels;
        layoutHeroPieces();
        if (!landscape) {
            final LinearLayout page = column();
            final int heroH = Math.min(a.dp(268), Math.round(height * 0.42f));
            page.addView(hero, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, heroH));
            final LinearLayout body = column();
            body.setGravity(Gravity.NO_GRAVITY);
            final int w = Math.min(a.dp(520), width - a.dp(32));
            page.addView(body, new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT));
            add(body, primary, a.dp(4));
            add(body, restart, a.dp(8));
            add(body, status, a.dp(9));
            add(body, chips, a.dp(10));
            add(body, roster, a.dp(14));
            add(body, cards, a.dp(5));
            add(body, support, a.dp(14));
            add(body, author, a.dp(4));
            add(body, log, 0);
            return scroll(page);
        }
        final LinearLayout row = new LinearLayout(a);
        // The hero on the left, Main and the chips at its foot on the 90 % scrim.
        add(heroFoot, primary, 0);
        add(heroFoot, restart, a.dp(6));
        add(heroFoot, status, a.dp(6));
        add(heroFoot, chips, a.dp(8));
        hero.addView(heroFoot, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM));
        row.addView(hero, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 0.45f));
        final LinearLayout right = column();
        right.setGravity(Gravity.NO_GRAVITY);
        right.setPadding(a.dp(14), 0, 0, a.dp(8));
        add(right, cards, 0);
        add(right, roster, a.dp(10));
        add(right, support, a.dp(12));
        add(right, author, a.dp(4));
        add(right, log, 0);
        row.addView(scroll(right), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 0.55f));
        return row;
    }

    /** The scrim, the logo and the wordmark where this shape wants them (portrait: at the foot; landscape: at the top). */
    private void layoutHeroPieces() {
        final GradientDrawable scrim = new GradientDrawable();
        scrim.setOrientation(GradientDrawable.Orientation.TOP_BOTTOM);
        final int bg = Ui.BG & 0xFFFFFF;
        if (landscape) {
            scrim.setColors(new int[] {0x40 << 24 | bg, bg, 0x8C << 24 | bg, 0xEB << 24 | bg, 0xFF << 24 | bg},
                    new float[] {0f, 0.28f, 0.55f, 0.78f, 1f});
        } else {
            final int at76 = Math.round(Math.max(0.78f, Math.min(1f, heroScrimAlpha)) * 255);
            scrim.setColors(new int[] {0x73 << 24 | bg, bg, bg, at76 << 24 | bg, 0xFF << 24 | bg},
                    new float[] {0f, 0.2f, 0.42f, 0.76f, 1f});
        }
        heroScrim.setBackground(scrim);
        final FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(a.dp(landscape ? 228 : 292), a.dp(landscape ? 100 : 128),
                landscape ? Gravity.TOP | Gravity.CENTER_HORIZONTAL : Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        if (landscape) lp.topMargin = a.dp(34);
        else lp.bottomMargin = a.dp(22);
        logo.setLayoutParams(lp);
        // B4S, 2026-12-11: the hero's full width, so the wordmark's lines can fit themselves to it (wordmark).
        final FrameLayout.LayoutParams wp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, lp.gravity);
        wp.topMargin = lp.topMargin;
        wp.bottomMargin = a.dp(landscape ? 0 : 24);
        wordmark.setLayoutParams(wp);
        // The fallback's medallion sits higher in landscape, where Main covers the foot.
        heroFallback.setPadding(0, 0, 0, landscape ? a.dp(150) : 0);
    }

    // --- refresh ------------------------------------------------------------------------------------------------------

    /** The pictures (when the chosen files changed), the chips and the cards again. */
    void refresh() {
        loadArt();
        final LauncherActivity.State st = a.state();
        // Main's icon follows what it does now (its label is LauncherActivity.refresh's): play, choose files, prepare.
        ((ImageView) primary.getChildAt(0)).setImageResource(st == LauncherActivity.State.READY ? R.drawable.ic_play
                : st == LauncherActivity.State.NEEDS_PREPARE ? R.drawable.ic_tool : R.drawable.ic_folder);
        final String gpu = AppFiles.prefs(a).getString("gpu_name", null);
        final Recommendation rec = gpu != null ? Recommendation.forThisPhone(gpu) : null;
        drawChips(st, gpu, rec);
        drawRoster();
        drawCards(gpu, rec);
    }

    // --- the chips ------------------------------------------------------------------------------------------------------

    private void drawChips(LauncherActivity.State st, String gpu, Recommendation rec) {
        chips.removeAllViews();
        final GameSource s = GameSource.load(a);
        final boolean gameOk = st == LauncherActivity.State.READY;
        final int gameValue = gameOk ? R.string.home_chip_game_ready : st == LauncherActivity.State.NO_ACCESS ? R.string.home_chip_game_access
                : st == LauncherActivity.State.NEEDS_PREPARE ? R.string.home_chip_game_prepare
                : s.hasBase() && !s.hasUpdate() ? R.string.home_chip_game_update : R.string.home_chip_game_none; // B4S, 2026-12-11
        addChip(Lang.t(R.string.home_chip_game), Lang.t(gameValue), gameOk ? 1 : 0, () -> {
            if (st == LauncherActivity.State.NO_ACCESS || st == LauncherActivity.State.NO_GAME) a.onPrimary();
            else a.openSettings(SettingsMenu.DATA);
        });
        final boolean known = gpu != null && !gpu.isEmpty();
        // B4S, 2026-12-11 (table 3): green on the first entry or one the table lists as tested here (r10 on a G720).
        final boolean driverOk = known && rec.driverAcceptable(a);
        addChip(Lang.t(R.string.home_chip_driver), driverShortName(a), !known ? -1 : driverOk ? 1 : 0, a::openDriverPage);
        final boolean hasRec = rec != null && rec.preset >= 0;
        final boolean applied = hasRec && AppFiles.recommendedApplied(a, gpu);
        addChip(Lang.t(R.string.home_chip_settings), hasRec ? Lang.t(applied ? R.string.home_chip_settings_ok : R.string.home_chip_settings_diff)
                : AppFiles.presetName(AppFiles.preset(a)), !hasRec ? -1 : applied ? 1 : 0, () -> {
            if (hasRec && !applied) recommendationSheet(gpu, rec);
            else a.openSettings(SettingsMenu.GRAPHICS);
        });
    }

    /** A readiness chip: its name in small capitals with a mark (1: ✓ green, 0: ! amber, -1: none), the value under it. */
    private void addChip(String name, String value, int ok, Runnable tap) {
        final LinearLayout chip = new LinearLayout(a);
        chip.setOrientation(LinearLayout.VERTICAL);
        chip.setPadding(a.dp(10), a.dp(8), a.dp(8), a.dp(9));
        chip.setMinimumHeight(a.dp(52));
        chip.setBackground(Ui.panelTouch(a, Ui.RADIUS_CARD));
        final LinearLayout head = new LinearLayout(a);
        head.setGravity(Gravity.CENTER_VERTICAL);
        if (ok >= 0) {
            final ImageView mark = Ui.icon(a, ok == 1 ? R.drawable.ic_check : R.drawable.ic_warn, ok == 1 ? Ui.SUCCESS : Ui.PENDING, 13);
            final LinearLayout.LayoutParams mp = new LinearLayout.LayoutParams(a.dp(13), a.dp(13));
            mp.rightMargin = a.dp(5);
            head.addView(mark, mp);
        }
        final TextView n = Ui.text(a, name.toUpperCase(java.util.Locale.ROOT), 10, Ui.MUTED);
        n.setLetterSpacing(0.06f);
        n.setSingleLine(true);
        head.addView(n);
        chip.addView(head);
        final TextView v = Ui.text(a, value, 12.5f, Ui.TEXT);
        v.setTypeface(Ui.BOLD);
        v.setSingleLine(true);
        v.setEllipsize(TextUtils.TruncateAt.END);
        chip.addView(v, Ui.matchWidth(a.dp(3)));
        chip.setContentDescription(name + ": " + value);
        chip.setFocusable(true);
        chip.setClickable(true);
        chip.setOnClickListener(x -> {
            if (!a.busy()) tap.run();
        });
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        if (chips.getChildCount() > 0) p.leftMargin = a.dp(7);
        chips.addView(chip, p);
    }

    /** The driver in use in a few words: "Turnip bawaan", "Driver bawaan HP", a downloaded one's name. */
    static String driverShortName(LauncherActivity a) {
        final String gpu = AppFiles.prefs(a).getString("gpu_name", null);
        if (gpu == null && AppFiles.DRIVER_AUTO.equals(AppFiles.driverChoice(a))) return Lang.t(R.string.home_driver_checking);
        final String used = AppFiles.effectiveDriver(a);
        if (AppFiles.DRIVER_BUNDLED.equals(used)) return Lang.t(R.string.home_driver_bundled);
        if (AppFiles.DRIVER_SYSTEM.equals(used)) return Lang.t(R.string.home_driver_system);
        final DriverManager.Installed d = AppFiles.hasFileAccess() ? DriverManager.find(used) : null;
        return d != null ? d.name + (d.version.isEmpty() ? "" : " " + d.version) : Lang.t(R.string.home_driver_missing);
    }

    // --- the roster strip -----------------------------------------------------------------------------------------------

    private void drawRoster() {
        roster.removeAllViews();
        if (!ArtStore.enabled(a)) {
            roster.setVisibility(View.GONE);
            return;
        }
        roster.setVisibility(View.VISIBLE);
        boolean any = false;
        for (Bitmap f : faces) any |= f != null;
        final int count = landscape ? 5 : BuildConfig.LITE ? 6 : ROSTER_TILES;
        final LinearLayout head = new LinearLayout(a);
        head.setGravity(Gravity.CENTER_VERTICAL);
        final TextView title = Ui.text(a, Lang.t(R.string.home_roster_title).toUpperCase(java.util.Locale.ROOT), 10, Ui.GOLD);
        title.setTypeface(Ui.BOLD);
        title.setLetterSpacing(0.16f);
        head.addView(title, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        if (!any) head.addView(Ui.text(a, Lang.t(R.string.home_roster_later), 10.5f, Ui.MUTED));
        roster.addView(head, Ui.matchWidth(0));
        final LinearLayout tiles = new LinearLayout(a);
        for (int i = 0; i < count; i++) {
            final FrameLayout tile = new FrameLayout(a);
            tile.setBackground(new Shapes.Face(a, faces[i], Ui.GOLD2, BuildConfig.LITE ? 0xFF7A5A14 : 0xFF6B5326));
            if (faces[i] == null) {
                final ImageView crest = Ui.crest(a, Ui.GOLD & 0x00FFFFFF | 0x8C000000, 24);
                tile.addView(crest, new FrameLayout.LayoutParams(a.dp(24), a.dp(24), Gravity.CENTER));
            } else if (ArtStore.NEW_WARLORDS.contains(ArtStore.ROSTER.get(i))) {
                final TextView tag = Ui.text(a, Lang.t(R.string.home_roster_new), 7.5f, Ui.ON_ACCENT);
                tag.setTypeface(Ui.BOLD);
                tag.setLetterSpacing(0.1f);
                tag.setGravity(Gravity.CENTER);
                tag.setBackgroundColor(Ui.ACCENT);
                final FrameLayout.LayoutParams tp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM);
                tp.setMargins(a.dp(1), 0, a.dp(1), a.dp(1));
                tile.addView(tag, tp);
            }
            final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, a.dp(50), 1f);
            if (i > 0) p.leftMargin = a.dp(6);
            tiles.addView(tile, p);
        }
        tiles.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS); // decoration only
        roster.addView(tiles, Ui.matchWidth(a.dp(5)));
    }

    // --- the cards ------------------------------------------------------------------------------------------------------

    private void drawCards(String gpu, Recommendation rec) {
        cards.removeAllViews();
        if (BuildConfig.PGO) {
            line(R.drawable.ic_info, Lang.t(R.string.pgo_value) + "\n" + Lang.t(R.string.pgo_sub), Ui.ACCENT_PRESSED, Ui.PENDING_BG,
                    () -> pgoSheet(a));
        }
        if (BuildConfig.LITE) liteCard(gpu, rec);
        else recommendationCard(gpu, rec);
        if (rec != null && rec.warning != null) line(R.drawable.ic_warn, rec.warning, Ui.PENDING, Ui.PENDING_BG, a::openDriverPage);
        final String found = Updater.foundVersion(a);
        if (found != null) updateCard(found);
        if (!BuildConfig.LITE) {
            final android.app.ActivityManager.MemoryInfo m = LauncherActivity.memoryInfo(a);
            if (m != null && LauncherActivity.memoryLow(m)) {
                line(R.drawable.ic_ram, Lang.t(R.string.home_ram_line, GameSource.gb(m.availMem), GameSource.gb(m.totalMem)),
                        Ui.PENDING, Ui.PENDING_BG, this::refresh);
            }
        }
        final int env = AppFiles.hasFileAccess() ? AppFiles.readEnvFile().size() : 0;
        if (env > 0) line(R.drawable.ic_tool, Lang.t(R.string.home_env_line, env), Ui.PENDING, Ui.PENDING_BG, a::openDiagnostics);
    }

    /** Whether the card is hidden for this GPU (its × in the normal edition). */
    private boolean dismissed(String gpu) {
        return gpu != null && gpu.equals(AppFiles.prefs(a).getString(REC_DISMISSED_KEY, null));
    }

    /**
     * The normal edition's card: shown while the settings (AppFiles.recommendedApplied) or the driver (a tested first
     * choice only, and only when the driver in force is not one the table lists as tested here either:
     * Recommendation.driverAcceptable, B4S, 2026-12-11) differ from the table's, unless hidden for this GPU.
     */
    private void recommendationCard(String gpu, Recommendation rec) {
        if (rec == null || gpu.isEmpty() || dismissed(gpu)) return;
        final boolean settingsOff = rec.preset >= 0 && !AppFiles.recommendedApplied(a, gpu);
        final Recommendation.Driver drv = rec.driver();
        final boolean driverOff = drv.kind != Recommendation.Driver.SYSTEM && drv.status == Recommendation.TESTED
                && !rec.driverAcceptable(a);
        if (!settingsOff && !driverOff) return;
        final LinearLayout card = cardBox();
        card.addView(cardTitle(Lang.t(R.string.home_rec_title, gpu), () -> {
            AppFiles.prefs(a).edit().putString(REC_DISMISSED_KEY, gpu).apply();
            refresh();
        }));
        if (settingsOff) {
            final List<String> diffs = diffs(rec);
            final StringBuilder body = new StringBuilder();
            if (!diffs.isEmpty()) body.append(Lang.t(R.string.home_rec_diff, join(diffs))).append(' ');
            body.append(Lang.t(R.string.home_rec_suggest, summary(rec)));
            card.addView(cardBody(body.toString()), Ui.matchWidth(a.dp(2)));
        }
        if (driverOff) {
            card.addView(cardBody(Lang.t(R.string.home_rec_driver, drv.name, Recommendation.statusName(drv.status))),
                    Ui.matchWidth(a.dp(4)));
        }
        final String hint = Recommendation.fpsHint(a);
        if (hint != null) card.addView(cardBody(hint), Ui.matchWidth(a.dp(4)));
        final LinearLayout actions = new LinearLayout(a);
        actions.setGravity(Gravity.CENTER_VERTICAL);
        actions.addView(Ui.chip(a, Lang.t(R.string.common_apply), true, v -> {
            if (!a.busy()) apply(gpu, rec);
        }));
        final TextView details = Ui.text(a, Lang.t(R.string.home_rec_details), 12.5f, Ui.MUTED);
        details.setTypeface(Ui.BOLD);
        details.setPadding(a.dp(12), a.dp(9), a.dp(12), a.dp(9));
        details.setBackground(Ui.focusBox(a, 0, 0, Ui.RADIUS_CONTROL));
        details.setFocusable(true);
        details.setOnClickListener(v -> recommendationSheet(gpu, rec));
        final LinearLayout.LayoutParams dp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        dp.leftMargin = a.dp(6);
        actions.addView(details, dp);
        card.addView(actions, Ui.matchWidth(a.dp(9)));
        addCard(card);
    }

    /**
     * Terapkan (the card, the chip's sheet, the gamepad's Y; FirstRunWizard): the settings (AppFiles.applyRecommended) and,
     * when the table's first driver is tested and not in use, the driver: an installed one it names is chosen; else its
     * download (DriverManager's, one more tap to use it) or the import picker (an entry without a download; faux123 has
     * one since table 4). B4S, 2026-12-11
     * (table 3): not when the driver in force is another one tested on this GPU (Recommendation.driverAcceptable: r10 on
     * a G720, faux123 on a G610); the card does not name the driver then, so Terapkan changes the settings only.
     */
    void apply(String gpu, Recommendation rec) {
        if (rec.preset >= 0 && !AppFiles.recommendedApplied(a, gpu)) AppFiles.applyRecommended(a, gpu);
        final Recommendation.Driver drv = rec.driver();
        Runnable then = null;
        if (drv.status == Recommendation.TESTED && !rec.driverAcceptable(a)) {
            if (drv.kind == Recommendation.Driver.AUTO) {
                AppFiles.prefs(a).edit().putString("driver", AppFiles.DRIVER_AUTO).apply();
            } else if (drv.kind == Recommendation.Driver.REMOTE || drv.kind == Recommendation.Driver.IMPORT) {
                final DriverManager.Installed have = drv.installed();
                if (have != null) {
                    AppFiles.prefs(a).edit().putString("driver", have.value).apply();
                } else if (drv.remote != null) {
                    then = () -> a.downloadDriver(drv.remote);
                } else {
                    then = a::pickDriverZip;
                }
            }
        }
        a.refresh();
        Toast.makeText(a, Lang.t(R.string.home_rec_applied_toast), Toast.LENGTH_SHORT).show();
        if (then != null) then.run();
    }

    /** What applyRecommended would change, the main ones by name (the rest counted). */
    private List<String> diffs(Recommendation rec) {
        final List<String> out = new ArrayList<>();
        final android.content.SharedPreferences p = AppFiles.prefs(a);
        if (AppFiles.presetChoice(a) != rec.preset) out.add(Lang.t(R.string.home_rec_diff_preset, AppFiles.presetName(AppFiles.presetChoice(a))));
        if (p.getBoolean("shadows", AppFiles.SHADOWS_DEFAULT) != rec.shadows) {
            out.add(Lang.t(rec.shadows ? R.string.home_rec_diff_shadows_off : R.string.home_rec_diff_shadows_on));
        }
        if (p.getBoolean(AppFiles.FPS_AUTO_KEY, false)) out.add(Lang.t(R.string.home_rec_diff_fps_auto));
        else if (AppFiles.fpsLockSaved(a) != 30) out.add(Lang.t(R.string.home_rec_diff_fps, AppFiles.fpsLockSaved(a)));
        if (p.getBoolean("game_fps30", false)) out.add(Lang.t(R.string.home_rec_diff_game30));
        if (p.getBoolean("safe_mode", false)) out.add(Lang.t(R.string.home_rec_diff_safe));
        if (BuildConfig.LITE && !AppFiles.liteHud(a)) out.add(Lang.t(R.string.home_rec_diff_hud));
        int more = 0;
        if (AppFiles.texMemChoice(a) != 0) more++;
        if (AppFiles.shadowQualityChoice(a) != 0) more++;
        if (!p.getBoolean("low_latency", true)) more++;
        if (p.getInt("display", AppFiles.DISPLAY_GAME) != AppFiles.DISPLAY_GAME) more++;
        if (p.getBoolean("gsr", false)) more++;
        if (p.getBoolean("framegen", false)) more++;
        if (more > 0) out.add(Lang.t(R.string.home_rec_diff_more, more));
        return out;
    }

    /** "Super Ringan, tanpa bayangan, 30 FPS, Mode aman mati" (Lite: "…, HUD minimal"). */
    static String summary(Recommendation rec) {
        if (BuildConfig.LITE) return Lang.t(R.string.lite_suggestion_line, AppFiles.presetName(rec.preset));
        return Lang.t(rec.shadows ? R.string.home_recommended_summary : R.string.home_recommended_summary_noshadows,
                AppFiles.presetName(rec.preset));
    }

    /** Rincian: every item applyRecommended sets, the driver, Terapkan / Nanti (the old "Setelan disarankan" sheet). */
    void recommendationSheet(String gpu, Recommendation rec) {
        if (rec == null || gpu == null) return;
        final Sheet s = new Sheet(a, Lang.t(R.string.home_rec_title, gpu), Lang.t(BuildConfig.LITE ? R.string.lite_suggestion_sub
                : R.string.home_recommended_sheet_sub, gpu));
        if (rec.preset >= 0) {
            final StringBuilder items = new StringBuilder(Lang.t(rec.shadows ? R.string.home_recommended_item_preset_shadows
                    : R.string.home_recommended_item_preset_noshadows, AppFiles.presetName(rec.preset)));
            items.append('\n').append(Lang.t(R.string.home_recommended_item_fps));
            if (BuildConfig.LITE) {
                items.append('\n').append(Lang.t(R.string.lite_suggestion_item_hud))
                        .append('\n').append(Lang.t(R.string.lite_suggestion_item_tex_safe))
                        .append('\n').append(Lang.t(R.string.lite_suggestion_item_image_latency));
            } else {
                items.append('\n').append(Lang.t(R.string.home_recommended_item_tex))
                        .append('\n').append(Lang.t(R.string.home_recommended_item_safe))
                        .append('\n').append(Lang.t(R.string.home_recommended_item_latency));
            }
            s.paragraph(items.toString());
        }
        final Recommendation.Driver drv = rec.driver();
        final Recommendation.Driver ok = rec.acceptedDriver(a); // B4S, 2026-12-11: or another one tested on this GPU
        if (ok != null && ok != drv) {
            s.step("✓", Lang.t(R.string.home_rec_driver_in_use, ok.name, Recommendation.statusName(ok.status)), ok.note);
        } else {
            s.step(ok != null ? "✓" : "›", Lang.t(R.string.home_rec_driver, drv.name, Recommendation.statusName(drv.status)), drv.note);
        }
        if (rec.warning != null) s.warning(Lang.t(R.string.home_chip_driver), rec.warning);
        s.paragraph(Lang.t(R.string.home_recommended_before_play));
        s.action(Lang.t(R.string.common_apply), null, true, false, () -> apply(gpu, rec));
        s.action(Lang.t(R.string.common_later), null, false, false, null).show();
    }

    /**
     * B4S Lite's card (LiteEdition's tips, folded in): the suggested settings (Terapkan while they differ), the driver,
     * the other apps with the RAM free now, the 30 FPS cap; hidden with its × (LiteEdition.TIPS_KEY; Lanjutan shows it).
     */
    private void liteCard(String gpu, Recommendation rec) {
        if (!LiteEdition.tipsShown(a)) return;
        final LinearLayout card = cardBox();
        card.addView(cardTitle(gpu != null && !gpu.isEmpty() ? Lang.t(R.string.home_rec_title, gpu) : Lang.t(R.string.lite_tips_caption), () -> {
            AppFiles.prefs(a).edit().putBoolean(LiteEdition.TIPS_KEY, false).apply();
            Toast.makeText(a, Lang.t(R.string.lite_tips_hidden), Toast.LENGTH_LONG).show();
            refresh();
        }));
        if (rec != null && rec.preset >= 0) {
            final boolean applied = AppFiles.recommendedApplied(a, gpu);
            tip(card, R.drawable.ic_graphics, Lang.t(applied ? R.string.home_rec_applied : R.string.home_rec_suggest, summary(rec)),
                    applied ? Ui.SUCCESS : Ui.SECONDARY, applied ? null : Ui.chip(a, Lang.t(R.string.common_apply), true, v -> {
                        if (!a.busy()) apply(gpu, rec);
                    }));
        }
        if (rec != null && gpu != null && !gpu.isEmpty()) {
            // B4S, 2026-12-11 (table 3): "sesuai saran" on the first entry or another one tested on this GPU, named as it is.
            final Recommendation.Driver ok = rec.acceptedDriver(a);
            final boolean inUse = ok != null;
            final Recommendation.Driver drv = inUse ? ok : rec.driver();
            tip(card, R.drawable.ic_gpu, Lang.t(inUse ? R.string.home_rec_driver_in_use : R.string.home_rec_driver, drv.name,
                    Recommendation.statusName(drv.status)) + (drv.note != null && !inUse ? "\n" + drv.note : ""),
                    inUse ? Ui.SUCCESS : Ui.SECONDARY, inUse ? null : Ui.chip(a, Lang.t(R.string.lite_tip_driver_download), false,
                            v -> a.openDriverPage()));
        }
        final android.app.ActivityManager.MemoryInfo m = LauncherActivity.memoryInfo(a);
        final boolean low = m != null && LauncherActivity.memoryLow(m);
        tip(card, R.drawable.ic_ram, Lang.t(R.string.lite_tip_close_apps_title) + "\n" + (m != null
                ? Lang.t(R.string.lite_tip_close_apps_ram, GameSource.gb(m.availMem), GameSource.gb(m.totalMem)) + " " : "")
                + Lang.t(R.string.lite_tip_close_apps_body), low ? Ui.PENDING : Ui.SECONDARY, null);
        // B4S, 2026-12-09 (custom FPS lock): 30 or under (20, 25: steady on phones that cannot hold 30) is fine here.
        final int lock = AppFiles.fpsLockSaved(a);
        final boolean fps30 = lock <= 30 && !AppFiles.gameFps30(a);
        if (!fps30) {
            tip(card, R.drawable.ic_performance, Lang.t(R.string.lite_tip_fps_title) + "\n" + (AppFiles.gameFps30(a)
                    ? Lang.t(R.string.lite_tip_fps_now_game30) : Lang.t(R.string.lite_tip_fps_now, lock)), Ui.PENDING,
                    Ui.chip(a, Lang.t(R.string.lite_tip_fps_reset), true, v -> {
                        AppFiles.setFpsLock(a, 30);
                        AppFiles.prefs(a).edit().putBoolean("game_fps30", false).apply();
                        a.refresh();
                        a.settingChangedNeedsRestart(Lang.t(R.string.lite_setting_fps_limit));
                    }));
        }
        addCard(card);
    }

    /** One tip in a card: an icon, its text (a first line bright when there are two), a button under it (may be null). */
    private void tip(LinearLayout card, int icon, String text, int color, View action) {
        final LinearLayout row = new LinearLayout(a);
        row.setPadding(0, a.dp(9), 0, 0);
        final LinearLayout.LayoutParams ip = new LinearLayout.LayoutParams(a.dp(16), a.dp(16));
        ip.topMargin = a.dp(2);
        ip.rightMargin = a.dp(10);
        row.addView(Ui.icon(a, icon, Ui.GOLD, 16), ip);
        final LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        final int cut = text.indexOf('\n');
        final TextView t = Ui.text(a, cut > 0 ? text.substring(0, cut) : text, 12.5f, cut > 0 ? Ui.TEXT : color);
        if (cut > 0) t.setTypeface(Ui.MEDIUM);
        words.addView(t);
        if (cut > 0) words.addView(Ui.text(a, text.substring(cut + 1), 12, color), Ui.matchWidth(a.dp(1)));
        if (action != null) {
            final LinearLayout.LayoutParams bp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            bp.topMargin = a.dp(7);
            words.addView(action, bp);
        }
        row.addView(words, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        card.addView(row, Ui.matchWidth(0));
    }

    /** The update notice: a gold title, a line under it; a tap checks again and shows what is new. */
    private void updateCard(String found) {
        final LinearLayout card = cardBox();
        card.setOrientation(LinearLayout.HORIZONTAL);
        card.setGravity(Gravity.CENTER_VERTICAL);
        final LinearLayout.LayoutParams ip = new LinearLayout.LayoutParams(a.dp(18), a.dp(18));
        ip.rightMargin = a.dp(10);
        card.addView(Ui.icon(a, R.drawable.ic_up, Ui.ACCENT_PRESSED, 18), ip);
        final LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        final TextView title = Ui.text(a, Lang.t(R.string.lite_update_title, found), 13.5f, Ui.ACCENT_PRESSED);
        title.setTypeface(Ui.BOLD);
        words.addView(title);
        words.addView(Ui.text(a, Lang.t(R.string.home_update_sub), 12, Ui.SECONDARY));
        card.addView(words, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        card.addView(Ui.text(a, "›", 18, Ui.MUTED));
        card.setBackground(Ui.panelTouch(a, Ui.RADIUS_CARD));
        card.setFocusable(true);
        card.setClickable(true);
        card.setOnClickListener(v -> {
            if (!a.busy()) a.updates().checkNow();
        });
        addCard(card);
    }

    /** A warning line: an icon and text on a tinted fill (no outline); a tap runs `tap`. */
    private void line(int icon, String text, int color, int fill, Runnable tap) {
        final LinearLayout row = new LinearLayout(a);
        row.setPadding(a.dp(12), a.dp(9), a.dp(12), a.dp(9));
        row.setBackground(Ui.focusBox(a, fill, 0, Ui.RADIUS_CARD));
        final LinearLayout.LayoutParams ip = new LinearLayout.LayoutParams(a.dp(16), a.dp(16));
        ip.topMargin = a.dp(1);
        ip.rightMargin = a.dp(9);
        row.addView(Ui.icon(a, icon, color, 16), ip);
        row.addView(Ui.text(a, text, 12, color), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        row.setFocusable(true);
        row.setClickable(true);
        row.setOnClickListener(v -> {
            if (!a.busy()) tap.run();
        });
        addCard(row);
    }

    private LinearLayout cardBox() {
        final LinearLayout card = Ui.card(a);
        card.setPadding(a.dp(14), a.dp(10), a.dp(10), a.dp(13));
        return card;
    }

    /** A card's title (bold) with a × that runs `close`. */
    private LinearLayout cardTitle(String title, Runnable close) {
        final LinearLayout head = new LinearLayout(a);
        head.setGravity(Gravity.CENTER_VERTICAL);
        final TextView t = Ui.text(a, title, 13.5f, Ui.TEXT);
        t.setTypeface(Ui.BOLD);
        head.addView(t, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final ImageView x = Ui.icon(a, R.drawable.ic_x, Ui.MUTED, 16);
        x.setPadding(a.dp(9), a.dp(9), a.dp(9), a.dp(9));
        x.setBackground(Ui.focusBox(a, 0, 0, Ui.RADIUS_PILL));
        x.setFocusable(true);
        x.setContentDescription(Lang.t(BuildConfig.LITE ? R.string.lite_tips_hide : R.string.home_rec_dismiss));
        x.setOnClickListener(v -> close.run());
        head.addView(x, new LinearLayout.LayoutParams(a.dp(36), a.dp(36)));
        return head;
    }

    private TextView cardBody(String text) {
        return Ui.text(a, text, 12, Ui.SECONDARY);
    }

    private void addCard(View card) {
        cards.addView(card, Ui.matchWidth(cards.getChildCount() > 0 ? a.dp(9) : a.dp(5)));
    }

    private static String join(List<String> items) {
        return TextUtils.join(", ", items);
    }

    /** B4S, 2026-12-10: what the PGO profiling build (BuildConfig.PGO) is, for its line on Beranda. */
    static void pgoSheet(LauncherActivity a) {
        new Sheet(a, Lang.t(R.string.pgo_label), Lang.t(R.string.pgo_value)).paragraph(Lang.t(R.string.pgo_sheet_body))
                .action(Lang.t(R.string.common_ok), null, true, false, null).show();
    }

    // --- the pictures -----------------------------------------------------------------------------------------------------

    /**
     * The art slots (ArtStore: the player's own game data, made at prepare time; the sce_sys copies before that), looked
     * for again only when ArtStore.stamp or the chosen files changed (ArtStore.listen makes LauncherActivity refresh when
     * pictures are made or deleted), decoded off the main thread. The bitmaps are ArtStore's (shared, never recycled).
     */
    private void loadArt() {
        final String key = artKey();
        if (key.equals(artKey) || artBusy) return;
        artBusy = true;
        new Thread(() -> {
            final Bitmap back = ArtStore.get(a, ArtStore.SLOT_HERO);
            final Bitmap mark = back != null ? ArtStore.get(a, ArtStore.SLOT_LOGO) : null;
            final float scrimAlpha = ArtStore.scrim(a, ArtStore.SLOT_HERO);
            final Bitmap[] got = new Bitmap[ROSTER_TILES];
            for (int i = 0; i < ROSTER_TILES; i++) got[i] = ArtStore.get(a, ArtStore.face(ArtStore.ROSTER.get(i)));
            final String done = artKey();
            a.runOnUiThread(() -> {
                artBusy = false;
                artKey = done;
                heroScrimAlpha = scrimAlpha;
                layoutHeroPieces();
                showArt(back, mark);
                faces = got;
                drawRoster();
            });
        }, "b4s:art").start();
    }

    private void showArt(Bitmap back, Bitmap mark) {
        final boolean art = back != null;
        heroArt.setImageBitmap(back);
        heroArt.setVisibility(art ? View.VISIBLE : View.GONE);
        heroScrim.setVisibility(art ? View.VISIBLE : View.GONE);
        heroFallback.setVisibility(art ? View.GONE : View.VISIBLE);
        logo.setImageBitmap(mark);
        logo.setVisibility(art && mark != null ? View.VISIBLE : View.GONE);
        wordmark.setVisibility(art && mark == null ? View.VISIBLE : View.GONE);
    }

    private String artKey() {
        final GameSource s = GameSource.load(a);
        return s.signature() + "|" + s.kind() + "|" + AppFiles.hasFileAccess() + "|" + ArtStore.stamp(a);
    }

    // --- the hero's pieces -----------------------------------------------------------------------------------------------

    /**
     * Without art: the kozane band, our emblem in a gold-ringed medallion, the wordmark. B4S, 2026-12-11 (agent LOGO): the
     * emblem (Ui.emblem, the launcher icon's kabuto; Lite's with its "lite" banner) in its own colours, was the gold-tinted
     * crest; 84 dp across, 5 dp inside the inner gold ring (94 dp).
     */
    private View fallbackHero() {
        final FrameLayout f = new FrameLayout(a);
        final View band = new View(a);
        band.setBackground(Ui.kozane(a));
        f.addView(band, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(120), Gravity.TOP));
        final LinearLayout center = column();
        center.setGravity(Gravity.CENTER);
        final FrameLayout medal = new FrameLayout(a);
        final GradientDrawable outer = new GradientDrawable();
        outer.setShape(GradientDrawable.OVAL);
        outer.setColor(Ui.BG);
        outer.setStroke(a.dp(1), Ui.GOLD & 0x00FFFFFF | 0x8C000000);
        final GradientDrawable inner = new GradientDrawable();
        inner.setShape(GradientDrawable.OVAL);
        inner.setGradientType(GradientDrawable.RADIAL_GRADIENT);
        inner.setColors(new int[] {0xFF1A1214, Ui.BG});
        inner.setGradientRadius(a.dp(60));
        inner.setStroke(a.dp(1), Ui.GOLD);
        final LayerDrawable rings = new LayerDrawable(new android.graphics.drawable.Drawable[] {outer, inner});
        rings.setLayerInset(1, a.dp(6), a.dp(6), a.dp(6), a.dp(6));
        medal.setBackground(rings);
        medal.addView(Ui.emblem(a, 84), new FrameLayout.LayoutParams(a.dp(84), a.dp(84), Gravity.CENTER));
        center.addView(medal, new LinearLayout.LayoutParams(a.dp(106), a.dp(106)));
        center.addView(wordmark(true), Ui.matchWidth(a.dp(8)));
        f.addView(center, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
                Gravity.CENTER));
        return f;
    }

    /**
     * The app's name in the display face (the logo slot's fallback); `small`: under the medallion. B4S, 2026-12-11 (owner:
     * the app is now "Basara 4 Sumeragi", was "B4S" over "Sengoku Basara 4 Sumeragi"): "BASARA 4" large, "SUMERAGI" (Lite:
     * "SUMERAGI LITE") spaced in gold under it, as the game's own logo stacks them. Both lines span the hero less a 16 dp
     * margin and take a smaller size where it is narrower than they are (Ui.oneLine; the landscape hero is 45 % of the page
     * beside the rail), never wrapped or cut. At full size "BASARA 4" is 245 dp wide (32 sp: 178), "SUMERAGI LITE" 232
     * (14 sp: 171), so a 360 dp portrait hero shows both at full size.
     */
    private LinearLayout wordmark(boolean small) {
        final LinearLayout w = column();
        w.setPadding(a.dp(16), 0, a.dp(16), 0);
        final TextView name = Ui.oneLine(Ui.display(a, "BASARA 4", small ? 32 : 44, Ui.TEXT), small ? 20 : 24, small ? 32 : 44);
        name.setGravity(Gravity.CENTER_HORIZONTAL);
        name.setShadowLayer(a.dp(6), 0, a.dp(2), 0xE6000000);
        name.setIncludeFontPadding(false);
        w.addView(name, Ui.matchWidth(0));
        final TextView sub = Ui.display(a, BuildConfig.LITE ? "SUMERAGI LITE" : "SUMERAGI", small ? 14 : 19, Ui.GOLD2);
        sub.setLetterSpacing(0.24f);
        Ui.oneLine(sub, small ? 9 : 10, small ? 14 : 19);
        sub.setGravity(Gravity.CENTER_HORIZONTAL);
        sub.setShadowLayer(a.dp(4), 0, a.dp(1), 0xE6000000);
        w.addView(sub, Ui.matchWidth(0));
        final TextView ver = Ui.text(a, Lang.t(R.string.home_wordmark_sub, BuildConfig.VERSION_NAME).toUpperCase(java.util.Locale.ROOT),
                10, Ui.MUTED);
        ver.setLetterSpacing(0.12f);
        w.addView(ver);
        return w;
    }

    /**
     * B4S, 2026-12-10 (dev14): the language chip: a globe, then "ID / EN" with the one in force bright; a tap opens
     * Bahasa / Language's three choices (LauncherActivity.languageSheet).
     */
    static View languageChip(LauncherActivity a) {
        final LinearLayout chip = new LinearLayout(a);
        chip.setGravity(Gravity.CENTER_VERTICAL);
        chip.setPadding(a.dp(11), a.dp(6), a.dp(13), a.dp(6));
        chip.setMinimumHeight(a.dp(40));
        chip.setBackground(Ui.focusBox(a, 0xC00C0A0B, 0, Ui.RADIUS_PILL));
        chip.addView(Ui.icon(a, R.drawable.ic_globe, Ui.GOLD2, 16));
        final boolean english = Lang.english();
        final String[] codes = {"ID", "/", "EN"};
        for (int i = 0; i < codes.length; i++) {
            final boolean on = i != 1 && (i == 2) == english;
            final TextView t = Ui.text(a, codes[i], 12.5f, on ? Ui.TEXT : Ui.MUTED);
            t.setTypeface(on ? Ui.BOLD : Ui.MEDIUM);
            final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            p.leftMargin = a.dp(i == 0 ? 7 : 4);
            chip.addView(t, p);
        }
        chip.setContentDescription(Lang.t(R.string.set_adv_language_title));
        chip.setFocusable(true);
        chip.setClickable(true);
        chip.setOnClickListener(v -> a.languageSheet());
        return chip;
    }

    // --- pieces -----------------------------------------------------------------------------------------------------------

    private static FrameLayout.LayoutParams matchParent() {
        return new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
    }

    private static void add(LinearLayout column, View v, int topPx) {
        column.addView(v, Ui.matchWidth(topPx));
    }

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

    static void detach(View v) {
        if (v.getParent() instanceof ViewGroup) ((ViewGroup) v.getParent()).removeView(v);
    }
}
