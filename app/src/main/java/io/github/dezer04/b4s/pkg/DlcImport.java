// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.Closeable;
import java.io.EOFException;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.zip.CRC32;
import java.util.zip.Inflater;
import java.util.zip.InflaterInputStream;

/**
 * B4S, 2026-12-09: Tambah DLC's installer, without Android (tools/app/pkgtest runs it on the PC). It takes a .zip
 * ({@link #importZip}: read through the zip's own table of contents from a seekable channel, one entry at a time, so
 * the zip is never copied whole), a folder ({@link #importFolder}, read by path) or one DLC package
 * ({@link #installPkg}), and installs every add-on in it to {@code <dlcDir>/<content id>/}, the folder the game reads
 * (runtime_content.c: each subfolder with sce_sys/param.sfo):
 * <ul>
 * <li>an add-on already unpacked: any folder, at any depth, that holds sce_sys/param.sfo. Its param.sfo is checked
 *     like a package's ({@link GamePreparer#checkUnpacked}: CUSA01159, category ac, a content id) and its files are
 *     copied with their paths below that folder (sce_sys/..., *.dlcp);</li>
 * <li>a .pkg: checked like a picked package ({@link GamePreparer#check}) and unpacked with PkgExtractor, as the
 *     preparation does for a chosen DLC package. One in a zip is first copied to a scratch file (deleted after), so
 *     the extra space needed is the largest package, not the zip.</li>
 * </ul>
 * An add-on that is already there with the same files (same names and sizes) is skipped. A copied file is written
 * under a temporary name and renamed once complete, and sce_sys/param.sfo is written last, so the game never takes a
 * half-copied add-on; one stopped half-way that was not there before is removed. Zip entries whose names leave their
 * folder ("..", absolute paths) are never written. The caller writes the content profile afterwards
 * ({@link GamePreparer#rewriteDlcProfile}). Messages for the player are Indonesian.
 */
public final class DlcImport {
    /** What a temporary file is called while it is written (renamed when complete). */
    static final String PART = ".b4s-part";
    /** Free space left on the phone after a copy. */
    static final long RESERVE = 64L << 20;

    private DlcImport() {}

    /** Progress for the player. */
    public interface Listener {
        /** @param text e.g. "DLC 3 dari 56: DLCXBGMXXXXXX001" (the launcher's language, PkgText); @param percent 0..100 */
        void progress(String text, int percent);
    }

    /** What an import did, for the summary (several sources may add to one report). */
    public static final class Report {
        /** {name in the source, content id}. */
        public final List<String[]> installed = new ArrayList<>();
        /** {name, why} (the launcher's language, PkgText): already there. */
        public final List<String[]> skipped = new ArrayList<>();
        /** {name, why} (the launcher's language, PkgText): not an add-on of this game, unreadable, no space. */
        public final List<String[]> refused = new ArrayList<>();
        public boolean cancelled;
        /** Bytes written. */
        public long bytes;
        /** Content ids met in this import, so one add-on twice (two zips, a zip and a folder) is written once. */
        final Set<String> seen = new HashSet<>();
    }

    private static final class Cancelled extends IOException {
        private static final long serialVersionUID = 1L;

        Cancelled() {
            super(PkgText.t("pkg_cancelled", "Dibatalkan."));
        }
    }

    // ---- entry points ------------------------------------------------------------------------------------------------

    /**
     * Every add-on in a .zip: unpacked folders and .pkg files (see the class comment). {@code ch} must allow positional
     * reads (a file, not a pipe); the caller closes it. {@code scratch}: where a .pkg in the zip is copied to.
     */
    public static void importZip(FileChannel ch, String zipName, File dlcDir, File scratch, Listener l, AtomicBoolean cancel,
                                 Report r) {
        final ZipSource z;
        try {
            z = new ZipSource(ch, zipName);
        } catch (IOException e) {
            r.refused.add(new String[] {zipName, PkgText.t("pkg_dlc_not_zip", "Bukan file .zip yang bisa dibaca: %1$s", e.getMessage())});
            return;
        }
        run(z, dlcDir, scratch, l, cancel, r);
    }

