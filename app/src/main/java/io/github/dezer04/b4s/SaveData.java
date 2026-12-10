package io.github.dezer04.b4s;

import android.content.Context;
import android.os.Build;
import android.os.Environment;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileWriter;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.PrintWriter;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Date;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * B4S SAVE (docs/research/savedata-backup-import.md): the game's saves, as Pengaturan › Data game › Save data backs
 * them up, imports and resets them. The layout is runtime/pcport/runtime_savedata.c's (the same file as krixsan's PC
 * port, so a PC save folder is laid out the same way):
 *   /sdcard/B4S/user/savedata/1/CUSA01159/<dir>/            the files the game writes (CUSA011590000/BSR4_SUMERAGI.DAT)
 *   /sdcard/B4S/user/savedata/1/CUSA01159/<dir>.sce_sys/    param.bin (OrbisSaveDataParam, 1328 bytes), icon0.png
 *   /sdcard/B4S/user/savedata/1/CUSA01159.memory/memory.dat SaveDataMemory (this game does not use it)
 * User id 1 is runtime_services.c's USER_ID (sceUserServiceGetInitialUser); the title folder is the game's
 * param.sfo TITLE_ID (no INSTALL_DIR_SAVEDATA in CUSA01159). Every change goes through a folder next to the saves
 * and a rename, after an automatic backup in /sdcard/B4S/backup, and never while the game's process runs.
 */
final class SaveData {
    private static final String TAG = "B4S";
    static final String TITLE = AppFiles.TITLE_ID;
    /** The user id the runtime gives the game. */
    static final int USER = 1;
    /** The directory the game mounts (sceSaveDataMount2 "CUSA011590000") and its one file. */
    static final String MAIN_DIR = TITLE + "0000";
    static final String GAME_FILE = "BSR4_SUMERAGI.DAT";
    static final String MANIFEST = "b4s-save-manifest.json";
    static final String FORMAT = "b4s-savedata";
    static final int PARAM_SIZE = 1328;
    /** Automatic backups kept in backupDir(). */
    static final int KEEP_AUTO = 10;
    static final String AUTO_PREFIX = "B4S-save-auto-";
    static final String MANUAL_PREFIX = "B4S-save-";
    /** The param.bin of a save made here, when an import brings none: the game's own words (a PC save's param.bin). */
    static final String DEFAULT_TITLE = "戦国BASARA4 皇";
    static final String DEFAULT_SUBTITLE = "セーブデータ";
    private static final String STAGING = ".b4s-import-";
    private static final String OLD = ".b4s-old-";

    private SaveData() {
    }

    static File savedataDir() {
        return new File(AppFiles.userDir(), "savedata");
    }

    static File userSaveDir() {
        return new File(savedataDir(), Integer.toString(USER));
    }

    static File titleDir() {
        return new File(userSaveDir(), TITLE);
    }

    static File memoryDir() {
        return new File(userSaveDir(), TITLE + ".memory");
    }

    static File backupDir() {
        return new File(AppFiles.dataDir(), "backup");
    }

