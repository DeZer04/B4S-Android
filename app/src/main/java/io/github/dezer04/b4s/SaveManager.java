package io.github.dezer04.b4s;

import android.media.MediaScannerConnection;
import android.net.Uri;
import android.widget.ProgressBar;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * B4S SAVE (docs/research/savedata-backup-import.md): Pengaturan › Data game › Save data, the sheets and the work
 * threads around SaveData (backup, reset) and SaveImport (import). Each operation first checks that the game's
 * process (":game") is not running, shows what it will replace or delete before it does, makes an automatic backup
 * first, and writes a line to /sdcard/B4S/logs/savedata.log.
 */
final class SaveManager {
    private final LauncherActivity a;
    /** Pengaturan's rows again (the save's date and size changed). */
    private final Runnable refresh;

    SaveManager(LauncherActivity activity, Runnable refresh) {
        a = activity;
        this.refresh = refresh;
    }

    /** False after telling why: no file access, or the game still runs (with a button to close it, then `retry`). */
    private boolean ready(Runnable retry) {
        if (!AppFiles.hasFileAccess()) {
            Toast.makeText(a, "Izinkan akses file dulu: save ada di " + AppFiles.dataDir() + ".", Toast.LENGTH_LONG).show();
            return false;
        }
        if (!SaveData.gameRunning(a)) return true;
        new Sheet(a, "Game masih berjalan", "Save tidak disentuh selama game berjalan (game bisa sedang menulis save). Tutup game "
                + "dulu, lalu coba lagi. Progres sejak save terakhir di game hilang kalau game ditutup sekarang.")
                .action("Tutup Game", null, true, false, () -> a.closeGameThen(retry))
                .action("Batal", null, false, false, null).show();
        return false;
    }

    private Sheet progress(String title, String about) {
        final ProgressBar bar = a.progressBar();
        bar.setIndeterminate(true);
        final Sheet s = new Sheet(a, title, about).view(bar).cancelable(false);
        s.show();
        return s;
    }

    private static String message(Throwable e) {
        return e.getMessage() != null ? e.getMessage() : e.toString();
    }

    // --- Backup Save -------------------------------------------------------------------------------------------

    void backup() {
        if (!ready(this::backup)) return;
        if (!SaveData.hasAny()) {
            new Sheet(a, "Belum ada save", "Belum ada save di HP ini. Game membuat save saat pertama kali menyimpan.")
                    .action("OK", null, true, false, null).show();
            return;
        }
        final Sheet wait = progress("Backup save", "Membuat zip…");
        new Thread(() -> {
            SaveData.Backup b = null;
            String error = null;
            try {
                if (SaveData.gameRunning(a)) throw new IOException("Game masih berjalan. Tutup game dulu.");
                SaveData.recover();
                b = SaveData.manualBackup();
                MediaScannerConnection.scanFile(a, new String[] {b.zip.getPath()}, new String[] {"application/zip"}, null);
            } catch (IOException | RuntimeException e) {
                error = message(e);
                SaveData.log("BACKUP FAILED " + error);
            }
            final SaveData.Backup done = b;
            final String problem = error;
            a.runOnUiThread(() -> {
                wait.dismiss();
                refresh.run();
                if (done == null) {
                    LogShare.errorSheet(a, "Backup gagal", problem, "Save tidak diubah.").show();
                    return;
                }
                new Sheet(a, "Backup selesai", done.files + " file, " + SaveData.size(done.bytes) + ".")
                        .note(done.zip.getPath())
                        .paragraph("Simpan zip ini di tempat aman (Drive, PC). Impor Save di sini memasangnya kembali.")
                        .action("OK", null, false, false, null)
                        .action("Bagikan", null, true, false, () -> LogShare.shareFile(a, done.zip, "Save B4S " + done.zip.getName(),
                                "Backup save Sengoku Basara 4 Sumeragi (B4S-Android " + BuildConfig.VERSION_NAME + ").", "Bagikan backup save"))
                        .show();
            });
        }, "b4s:save-backup").start();
    }

    // --- Impor Save --------------------------------------------------------------------------------------------

    void importMenu() {
        if (!ready(this::importMenu)) return;
        final Sheet s = new Sheet(a, "Impor save", "Pilih zip atau folder save. Yang bisa diimpor: zip dari Backup Save, save PS4 "
                + "yang sudah didekripsi (Apollo Save Tool / Save Wizard: folder atau zip berisi sce_sys/param.sfo), folder save "
                + "port PC (user/savedata), atau " + SaveData.GAME_FILE + ". Sebelum diganti, save sekarang dibackup otomatis.");
        s.action("Pilih file (.zip)", "Zip dari Backup Save, Apollo, Save Wizard atau port PC; juga " + SaveData.GAME_FILE + ".",
                true, false, a::pickSaveFile);
        s.action("Pilih folder", "Folder save PS4 (mis. PS4/APOLLO/…_CUSA01159_CUSA011590000) atau folder user/savedata port PC.",
                false, false, a::pickSaveFolder);
        final File[] auto = SaveData.autoBackups();
        if (auto.length > 0) {
            // B4S, 2026-12-08: the ones made as the game starts too (SaveData.startBackup).
            s.action("Backup otomatis…", auto.length + " backup terakhir di " + SaveData.backupDir() + " (dibuat setiap game "
                    + "dimulai, dan sebelum impor dan reset).", false, false, () -> autoList(auto));
        }
        s.action("Batal", null, false, false, null).show();
    }