    /**
     * Every add-on in a folder (unpacked add-on folders below it, or the folder itself; .pkg files read in place).
     * {@code dlcDir} itself is left out when it is inside.
     */
    public static void importFolder(File dir, File dlcDir, File scratch, Listener l, AtomicBoolean cancel, Report r) {
        final DirSource d = new DirSource(dir, dlcDir);
        run(d, dlcDir, scratch, l, cancel, r);
    }

    /**
     * One add-on package (a picked file in folder mode, a .pkg in a zip or a folder): checked, unpacked to
     * {@code <dlcDir>/<content id>/} (files already written by an earlier run are kept). The caller closes {@code ch}.
     */
    public static void installPkg(FileChannel ch, String name, File dlcDir, Listener l, AtomicBoolean cancel, Report r) {
        final Progress p = new Progress(l, 1, 0);
        p.unit(name);
        installPkg(ch, name, dlcDir, p, cancel != null ? cancel : new AtomicBoolean(), r);
    }

    // ---- planning ----------------------------------------------------------------------------------------------------

    /** The add-ons in a source: the unpacked ones by their folder ("" for the source's top), then the packages. */
    private static void run(Source src, File dlcDir, File scratch, Listener l, AtomicBoolean cancelFlag, Report r) {
        final AtomicBoolean cancel = cancelFlag != null ? cancelFlag : new AtomicBoolean();
        try {
            final String sfo = "sce_sys/param.sfo";
            final Map<String, Item> roots = new TreeMap<>(); // folder ("" or ending in '/') -> its param.sfo
            final List<Item> pkgs = new ArrayList<>();
            for (Item it : src.items) {
                if (it.path.toLowerCase(Locale.ROOT).endsWith(".pkg")) pkgs.add(it);
                else if (it.path.equals(sfo)) roots.put("", it);
                else if (it.path.endsWith("/" + sfo)) roots.put(it.path.substring(0, it.path.length() - sfo.length()), it);
            }
            // Each other file belongs to the deepest add-on folder above it; files outside every add-on are left alone.
            final Map<String, List<Item>> files = new HashMap<>();
            for (String root : roots.keySet()) files.put(root, new ArrayList<>());
            for (Item it : src.items) {
                if (it.path.toLowerCase(Locale.ROOT).endsWith(".pkg")) continue;
                for (int cut = it.path.lastIndexOf('/'); ; cut = it.path.lastIndexOf('/', cut - 1)) {
                    final String root = cut < 0 ? "" : it.path.substring(0, cut + 1);
                    final List<Item> in = files.get(root);
                    if (in != null) {
                        in.add(it);
                        break;
                    }
                    if (cut < 0) break;
                }
            }
            if (src.unsafe.size() > 0) {
                r.refused.add(new String[] {src.name, PkgText.t("pkg_dlc_unsafe_names", "%1$d file dilewati karena namanya keluar dari "
                        + "foldernya (misalnya ../ atau path absolut), contohnya %2$s.", src.unsafe.size(), src.unsafe.get(0))});
            }
            if (roots.isEmpty() && pkgs.isEmpty()) {
                r.refused.add(new String[] {src.name, PkgText.t("pkg_dlc_none", "Tidak ada DLC di sini: tidak ada file .pkg, dan tidak "
                        + "ada folder berisi sce_sys/param.sfo.")});
                return;
            }
            long total = 0;
            for (List<Item> in : files.values()) for (Item it : in) total += it.size;
            for (Item it : pkgs) total += it.size;
            mkdirs(dlcDir);
            final Progress p = new Progress(l, roots.size() + pkgs.size(), total);
            for (Map.Entry<String, Item> e : roots.entrySet()) {
                if (cancel.get()) throw new Cancelled();
                final String root = e.getKey();
                final String name = root.isEmpty() ? src.name : root.substring(root.lastIndexOf('/', root.length() - 2) + 1, root.length() - 1);
                p.unit(name);
                long size = 0;
                for (Item it : files.get(root)) size += it.size;
                final long end = p.done + size;
                installUnpacked(src, root, name, e.getValue(), files.get(root), dlcDir, p, cancel, r);
                p.done = end;
            }
            for (Item it : pkgs) {
                if (cancel.get()) throw new Cancelled();
                final String name = it.path.substring(it.path.lastIndexOf('/') + 1);
                p.unit(name);
                final long end = p.done + it.size;
                installPkgItem(src, it, name, dlcDir, scratch, p, cancel, r);
                p.done = end;
            }
        } catch (Cancelled e) {
            r.cancelled = true;
        } catch (IOException e) {
            r.refused.add(new String[] {src.name, PkgText.t("pkg_dlc_failed", "Gagal: %1$s", e.getMessage())});
        } finally {
            try {
                src.close();
            } catch (IOException ignored) {
                // read-only
            }
        }
        if (cancel.get()) r.cancelled = true;
    }

