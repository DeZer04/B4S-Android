package io.github.dezer04.b4s;

import android.graphics.Bitmap;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.util.Locale;

import io.github.dezer04.b4s.pkg.GamePreparer;

/**
 * Beranda, the launcher's first page (laid out like the sibling port's start screen, U3Wii-Android): the game's
 * art as a large header (GameArt: read at run time from the player's own files, never in the APK), Main and
 * Main Ulang with the one-line state LauncherActivity.refresh writes, and a status block: the game files, the
 * GPU driver, the graphics preset, the memory available now and the app's version. A tap on a status row opens
 * its place in Pengaturan.
 *
 * The views are made once and only moved between the portrait and landscape layouts (view), so the state
 * LauncherActivity keeps in them survives a turn of the phone.
 * B4S, 2026-12-09: in B4S Lite (BuildConfig.LITE) LiteEdition lays them out instead: a LITE pill on the header, a short
 * status, the update notice and a tips card for weak phones; the status block's details are in Pengaturan.
 */
final class HomePage {
    private final LauncherActivity a;
    private final FrameLayout art;
    private final ImageView backdrop, icon;
    private final TextView author;
    final LinearLayout primary, restart;
    /** B4S, 2026-12-09: Saweria under Main (LauncherActivity.saweriaButton), as on the Utage port's first screen. */
    private final LinearLayout support;
    final TextView status;
    private final LinearLayout info, infoRows;
    private final TextView log;
    /** What the pictures were last looked for with (the chosen files, file access); null: not yet. */
    private String artKey;
    private boolean artBusy;
    /** B4S, 2026-12-09: B4S Lite's Beranda (LiteEdition: compact status, tips), only in the lite flavor. */
    private LiteEdition lite;

    HomePage(LauncherActivity activity) {
        a = activity;
        // The header: the backdrop, a scrim so the title reads on any picture, the icon and the title.
        art = new FrameLayout(a) {
            @Override
            protected void onMeasure(int widthSpec, int heightSpec) {
                // 16:9 like pic1.png, at most 45 % of the screen's height (landscape keeps room for Main).
                final int w = MeasureSpec.getSize(widthSpec);
                final int h = Math.min(w * 9 / 16, Math.round(getResources().getDisplayMetrics().heightPixels * 0.45f));
                super.onMeasure(widthSpec, MeasureSpec.makeMeasureSpec(h, MeasureSpec.EXACTLY));
            }
        };
        art.setBackground(Ui.box(a, Ui.CARD, Ui.BORDER, Ui.RADIUS_WINDOW));
        art.setClipToOutline(true);
        art.setElevation(a.dp(6));
        backdrop = new ImageView(a);
        backdrop.setScaleType(ImageView.ScaleType.CENTER_CROP);
        // The stand-in as the background (drawn to the view's own bounds), the picture over it once read.
        backdrop.setBackground(GameArt.placeholder(a));
        art.addView(backdrop, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        final View scrim = new View(a);
        scrim.setBackground(new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, new int[] {0x000C0D11, 0x590C0D11, 0xE60C0D11}));
        art.addView(scrim, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        final LinearLayout title = new LinearLayout(a);
        title.setGravity(Gravity.CENTER_VERTICAL);
        title.setPadding(a.dp(16), 0, a.dp(16), a.dp(14));
        icon = new ImageView(a);
        icon.setScaleType(ImageView.ScaleType.CENTER_CROP);
        icon.setClipToOutline(true);
        icon.setBackground(Ui.box(a, Ui.RAISED, Ui.BORDER_STRONG, Ui.RADIUS_CARD));
        showMark();
        title.addView(icon, new LinearLayout.LayoutParams(a.dp(60), a.dp(60)));
        final LinearLayout names = new LinearLayout(a);
        names.setOrientation(LinearLayout.VERTICAL);
        final TextView name = Ui.text(a, "Sengoku Basara 4 Sumeragi", 19, Ui.TEXT);
        name.setTypeface(Typeface.DEFAULT_BOLD);
        name.setShadowLayer(a.dp(4), 0, 0, 0xCC000000);
        if (BuildConfig.LITE) names.addView(LiteEdition.badge(a)); // B4S, 2026-12-09: B4S Lite's gold LITE pill over the name
        names.addView(name);
        final TextView sub = Ui.text(a, (BuildConfig.LITE ? "B4S Lite" : "戦国BASARA4 皇") + "  ·  PS4 " + AppFiles.TITLE_ID
                + "  ·  update 01.02", 12, Ui.SECONDARY);
        sub.setShadowLayer(a.dp(3), 0, 0, 0xCC000000);
        names.addView(sub);
        final LinearLayout.LayoutParams np = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        np.leftMargin = a.dp(12);
        title.addView(names, np);
        art.addView(title, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM));

        author = Ui.text(a, "Port Android oleh DeZer04", 13, Ui.ACCENT);
        author.setTypeface(Typeface.DEFAULT_BOLD);
        author.setGravity(Gravity.CENTER);
        author.setOnClickListener(v -> a.showTab(LauncherActivity.TAB_ABOUT));
        // Main: the big button (its label and what it does follow the state: LauncherActivity.refresh, onPrimary).
        primary = Ui.button(a, R.drawable.ic_play, "Main", Ui.PRIMARY, v -> a.onPrimary());
        primary.setMinimumHeight(a.dp(54));
        Ui.label(primary).setTextSize(17);
        Ui.label(primary).setTypeface(Typeface.DEFAULT_BOLD);
        restart = Ui.button(a, "Main Ulang", Ui.PLAIN, v -> a.confirmRestart());
        restart.setVisibility(View.GONE);
        support = LauncherActivity.saweriaButton(a);
        status = Ui.text(a, "", 13, Ui.SECONDARY);
        status.setGravity(Gravity.CENTER);

        info = Ui.card(a);
        final TextView caption = Ui.caption(a, "Status");
        caption.setPadding(0, 0, 0, a.dp(4));
        info.addView(caption);
        infoRows = new LinearLayout(a);
        infoRows.setOrientation(LinearLayout.VERTICAL);
        info.addView(infoRows, Ui.matchWidth(0));
        log = Ui.text(a, "Ada masalah? Kirim Log", 12.5f, Ui.MUTED);
        log.setGravity(Gravity.CENTER);
        log.setPadding(0, a.dp(10), 0, a.dp(4));
        log.setOnClickListener(v -> LogShare.share(a));
        if (BuildConfig.LITE) lite = new LiteEdition(a, art, author, primary, restart, support, status, log);
    }

