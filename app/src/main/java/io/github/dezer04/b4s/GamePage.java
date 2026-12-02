package io.github.dezer04.b4s;

import android.graphics.Typeface;
import android.view.Gravity;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;

import io.github.dezer04.b4s.pkg.GamePreparer;

/**
 * The Game tab: the chosen .pkg files (base game, update 01.02, DLC) with their title, version and size, how
 * the game is loaded (read in place or unpacked), and the buttons to choose files and prepare the game.
 */
final class GamePage {
    private final LauncherActivity a;
    private final LinearLayout card;
    private final LinearLayout rows;
    private final LinearLayout actions;
    private final TextView note;

    GamePage(LauncherActivity activity) {
        a = activity;
        card = Ui.card(a);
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
            rows.addView(row("Folder game", AppFiles.gameDir().getPath(), "Dipasang lewat adb (cara pengujian di PC)", Ui.SUCCESS));
        }
        rows.addView(pkgRow("Game dasar", s.base(), "Belum dipilih (CUSA01159, kategori gd)"));
        rows.addView(pkgRow("Update 01.02", s.update(), "Belum dipilih: wajib, versi 01.02"));
        if (s.dlc().isEmpty()) {
            rows.addView(row("DLC", "Tidak ada (opsional)", null, Ui.MUTED));
        } else {
            for (GameSource.Pkg d : s.dlc()) rows.addView(pkgRow("DLC", d, null));
        }
        if (kind == GameSource.Kind.PACKAGES) {
            final boolean prepared = s.prepared(a);
            rows.addView(row("Cara memuat", s.mode == GamePreparer.MODE_READ ? "Baca langsung dari .pkg" : "Ekstrak ke " + AppFiles.gameDir(),
                    prepared ? "Sudah disiapkan" : "Belum disiapkan", prepared ? Ui.SUCCESS : Ui.PENDING));
        }

        final boolean any = !s.pkgs.isEmpty();
        actions.addView(button(any ? "Pilih File .pkg Lagi" : "Pilih File .pkg", any ? Ui.PLAIN : Ui.PRIMARY, a::pickPackages));
        if (kind == GameSource.Kind.PACKAGES && s.base() != null && s.update() != null) {
            actions.addView(button("Ganti Cara Memuat", Ui.PLAIN, () -> a.prepare(false)));
            actions.addView(button("Siapkan Ulang", Ui.PLAIN, () -> a.prepare(true)));
        } else if (kind == GameSource.Kind.FOLDER) {
            actions.addView(button("Buat Ulang boot-linked.bin", Ui.PLAIN, () -> a.prepare(true)));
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
        note.setText("Baca langsung: tidak perlu ruang tambahan, file .pkg tetap di tempatnya. Ekstrak: ~30 GB, sekali saja. "
                + "PKG retail (terenkripsi PSN) tidak bisa dipakai.");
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
        final LinearLayout b = Ui.button(a, label, style, v -> {
            if (!a.busy()) run.run();
        });
        b.setLayoutParams(Ui.matchWidth(a.dp(8)));
        return b;
    }
}