    // ---- an unpacked add-on ------------------------------------------------------------------------------------------

    private static void installUnpacked(Source src, String root, String name, Item sfoItem, List<Item> items, File dlcDir,
                                        Progress p, AtomicBoolean cancel, Report r) throws Cancelled {
        final Sfo sfo;
        try {
            if (sfoItem.size > (1 << 20)) {
                throw new PkgException(PkgException.Kind.CORRUPT, PkgText.t("pkg_dlc_sfo_too_large", "param.sfo terlalu besar"));
            }
            final byte[] data;
            try (InputStream in = src.open(sfoItem)) {
                data = readAll(in, (int) sfoItem.size);
            }
            sfo = Sfo.parse(data);
        } catch (IOException e) {
            r.refused.add(new String[] {name, PkgText.t("pkg_dlc_sfo_unreadable", "sce_sys/param.sfo tidak bisa dibaca: %1$s",
                    e.getMessage())});
            return;
        }
        final GamePreparer.Checked c = GamePreparer.checkUnpacked(sfo, name);
        if (c.problem != null) {
            r.refused.add(new String[] {name, c.problem});
            return;
        }
        if (!GamePreparer.ROLE_DLC.equals(c.role)) {
            r.refused.add(new String[] {name, GamePreparer.ROLE_BASE.equals(c.role)
                    ? PkgText.t("pkg_dlc_folder_is_base", "Bukan DLC: ini folder game dasar. Game dipilih lewat \"Pilih Folder Game\" "
                            + "atau \"Pilih File .pkg\".")
                    : PkgText.t("pkg_dlc_folder_is_update", "Bukan DLC: ini folder update. Game dipilih lewat \"Pilih Folder Game\" "
                            + "atau \"Pilih File .pkg\".")});
            return;
        }
        final String id = c.info.contentId;
        if (!r.seen.add(id)) {
            r.skipped.add(new String[] {name, PkgText.t("pkg_dlc_same_twice", "DLC yang sama (%1$s) sudah dipasang dari bagian lain.",
                    label(id))});
            return;
        }
        final File out = new File(dlcDir, id);
        final boolean existed = out.isDirectory();
        final List<Item> todo = new ArrayList<>();
        Item sfoTodo = null;
        long need = 0;
        for (Item it : items) {
            final File f = new File(out, it.path.substring(root.length()));
            if (f.isFile() && f.length() == it.size) continue;
            if (it == sfoItem) sfoTodo = it;
            else todo.add(it);
            need += it.size;
        }
        if (existed && todo.isEmpty() && sfoTodo == null) {
            r.skipped.add(new String[] {name, PkgText.t("pkg_dlc_installed_same", "Sudah terpasang (%1$s, file sama).", label(id))});
            return;
        }
        final long free = dlcDir.getUsableSpace();
        if (need + RESERVE > free) {
            r.refused.add(new String[] {name, PkgText.t("pkg_dlc_no_space", "Ruang penyimpanan tidak cukup: butuh %1$.1f MB, tersedia "
                    + "%2$.1f MB.", need / 1e6, free / 1e6)});
            return;
        }
        // param.sfo last: the game takes the folder once it is there.
        if (sfoTodo != null) todo.add(sfoTodo);
        try {
            mkdirs(out);
            final String base = out.getCanonicalPath() + File.separator;
            for (Item it : todo) {
                if (cancel.get()) throw new Cancelled();
                final File f = new File(out, it.path.substring(root.length()));
                if (!f.getCanonicalPath().startsWith(base)) {
                    throw new IOException(PkgText.t("pkg_dlc_unsafe_name", "nama file tidak aman: %1$s", it.path));
                }
                try (InputStream in = src.open(it)) {
                    r.bytes += write(in, it.size, f, p, cancel);
                }
            }
            r.installed.add(new String[] {name, id});
        } catch (Cancelled e) {
            if (!existed) GamePreparer.deleteTree(out);
            throw e;
        } catch (IOException e) {
            if (!existed) GamePreparer.deleteTree(out);
            r.refused.add(new String[] {name, PkgText.t("pkg_dlc_copy_failed", "Gagal disalin: %1$s", e.getMessage())});
        }
    }