    /**
     * The page for the phone's shape. Portrait: one column (header, Main, status block). Landscape: the header
     * and Main on the left, the status block beside them; each side scrolls on its own.
     */
    View view(boolean landscape) {
        for (View v : new View[] {art, author, primary, restart, support, status, info, log}) detach(v);
        if (BuildConfig.LITE) return lite.view(landscape); // B4S, 2026-12-09: no status block in B4S Lite (LiteEdition)
        final int width = a.getResources().getDisplayMetrics().widthPixels;
        if (!landscape) {
            final LinearLayout column = column();
            final int w = Math.min(a.dp(520), width - a.dp(32));
            column.addView(art, new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT));
            addActions(column, w);
            final LinearLayout.LayoutParams ip = new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT);
            ip.topMargin = a.dp(14);
            column.addView(info, ip);
            column.addView(log, new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT));
            return scroll(column);
        }
        final LinearLayout row = new LinearLayout(a);
        final LinearLayout left = column();
        left.addView(art, Ui.matchWidth(0));
        addActions(left, ViewGroup.LayoutParams.MATCH_PARENT);
        row.addView(scroll(left), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f));
        final LinearLayout right = column();
        right.addView(info, Ui.matchWidth(0));
        right.addView(log, Ui.matchWidth(0));
        final LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f);
        rp.leftMargin = a.dp(18);
        row.addView(scroll(right), rp);
        return row;
    }

    private void addActions(LinearLayout column, int w) {
        final LinearLayout.LayoutParams ap = new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT);
        ap.topMargin = a.dp(12);
        column.addView(author, ap);
        final LinearLayout.LayoutParams pp = new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT);
        pp.topMargin = a.dp(12);
        column.addView(primary, pp);
        final LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT);
        rp.topMargin = a.dp(8);
        column.addView(restart, rp);
        final LinearLayout.LayoutParams wp = new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT);
        wp.topMargin = a.dp(8);
        column.addView(support, wp);
        final LinearLayout.LayoutParams sp = new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT);
        sp.topMargin = a.dp(10);
        column.addView(status, sp);
    }

    /** The pictures (when the chosen files changed) and the status block again. */
    void refresh() {
        loadArt();
        final LauncherActivity.State st = a.state();
        // Main's icon follows what it does now (its label is LauncherActivity.refresh's): play, choose files, prepare.
        ((ImageView) primary.getChildAt(0)).setImageResource(st == LauncherActivity.State.READY ? R.drawable.ic_play
                : st == LauncherActivity.State.NEEDS_PREPARE ? R.drawable.ic_tool : R.drawable.ic_folder);
        if (BuildConfig.LITE) { // B4S, 2026-12-09: B4S Lite's short status and tips instead of the block (LiteEdition)
            lite.refresh();
            return;
        }
        infoRows.removeAllViews();
        updateRow();
        gameRow(st);
        driverRow();
        recommendedRow();
        presetRow();
        memoryRow();
        versionRow();
    }

    // --- the status block ------------------------------------------------------------------------------

    /**
     * B4S, 2026-12-08 (Updater): a newer release the last check found (the quiet one when the launcher opens, or Cek
     * Update), first in the block until it is installed; a tap checks again and shows what is new.
     */
    private void updateRow() {
        final String found = Updater.foundVersion(a);
        if (found == null) return;
        infoRow(R.drawable.ic_download, "Update aplikasi", "Tersedia " + found,
                "Ketuk untuk melihat yang baru dan memasang. Setelan dan save tetap ada.", Ui.ACCENT_PRESSED,
                () -> a.updates().checkNow());
    }

    private void gameRow(LauncherActivity.State st) {
        final GameSource s = GameSource.load(a);
        String value, sub;
        switch (st == LauncherActivity.State.NO_ACCESS ? GameSource.Kind.NONE : s.kind()) {
            case FOLDER:
                value = "Folder " + AppFiles.TITLE_ID + " (" + AppFiles.folderDir(a) + ")";
                sub = st == LauncherActivity.State.READY ? "Siap · boot-linked.bin sudah ada" : "boot-linked.bin perlu dibuat";
                break;
            case PACKAGES:
                final int dlc = s.dlc().size();
                value = ".pkg: game dasar " + (s.base() != null ? "✓" : "✗") + "  ·  update "
                        + (s.update() != null ? s.update().version + " ✓" : "01.02 ✗") + (dlc > 0 ? "  ·  DLC " + dlc : "");
                sub = st == LauncherActivity.State.READY ? (s.mode == GamePreparer.MODE_READ ? "Siap · dibaca langsung dari .pkg"
                        : "Siap · hasil ekstrak di " + AppFiles.gameDir())
                        : s.base() == null || s.update() == null ? "Game dasar dan update 01.02 wajib" : "Belum disiapkan";
                break;
            default:
                value = st == LauncherActivity.State.NO_ACCESS ? "Izin akses file belum diberikan" : "Belum dipilih";
                sub = "File .pkg game milikmu: game dasar " + AppFiles.TITLE_ID + " + update 01.02";
        }
        infoRow(R.drawable.ic_folder, "File game", value, sub, st == LauncherActivity.State.READY ? Ui.SUCCESS : Ui.PENDING,
                () -> a.openSettings(SettingsMenu.DATA));
    }

    private void driverRow() {
        // The GPU's name comes from a GLES query the launcher makes once off the main thread; until then the
        // driver "Otomatis" resolves to is not known yet (effectiveDriver would query it here).
        final String gpu = AppFiles.prefs(a).getString("gpu_name", null);
        final String choice = AppFiles.driverChoice(a);
        String value;
        if (gpu == null && AppFiles.DRIVER_AUTO.equals(choice)) {
            value = "Memeriksa GPU…";
        } else {
            final String used = AppFiles.effectiveDriver(a);
            if (AppFiles.DRIVER_BUNDLED.equals(used)) {
                value = "Turnip bawaan aplikasi";
            } else if (AppFiles.DRIVER_SYSTEM.equals(used)) {
                value = "Driver bawaan HP";
            } else {
                final DriverManager.Installed d = AppFiles.hasFileAccess() ? DriverManager.find(used) : null;
                value = d != null ? d.label() : "Driver custom tidak ada lagi (cadangan dipakai)";
            }
        }
        final String sub = (AppFiles.DRIVER_AUTO.equals(choice) ? "Otomatis" : "Dipilih sendiri")
                + (gpu != null && !gpu.isEmpty() ? " · " + gpu : "");
        infoRow(R.drawable.ic_gpu, "Driver GPU", value, sub, Ui.TEXT, () -> a.openSettings(SettingsMenu.DRIVER));
    }

    /**
     * B4S, 2026-12-07: when this GPU has suggested settings (AppFiles.recommendedPreset) that are not the saved
     * ones, a row that lists them in a sheet and applies them in one tap (AppFiles.applyRecommended).
     */
    private void recommendedRow() {
        final String gpu = AppFiles.prefs(a).getString("gpu_name", null);
        final int preset = AppFiles.recommendedPreset(gpu);
        if (preset < 0 || AppFiles.recommendedApplied(a, gpu)) return;
        final boolean shadows = AppFiles.recommendedShadows(gpu);
        final String summary = AppFiles.presetName(preset) + (shadows ? "" : ", tanpa bayangan") + ", 30 FPS, Mode aman mati";
        infoRow(R.drawable.ic_performance, "Setelan disarankan", "Untuk " + gpu + ": " + summary,
                "Setelanmu sekarang berbeda. Ketuk untuk melihat dan menerapkan.", Ui.PENDING,
                () -> new Sheet(a, "Setelan disarankan", "Untuk " + gpu + ": paling lancar tanpa stutter.")
                        .paragraph("\u2022 Preset " + AppFiles.presetName(preset) + (shadows ? ", bayangan aktif" : ", bayangan mati")
                                + "\n\u2022 Kualitas tekstur Otomatis (hemat memori di HP yang butuh)"
                                + "\n\u2022 Batas FPS 30, Mode 30 fps bawaan game mati (tidak slow-mo)"
                                + "\n\u2022 Mode aman mati (kode native, jauh lebih cepat)"
                                + "\n\u2022 Mode latensi rendah aktif, gambar seukuran game, tanpa penajam dan frame generation")
                        .paragraph("Sebelum main: restart HP atau tutup aplikasi lain supaya RAM lega.")
                        .action("Terapkan", null, true, false, () -> {
                            AppFiles.applyRecommended(a, gpu);
                            refresh();
                        })
                        .action("Nanti", null, false, false, null).show());
    }

    private void presetRow() {
        final int forced = AppFiles.presetFromEnv();
        final int preset = AppFiles.preset(a);
        String value = AppFiles.presetName(preset);
        if (preset == AppFiles.PRESET_CUSTOM) value += " · " + Lang.t(AppFiles.PATCH_NAMES[AppFiles.patchChoice(a)]);
        // B4S, 2026-12-07 (agent SHADOW): "Batas FPS" 30 / 60 and "Bayangan" (AppFiles.frameCap, AppFiles.shadows).
        final StringBuilder sub = new StringBuilder(AppFiles.gameFps30(a) ? "Mode 30 fps bawaan game"
                : "Batas " + AppFiles.frameCap(a) + " FPS");
        if (!AppFiles.shadows(a)) sub.append(" · tanpa bayangan");
        sub.append(" · layar ").append(Lang.t(AppFiles.DISPLAY_NAMES[AppFiles.display(a)]));
        if (AppFiles.imageSharpener(a)) sub.append(" · Penajam GSR");
        if (FrameGenSetting.active(a)) sub.append(" · Frame generation");
        if (forced >= 0) sub.append("\nenv.txt (B4S_PRESET) memakai ").append(AppFiles.presetName(forced));
        if (AppFiles.readEnvFile().containsKey("B4S_DISPLAY")) sub.append("\nenv.txt (B4S_DISPLAY) mengatur resolusi layar");
        infoRow(R.drawable.ic_graphics, "Preset grafis", value, sub.toString(), forced >= 0 ? Ui.PENDING : Ui.TEXT,
                () -> a.openSettings(SettingsMenu.GRAPHICS));
    }

    /** The memory free now, with the same test as the notice before Main (LauncherActivity.memoryLow). */
    private void memoryRow() {
        final android.app.ActivityManager.MemoryInfo m = LauncherActivity.memoryInfo(a);
        if (m == null) return;
        final boolean low = LauncherActivity.memoryLow(m);
        infoRow(R.drawable.ic_performance, "RAM tersedia", GameSource.gb(m.availMem) + " dari " + GameSource.gb(m.totalMem),
                low ? "Kurang dari 3 GB" + (m.lowMemory ? " (sistem kekurangan memori)" : "")
                        + ": tutup aplikasi lain dulu supaya battle tidak patah-patah" : "Cukup untuk main",
                low ? Ui.PENDING : Ui.SUCCESS, this::refresh); // a tap reads it again
    }

    private void versionRow() {
        final File recomp = new File(a.getApplicationInfo().nativeLibraryDir, "librecomp.so");
        final String sub = (recomp.isFile() ? String.format(Locale.ROOT, "Kode game native: librecomp.so, %d MB",
                Math.round(recomp.length() / 1e6)) : "Tanpa librecomp.so: semua kode game lewat FEX")
                + (AppFiles.safeMode(a) ? " · Mode aman aktif" : "");
        infoRow(R.drawable.ic_info, "Versi aplikasi", "B4S-Android v" + BuildConfig.VERSION_NAME + " (build "
                + BuildConfig.VERSION_CODE + ")", sub, Ui.TEXT, () -> a.showTab(LauncherActivity.TAB_ABOUT));
    }

    /** An icon, a label, the value (in `color` when it says whether things are in order) and a line under it. */
    private void infoRow(int iconRes, String label, String value, String sub, int color, Runnable tap) {
        final LinearLayout row = new LinearLayout(a);
        row.setGravity(Gravity.TOP);
        row.setPadding(a.dp(8), a.dp(8), a.dp(8), a.dp(8));
        row.setBackground(Ui.touchBox(a, 0, 0, Ui.RADIUS_CONTROL));
        final View mark = Ui.icon(a, iconRes, Ui.SECONDARY, 18);
        final LinearLayout.LayoutParams mp = new LinearLayout.LayoutParams(a.dp(18), a.dp(18));
        mp.topMargin = a.dp(1);
        mp.rightMargin = a.dp(12);
        row.addView(mark, mp);
        final LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        words.addView(Ui.text(a, label, 11.5f, Ui.MUTED));
        final TextView v = Ui.text(a, value, 14, color == Ui.SUCCESS ? Ui.TEXT : color);
        v.setTypeface(Ui.MEDIUM);
        words.addView(v);
        if (sub != null) words.addView(Ui.text(a, sub, 12, color == Ui.SUCCESS ? Ui.SUCCESS : Ui.MUTED));
        row.addView(words, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final TextView more = Ui.text(a, "›", 18, Ui.MUTED);
        row.addView(more);
        row.setClickable(true);
        row.setOnClickListener(x -> {
            if (!a.busy()) tap.run();
        });
        infoRows.addView(row, Ui.matchWidth(infoRows.getChildCount() > 0 ? a.dp(2) : 0));
    }

    // --- the pictures ----------------------------------------------------------------------------------

    /**
     * The game's background and icon (GameArt), looked for again only when the chosen files or the file access
     * changed (a .pkg is opened and read for them), decoded off the main thread.
     */
    private void loadArt() {
        final String key = artKey();
        if (key.equals(artKey) || artBusy) return;
        artBusy = true;
        final int width = Math.min(a.getResources().getDisplayMetrics().widthPixels, a.dp(560));
        new Thread(() -> {
            GameArt.find(a);
            final Bitmap back = GameArt.decode(GameArt.backdropFile(a), width);
            final Bitmap mark = GameArt.decode(AppFiles.iconFile(a), a.dp(120));
            final String done = artKey();
            a.runOnUiThread(() -> {
                artBusy = false;
                artKey = done;
                backdrop.setImageBitmap(back); // null: the stand-in under it shows
                if (mark != null) {
                    icon.setImageBitmap(mark);
                    icon.setImageTintList(null);
                    icon.setPadding(0, 0, 0, 0);
                } else {
                    showMark();
                }
            });
        }, "b4s:art").start();
    }

    private String artKey() {
        final GameSource s = GameSource.load(a);
        return s.signature() + "|" + s.kind() + "|" + AppFiles.hasFileAccess() + "|" + GameArt.backdropFile(a).lastModified()
                + "|" + AppFiles.iconFile(a).lastModified();
    }

    /** The app's own mark in the icon's place (no game icon yet). */
    private void showMark() {
        icon.setImageResource(R.drawable.ic_launcher_foreground);
        // B4S, 2026-12-09: B4S Lite's mark in its own colours (a tint would fill its gold LITE badge solid).
        icon.setImageTintList(BuildConfig.LITE ? null : android.content.res.ColorStateList.valueOf(Ui.ACCENT));
        icon.setPadding(0, 0, 0, 0);
    }

    // --- pieces ----------------------------------------------------------------------------------------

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
