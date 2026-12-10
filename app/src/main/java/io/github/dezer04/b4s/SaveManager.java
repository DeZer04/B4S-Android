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
 * B4S, 2026-12-10 (agent I18N): the texts are string resources (save_*, Lang); savedata.log's lines are not.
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
            Toast.makeText(a, Lang.t(R.string.save_need_access, AppFiles.dataDir()), Toast.LENGTH_LONG).show();
            return false;
        }
        if (!SaveData.gameRunning(a)) return true;
        new Sheet(a, Lang.t(R.string.save_game_running_title), Lang.t(R.string.save_game_running_about))
                .action(Lang.t(R.string.save_close_game), null, true, false, () -> a.closeGameThen(retry))
                .action(Lang.t(R.string.common_cancel), null, false, false, null).show();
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
            new Sheet(a, Lang.t(R.string.save_none_title), Lang.t(R.string.save_none_yet))
                    .action(Lang.t(R.string.common_ok), null, true, false, null).show();
            return;
        }
        final Sheet wait = progress(Lang.t(R.string.save_backup_title), Lang.t(R.string.save_backup_making_zip));
        new Thread(() -> {
            SaveData.Backup b = null;
            String error = null;
            try {
                if (SaveData.gameRunning(a)) throw new IOException(Lang.t(R.string.save_error_game_running));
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
                    LogShare.errorSheet(a, Lang.t(R.string.save_backup_failed), problem, Lang.t(R.string.save_unchanged)).show();
                    return;
                }
                new Sheet(a, Lang.t(R.string.save_backup_done_title), Lang.t(R.string.save_backup_done_about, done.files,
                        SaveData.size(done.bytes)))
                        .note(done.zip.getPath())
                        .paragraph(Lang.t(R.string.save_backup_done_keep))
                        .action(Lang.t(R.string.common_ok), null, false, false, null)
                        .action(Lang.t(R.string.save_share), null, true, false, () -> LogShare.shareFile(a, done.zip,
                                Lang.t(R.string.save_share_subject, done.zip.getName()),
                                Lang.t(R.string.save_share_text, BuildConfig.VERSION_NAME), Lang.t(R.string.save_share_chooser)))
                        .show();
            });
        }, "b4s:save-backup").start();
    }

    // --- Impor Save --------------------------------------------------------------------------------------------

    void importMenu() {
        if (!ready(this::importMenu)) return;
        final Sheet s = new Sheet(a, Lang.t(R.string.save_import_title), Lang.t(R.string.save_import_about, SaveData.GAME_FILE));
        s.action(Lang.t(R.string.save_import_pick_file), Lang.t(R.string.save_import_pick_file_about, SaveData.GAME_FILE),
                true, false, a::pickSaveFile);
        s.action(Lang.t(R.string.save_import_pick_folder), Lang.t(R.string.save_import_pick_folder_about),
                false, false, a::pickSaveFolder);
        final File[] auto = SaveData.autoBackups();
        if (auto.length > 0) {
            // B4S, 2026-12-08: the ones made as the game starts too (SaveData.startBackup).
            s.action(Lang.t(R.string.save_import_auto), Lang.t(R.string.save_import_auto_about, auto.length, SaveData.backupDir()),
                    false, false, () -> autoList(auto));
        }
        s.action(Lang.t(R.string.common_cancel), null, false, false, null).show();
    }

    private void autoList(File[] auto) {
        final Sheet s = new Sheet(a, Lang.t(R.string.save_auto_title), Lang.t(R.string.save_auto_about));
        for (File f : auto) {
            final String n = f.getName();
            // The reason from the file's name (SaveData.autoBackup's suffix, Indonesian on every phone).
            final String reason = n.contains("sebelum-reset") ? " · " + Lang.t(R.string.save_auto_reason_reset)
                    : n.contains("sebelum-impor") ? " · " + Lang.t(R.string.save_auto_reason_import)
                    : SaveData.isStartBackup(f) ? " · " + Lang.t(R.string.save_auto_reason_start) : "";
            s.option(SaveData.date(f.lastModified()) + reason, SaveData.size(f.length()) + " · " + n, false, () -> importFile(f));
        }
        s.action(Lang.t(R.string.common_close), null, false, false, null).show();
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
        final Sheet wait = progress(Lang.t(R.string.save_import_title), Lang.t(R.string.save_import_checking, shown != null ? shown : "file"));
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
                    final boolean encrypted = SaveImport.encrypted().equals(problem);
                    final Sheet s = new Sheet(a, Lang.t(encrypted ? R.string.save_encrypted_title : R.string.save_import_refused_title), problem);
                    s.paragraph(Lang.t(R.string.save_current_unchanged));
                    s.action(Lang.t(R.string.common_ok), null, true, false, null);
                    if (!encrypted) s.action(Lang.t(R.string.save_send_log), null, false, false, () -> LogShare.share(a));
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
            if (replaced) {
                gone.append("• ").append(d.line()).append(" — ").append(Lang.t(p.fullReplace && !brings(p, d.name)
                        ? R.string.save_confirm_removed : R.string.save_confirm_replaced)).append('\n');
            }
        }
        if (memoryNow && (p.memory != null || p.fullReplace)) {
            gone.append("• memory.dat — ").append(Lang.t(p.memory != null ? R.string.save_confirm_replaced : R.string.save_confirm_removed))
                    .append('\n');
        }
        final Sheet s = new Sheet(a, Lang.t(R.string.save_confirm_title), Lang.t(R.string.save_confirm_from, p.source.name, p.kind));
        s.paragraph(Lang.t(R.string.save_confirm_incoming, in.toString().trim()));
        if (gone.length() > 0) {
            s.warning(Lang.t(R.string.save_confirm_replaced_title), Lang.t(R.string.save_confirm_backup_first, gone.toString().trim(),
                    SaveData.backupDir()));
        } else {
            s.paragraph(Lang.t(now.isEmpty() ? R.string.save_confirm_none_now : R.string.save_confirm_others_stay));
        }
        if (!p.notes.isEmpty()) s.note(String.join("\n", p.notes));
        final AtomicBoolean going = new AtomicBoolean();
        s.action(Lang.t(R.string.save_confirm_import), null, true, false, () -> {
            going.set(true);
            apply(p);
        });
        s.action(Lang.t(R.string.common_cancel), null, false, false, null);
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
        final Sheet wait = progress(Lang.t(R.string.save_import_title), Lang.t(R.string.save_import_working));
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
                    LogShare.errorSheet(a, Lang.t(R.string.save_import_failed), problem, Lang.t(R.string.save_import_failed_note)).show();
                    return;
                }
                final Sheet s = new Sheet(a, Lang.t(R.string.save_imported_title), Lang.t(R.string.save_imported_about,
                        String.join(", ", done.dirs)));
                if (done.backup != null) s.note(Lang.t(R.string.save_imported_backup, done.backup.zip.getPath()));
                s.action(Lang.t(R.string.common_ok), null, true, false, null).show();
            });
        }, "b4s:save-import").start();
    }

    // --- Reset Save --------------------------------------------------------------------------------------------

    void reset() {
        if (!ready(this::reset)) return;
        final List<SaveData.Dir> now = SaveData.current();
        final boolean memory = SaveData.memoryFile().isFile();
        if (now.isEmpty() && !memory) {
            new Sheet(a, Lang.t(R.string.save_none_title), Lang.t(R.string.save_reset_none))
                    .action(Lang.t(R.string.common_ok), null, true, false, null).show();
            return;
        }
        final StringBuilder list = new StringBuilder();
        for (SaveData.Dir d : now) list.append("• ").append(d.line()).append('\n');
        if (memory) list.append("• memory.dat (").append(SaveData.size(SaveData.memoryFile().length())).append(")\n");
        new Sheet(a, Lang.t(R.string.save_reset_title), Lang.t(R.string.save_reset_about))
                .warning(Lang.t(R.string.save_reset_deleted_from, SaveData.titleDir()), list.toString().trim())
                .paragraph(Lang.t(R.string.save_reset_backup_first, SaveData.backupDir()))
                .action(Lang.t(R.string.save_reset_delete), null, false, true, this::doReset)
                .action(Lang.t(R.string.common_cancel), null, true, false, null).show();
    }

    private void doReset() {
        if (!ready(this::doReset)) return;
        final Sheet wait = progress(Lang.t(R.string.save_reset_progress_title), Lang.t(R.string.save_reset_working));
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
                    LogShare.errorSheet(a, Lang.t(R.string.save_reset_failed), problem, Lang.t(R.string.save_reset_not_deleted)).show();
                    return;
                }
                final Sheet s = new Sheet(a, Lang.t(R.string.save_reset_done_title), Lang.t(R.string.save_reset_done_about));
                if (done.backup != null) s.note(Lang.t(R.string.save_reset_done_backup, done.backup.zip.getPath()));
                s.action(Lang.t(R.string.common_ok), null, true, false, null).show();
            });
        }, "b4s:save-reset").start();
    }
}