    /** One file from {@code in} to {@code to} through a temporary name; returns the bytes written. */
    private static long write(InputStream in, long size, File to, Progress p, AtomicBoolean cancel) throws IOException {
        final File dir = to.getParentFile();
        mkdirs(dir);
        if (to.isDirectory()) throw new IOException(PkgText.t("pkg_dlc_is_folder", "%1$s adalah folder, bukan file", to));
        final File part = new File(dir, to.getName() + PART);
        long n = 0;
        try {
            try (OutputStream o = new FileOutputStream(part)) {
                final byte[] buf = new byte[1 << 20];
                for (int k; (k = in.read(buf)) > 0; ) {
                    if (cancel.get()) throw new Cancelled();
                    o.write(buf, 0, k);
                    n += k;
                    p.add(k);
                }
            }
            if (n != size) throw new IOException(PkgText.t("pkg_dlc_short_write", "%1$s: %2$d dari %3$d byte", to.getName(), n, size));
            Files.move(part.toPath(), to.toPath(), StandardCopyOption.REPLACE_EXISTING);
            return n;
        } finally {
            //noinspection ResultOfMethodCallIgnored
            part.delete();
        }
    }

    // ---- a package ---------------------------------------------------------------------------------------------------

    private static void installPkgItem(Source src, Item it, String name, File dlcDir, File scratch, Progress p, AtomicBoolean cancel,
                                       Report r) throws Cancelled {
        File f = src.file(it);
        final boolean copied = f == null;
        try {
            if (copied) {
                mkdirs(scratch.getAbsoluteFile().getParentFile());
                final long free = scratch.getAbsoluteFile().getParentFile().getUsableSpace();
                if (it.size + RESERVE > free) {
                    r.refused.add(new String[] {name, PkgText.t("pkg_dlc_no_space_unpack", "Ruang penyimpanan tidak cukup untuk "
                            + "membongkar file ini: butuh %1$.1f MB, tersedia %2$.1f MB.", it.size / 1e6, free / 1e6)});
                    return;
                }
                try (InputStream in = src.open(it)) {
                    write(in, it.size, scratch, p, cancel);
                }
                f = scratch;
            } else {
                p.add(it.size);
            }
            try (FileChannel ch = FileChannel.open(f.toPath(), StandardOpenOption.READ)) {
                installPkg(ch, name, dlcDir, p, cancel, r);
            }
        } catch (Cancelled e) {
            throw e;
        } catch (IOException e) {
            r.refused.add(new String[] {name, PkgText.t("pkg_dlc_read_failed", "Gagal dibaca: %1$s", e.getMessage())});
        } finally {
            //noinspection ResultOfMethodCallIgnored
            if (copied) scratch.delete();
        }
        if (cancel.get()) throw new Cancelled();
    }