    static File downloadDir() {
        return Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS);
    }

    static File logFile() {
        return new File(AppFiles.logDir(), "savedata.log");
    }

    static boolean gameRunning(Context c) {
        return GameCacheSetting.gameRunning(c);
    }

    // --- what is there ------------------------------------------------------------------------------------

    /** One save directory (a folder under CUSA01159 with its .sce_sys beside it). */
    static final class Dir {
        final String name;
        final long bytes;
        final int files;
        /** The newest of its files, ms (0: none). */
        final long time;
        final String title, subtitle;

        Dir(String name, long bytes, int files, long time, String title, String subtitle) {
            this.name = name;
            this.bytes = bytes;
            this.files = files;
            this.time = time;
            this.title = title;
            this.subtitle = subtitle;
        }

        String line() {
            return Lang.t(R.string.save_dir_line, name, time > 0 ? date(time) : Lang.t(R.string.save_no_date), size(bytes), files);
        }
    }

    /** The save directories of user 1, by name. */
    static List<Dir> current() {
        return dirsIn(titleDir());
    }

    static List<Dir> dirsIn(File title) {
        final List<Dir> out = new ArrayList<>();
        final File[] all = title.listFiles();
        if (all == null) return out;
        Arrays.sort(all, (x, y) -> x.getName().compareTo(y.getName()));
        for (File d : all) {
            final String n = d.getName();
            if (!d.isDirectory() || n.startsWith(".") || n.endsWith(".sce_sys")) continue;
            final long[] t = tally(d, new long[3]);
            final File meta = new File(title, n + ".sce_sys");
            tally(meta, t);
            final String[] p = readParamBin(new File(meta, "param.bin"));
            out.add(new Dir(n, t[0], (int) t[1], t[2], p[0], p[1]));
        }
        return out;
    }

    static File memoryFile() {
        return new File(memoryDir(), "memory.dat");
    }

    /** Anything to back up for this title (any user id). */
    static boolean hasAny() {
        return !files().isEmpty();
    }

    /** One line for Pengaturan: what the save is now. */
    static String summary() {
        final List<Dir> dirs = current();
        if (dirs.isEmpty()) {
            return memoryFile().isFile() ? Lang.t(R.string.save_summary_memory_only, size(memoryFile().length()))
                    : Lang.t(R.string.save_summary_none);
        }
        long bytes = 0, time = 0;
        for (Dir d : dirs) {
            bytes += d.bytes;
            time = Math.max(time, d.time);
        }
        if (dirs.size() == 1) return Lang.t(R.string.save_summary_one, dirs.get(0).line());
        return Lang.t(R.string.save_summary_many, dirs.size(), date(time), size(bytes));
    }

    /** {bytes, files, newest ms} of a tree, added to t. */
    private static long[] tally(File f, long[] t) {
        if (f.isFile()) {
            t[0] += f.length();
            t[1]++;
            t[2] = Math.max(t[2], f.lastModified());
            return t;
        }
        final File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) tally(k, t);
        return t;
    }

    /**
     * Title folders elsewhere under savedata/ (another user id, or a title other than CUSA01159, e.g. the runtime's
     * "UNKNOWN" when it cannot read param.sfo) that hold save directories. No app version wrote saves anywhere but
     * savedata/1/CUSA01159 (git history), so this is normally empty; when not, Pengaturan offers to import them.
     */
    static List<File> elsewhere() {
        final List<File> out = new ArrayList<>();
        final File[] users = savedataDir().listFiles(File::isDirectory);
        if (users == null) return out;
        for (File u : users) {
            if (u.getName().startsWith(".")) continue;
            final File[] titles = u.listFiles(File::isDirectory);
            if (titles == null) continue;
            for (File t : titles) {
                final String n = t.getName();
                if (n.startsWith(".") || n.endsWith(".memory")) continue;
                if (u.getName().equals(Integer.toString(USER)) && n.equals(TITLE)) continue;
                if (!dirsIn(t).isEmpty()) out.add(t);
            }
        }
        return out;
    }

    // --- backup -------------------------------------------------------------------------------------------

    /** A file of the title's trees: its path in a backup (savedata/<user>/...) and on the phone. */
    private static final class Entry {
        final String path;
        final File file;

        Entry(String path, File file) {
            this.path = path;
            this.file = file;
        }
    }

    /** Every file of savedata/<user id>/CUSA01159 and CUSA01159.memory, for every user id (normally only 1). */
    private static List<Entry> files() {
        final List<Entry> out = new ArrayList<>();
        final File[] users = savedataDir().listFiles(f -> f.isDirectory() && f.getName().matches("\\d+"));
        if (users == null) return out;
        Arrays.sort(users, (x, y) -> x.getName().compareTo(y.getName()));
        for (File u : users) {
            for (String sub : new String[] {TITLE, TITLE + ".memory"}) {
                collect(new File(u, sub), "savedata/" + u.getName() + "/" + sub, out);
            }
        }
        return out;
    }

    private static void collect(File f, String path, List<Entry> out) {
        if (f.isFile()) {
            if (!f.getName().endsWith(".bbtmp")) out.add(new Entry(path, f)); // runtime_savedata.c's half-written temp
            return;
        }
        final File[] kids = f.listFiles();
        if (kids == null) return;
        Arrays.sort(kids, (x, y) -> x.getName().compareTo(y.getName()));
        for (File k : kids) collect(k, path + "/" + k.getName(), out);
    }

    static final class Backup {
        final File zip;
        final int files;
        final long bytes;

        Backup(File zip, int files, long bytes) {
            this.zip = zip;
            this.files = files;
            this.bytes = bytes;
        }
    }

    /** "Belum ada save": nothing to back up. */
    static final class NoSave extends IOException {
        NoSave() {
            super(Lang.t(R.string.save_none_yet));
        }
    }

    /**
     * The title's trees as a zip at `out` (written beside it, then renamed): savedata/<user>/... as on the phone, and
     * b4s-save-manifest.json (app version, date, user ids, every file with its size and SHA-256, the save dirs).
     */
    static Backup writeBackup(File out, String reason) throws IOException {
        final List<Entry> entries = files();
        if (entries.isEmpty()) throw new NoSave();
        final File parent = out.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) throw new IOException(Lang.t(R.string.save_error_mkdir, parent));
        final File tmp = new File(out.getPath() + ".tmp");
        long bytes = 0;
        final JSONArray list = new JSONArray();
        final Set<String> users = new HashSet<>();
        try (FileOutputStream fo = new FileOutputStream(tmp); ZipOutputStream zip = new ZipOutputStream(fo)) {
            final byte[] buf = new byte[1 << 16];
            for (Entry e : entries) {
                final ZipEntry z = new ZipEntry(e.path);
                z.setTime(e.file.lastModified());
                zip.putNextEntry(z);
                final MessageDigest sha = sha256();
                long n = 0;
                try (InputStream in = new FileInputStream(e.file)) {
                    for (int k; (k = in.read(buf)) > 0; ) {
                        zip.write(buf, 0, k);
                        sha.update(buf, 0, k);
                        n += k;
                    }
                }
                zip.closeEntry();
                bytes += n;
                users.add(e.path.split("/")[1]);
                list.put(new JSONObject().put("path", e.path).put("size", n).put("sha256", hex(sha.digest()))
                        .put("modified", e.file.lastModified()));
            }
            // The save dirs (an empty one has no file in the zip) and what param.bin says of them.
            final JSONArray saves = new JSONArray();
            for (String u : users) {
                for (Dir d : dirsIn(new File(new File(savedataDir(), u), TITLE))) {
                    saves.put(new JSONObject().put("user", Integer.parseInt(u)).put("dir", d.name).put("title", d.title)
                            .put("subtitle", d.subtitle).put("modified", d.time).put("bytes", d.bytes));
                }
            }
            final JSONArray ids = new JSONArray();
            for (String u : users) ids.put(Integer.parseInt(u));
            final JSONObject m = new JSONObject()
                    .put("format", FORMAT).put("version", 1)
                    .put("app", "B4S-Android").put("appVersion", BuildConfig.VERSION_NAME).put("appVersionCode", BuildConfig.VERSION_CODE)
                    .put("created", new SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ssZ", Locale.ROOT).format(new Date()))
                    .put("reason", reason)
                    .put("device", Build.MANUFACTURER + " " + Build.MODEL)
                    .put("titleId", TITLE).put("userIds", ids)
                    .put("layout", "savedata/<user id>/<title id>/<dir>/ (game files), <dir>.sce_sys/ (param.bin, icon0.png), "
                            + "<title id>.memory/memory.dat; runtime/pcport/runtime_savedata.c")
                    .put("files", list).put("saves", saves);
            zip.putNextEntry(new ZipEntry(MANIFEST));
            zip.write(m.toString(2).getBytes(StandardCharsets.UTF_8));
            zip.closeEntry();
            zip.finish();
            fo.getFD().sync();
        } catch (JSONException e) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            throw new IOException("manifest: " + e.getMessage());
        } catch (IOException | RuntimeException e) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            throw e;
        }
        if (out.exists() && !out.delete()) throw new IOException(Lang.t(R.string.save_error_replace, out));
        if (!tmp.renameTo(out)) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            throw new IOException(Lang.t(R.string.save_error_save, out));
        }
        return new Backup(out, entries.size(), bytes);
    }

    /** `dir`/`base`.zip, or base-2.zip, base-3.zip, ... when one is there already (two backups in one second). */
    private static File unique(File dir, String base) {
        File f = new File(dir, base + ".zip");
        for (int n = 2; f.exists(); n++) f = new File(dir, base + "-" + n + ".zip");
        return f;
    }

    /** Backup Save: /sdcard/Download/B4S-save-<yyyyMMdd-HHmmss>.zip. */
    static Backup manualBackup() throws IOException {
        final Backup b = writeBackup(unique(downloadDir(), MANUAL_PREFIX + stamp()), "manual");
        log("BACKUP ok " + b.zip + " (" + b.files + " file, " + size(b.bytes) + ")");
        return b;
    }

    /**
     * The automatic backup before an import or a reset, /sdcard/B4S/backup/B4S-save-auto-<date>-<reason>.zip (the
     * newest KEEP_AUTO are kept). Null when there is nothing to back up.
     */
    static Backup autoBackup(String reason) throws IOException {
        if (!hasAny()) return null;
        final Backup b = writeBackup(unique(backupDir(), AUTO_PREFIX + stamp() + "-" + reason), reason);
        log("AUTO-BACKUP ok " + b.zip + " (" + b.files + " file, " + size(b.bytes) + ")");
        prune(false);
        return b;
    }

    /**
     * B4S, 2026-12-08: the newest KEEP_AUTO automatic backups of one kind are kept: the ones before a game start (`start`)
     * and the ones before an import or a reset each count on their own, so ten starts never take the backup an import made.
     */
    private static void prune(boolean start) {
        int kept = 0;
        for (File f : autoBackups()) {
            if (isStartBackup(f) != start) continue;
            if (++kept > KEEP_AUTO && f.delete()) log("AUTO-BACKUP removed old " + f.getName());
        }
    }

    /** B4S, 2026-12-08: the reason in the name of the backup made as a game starts (startBackup). */
    static final String START_REASON = "sebelum-main";
    /** startBackup's note of the save it last backed up (its files' paths, sizes and times) and that zip's name. */
    private static final String START_MARK = ".last-start-backup";

    static boolean isStartBackup(File f) {
        return f.getName().contains("-" + START_REASON);
    }

    /**
     * B4S, 2026-12-08 (docs/research/fitur-tambahan-2026-12-08.md, quick win 5): a backup of the save each time the game
     * starts, made by GameActivity before the runtime starts (the game never writes meanwhile), as
     * /sdcard/B4S/backup/B4S-save-auto-<date>-sebelum-main.zip; the newest KEEP_AUTO of these are kept (prune). A save
     * that did not change since the last one (the same files, sizes and times) is not backed up again, so the ten kept
     * are ten different saves. Null when nothing was written. The game has only one autosave slot, and a crash while it
     * writes could spoil it: Impor Save › Backup otomatis puts one of these back.
     */
    static Backup startBackup() throws IOException {
        final List<Entry> entries = files();
        if (entries.isEmpty()) return null;
        final StringBuilder print = new StringBuilder();
        for (Entry e : entries) print.append(e.path).append(':').append(e.file.length()).append(':').append(e.file.lastModified()).append('\n');
        final File mark = new File(backupDir(), START_MARK);
        final String last = AppFiles.readText(mark);
        if (last != null) {
            final int cut = last.lastIndexOf("\nzip=");
            if (cut >= 0 && last.substring(0, cut + 1).equals(print.toString())
                    && new File(backupDir(), last.substring(cut + 5).trim()).isFile()) {
                return null; // unchanged since that backup, which is still there
            }
        }
        final Backup b = writeBackup(unique(backupDir(), AUTO_PREFIX + stamp() + "-" + START_REASON), START_REASON);
        log("START-BACKUP ok " + b.zip + " (" + b.files + " file, " + size(b.bytes) + ")");
        AppFiles.writeText(mark, print + "zip=" + b.zip.getName() + "\n");
        prune(true);
        return b;
    }

    /** The automatic backups, newest first. */
    static File[] autoBackups() {
        final File[] all = backupDir().listFiles(f -> f.isFile() && f.getName().startsWith(AUTO_PREFIX) && f.getName().endsWith(".zip"));
        if (all == null) return new File[0];
        Arrays.sort(all, (x, y) -> x.lastModified() != y.lastModified() ? Long.compare(y.lastModified(), x.lastModified())
                : y.getName().compareTo(x.getName()));
        return all;
    }

    // --- changes: staging, swap, recovery ---------------------------------------------------------------------

    /**
     * Leftovers of a change cut short (the app killed between the renames): the old trees go back when the new ones
     * are not in place, else they go; a staging folder always goes.
     */
    static void recover() {
        final File[] left = userSaveDir().listFiles(f -> f.getName().startsWith(OLD) || f.getName().startsWith(STAGING));
        if (left == null) return;
        for (File f : left) {
            if (f.getName().startsWith(OLD)) {
                for (File target : new File[] {titleDir(), memoryDir()}) {
                    final File old = new File(f, target.getName());
                    if (old.exists() && !target.exists()) {
                        log("RECOVER " + old + " -> " + target + (old.renameTo(target) ? " ok" : " FAILED"));
                    }
                }
            }
            deleteTree(f);
        }
    }

    /**
     * Puts staging/CUSA01159 and staging/CUSA01159.memory, those that are there, in place of the current trees; with
     * `replaceAll` a current tree goes even when staging has none for it (a full restore, a reset). The current ones
     * are renamed aside first and come back when a later rename fails; at the end they are deleted (the caller made
     * a backup of them).
     */
    static void swapIn(File staging, boolean replaceAll) throws IOException {
        final File old = new File(userSaveDir(), OLD + stamp());
        if (!old.mkdirs()) throw new IOException(Lang.t(R.string.save_error_mkdir, old));
        final List<File[]> moved = new ArrayList<>(); // {from, to}, to undo
        try {
            for (File target : new File[] {titleDir(), memoryDir()}) {
                final File fresh = new File(staging, target.getName());
                if (!fresh.exists() && !replaceAll) continue;
                if (target.exists()) {
                    final File aside = new File(old, target.getName());
                    if (!target.renameTo(aside)) throw new IOException(Lang.t(R.string.save_error_move, target));
                    moved.add(new File[] {target, aside});
                }
                if (fresh.exists()) {
                    if (!fresh.renameTo(target)) throw new IOException(Lang.t(R.string.save_error_install, target));
                    moved.add(new File[] {fresh, target});
                }
            }
        } catch (IOException e) {
            for (int i = moved.size() - 1; i >= 0; i--) {
                final File[] m = moved.get(i);
                if (!m[1].renameTo(m[0])) Log.w(TAG, "save swap: cannot undo " + m[1] + " -> " + m[0]);
            }
            recover();
            throw e;
        }
        deleteTree(old);
    }

    /** A fresh staging folder beside the saves (the same volume, so swapIn's renames are cheap and whole). */
    static File newStaging() throws IOException {
        final File s = new File(userSaveDir(), STAGING + stamp());
        if (!s.mkdirs()) throw new IOException(Lang.t(R.string.save_error_mkdir, s));
        return s;
    }

    static final class Reset {
        final Backup backup;
        final List<Dir> removed;

        Reset(Backup backup, List<Dir> removed) {
            this.backup = backup;
            this.removed = removed;
        }
    }

    /** Reset Save: an automatic backup, then the title's trees of user 1 renamed aside and deleted. */
    static Reset reset(Context c) throws IOException {
        if (gameRunning(c)) throw new IOException(Lang.t(R.string.save_error_game_running));
        recover();
        final List<Dir> before = current();
        if (before.isEmpty() && !memoryFile().isFile()) throw new NoSave();
        final Backup b = autoBackup("sebelum-reset");
        final File staging = newStaging();
        try {
            swapIn(staging, true); // nothing new: both trees go
        } finally {
            deleteTree(staging);
        }
        final StringBuilder s = new StringBuilder("RESET ok, backup " + (b != null ? b.zip : "-") + ", removed:");
        for (Dir d : before) s.append(' ').append(d.name);
        log(s.toString());
        return new Reset(b, before);
    }

    // --- param.bin (OrbisSaveDataParam) -----------------------------------------------------------------------

    /**
     * runtime_savedata.c's param.bin: the OrbisSaveDataParam struct as it is in memory, 1328 bytes, little-endian:
     * title[128] (param.sfo MAINTITLE), subtitle[128] (SUBTITLE), detail[1024] (DETAIL), userParam u32 at 1280
     * (SAVEDATA_LIST_PARAM), 4 bytes padding, mtime i64 at 1288 (seconds; the runtime reads the file's own time
     * instead), 32 reserved bytes. Strings are UTF-8 and end with a zero byte.
     */
    static byte[] paramBin(String title, String subtitle, String detail, int userParam, long mtimeSeconds) {
        final ByteBuffer b = ByteBuffer.allocate(PARAM_SIZE).order(ByteOrder.LITTLE_ENDIAN);
        putString(b, 0, title, 128);
        putString(b, 128, subtitle, 128);
        putString(b, 256, detail, 1024);
        b.putInt(1280, userParam);
        b.putLong(1288, mtimeSeconds);
        return b.array();
    }

    private static void putString(ByteBuffer b, int at, String s, int max) {
        if (s == null) return;
        final byte[] d = s.getBytes(StandardCharsets.UTF_8);
        int n = Math.min(d.length, max - 1);
        while (n > 0 && n < d.length && (d[n] & 0xC0) == 0x80) n--; // not inside a character
        for (int i = 0; i < n; i++) b.put(at + i, d[i]);
    }

    /** {title, subtitle} of a param.bin ("" when missing). */
    static String[] readParamBin(File f) {
        final String[] out = {"", ""};
        if (!f.isFile() || f.length() < 256) return out;
        final byte[] d = new byte[256];
        try (InputStream in = new FileInputStream(f)) {
            int n = 0;
            while (n < d.length) {
                final int k = in.read(d, n, d.length - n);
                if (k < 0) break;
                n += k;
            }
        } catch (IOException e) {
            return out;
        }
        out[0] = cString(d, 0, 128);
        out[1] = cString(d, 128, 128);
        return out;
    }

    static String cString(byte[] d, int at, int max) {
        int n = 0;
        while (n < max && at + n < d.length && d[at + n] != 0) n++;
        return new String(d, at, n, StandardCharsets.UTF_8);
    }

    // --- small pieces ---------------------------------------------------------------------------------------

    static MessageDigest sha256() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    static String hex(byte[] d) {
        final StringBuilder s = new StringBuilder(d.length * 2);
        for (byte b : d) s.append(String.format(Locale.ROOT, "%02x", b & 0xff));
        return s.toString();
    }

    /** Copies `in` to `out` through out.tmp and a rename; checks the size and SHA-256 when given (-1 / null: not). */
    static void writeFile(InputStream in, File out, long size, String sha, long time) throws IOException {
        final File dir = out.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException(Lang.t(R.string.save_error_mkdir, dir));
        final File tmp = new File(out.getPath() + ".tmp");
        final MessageDigest md = sha256();
        long n = 0;
        try (FileOutputStream o = new FileOutputStream(tmp)) {
            final byte[] buf = new byte[1 << 16];
            for (int k; (k = in.read(buf)) > 0; ) {
                o.write(buf, 0, k);
                md.update(buf, 0, k);
                n += k;
            }
            o.getFD().sync();
        } catch (IOException e) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            throw e;
        }
        if ((size >= 0 && n != size) || (sha != null && !sha.equalsIgnoreCase(hex(md.digest())))) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            throw new IOException(Lang.t(R.string.save_error_manifest_mismatch, out.getName()));
        }
        if (!tmp.renameTo(out)) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            throw new IOException(Lang.t(R.string.save_error_write, out));
        }
        if (time > 0) //noinspection ResultOfMethodCallIgnored
            out.setLastModified(time);
    }

    static void writeBytes(File out, byte[] data, long time) throws IOException {
        writeFile(new java.io.ByteArrayInputStream(data), out, data.length, null, time);
    }

    static void copyTree(File from, File to) throws IOException {
        if (from.isFile()) {
            try (InputStream in = new FileInputStream(from)) {
                writeFile(in, to, from.length(), null, from.lastModified());
            }
            return;
        }
        if (!to.isDirectory() && !to.mkdirs()) throw new IOException(Lang.t(R.string.save_error_mkdir, to));
        final File[] kids = from.listFiles();
        if (kids != null) for (File k : kids) copyTree(k, new File(to, k.getName()));
    }

    static void deleteTree(File f) {
        final File[] kids = f.isDirectory() ? f.listFiles() : null;
        if (kids != null) for (File k : kids) deleteTree(k);
        if (f.exists() && !f.delete()) Log.w(TAG, "cannot delete " + f);
    }

    static String stamp() {
        return new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date());
    }

    static String date(long ms) {
        return new SimpleDateFormat("dd-MM-yyyy HH:mm", Locale.ROOT).format(new Date(ms));
    }

    static String size(long bytes) {
        if (bytes >= 1e6) return String.format(Locale.ROOT, "%.1f MB", bytes / 1e6);
        if (bytes >= 1e3) return String.format(Locale.ROOT, "%.0f KB", bytes / 1e3);
        return bytes + " B";
    }

    /** One line in /sdcard/B4S/logs/savedata.log (Kirim Log takes it); over 512 KB it starts again as .log.1. */
    static synchronized void log(String line) {
        Log.i(TAG, "savedata: " + line);
        try {
            final File f = logFile();
            final File dir = f.getParentFile();
            if (dir != null && !dir.isDirectory() && !dir.mkdirs()) return;
            if (f.length() > (512L << 10)) {
                final File prev = new File(f.getPath() + ".1");
                //noinspection ResultOfMethodCallIgnored
                prev.delete();
                //noinspection ResultOfMethodCallIgnored
                f.renameTo(prev);
            }
            try (PrintWriter w = new PrintWriter(new FileWriter(f, true))) {
                w.println(new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT).format(new Date()) + " ["
                        + BuildConfig.VERSION_NAME + "] " + line);
            }
        } catch (IOException | RuntimeException e) {
            Log.w(TAG, "savedata.log", e);
        }
    }

    /** For an OutputStream copy outside this class (LogShare's share copy). */
    static void copy(InputStream in, OutputStream out) throws IOException {
        final byte[] buf = new byte[1 << 16];
        for (int k; (k = in.read(buf)) > 0; ) out.write(buf, 0, k);
    }
}