    private void autoList(File[] auto) {
        final Sheet s = new Sheet(a, "Backup otomatis", "Pilih backup untuk dipasang kembali. Save sekarang dibackup dulu.");
        for (File f : auto) {
            final String n = f.getName();
            final String reason = n.contains("sebelum-reset") ? " · sebelum reset" : n.contains("sebelum-impor") ? " · sebelum impor"
                    : SaveData.isStartBackup(f) ? " · saat game dimulai" : "";
            s.option(SaveData.date(f.lastModified()) + reason, SaveData.size(f.length()) + " · " + n, false, () -> importFile(f));
        }
        s.action("Tutup", null, false, false, null).show();
    }

    /** A save elsewhere under savedata/ (Pengaturan lists them), or an automatic backup. */
    void importFile(File f) {
        if (!ready(() -> importFile(f))) return;
        analyze(f.getName(), () -> SaveImport.fromFile(a, f));
    }

    /** The picker's answer (LauncherActivity): a document, or a folder (`tree`). */
    void importUri(Uri uri, boolean tree) {
        if (!ready(() -> importUri(uri, tree))) return;
        String shown = uri.getLastPathSegment(); // a document id such as primary:Download/x.zip
        if (shown != null) shown = shown.substring(Math.max(shown.lastIndexOf('/'), shown.lastIndexOf(':')) + 1);
        analyze(shown, () -> tree ? SaveImport.fromTree(a, uri) : SaveImport.fromDocument(a, uri));
    }

    private interface Open {
        SaveImport.Source open() throws IOException;
    }

    /** Reads the source and finds the saves in it (a worker thread), then shows what the import will do. */
    private void analyze(String shown, Open open) {
        final Sheet wait = progress("Impor save", "Memeriksa " + (shown != null ? shown : "file") + "…");
        new Thread(() -> {
            SaveImport.Source src = null;
            SaveImport.Plan plan = null;
            String error = null;
            try {
                src = open.open();
                plan = SaveImport.analyze(src);
            } catch (IOException | RuntimeException e) {
                error = message(e);
                SaveData.log("IMPORT refused " + (src != null ? src.name : shown) + ": " + error.replace('\n', ' '));
                if (src != null) src.close();
            }
            final SaveImport.Plan found = plan;
            final String problem = error;
            final List<SaveData.Dir> now = SaveData.current();
            final boolean memoryNow = SaveData.memoryFile().isFile();
            a.runOnUiThread(() -> {
                wait.dismiss();
                if (found == null) {
                    final boolean encrypted = SaveImport.ENCRYPTED.equals(problem);
                    final Sheet s = new Sheet(a, encrypted ? "Save PS4 terenkripsi" : "Tidak bisa diimpor", problem);
                    s.paragraph("Save sekarang tidak diubah.");
                    s.action("OK", null, true, false, null);
                    if (!encrypted) s.action("Kirim Log", null, false, false, () -> LogShare.share(a));
                    s.show();
                    return;
                }
                confirm(found, now, memoryNow);
            });
        }, "b4s:save-check").start();
    }

    /** What will be replaced (dirs, dates) and what comes in, before anything changes. */
    private void confirm(SaveImport.Plan p, List<SaveData.Dir> now, boolean memoryNow) {
        final StringBuilder in = new StringBuilder();
        for (SaveImport.Incoming i : p.dirs) in.append("• ").append(i.line()).append('\n');
        if (p.memory != null) in.append("• memory.dat (").append(SaveData.size(Math.max(0, p.memory.size))).append(")\n");
        final StringBuilder gone = new StringBuilder();
        for (SaveData.Dir d : now) {
            boolean replaced = p.fullReplace;
            for (SaveImport.Incoming i : p.dirs) replaced |= i.dir.equals(d.name);
            if (replaced) gone.append("• ").append(d.line()).append(p.fullReplace && !brings(p, d.name) ? " — dihapus" : " — diganti").append('\n');
        }
        if (memoryNow && (p.memory != null || p.fullReplace)) gone.append("• memory.dat — ").append(p.memory != null ? "diganti" : "dihapus").append('\n');
        final Sheet s = new Sheet(a, "Impor save?", "Dari: " + p.source.name + "\n" + p.kind);
        s.paragraph("Save yang dipasang:\n" + in.toString().trim());
        if (gone.length() > 0) {
            s.warning("Save sekarang yang diganti", gone.toString().trim() + "\nSemuanya dibackup otomatis dulu ke " + SaveData.backupDir() + ".");
        } else {
            s.paragraph(now.isEmpty() ? "Belum ada save di HP ini: tidak ada yang diganti." : "Save lain di HP ini tetap ada.");
        }
        if (!p.notes.isEmpty()) s.note(String.join("\n", p.notes));
        final AtomicBoolean going = new AtomicBoolean();
        s.action("Impor", null, true, false, () -> {
            going.set(true);
            apply(p);
        });
        s.action("Batal", null, false, false, null);
        s.onDismiss(() -> {
            if (!going.get()) p.source.close();
        });
        s.show();
    }