    private static void installPkg(FileChannel ch, String name, File dlcDir, Progress p, AtomicBoolean cancel, Report r) {
        final GamePreparer.Checked c = GamePreparer.check(ch, name);
        if (c.problem != null) {
            r.refused.add(new String[] {name, c.problem});
            return;
        }
        if (!GamePreparer.ROLE_DLC.equals(c.role)) {
            r.refused.add(new String[] {name, GamePreparer.ROLE_BASE.equals(c.role)
                    ? PkgText.t("pkg_dlc_pkg_is_base", "Bukan DLC (game dasar). Game dasar dan update dipilih lewat \"Pilih File .pkg\".")
                    : PkgText.t("pkg_dlc_pkg_is_update", "Bukan DLC (update). Game dasar dan update dipilih lewat \"Pilih File .pkg\".")});
            return;
        }
        final String id = c.info.contentId;
        if (id == null || !id.matches(GamePreparer.CONTENT_ID_PATTERN)) {
            r.refused.add(new String[] {name, PkgText.t("pkg_dlc_unknown_content_id", "Content ID paket ini tidak dikenal (%1$s).", id)});
            return;
        }
        if (!r.seen.add(id)) {
            r.skipped.add(new String[] {name, PkgText.t("pkg_dlc_same_twice", "DLC yang sama (%1$s) sudah dipasang dari bagian lain.",
                    label(id))});
            return;
        }
        final File out = new File(dlcDir, id);
        final boolean existed = out.isDirectory();
        final PkgExtractor.Options o = new PkgExtractor.Options();
        o.resume = true;
        try (PkgFileSystem fs = PkgFileSystem.open(ch, name, 64)) {
            final long bytes = PkgExtractor.extract(fs, out, (done, total, file) -> p.within(done, total), cancel, o);
            r.bytes += bytes;
            if (existed && bytes == 0) {
                r.skipped.add(new String[] {name, PkgText.t("pkg_dlc_installed", "Sudah terpasang (%1$s).", label(id))});
            }
            else r.installed.add(new String[] {name, id});
        } catch (IOException e) {
            if (!existed) GamePreparer.deleteTree(out);
            if (cancel.get()) {
                r.cancelled = true;
                return;
            }
            r.refused.add(new String[] {name, GamePreparer.problem(e, null).getMessage()});
        }
    }

    // ---- sources -----------------------------------------------------------------------------------------------------

    /** A file in a zip or a folder: its path with '/', checked ({@link #safePath}). */
    static final class Item {
        final String path;
        final long size;
        /** Zip: the local header, the stored size, CRC-32, method and flags. */
        final long local, packed, crc;
        final int method, flags;
        /** Folder: the file. */
        final File file;

        Item(String path, long size, long local, long packed, long crc, int method, int flags) {
            this.path = path;
            this.size = size;
            this.local = local;
            this.packed = packed;
            this.crc = crc;
            this.method = method;
            this.flags = flags;
            this.file = null;
        }

        Item(String path, File file) {
            this.path = path;
            this.size = file.length();
            this.local = this.packed = this.crc = -1;
            this.method = this.flags = 0;
            this.file = file;
        }
    }

    abstract static class Source implements Closeable {
        final String name;
        final List<Item> items = new ArrayList<>();
        /** Names that leave their folder, never written. */
        final List<String> unsafe = new ArrayList<>();

        Source(String name) {
            this.name = name;
        }

        abstract InputStream open(Item it) throws IOException;

        /** The file itself when it can be read in place (a folder), else null (a zip entry: copied out first). */
        File file(Item it) {
            return null;
        }

        @Override
        public void close() throws IOException {
        }
    }

    /**
     * A name from a zip or a folder as a relative path with '/', or null when it would leave its folder: "..", an
     * absolute path, a drive letter, a NUL. "." and empty parts are dropped; '\' counts as a separator.
     */
    static String safePath(String raw) {
        if (raw == null || raw.isEmpty() || raw.indexOf('\0') >= 0) return null;
        final String s = raw.replace('\\', '/');
        if (s.startsWith("/") || (s.length() >= 2 && s.charAt(1) == ':')) return null;
        final StringBuilder out = new StringBuilder();
        for (String part : s.split("/")) {
            if (part.isEmpty() || part.equals(".")) continue;
            if (part.equals("..")) return null;
            if (out.length() > 0) out.append('/');
            out.append(part);
        }
        return out.length() == 0 ? null : out.toString();
    }

    /** A folder read by path ("Pilih Folder DLC"; the phone's storage with "Akses semua file"). */
    static final class DirSource extends Source {
        private static final int MAX_DEPTH = 12, MAX_FILES = 200000;
        private final String skip;

        DirSource(File dir, File skipDir) {
            super(dir.getName());
            String s = null;
            try {
                s = skipDir != null ? skipDir.getCanonicalPath() : null;
            } catch (IOException ignored) {
                // nothing to skip
            }
            skip = s;
            walk(dir, "", 0);
        }

