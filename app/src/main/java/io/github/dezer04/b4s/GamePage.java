package io.github.dezer04.b4s;

import android.graphics.Typeface;
import android.view.Gravity;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;

import io.github.dezer04.b4s.pkg.GamePreparer;

/**
 * Pengaturan > Data game (the Game tab up to 0.1.3): the chosen .pkg files (base game, update 01.02, DLC) with
 * their title, version and size, how the game is loaded (read in place or unpacked), and the buttons to choose
 * files and the way they are loaded. Preparing again is the section's own row under it (SettingsPage).
 * B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): either side may be an extracted folder (a base
 * game folder that is not 01.02, an update folder): its row shows the folder, and a base game without its update offers
 * "Tambah Update .pkg" and "Pilih Folder Update" side by side.
 */
final class GamePage {
    private final LauncherActivity a;
    private final LinearLayout card;
    private final LinearLayout rows;
    private final LinearLayout actions;
    private final TextView note;

    GamePage(LauncherActivity activity) {
        a = activity;
        card = new LinearLayout(a);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(Ui.box(a, Ui.CARD, 0, Ui.RADIUS_CARD));
        card.setPadding(a.dp(14), a.dp(12), a.dp(14), a.dp(12));
        card.addView(Ui.text(a, Lang.t(R.string.gamepage_intro), 13, Ui.SECONDARY));
        rows = new LinearLayout(a);
        rows.setOrientation(LinearLayout.VERTICAL);
        card.addView(rows, Ui.matchWidth(a.dp(10)));
        actions = new LinearLayout(a);
        actions.setOrientation(LinearLayout.VERTICAL);
        card.addView(actions, Ui.matchWidth(a.dp(8)));
        note = Ui.text(a, "", 11.5f, Ui.MUTED);
        card.addView(note, Ui.matchWidth(a.dp(10)));
    }

    View view() {
        return card;
    }