    private static boolean brings(SaveImport.Plan p, String dir) {
        for (SaveImport.Incoming i : p.dirs) if (i.dir.equals(dir)) return true;
        return false;
    }

    private void apply(SaveImport.Plan p) {
        if (SaveData.gameRunning(a)) {
            p.source.close();
            ready(null);
            return;
        }
        final Sheet wait = progress("Impor save", "Membackup save sekarang, lalu memasang save baru…");
        new Thread(() -> {
            SaveImport.Result r = null;
            String error = null;
            try {
                r = SaveImport.apply(a, p);
                final StringBuilder line = new StringBuilder("IMPORT ok from " + p.source.name + " (" + p.kind + "), backup "
                        + (r.backup != null ? r.backup.zip : "-") + ", dirs:");
                for (SaveImport.Incoming i : p.dirs) line.append(' ').append(i.dir).append('[').append(i.files.size()).append(" file, ")
                        .append(SaveData.size(i.bytes())).append(']');
                if (p.memory != null) line.append(" memory.dat");
                SaveData.log(line.toString());
            } catch (IOException | RuntimeException e) {
                error = message(e);
                SaveData.log("IMPORT FAILED from " + p.source.name + ": " + error);
            } finally {
                p.source.close();
            }
            final SaveImport.Result done = r;
            final String problem = error;
            a.runOnUiThread(() -> {
                wait.dismiss();
                refresh.run();
                if (done == null) {
                    LogShare.errorSheet(a, "Impor gagal", problem, "Save lama tidak diubah (impor ditulis ke folder sementara dulu).").show();
                    return;
                }
                final Sheet s = new Sheet(a, "Save diimpor", String.join(", ", done.dirs) + " terpasang. Mulai game untuk memakainya.");
                if (done.backup != null) s.note("Backup save lama: " + done.backup.zip.getPath() + "\n(Impor Save › Backup otomatis)");
                s.action("OK", null, true, false, null).show();
            });
        }, "b4s:save-import").start();
    }

    // --- Reset Save --------------------------------------------------------------------------------------------

    void reset() {
        if (!ready(this::reset)) return;
        final List<SaveData.Dir> now = SaveData.current();
        final boolean memory = SaveData.memoryFile().isFile();
        if (now.isEmpty() && !memory) {
            new Sheet(a, "Belum ada save", "Tidak ada save untuk dihapus.").action("OK", null, true, false, null).show();
            return;
        }
        final StringBuilder list = new StringBuilder();
        for (SaveData.Dir d : now) list.append("• ").append(d.line()).append('\n');
        if (memory) list.append("• memory.dat (").append(SaveData.size(SaveData.memoryFile().length())).append(")\n");
        new Sheet(a, "Hapus save?", "Game mulai dari awal (save baru) saat dimainkan berikutnya.")
                .warning("Yang dihapus dari " + SaveData.titleDir(), list.toString().trim())
                .paragraph("Sebelum dihapus, save dibackup otomatis ke " + SaveData.backupDir() + " (bisa dipasang lagi lewat Impor "
                        + "Save › Backup otomatis).")
                .action("Hapus Save", null, false, true, this::doReset)
                .action("Batal", null, true, false, null).show();
    }

    private void doReset() {
        if (!ready(this::doReset)) return;
        final Sheet wait = progress("Reset save", "Membackup lalu menghapus save…");
        new Thread(() -> {
            SaveData.Reset r = null;
            String error = null;
            try {
                r = SaveData.reset(a);
            } catch (IOException | RuntimeException e) {
                error = message(e);
                SaveData.log("RESET FAILED " + error);
            }
            final SaveData.Reset done = r;
            final String problem = error;
            a.runOnUiThread(() -> {
                wait.dismiss();
                refresh.run();
                if (done == null) {
                    LogShare.errorSheet(a, "Reset gagal", problem, "Save tidak dihapus.").show();
                    return;
                }
                final Sheet s = new Sheet(a, "Save dihapus", "Game membuat save baru saat dimainkan berikutnya.");
                if (done.backup != null) s.note("Backup save yang dihapus: " + done.backup.zip.getPath() + "\n(Impor Save › Backup otomatis)");
                s.action("OK", null, true, false, null).show();
            });
        }, "b4s:save-reset").start();
    }
}