        private void walk(File d, String prefix, int depth) {
            if (depth > MAX_DEPTH || items.size() >= MAX_FILES) return;
            try {
                if (skip != null && d.getCanonicalPath().equals(skip)) return;
            } catch (IOException e) {
                return;
            }
            final File[] kids = d.listFiles();
            if (kids == null) return;
            Arrays.sort(kids);
            for (File k : kids) {
                if (Files.isSymbolicLink(k.toPath())) continue;
                final String p = prefix.isEmpty() ? k.getName() : prefix + "/" + k.getName();
                if (k.isDirectory()) walk(k, p, depth + 1);
                else if (k.isFile() && !k.getName().endsWith(PART)) items.add(new Item(p, k));
            }
        }

        @Override
        InputStream open(Item it) throws IOException {
            return new FileInputStream(it.file);
        }

        @Override
        File file(Item it) {
            return it.file;
        }
    }

    /**
     * A zip read through its central directory (ZIP64 too) with positional reads: entries are found without reading
     * the data, and each one is read on its own (stored, or deflated), its size and CRC-32 checked at the end.
     */
    static final class ZipSource extends Source {
        private static final int EOCD = 0x06054b50, EOCD64 = 0x06064b50, LOCATOR64 = 0x07064b50, CENTRAL = 0x02014b50,
                LOCAL = 0x04034b50;
        private final FileChannel ch;
        private final long size;

        ZipSource(FileChannel ch, String name) throws IOException {
            super(name);
            this.ch = ch;
            size = ch.size();
            if (size < 22) throw new PkgException(PkgException.Kind.CORRUPT, PkgText.t("pkg_zip_too_small", "terlalu kecil"));
            final int tail = (int) Math.min(size, 22 + 0xFFFF + 20);
            final ByteBuffer t = read(size - tail, tail);
            int at = -1;
            for (int i = tail - 22; i >= 0; i--) {
                if (t.getInt(i) == EOCD) {
                    at = i;
                    break;
                }
            }
            if (at < 0) {
                throw new PkgException(PkgException.Kind.CORRUPT, PkgText.t("pkg_zip_no_end", "akhir zip tidak ditemukan (belum selesai "
                        + "diunduh/disalin?)"));
            }
            long count = t.getShort(at + 10) & 0xFFFF;
            long cdSize = t.getInt(at + 12) & 0xFFFFFFFFL;
            long cdOffset = t.getInt(at + 16) & 0xFFFFFFFFL;
            if (at >= 20 && t.getInt(at - 20) == LOCATOR64) {
                final long z = t.getLong(at - 20 + 8);
                if (z < 0 || z + 56 > size) throw corrupt("ZIP64");
                final ByteBuffer e = read(z, 56);
                if (e.getInt(0) != EOCD64) throw corrupt("ZIP64");
                count = e.getLong(32);
                cdSize = e.getLong(40);
                cdOffset = e.getLong(48);
            }
            if (cdOffset < 0 || cdSize < 0 || cdOffset + cdSize > size || cdSize > (256 << 20) || count < 0) {
                throw corrupt(PkgText.t("pkg_zip_part_toc", "daftar isi"));
            }
            final ByteBuffer cd = read(cdOffset, (int) cdSize);
            int p = 0;
            for (long i = 0; i < count; i++) {
                if (p + 46 > cd.limit() || cd.getInt(p) != CENTRAL) throw corrupt(PkgText.t("pkg_zip_part_toc_entry", "daftar isi, entri %1$d", i));
                final int flags = cd.getShort(p + 8) & 0xFFFF;
                final int method = cd.getShort(p + 10) & 0xFFFF;
                final long crc = cd.getInt(p + 16) & 0xFFFFFFFFL;
                long packed = cd.getInt(p + 20) & 0xFFFFFFFFL;
                long plain = cd.getInt(p + 24) & 0xFFFFFFFFL;
                final int nameLen = cd.getShort(p + 28) & 0xFFFF, extraLen = cd.getShort(p + 30) & 0xFFFF,
                        commentLen = cd.getShort(p + 32) & 0xFFFF;
                long local = cd.getInt(p + 42) & 0xFFFFFFFFL;
                if (p + 46 + nameLen + extraLen + commentLen > cd.limit()) throw corrupt(PkgText.t("pkg_zip_part_toc_entry", "daftar isi, entri %1$d", i));
                final byte[] raw = new byte[nameLen];
                cd.position(p + 46);
                cd.get(raw);
                for (int e = p + 46 + nameLen, end = e + extraLen; e + 4 <= end; ) {
                    final int id = cd.getShort(e) & 0xFFFF, len = cd.getShort(e + 2) & 0xFFFF;
                    if (id == 0x0001) { // ZIP64: the 8-byte values, in this order, for the fields that hold 0xFFFFFFFF
                        int q = e + 4;
                        final int qEnd = Math.min(end, q + len);
                        if (plain == 0xFFFFFFFFL && q + 8 <= qEnd) {
                            plain = cd.getLong(q);
                            q += 8;
                        }
                        if (packed == 0xFFFFFFFFL && q + 8 <= qEnd) {
                            packed = cd.getLong(q);
                            q += 8;
                        }
                        if (local == 0xFFFFFFFFL && q + 8 <= qEnd) local = cd.getLong(q);
                    }
                    e += 4 + len;
                }
                p += 46 + nameLen + extraLen + commentLen;
                final String entry = new String(raw, StandardCharsets.UTF_8);
                if (entry.endsWith("/") || entry.endsWith("\\")) continue; // a folder
                final String path = safePath(entry);
                if (path == null) {
                    unsafe.add(entry);
                    continue;
                }
                if (plain < 0 || packed < 0 || local < 0 || local >= size) throw corrupt(entry);
                items.add(new Item(path, plain, local, packed, crc, method, flags));
            }
        }