    void refresh() {
        rows.removeAllViews();
        actions.removeAllViews();
        final GameSource s = GameSource.load(a);
        final GameSource.Kind kind = s.kind();
        if (kind == GameSource.Kind.FOLDER && !s.folderNeedsUpdate()) { // B4S, 2026-12-11: a base game folder is the base row
            final boolean picked = !AppFiles.folderDir(a).equals(AppFiles.gameDir());
            rows.addView(row(Lang.t(R.string.gamepage_folder_label), AppFiles.folderDir(a).getPath(), picked
                    ? Lang.t(R.string.gamepage_folder_picked) : Lang.t(R.string.gamepage_folder_default, AppFiles.TITLE_ID,
                    AppFiles.dataDir()), Ui.SUCCESS));
        }
        // B4S, 2026-12-11 (mixed source): a side may be a folder (the game folder as the base game, an update folder)
        if (s.base() == null && s.baseFolderInUse()) {
            rows.addView(row(Lang.t(R.string.gamepage_base_label), s.folder.getPath(), Lang.t(R.string.gamepage_base_folder,
                    AppFiles.TITLE_ID, s.folderVersion()), Ui.SUCCESS));
        } else {
            rows.addView(pkgRow(Lang.t(R.string.gamepage_base_label), s.base(), Lang.t(R.string.gamepage_base_missing)));
        }
        if (s.update() == null && s.updateFolder != null) {
            rows.addView(row(Lang.t(R.string.gamepage_update_label), s.updateFolder.getPath(), Lang.t(R.string.gamepage_update_folder,
                    AppFiles.TITLE_ID, String.valueOf(GameSource.appVersion(s.updateFolder))), Ui.SUCCESS));
        } else {
            rows.addView(pkgRow(Lang.t(R.string.gamepage_update_label), s.update(), Lang.t(R.string.gamepage_update_missing)));
        }
        // B4S, 2026-12-08: add-ons a .zip brought in (LauncherActivity.importDlc): DLC folders no chosen package names.
        // B4S, 2026-12-09: and the ones from a DLC folder, and in folder mode every add-on (no package is kept there).
        final java.util.Set<String> fromPkgs = new java.util.HashSet<>();
        for (GameSource.Pkg d : s.dlc()) if (d.contentId != null) fromPkgs.add(d.contentId);
        final File[] dlcFolders = AppFiles.hasFileAccess() ? AppFiles.dlcDir().listFiles(File::isDirectory) : null;
        int fromZip = 0;
        if (dlcFolders != null) for (File f : dlcFolders) if (!fromPkgs.contains(f.getName())) fromZip++;
        // B4S, 2026-12-11: a layered game keeps its DLC packages as the .pkg mode does
        final boolean keepsPkgs = kind == GameSource.Kind.PACKAGES || kind == GameSource.Kind.MIXED;
        if (fromZip > 0) {
            final View r = row("DLC", Lang.t(R.string.gamepage_dlc_installed, fromZip), Lang.t(keepsPkgs
                    ? R.string.gamepage_dlc_from_zip : R.string.gamepage_dlc_from_any), Ui.SUCCESS);
            final int count = fromZip;
            r.setOnClickListener(v -> {
                if (a.busy()) return;
                new Sheet(a, Lang.t(R.string.gamepage_dlc_remove_all_title), Lang.t(keepsPkgs
                        ? R.string.gamepage_dlc_remove_all_zip : R.string.gamepage_dlc_remove_all_any, count, AppFiles.dlcDir()))
                        .action(Lang.t(R.string.common_delete), null, false, true, a::removeZipDlc)
                        .action(Lang.t(R.string.common_cancel), null, false, false, null).show();
            });
            rows.addView(r);
        }
        if (s.dlc().isEmpty()) {
            if (fromZip == 0) rows.addView(row("DLC", Lang.t(R.string.gamepage_dlc_none), null, Ui.MUTED));
        } else {
            // B4S, 2026-12-08: a tap on an add-on offers to remove that one alone (LauncherActivity.removeDlc).
            for (GameSource.Pkg d : s.dlc()) {
                final View r = pkgRow("DLC", d, null);
                r.setOnClickListener(v -> {
                    if (a.busy()) return;
                    new Sheet(a, Lang.t(R.string.gamepage_dlc_remove_one_title), Lang.t(R.string.gamepage_dlc_remove_one, d.name,
                            AppFiles.dlcDir()))
                            .action(Lang.t(R.string.gamepage_dlc_remove_one_button), null, false, true, () -> a.removeDlc(d))
                            .action(Lang.t(R.string.common_cancel), null, false, false, null).show();
                });
                rows.addView(r);
            }
        }
        if (kind == GameSource.Kind.PACKAGES) {
            final boolean prepared = s.prepared(a);
            rows.addView(row(Lang.t(R.string.gamepage_load_label), s.mode == GamePreparer.MODE_READ ? Lang.t(R.string.gamepage_load_read)
                    : Lang.t(R.string.gamepage_load_extract, AppFiles.gameDir()),
                    Lang.t(prepared ? R.string.gamepage_prepared : R.string.gamepage_not_prepared), prepared ? Ui.SUCCESS : Ui.PENDING));
        } else if (kind == GameSource.Kind.MIXED) {
            // B4S, 2026-12-11 (mixed source): which combination, read in place, layered
            final boolean prepared = s.prepared(a);
            rows.addView(row(Lang.t(R.string.gamepage_load_label), Lang.t(R.string.gamepage_load_layered, s.layoutLabel()),
                    Lang.t(prepared ? R.string.gamepage_prepared : R.string.gamepage_not_prepared), prepared ? Ui.SUCCESS : Ui.PENDING));
        }

        // B4S, 2026-12-11 (mixed source): a base game (.pkg or folder) without its update: the update as a .pkg or a folder
        final boolean needUpdate = s.hasBase() && !s.hasUpdate();
        if (needUpdate) {
            actions.addView(button(R.drawable.ic_file, Lang.t(R.string.launch_update_offer_pkg), Ui.PRIMARY, a::pickPackages));
            actions.addView(button(R.drawable.ic_folder, Lang.t(R.string.launch_update_offer_folder), Ui.PLAIN, a::pickUpdateFolder));
        }
        final boolean any = !s.pkgs.isEmpty();
        actions.addView(button(R.drawable.ic_folder, Lang.t(any ? R.string.gamepage_pick_pkg_again : R.string.gamepage_pick_pkg),
                any || needUpdate ? Ui.PLAIN : Ui.PRIMARY, a::pickPackages));
        // B4S, 2026-12-08: a dump already unpacked (a .zip holding CUSA01159/eboot.bin, sce_sys, nativePS4...), wherever it is.
        actions.addView(button(R.drawable.ic_folder, Lang.t(kind == GameSource.Kind.FOLDER ? R.string.gamepage_pick_folder_other
                : R.string.gamepage_pick_folder), Ui.PLAIN, a::pickGameFolder));
        if (!AppFiles.folderDir(a).equals(AppFiles.gameDir())) {
            actions.addView(button(Lang.t(R.string.gamepage_forget_folder), Ui.DANGER, () -> new Sheet(a,
                    Lang.t(R.string.gamepage_forget_folder_title), Lang.t(R.string.gamepage_forget_folder_sheet, AppFiles.folderDir(a)))
                    .action(Lang.t(R.string.gamepage_forget), null, false, true, a::forgetGameFolder)
                    .action(Lang.t(R.string.common_cancel), null, false, false, null).show()));
        }
        // B4S, 2026-12-11 (mixed source): the chosen update folder: another one, or forget it (the folder is not touched)
        if (s.updateFolder != null) {
            actions.addView(button(R.drawable.ic_folder, Lang.t(R.string.gamepage_pick_update_folder_other), Ui.PLAIN, a::pickUpdateFolder));
            actions.addView(button(Lang.t(R.string.gamepage_forget_update_folder), Ui.DANGER, () -> new Sheet(a,
                    Lang.t(R.string.gamepage_forget_update_folder_title), Lang.t(R.string.gamepage_forget_folder_sheet, s.updateFolder))
                    .action(Lang.t(R.string.gamepage_forget), null, false, true, a::forgetUpdateFolder)
                    .action(Lang.t(R.string.common_cancel), null, false, false, null).show()));
        }
        // B4S, 2026-12-08: add-ons on their own, after the base game and the update (only DLC packages are taken).
        // B4S, 2026-12-09: also for a game played from a folder; .zip of packages or unpacked DLC folders, or a DLC folder.
        // B4S, 2026-12-11: and for a layered game (MIXED).
        if (kind == GameSource.Kind.PACKAGES && s.base() != null && s.update() != null || kind == GameSource.Kind.FOLDER
                || kind == GameSource.Kind.MIXED) {
            actions.addView(button(R.drawable.ic_folder, Lang.t(R.string.gamepage_add_dlc), Ui.PLAIN, a::pickDlc));
        }
        if (kind == GameSource.Kind.PACKAGES && s.base() != null && s.update() != null) {
            actions.addView(button(Lang.t(R.string.gamepage_change_load), Ui.PLAIN, () -> a.prepare(false)));
        }
        if (any || s.updateFolder != null) {
            actions.addView(button(Lang.t(R.string.gamepage_clear_files), Ui.DANGER, () -> new Sheet(a,
                    Lang.t(R.string.gamepage_clear_files_title), Lang.t(R.string.gamepage_clear_files_sheet))
                    .action(Lang.t(R.string.common_delete), null, false, true, a::clearPackages)
                    .action(Lang.t(R.string.common_cancel), null, false, false, null).show()));
        }
        // An unpacked copy left over while the game is read from its packages: offer the space back.
        final File extracted = new File(AppFiles.gameDir(), "eboot.bin");
        if (kind == GameSource.Kind.PACKAGES && s.mode == GamePreparer.MODE_READ && AppFiles.hasFileAccess() && extracted.isFile()) {
            actions.addView(button(Lang.t(R.string.gamepage_delete_extracted), Ui.DANGER, () -> new Sheet(a,
                    Lang.t(R.string.gamepage_delete_extracted_title), Lang.t(R.string.gamepage_delete_extracted_sheet, AppFiles.gameDir()))
                    .action(Lang.t(R.string.common_delete), null, false, true, () -> new Thread(() -> {
                        GamePreparer.deleteTree(AppFiles.gameDir());
                        a.runOnUiThread(a::refresh);
                    }, "b4s:delete").start())
                    .action(Lang.t(R.string.common_cancel), null, false, false, null).show()));
        }
        note.setText(Lang.t(R.string.gamepage_note, AppFiles.dlcDir()));
    }

