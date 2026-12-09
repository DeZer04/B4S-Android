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
        card.addView(Ui.text(a, "Pakai file .pkg (fake-signed) dari game milikmu sendiri: game dasar CUSA01159, update "
                + "01.02 (wajib) dan DLC (opsional). Pilih beberapa file sekaligus. Aplikasi ini tidak berisi data game.",
                13, Ui.SECONDARY));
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
        if (kind == GameSource.Kind.FOLDER) {
            final boolean picked = !AppFiles.folderDir(a).equals(AppFiles.gameDir());
            rows.addView(row("Folder game", AppFiles.folderDir(a).getPath(), picked ? "Dipilih dari penyimpanan HP (game 01.02 hasil ekstrak)"
                    : "Folder " + AppFiles.TITLE_ID + " di " + AppFiles.dataDir(), Ui.SUCCESS));
        }
        rows.addView(pkgRow("Game dasar", s.base(), "Belum dipilih (CUSA01159, kategori gd)"));
        rows.addView(pkgRow("Update 01.02", s.update(), "Belum dipilih: wajib, versi 01.02"));
        // B4S, 2026-12-08: add-ons a .zip brought in (LauncherActivity.importDlc): DLC folders no chosen package names.
        // B4S, 2026-12-09: and the ones from a DLC folder, and in folder mode every add-on (no package is kept there).
        final java.util.Set<String> fromPkgs = new java.util.HashSet<>();
        for (GameSource.Pkg d : s.dlc()) if (d.contentId != null) fromPkgs.add(d.contentId);
        final File[] dlcFolders = AppFiles.hasFileAccess() ? AppFiles.dlcDir().listFiles(File::isDirectory) : null;
        int fromZip = 0;
        if (dlcFolders != null) for (File f : dlcFolders) if (!fromPkgs.contains(f.getName())) fromZip++;
        if (fromZip > 0) {
            final View r = row("DLC", fromZip + " DLC terpasang", (kind == GameSource.Kind.PACKAGES ? "Dari .zip/folder" : "Dari .pkg, .zip "
                    + "atau folder") + " · ketuk untuk menghapus", Ui.SUCCESS);
            final int count = fromZip;
            r.setOnClickListener(v -> {
                if (a.busy()) return;
                new Sheet(a, "Hapus DLC terpasang?", count + " DLC yang dipasang lewat Tambah DLC (.zip, folder"
                        + (kind == GameSource.Kind.PACKAGES ? "" : " atau .pkg") + ") dihapus dari " + AppFiles.dlcDir()
                        + ". File .zip, folder atau .pkg asalnya tidak dihapus.")
                        .action("Hapus", null, false, true, a::removeZipDlc)
                        .action("Batal", null, false, false, null).show();
            });
            rows.addView(r);
        }
        if (s.dlc().isEmpty()) {
            if (fromZip == 0) rows.addView(row("DLC", "Tidak ada (opsional)", null, Ui.MUTED));
        } else {
            // B4S, 2026-12-08: a tap on an add-on offers to remove that one alone (LauncherActivity.removeDlc).
            for (GameSource.Pkg d : s.dlc()) {
                final View r = pkgRow("DLC", d, null);
                r.setOnClickListener(v -> {
                    if (a.busy()) return;
                    new Sheet(a, "Hapus DLC ini?", d.name + "\n\nAplikasi lupa file ini dan menghapus hasil bongkarnya di "
                            + AppFiles.dlcDir() + ". File .pkg-nya sendiri tidak dihapus. Game disiapkan ulang sebelum main.")
                            .action("Hapus DLC", null, false, true, () -> a.removeDlc(d))
                            .action("Batal", null, false, false, null).show();
                });
                rows.addView(r);
            }
        }
        if (kind == GameSource.Kind.PACKAGES) {
            final boolean prepared = s.prepared(a);
            rows.addView(row("Cara memuat", s.mode == GamePreparer.MODE_READ ? "Baca langsung dari .pkg" : "Ekstrak ke " + AppFiles.gameDir(),
                    prepared ? "Sudah disiapkan" : "Belum disiapkan", prepared ? Ui.SUCCESS : Ui.PENDING));
        }

        final boolean any = !s.pkgs.isEmpty();
        actions.addView(button(R.drawable.ic_folder, any ? "Pilih File .pkg Lagi" : "Pilih File .pkg", any ? Ui.PLAIN : Ui.PRIMARY,
                a::pickPackages));
        // B4S, 2026-12-08: a dump already unpacked (a .zip holding CUSA01159/eboot.bin, sce_sys, nativePS4...), wherever it is.
        actions.addView(button(R.drawable.ic_folder, kind == GameSource.Kind.FOLDER ? "Pilih Folder Game Lain" : "Pilih Folder Game (hasil ekstrak)",
                Ui.PLAIN, a::pickGameFolder));
        if (!AppFiles.folderDir(a).equals(AppFiles.gameDir())) {
            actions.addView(button("Lupakan Folder Game", Ui.DANGER, () -> new Sheet(a, "Lupakan folder game?",
                    "Aplikasi berhenti memakai " + AppFiles.folderDir(a) + ". Folder dan isinya tidak dihapus.")
                    .action("Lupakan", null, false, true, a::forgetGameFolder)
                    .action("Batal", null, false, false, null).show()));
        }
        // B4S, 2026-12-08: add-ons on their own, after the base game and the update (only DLC packages are taken).
        // B4S, 2026-12-09: also for a game played from a folder; .zip of packages or unpacked DLC folders, or a DLC folder.
        if (kind == GameSource.Kind.PACKAGES && s.base() != null && s.update() != null || kind == GameSource.Kind.FOLDER) {
            actions.addView(button(R.drawable.ic_folder, "Tambah DLC (.pkg / .zip / folder)", Ui.PLAIN, a::pickDlc));
        }
        if (kind == GameSource.Kind.PACKAGES && s.base() != null && s.update() != null) {
            actions.addView(button("Ganti Cara Memuat", Ui.PLAIN, () -> a.prepare(false)));
        }
        if (any) {
            actions.addView(button("Hapus Pilihan File", Ui.DANGER, () -> new Sheet(a, "Hapus pilihan file?",
                    "Aplikasi lupa file .pkg yang dipilih. File-nya sendiri tidak dihapus.")
                    .action("Hapus", null, false, true, a::clearPackages)
                    .action("Batal", null, false, false, null).show()));
        }
        // An unpacked copy left over while the game is read from its packages: offer the space back.
        final File extracted = new File(AppFiles.gameDir(), "eboot.bin");
        if (kind == GameSource.Kind.PACKAGES && s.mode == GamePreparer.MODE_READ && AppFiles.hasFileAccess() && extracted.isFile()) {
            actions.addView(button("Hapus Folder Hasil Ekstrak", Ui.DANGER, () -> new Sheet(a, "Hapus folder hasil ekstrak?",
                    AppFiles.gameDir() + " (~30 GB) tidak dipakai saat game dibaca langsung dari .pkg. Save tidak ikut terhapus.")
                    .action("Hapus", null, false, true, () -> new Thread(() -> {
                        GamePreparer.deleteTree(AppFiles.gameDir());
                        a.runOnUiThread(a::refresh);
                    }, "b4s:delete").start())
                    .action("Batal", null, false, false, null).show()));
        }
        note.setText("Game dalam .zip (folder CUSA01159 berisi eboot.bin, sce_sys, nativePS4...): ekstrak dulu, misalnya "
                + "dengan ZArchiver, lalu Pilih Folder Game dan pilih folder CUSA01159-nya. Harus versi 01.02. "
                + "Baca langsung: tidak perlu ruang tambahan, file .pkg tetap di tempatnya. Ekstrak: ~30 GB, sekali saja. "
                + "PKG retail (terenkripsi PSN) tidak bisa dipakai. DLC dipasang ke " + AppFiles.dlcDir() + "; ketuk baris DLC "
                + "untuk menghapusnya. Tambah DLC menerima file .pkg DLC, file .zip berisi file .pkg DLC atau folder DLC hasil "
                + "ekstrak (tiap folder berisi sce_sys/param.sfo; zip dibaca langsung, satu per satu), atau Pilih Folder DLC "
                + "untuk folder DLC yang sudah diekstrak. Bisa juga saat game dimuat dari folder.");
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