        private ByteBuffer read(long at, int n) throws IOException {
            final ByteBuffer b = ByteBuffer.allocate(n).order(ByteOrder.LITTLE_ENDIAN);
            while (b.hasRemaining()) {
                if (ch.read(b, at + b.position()) < 0) throw new EOFException(PkgText.t("pkg_zip_truncated", "zip terpotong"));
            }
            b.flip();
            return b;
        }

        private static PkgException corrupt(String what) {
            return new PkgException(PkgException.Kind.CORRUPT, PkgText.t("pkg_zip_corrupt", "zip rusak (%1$s)", what));
        }

        @Override
        InputStream open(Item it) throws IOException {
            if ((it.flags & 1) != 0) {
                throw new PkgException(PkgException.Kind.UNSUPPORTED, PkgText.t("pkg_zip_encrypted", "%1$s terenkripsi (zip bersandi)",
                        it.path));
            }
            final ByteBuffer h = read(it.local, 30);
            if (h.getInt(0) != LOCAL) throw corrupt(it.path);
            final long data = it.local + 30 + (h.getShort(26) & 0xFFFF) + (h.getShort(28) & 0xFFFF);
            if (data + it.packed > size) throw corrupt(it.path);
            final InputStream in;
            if (it.method == 0) {
                if (it.packed != it.size) throw corrupt(it.path);
                in = new Range(ch, data, it.packed, false);
            } else if (it.method == 8) {
                final Inflater inf = new Inflater(true);
                in = new InflaterInputStream(new Range(ch, data, it.packed, true), inf, 1 << 16) {
                    @Override
                    public void close() throws IOException {
                        super.close();
                        inf.end();
                    }
                };
            } else {
                throw new PkgException(PkgException.Kind.UNSUPPORTED, PkgText.t("pkg_zip_method", "metode kompresi %1$d tidak "
                        + "didukung (buat ulang .zip-nya dengan Deflate atau tanpa kompresi)", it.method));
            }
            return new Verified(in, it);
        }
    }

    /** Positional reads of [at, at + n) of a channel; a deflated range gets one extra zero byte (as java.util.zip.ZipFile). */
    private static final class Range extends InputStream {
        private final FileChannel ch;
        private long at;
        private final long end;
        private boolean pad;

        Range(FileChannel ch, long at, long n, boolean pad) {
            this.ch = ch;
            this.at = at;
            this.end = at + n;
            this.pad = pad;
        }

        @Override
        public int read() throws IOException {
            final byte[] one = new byte[1];
            return read(one, 0, 1) < 0 ? -1 : one[0] & 0xFF;
        }