    private View pkgRow(String what, GameSource.Pkg p, String missing) {
        if (p == null) return row(what, missing, null, Ui.PENDING);
        return row(what, p.name, p.titleId + " · v" + p.version + " · " + GameSource.gb(p.size), Ui.SUCCESS);
    }

    /** A label, a value and a small line under it; the value's colour says whether it is in order. */
    private View row(String label, String value, String sub, int color) {
        final LinearLayout r = new LinearLayout(a);
        r.setPadding(0, a.dp(6), 0, a.dp(6));
        r.setGravity(Gravity.TOP);
        r.addView(Ui.text(a, label, 13, Ui.MUTED), new LinearLayout.LayoutParams(a.dp(104), LinearLayout.LayoutParams.WRAP_CONTENT));
        final LinearLayout v = new LinearLayout(a);
        v.setOrientation(LinearLayout.VERTICAL);
        final TextView t = Ui.text(a, value, 13, color == Ui.SUCCESS ? Ui.TEXT : color);
        t.setTypeface(Ui.MEDIUM);
        v.addView(t);
        if (sub != null) {
            final TextView st = Ui.text(a, sub, 11.5f, color == Ui.SUCCESS ? Ui.SUCCESS : Ui.MUTED);
            st.setTypeface(Typeface.DEFAULT);
            v.addView(st);
        }
        r.addView(v, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        return r;
    }

    private View button(String label, int style, Runnable run) {
        return button(0, label, style, run);
    }

    private View button(int icon, String label, int style, Runnable run) {
        final LinearLayout b = Ui.button(a, icon, label, style, v -> {
            if (!a.busy()) run.run();
        });
        b.setLayoutParams(Ui.matchWidth(a.dp(8)));
        return b;
    }
}