        @Override
        public int read(byte[] b, int off, int len) throws IOException {
            if (len == 0) return 0;
            if (at >= end) {
                if (!pad) return -1;
                pad = false;
                b[off] = 0;
                return 1;
            }
            final int k = ch.read(ByteBuffer.wrap(b, off, (int) Math.min(len, end - at)), at);
            if (k <= 0) throw new EOFException(PkgText.t("pkg_zip_truncated", "zip terpotong"));
            at += k;
            return k;
        }
    }

    /** An entry's bytes, its size and CRC-32 checked at the end. */
    private static final class Verified extends FilterInputStream {
        private final Item it;
        private final CRC32 crc = new CRC32();
        private long n;

        Verified(InputStream in, Item it) {
            super(in);
            this.it = it;
        }

        @Override
        public int read() throws IOException {
            final byte[] one = new byte[1];
            return read(one, 0, 1) < 0 ? -1 : one[0] & 0xFF;
        }

        @Override
        public int read(byte[] b, int off, int len) throws IOException {
            final int k;
            try {
                k = in.read(b, off, (int) Math.min(len, Math.max(1, it.size - n + 1)));
            } catch (java.util.zip.ZipException e) {
                throw new PkgException(PkgException.Kind.CORRUPT, PkgText.t("pkg_zip_entry_corrupt", "%1$s: isi zip rusak (%2$s)",
                        it.path, e.getMessage()), e);
            }
            if (k < 0) {
                if (n != it.size || crc.getValue() != it.crc) {
                    throw new PkgException(PkgException.Kind.CORRUPT, PkgText.t("pkg_zip_entry_crc", "%1$s: isi zip rusak (CRC atau "
                            + "ukuran tidak cocok)", it.path));
                }
                return -1;
            }
            crc.update(b, off, k);
            n += k;
            if (n > it.size) {
                throw new PkgException(PkgException.Kind.CORRUPT, PkgText.t("pkg_zip_entry_too_large", "%1$s: isi zip lebih besar dari "
                        + "yang tertulis", it.path));
            }
            return k;
        }
    }

    // ---- small things ------------------------------------------------------------------------------------------------

    /** Progress over a whole source: the add-on's number and name, the bytes done; at most every 200 ms. */
    private static final class Progress {
        private final Listener l;
        private final int units;
        private final long total;
        private int unit;
        private String name = "";
        long done;
        private long last;

        Progress(Listener l, int units, long total) {
            this.l = l;
            this.units = units;
            this.total = total;
        }

        void unit(String name) {
            unit++;
            this.name = name;
            last = 0;
            tick();
        }

        void add(long n) {
            done += n;
            tick();
        }

        void tick() {
            within(0, 0);
        }

        /** {@code part} of {@code of} done inside the current add-on (a package being unpacked): shown when nothing else is. */
        void within(long part, long of) {
            if (l == null) return;
            final long now = System.nanoTime() / 1000000;
            if (last != 0 && now - last < 200) return;
            last = now;
            final int percent = total > 0 ? (int) Math.min(100, 100 * done / total) : of > 0 ? (int) Math.min(100, 100 * part / of) : 0;
            l.progress(units > 1 ? PkgText.t("pkg_dlc_progress", "DLC %1$d dari %2$d: %3$s", unit, units, name) : "DLC: " + name,
                    percent);
        }
    }

    /** The add-on's 16-character label (the content id's last part), as the profile and the game name it. */
    public static String label(String contentId) {
        return contentId != null && contentId.length() >= 36 ? contentId.substring(20, 36) : String.valueOf(contentId);
    }

    private static byte[] readAll(InputStream in, int expect) throws IOException {
        final byte[] out = new byte[expect];
        int n = 0;
        for (int k; n < expect && (k = in.read(out, n, expect - n)) > 0; ) n += k;
        if (n != expect || in.read() >= 0) {
            throw new PkgException(PkgException.Kind.CORRUPT, PkgText.t("pkg_size_mismatch", "ukuran tidak cocok"));
        }
        return out;
    }

    private static void mkdirs(File d) throws IOException {
        if (d != null && !d.isDirectory() && !d.mkdirs() && !d.isDirectory()) {
            throw new IOException(PkgText.t("pkg_dlc_mkdir", "Tidak bisa membuat folder %1$s", d));
        }
    }
}
