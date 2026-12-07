package io.github.dezer04.b4s;

import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.Closeable;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * B4S SAVE (docs/research/savedata-backup-import.md): Impor Save. A source (a .zip or a single file picked with the
 * system picker, a folder picked as a tree, or a file/folder on the phone) becomes a list of files with paths, and
 * analyze() finds the saves in it:
 *   (a) a Backup Save zip of this app: b4s-save-manifest.json and savedata/<user id>/CUSA01159/... (sizes and SHA-256
 *       checked; restores the whole title, like the backup was);
 *   (b) a decrypted PS4 save (Apollo Save Tool: PS4/APOLLO/<user>_<title>_<dir>/, or a Save Wizard / Apollo zip):
 *       <root>/sce_sys/param.sfo and the game's files beside sce_sys. param.sfo's TITLE_ID must be CUSA01159, or the
 *       save must hold BSR4_SUMERAGI.DAT (another release of the game); the dir is SAVEDATA_DIRECTORY (else the folder
 *       name); param.sfo becomes param.bin (SaveData.paramBin) and is kept beside it with icon0.png and keystone;
 *   (c) the host layout of runtime_savedata.c (this app's user/ folder, krixsan's PC port user/savedata, its zips):
 *       <dir>/ with <dir>.sce_sys/param.bin beside it;
 *   (d) BSR4_SUMERAGI.DAT alone (Save Wizard's "export decrypted", the PC port's "Save Data / Weapon Pack" zips).
 * An encrypted PS4 save (sdimg_<dir> and <dir>.bin from PS4/SAVEDATA/<account>/<title>/) is refused: it must be
 * decrypted on a PS4 first. Imports (b)-(d) replace only the dirs they bring; apply() stages the new tree next to the
 * saves and swaps it in (SaveData.swapIn) after an automatic backup.
 */
final class SaveImport {
    private static final long MAX_ZIP = 512L << 20;
    private static final long MAX_FILE = 256L << 20;
    private static final int MAX_NODES = 20000;
    private static final int MAX_DEPTH = 12;
    private static final Pattern TITLE_ID = Pattern.compile("[A-Z]{4}\\d{5}");
    /** A PS4 game's main save dir: its title id and four digits (CUSA011590000). */
    private static final Pattern MAIN_DIR_OF_A_TITLE = Pattern.compile("[A-Z]{4}\\d{5}\\d{4}");
    /** Apollo Save Tool's copy to USB: PS4/APOLLO/<user id, 8 hex>_<title id>_<dir>/. */
    private static final Pattern APOLLO_FOLDER = Pattern.compile("[0-9a-fA-F]{8}_([A-Z]{4}\\d{5})_(.+)");
    /** Apollo's zip export: <title id>-<dir>_<yyyy-mm-dd>_<hhmmss>.zip. */
    private static final Pattern APOLLO_ZIP = Pattern.compile("([A-Z]{4}\\d{5})-(.+)_\\d{4}-\\d{2}-\\d{2}_\\d{6}(\\.zip)?",
            Pattern.CASE_INSENSITIVE);

    private SaveImport() {
    }

    // --- sources ------------------------------------------------------------------------------------------

    /** A file of a source: its path inside it ('/'-separated, no "..") and how to read it. */
    abstract static class Node {
        final String path;
        final long size;
        final long time;

        Node(String path, long size, long time) {
            this.path = path;
            this.size = size;
            this.time = time;
        }

        String name() {
            return path.substring(path.lastIndexOf('/') + 1);
        }

        abstract InputStream open() throws IOException;
    }

    /** What was picked: its name (shown) and files. Close it to drop the zip's copy in the cache. */
    static final class Source implements Closeable {
        final String name;
        final List<Node> nodes = new ArrayList<>();
        private ZipFile zip;
        private File copy;

        Source(String name) {
            this.name = name;
        }

        @Override
        public void close() {
            try {
                if (zip != null) zip.close();
            } catch (IOException ignored) {
                // read only
            }
            zip = null;
            if (copy != null) //noinspection ResultOfMethodCallIgnored
                copy.delete();
            copy = null;
        }
    }

    private static File cacheDir(Context c) throws IOException {
        final File d = new File(c.getCacheDir(), "save-import");
        if (!d.isDirectory() && !d.mkdirs()) throw new IOException("tidak bisa membuat " + d);
        return d;
    }

    /** A document from ACTION_OPEN_DOCUMENT (copied to the cache first: a zip needs to be read out of order). */
    static Source fromDocument(Context c, Uri uri) throws IOException {
        String name = "file";
        try (Cursor cur = c.getContentResolver().query(uri, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (cur != null && cur.moveToFirst() && cur.getString(0) != null) name = cur.getString(0);
        } catch (RuntimeException ignored) {
            // the default name
        }
        final File copy = new File(cacheDir(c), "picked-" + SaveData.stamp());
        try (InputStream in = c.getContentResolver().openInputStream(uri); OutputStream out = new FileOutputStream(copy)) {
            if (in == null) throw new IOException("file tidak bisa dibuka");
            final byte[] buf = new byte[1 << 16];
            long total = 0;
            for (int k; (k = in.read(buf)) > 0; ) {
                out.write(buf, 0, k);
                if ((total += k) > MAX_ZIP) throw new IOException("file terlalu besar untuk sebuah save (lebih dari 512 MB)");
            }
        } catch (IOException | RuntimeException e) {
            //noinspection ResultOfMethodCallIgnored
            copy.delete();
            throw e instanceof IOException ? (IOException) e : new IOException(e.toString());
        }
        return fromCopiedFile(copy, name);
    }

    /** A file or folder on the phone (an automatic backup, a save folder elsewhere under savedata/). */
    static Source fromFile(Context c, File f) throws IOException {
        if (f.isDirectory()) return fromDirectory(f, f.getName());
        if (f.length() > MAX_ZIP) throw new IOException("file terlalu besar untuk sebuah save (lebih dari 512 MB)");
        final File copy = new File(cacheDir(c), "picked-" + SaveData.stamp());
        try (InputStream in = new FileInputStream(f)) {
            SaveData.writeFile(in, copy, f.length(), null, 0);
        }
        return fromCopiedFile(copy, f.getName());
    }

    /** A copy in the cache: a zip's entries, else the one file. */
    private static Source fromCopiedFile(File copy, String name) throws IOException {
        final Source s = new Source(name);
        s.copy = copy;
        final byte[] head = new byte[4];
        int got = 0;
        try (InputStream in = new FileInputStream(copy)) {
            got = in.read(head);
        }
        if (got == 4 && head[0] == 'P' && head[1] == 'K' && head[2] == 3 && head[3] == 4) {
            try {
                s.zip = openZip(copy);
                for (Enumeration<? extends ZipEntry> e = s.zip.entries(); e.hasMoreElements(); ) {
                    final ZipEntry z = e.nextElement();
                    final String p = clean(z.getName());
                    if (z.isDirectory() || p == null) continue;
                    if (s.nodes.size() >= MAX_NODES) throw new IOException("zip ini berisi terlalu banyak file untuk sebuah save");
                    final ZipFile zf = s.zip;
                    s.nodes.add(new Node(p, z.getSize(), z.getTime()) {
                        @Override
                        InputStream open() throws IOException {
                            return zf.getInputStream(z);
                        }
                    });
                }
            } catch (IOException e) {
                s.close();
                throw new IOException("zip tidak bisa dibaca: " + e.getMessage());
            }
            return s;
        }
        s.nodes.add(new Node(name, copy.length(), copy.lastModified()) {
            @Override
            InputStream open() throws IOException {
                return new FileInputStream(copy);
            }
        });
        return s;
    }

    /** UTF-8 names first, then the code page old Windows zips use. */
    private static ZipFile openZip(File f) throws IOException {
        try {
            return new ZipFile(f);
        } catch (IOException | IllegalArgumentException e) {
            return new ZipFile(f, Charset.forName("IBM437"));
        }
    }

    /**
     * A folder from ACTION_OPEN_DOCUMENT_TREE: read as files when it is on the phone's own storage (this app has "All
     * files access"), else through the documents provider (an SD card, a USB drive).
     */
    static Source fromTree(Context c, Uri tree) throws IOException {
        final String id = DocumentsContract.getTreeDocumentId(tree);
        if ("com.android.externalstorage.documents".equals(tree.getAuthority()) && id.startsWith("primary:") && AppFiles.hasFileAccess()) {
            final File f = new File(Environment.getExternalStorageDirectory(), id.substring("primary:".length()));
            if (f.isDirectory()) return fromDirectory(f, f.getName().isEmpty() ? "penyimpanan internal" : f.getName());
        }
        final String name = id.contains(":") ? id.substring(id.lastIndexOf(':') + 1) : id;
        final Source s = new Source(name.contains("/") ? name.substring(name.lastIndexOf('/') + 1) : name);
        walk(new SafLister(c, tree), new Item(id, "", true, 0, 0), s);
        return s;
    }

    static Source fromDirectory(File dir, String name) throws IOException {
        final Source s = new Source(name);
        walk(new FileLister(), new Item(dir.getPath(), "", true, 0, 0), s);
        return s;
    }

    /** A folder entry while walking: id (a path, or a document id), its path in the source. */
    private static final class Item {
        final String id, path;
        final boolean dir;
        final long size, time;

        Item(String id, String path, boolean dir, long size, long time) {
            this.id = id;
            this.path = path;
            this.dir = dir;
            this.size = size;
            this.time = time;
        }

        String name() {
            return path.substring(path.lastIndexOf('/') + 1);
        }
    }

    private interface Lister {
        List<Item> list(Item dir) throws IOException;

        Node node(Item file);
    }

    private static final class FileLister implements Lister {
        @Override
        public List<Item> list(Item dir) {
            final List<Item> out = new ArrayList<>();
            final File[] kids = new File(dir.id).listFiles();
            if (kids == null) return out;
            for (File k : kids) {
                out.add(new Item(k.getPath(), dir.path.isEmpty() ? k.getName() : dir.path + "/" + k.getName(), k.isDirectory(),
                        k.length(), k.lastModified()));
            }
            return out;
        }

        @Override
        public Node node(Item f) {
            return new Node(f.path, f.size, f.time) {
                @Override
                InputStream open() throws IOException {
                    return new FileInputStream(f.id);
                }
            };
        }
    }

    private static final class SafLister implements Lister {
        private final Context c;
        private final Uri tree;

        SafLister(Context c, Uri tree) {
            this.c = c;
            this.tree = tree;
        }

        @Override
        public List<Item> list(Item dir) throws IOException {
            final List<Item> out = new ArrayList<>();
            final Uri kids = DocumentsContract.buildChildDocumentsUriUsingTree(tree, dir.id);
            try (Cursor cur = c.getContentResolver().query(kids, new String[] {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                    DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE,
                    DocumentsContract.Document.COLUMN_SIZE, DocumentsContract.Document.COLUMN_LAST_MODIFIED}, null, null, null)) {
                if (cur == null) return out;
                while (cur.moveToNext()) {
                    final String name = cur.getString(1);
                    if (name == null || name.contains("/")) continue;
                    out.add(new Item(cur.getString(0), dir.path.isEmpty() ? name : dir.path + "/" + name,
                            DocumentsContract.Document.MIME_TYPE_DIR.equals(cur.getString(2)), cur.isNull(3) ? -1 : cur.getLong(3),
                            cur.isNull(4) ? 0 : cur.getLong(4)));
                }
            } catch (RuntimeException e) {
                throw new IOException("folder tidak bisa dibaca: " + e.getMessage());
            }
            return out;
        }

        @Override
        public Node node(Item f) {
            return new Node(f.path, f.size, f.time) {
                @Override
                InputStream open() throws IOException {
                    final InputStream in = c.getContentResolver().openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, f.id));
                    if (in == null) throw new IOException("tidak bisa membuka " + f.path);
                    return in;
                }
            };
        }
    }

    /**
     * Every file under `root`, breadth first. A folder holding savedata/ (the PC port's user/, a copy of this app's
     * user/) or user/savedata/ (the PC port's own folder, with gigabytes of game data beside it) is read only there.
     */
    private static void walk(Lister lister, Item root, Source s) throws IOException {
        final ArrayDeque<Item> queue = new ArrayDeque<>();
        final ArrayDeque<Integer> depth = new ArrayDeque<>();
        queue.add(root);
        depth.add(0);
        int seen = 0;
        while (!queue.isEmpty()) {
            final Item dir = queue.poll();
            final int d = depth.poll();
            List<Item> kids = lister.list(dir);
            final Item narrowed = savedataChild(lister, kids);
            if (narrowed != null) kids = java.util.Collections.singletonList(narrowed);
            for (Item k : kids) {
                if (++seen > MAX_NODES) {
                    throw new IOException("folder ini terlalu besar. Pilih folder save-nya saja (mis. user/savedata, atau folder "
                            + "save PS4 yang berisi sce_sys).");
                }
                if (k.dir) {
                    if (d + 1 < MAX_DEPTH) {
                        queue.add(k);
                        depth.add(d + 1);
                    }
                } else if (clean(k.path) != null) {
                    s.nodes.add(lister.node(k));
                }
            }
        }
    }

    /** savedata/ among `kids`, or user/ when it holds savedata/; else null. */
    private static Item savedataChild(Lister lister, List<Item> kids) throws IOException {
        for (Item k : kids) if (k.dir && k.name().equalsIgnoreCase("savedata")) return k;
        for (Item k : kids) {
            if (!k.dir || !k.name().equalsIgnoreCase("user")) continue;
            for (Item u : lister.list(k)) if (u.dir && u.name().equalsIgnoreCase("savedata")) return u;
        }
        return null;
    }

    /** A path inside a source, '/'-separated, without leading "/" or "./"; null for "..", empty or odd parts. */
    static String clean(String p) {
        if (p == null) return null;
        final String[] parts = p.replace('\\', '/').split("/");
        final StringBuilder out = new StringBuilder();
        for (String part : parts) {
            if (part.isEmpty() || part.equals(".")) continue;
            if (part.equals("..") || part.indexOf(0) >= 0) return null;
            if (out.length() > 0) out.append('/');
            out.append(part);
        }
        return out.length() == 0 ? null : out.toString();
    }

    // --- what is in it ------------------------------------------------------------------------------------

    /** A file to write: from a node, or bytes made here. */
    static final class Put {
        final String path;
        final Node node;
        final byte[] data;
        final long size;
        final String sha;
        final long time;

        Put(String path, Node node, String sha, long time) {
            this.path = path;
            this.node = node;
            this.data = null;
            this.size = node.size;
            this.sha = sha;
            this.time = time > 0 ? time : node.time;
        }

        Put(String path, byte[] data, long time) {
            this.path = path;
            this.node = null;
            this.data = data;
            this.size = data.length;
            this.sha = null;
            this.time = time;
        }
    }

    /** A save directory to put in place. */
    static final class Incoming {
        String dir;
        final List<Put> files = new ArrayList<>();
        /** Into <dir>.sce_sys/. */
        final List<Put> sys = new ArrayList<>();
        /** Where it was in the source (shown). */
        final String from;
        /** A param.bin and icon0.png come from the current save of the same dir when the import brings none. */
        boolean keepCurrentMeta = true;

        Incoming(String dir, String from) {
            this.dir = dir;
            this.from = from;
        }

        long bytes() {
            long n = 0;
            for (Put p : files) n += Math.max(0, p.size);
            return n;
        }

        long time() {
            long t = 0;
            for (Put p : files) t = Math.max(t, p.time);
            for (Put p : sys) t = Math.max(t, p.time);
            return t;
        }

        boolean has(String name) {
            for (Put p : files) if (p.path.equalsIgnoreCase(name)) return true;
            return false;
        }

        String line() {
            final long t = time();
            final StringBuilder s = new StringBuilder(dir + " — " + (t > 0 ? SaveData.date(t) : "tanpa tanggal") + ", "
                    + SaveData.size(bytes()) + " (" + files.size() + " file");
            if (has(SaveData.GAME_FILE)) s.append(", ").append(SaveData.GAME_FILE);
            return s.append(')').toString();
        }
    }

    /** What an import does, shown before it is confirmed. */
    static final class Plan {
        final Source source;
        String kind;
        final List<Incoming> dirs = new ArrayList<>();
        Put memory;
        /** A Backup Save zip: the title becomes what the backup held (other dirs and memory.dat go). */
        boolean fullReplace;
        final List<String> notes = new ArrayList<>();

        Plan(Source source) {
            this.source = source;
        }
    }

    /** A reason a part of the source is not imported. */
    static final class Refused extends IOException {
        Refused(String message) {
            super(message);
        }
    }

    static final String ENCRYPTED = "Ini save PS4 yang masih terenkripsi (file sdimg_… dan .bin dari PS4/SAVEDATA). HP tidak "
            + "bisa membukanya. Dekripsi dulu di PS4, misalnya dengan Apollo Save Tool (Copy save ke USB: folder "
            + "PS4/APOLLO/…), lalu impor folder atau zip hasilnya.";

    static Plan analyze(Source s) throws IOException {
        final Plan plan = new Plan(s);
        s.nodes.removeIf(n -> junk(n.path));
        final Map<String, Node> byPath = new HashMap<>();
        for (Node n : s.nodes) byPath.put(n.path, n);
        boolean encrypted = false;
        for (Node n : s.nodes) {
            final String lower = n.path.toLowerCase(Locale.ROOT);
            if (n.name().startsWith("sdimg_") || lower.contains("ps4/savedata/") || isPfsImage(n)) encrypted = true;
        }
        // (a) this app's backup
        for (Node n : s.nodes) {
            if (n.name().equals(SaveData.MANIFEST)) {
                ownBackup(plan, n, byPath);
                return plan;
            }
        }
        final List<String> used = new ArrayList<>();
        final List<String> refused = new ArrayList<>();
        // (b) decrypted PS4 saves: <root>/sce_sys/param.sfo
        for (Node n : s.nodes) {
            final String[] parts = n.path.split("/");
            if (parts.length < 2 || !parts[parts.length - 1].equalsIgnoreCase("param.sfo") || !parts[parts.length - 2].equals("sce_sys")) continue;
            final String root = n.path.substring(0, n.path.length() - "sce_sys/param.sfo".length());
            try {
                add(plan, ps4Save(plan, s, root, n, byPath), used);
            } catch (Refused e) {
                refused.add(e.getMessage());
                for (Node k : s.nodes) if (k.path.startsWith(root)) used.add(k.path); // not taken up by (c) or (d) either
            }
        }
        // (c) runtime_savedata.c's layout: <title>/<dir>/ and <title>/<dir>.sce_sys/param.bin
        for (Node n : s.nodes) {
            if (!n.path.endsWith(".sce_sys/param.bin") || used.contains(n.path)) continue;
            try {
                add(plan, hostSave(plan, s, n, byPath), used);
            } catch (Refused e) {
                refused.add(e.getMessage());
            }
        }
        // (d) the game's file alone
        for (Node n : s.nodes) {
            if (!n.name().equalsIgnoreCase(SaveData.GAME_FILE) || used.contains(n.path)) continue;
            final Incoming in = new Incoming(SaveData.MAIN_DIR, n.path);
            in.files.add(new Put(SaveData.GAME_FILE, n, null, 0));
            plan.notes.add(SaveData.GAME_FILE + " tanpa folder save: dipasang di " + SaveData.MAIN_DIR + "/.");
            if (plan.kind == null) plan.kind = "File " + SaveData.GAME_FILE + " saja (Save Wizard / port PC)";
            add(plan, in, used);
        }
        if (plan.dirs.isEmpty()) {
            if (encrypted) throw new Refused(ENCRYPTED);
            if (!refused.isEmpty()) throw new Refused(String.join("\n", refused));
            throw new Refused("Tidak ada save Sengoku Basara 4 Sumeragi di \"" + s.name + "\". Yang bisa diimpor: zip dari Backup "
                    + "Save, save PS4 yang sudah didekripsi (folder atau zip berisi sce_sys/param.sfo), folder save port PC "
                    + "(user/savedata), atau " + SaveData.GAME_FILE + ".");
        }
        if (encrypted) plan.notes.add("File save PS4 terenkripsi (sdimg_…) di sumber ini dilewati.");
        plan.notes.addAll(refused);
        // Two saves for one dir: the newest wins.
        final Map<String, Incoming> one = new LinkedHashMap<>();
        for (Incoming in : plan.dirs) {
            final Incoming had = one.get(in.dir);
            if (had == null || in.time() > had.time()) one.put(in.dir, in);
            if (had != null) {
                plan.notes.add("Ada lebih dari satu save untuk " + in.dir + ": yang terbaru dipakai (" + one.get(in.dir).from + ").");
            }
        }
        plan.dirs.clear();
        plan.dirs.addAll(one.values());
        if (plan.kind == null) plan.kind = "Save";
        return plan;
    }

    /** What zip tools and file managers leave beside the files (macOS, Windows). */
    private static boolean junk(String path) {
        final String name = path.substring(path.lastIndexOf('/') + 1);
        return path.startsWith("__MACOSX/") || name.startsWith("._") || name.equals(".DS_Store") || name.equalsIgnoreCase("Thumbs.db")
                || name.equalsIgnoreCase("desktop.ini");
    }

    private static void add(Plan plan, Incoming in, List<String> used) {
        plan.dirs.add(in);
        for (Put p : in.files) if (p.node != null) used.add(p.node.path);
        for (Put p : in.sys) if (p.node != null) used.add(p.node.path);
    }

    /** A sealed PFS image (an encrypted save's sdimg_): "version" 1 and the magic 20130315 at its start. */
    private static boolean isPfsImage(Node n) {
        if (n.size < 0x10000 || n.size > MAX_FILE) return false;
        if (!n.name().startsWith("sdimg") && n.name().contains(".")) return false; // only extensionless files are read
        try (InputStream in = n.open()) {
            final byte[] h = new byte[16];
            int got = 0;
            while (got < 16) {
                final int k = in.read(h, got, 16 - got);
                if (k < 0) return false;
                got += k;
            }
            final ByteBuffer b = ByteBuffer.wrap(h).order(ByteOrder.LITTLE_ENDIAN);
            return b.getLong(0) == 1 && b.getLong(8) == 20130315L;
        } catch (IOException e) {
            return false;
        }
    }

    /** (a): every file the manifest lists, of user 1 (or the lowest user id in it), with its size and SHA-256. */
    private static void ownBackup(Plan plan, Node manifest, Map<String, Node> byPath) throws IOException {
        final String prefix = manifest.path.substring(0, manifest.path.length() - SaveData.MANIFEST.length());
        final JSONObject m;
        try (InputStream in = manifest.open()) {
            m = new JSONObject(new String(readAll(in, 4L << 20), StandardCharsets.UTF_8));
        } catch (JSONException e) {
            throw new Refused("Manifest backup rusak: " + e.getMessage());
        }
        if (!SaveData.FORMAT.equals(m.optString("format"))) throw new Refused("Zip ini bukan backup save B4S (format manifest lain).");
        if (!SaveData.TITLE.equals(m.optString("titleId"))) {
            throw new Refused("Backup ini untuk " + m.optString("titleId") + ", bukan " + SaveData.TITLE + ".");
        }
        plan.fullReplace = true;
        plan.kind = "Backup Save B4S-Android " + m.optString("appVersion", "?") + ", dibuat " + m.optString("created", "?")
                + (m.optString("device").isEmpty() ? "" : " di " + m.optString("device"));
        final JSONArray files = m.optJSONArray("files");
        if (files == null) throw new Refused("Manifest backup tidak berisi daftar file.");
        // The save of user 1 (the runtime's); a backup without one gives its lowest user id.
        int lowest = Integer.MAX_VALUE;
        boolean hasOurs = false;
        for (int i = 0; i < files.length(); i++) {
            final JSONObject f = files.optJSONObject(i);
            final String[] p = f == null ? new String[0] : f.optString("path").split("/");
            if (p.length < 2 || !p[1].matches("\\d{1,9}")) continue;
            final int u = Integer.parseInt(p[1]);
            if (u == SaveData.USER) hasOurs = true;
            lowest = Math.min(lowest, u);
        }
        final String uid = Integer.toString(hasOurs || lowest == Integer.MAX_VALUE ? SaveData.USER : lowest);
        if (!hasOurs && lowest != Integer.MAX_VALUE) plan.notes.add("Backup ini dari user id " + uid + "; dipasang sebagai user id " + SaveData.USER + ".");
        final Map<String, Incoming> dirs = new LinkedHashMap<>();
        final String title = "savedata/" + uid + "/" + SaveData.TITLE + "/";
        final String memory = "savedata/" + uid + "/" + SaveData.TITLE + ".memory/memory.dat";
        boolean otherUsers = false;
        for (int i = 0; i < files.length(); i++) {
            final JSONObject f = files.optJSONObject(i);
            final String path = f == null ? null : clean(f.optString("path"));
            if (path == null) throw new Refused("Manifest backup berisi path yang tidak sah.");
            final Node n = byPath.get(prefix + path);
            if (n == null) throw new Refused("Backup tidak lengkap: " + path + " tidak ada di zip.");
            final long size = f.optLong("size", -1);
            final String sha = f.optString("sha256", null);
            final long time = f.optLong("modified", 0);
            if (path.equals(memory)) {
                plan.memory = new Put("memory.dat", n, sha, time);
                continue;
            }
            if (!path.startsWith(title)) {
                otherUsers = true;
                continue;
            }
            final String rest = path.substring(title.length());
            final int slash = rest.indexOf('/');
            if (slash <= 0) continue;
            final String top = rest.substring(0, slash);
            final boolean meta = top.endsWith(".sce_sys");
            final String dir = meta ? top.substring(0, top.length() - ".sce_sys".length()) : top;
            if (!validDir(dir)) throw new Refused("Backup berisi nama folder save yang tidak sah: " + dir);
            final Incoming in = dirs.computeIfAbsent(dir, d -> new Incoming(d, title + d));
            in.keepCurrentMeta = false;
            final Put put = new Put(rest.substring(slash + 1), n, sha, time);
            if (size >= 0 && n.size >= 0 && size != n.size) throw new Refused("Backup rusak: ukuran " + path + " tidak cocok.");
            (meta ? in.sys : in.files).add(put);
        }
        // Dirs with no file (an empty save dir) are listed in "saves".
        final JSONArray saves = m.optJSONArray("saves");
        if (saves != null) {
            for (int i = 0; i < saves.length(); i++) {
                final JSONObject d = saves.optJSONObject(i);
                if (d == null || !uid.equals(Integer.toString(d.optInt("user", -1)))) continue;
                final String name = d.optString("dir");
                if (validDir(name) && !dirs.containsKey(name)) {
                    final Incoming in = new Incoming(name, title + name);
                    in.keepCurrentMeta = false;
                    dirs.put(name, in);
                }
            }
        }
        if (otherUsers) plan.notes.add("Save user id lain di backup ini tidak dipasang (game di HP ini memakai user id " + SaveData.USER + ").");
        if (dirs.isEmpty() && plan.memory == null) throw new Refused("Backup ini tidak berisi save.");
        plan.dirs.addAll(dirs.values());
    }

    /** (b): a decrypted PS4 save at `root` ("" or ending in '/'). */
    private static Incoming ps4Save(Plan plan, Source s, String root, Node sfoNode, Map<String, Node> byPath) throws IOException {
        final Map<String, Object> sfo;
        try (InputStream in = sfoNode.open()) {
            sfo = parseSfo(readAll(in, 1 << 20));
        } catch (Refused e) {
            throw new Refused(sfoNode.path + ": " + e.getMessage());
        }
        final String category = str(sfo.get("CATEGORY"));
        if (!category.isEmpty() && !category.startsWith("sd")) {
            throw new Refused(sfoNode.path + " bukan param.sfo save (CATEGORY " + category + "): ini file game atau DLC, bukan save.");
        }
        final String titleId = str(sfo.get("TITLE_ID"));
        final String folder = root.isEmpty() ? s.name : root.substring(0, root.length() - 1).substring(root.lastIndexOf('/', root.length() - 2) + 1);
        String dir = str(sfo.get("SAVEDATA_DIRECTORY"));
        if (!validDir(dir)) {
            final Matcher a = APOLLO_FOLDER.matcher(folder), z = APOLLO_ZIP.matcher(folder);
            dir = a.matches() ? a.group(2) : z.matches() ? z.group(2) : folder.replaceAll("(?i)\\.zip$", "");
        }
        final Incoming in = new Incoming(dir, root.isEmpty() ? s.name : root);
        final String sys = root + "sce_sys/";
        for (Node n : s.nodes) {
            if (!n.path.startsWith(root) || n == sfoNode) continue;
            if (n.path.startsWith(sys)) {
                final String rest = n.path.substring(sys.length());
                if (!rest.contains("/") && !rest.equals("param.bin")) in.sys.add(new Put(rest, n, null, 0));
                continue;
            }
            final String rest = n.path.substring(root.length());
            if (rest.contains("/sce_sys/") || nestedSaveRoot(byPath, root, rest)) continue; // another save inside: its own
            in.files.add(new Put(rest, n, null, 0));
        }
        final boolean game = in.has(SaveData.GAME_FILE);
        if (!SaveData.TITLE.equals(titleId)) {
            if (!game) {
                throw new Refused("Save di " + in.from + " milik game lain (TITLE_ID " + (titleId.isEmpty() ? "kosong" : titleId)
                        + "), bukan Sengoku Basara 4 Sumeragi (" + SaveData.TITLE + ").");
            }
            plan.notes.add("param.sfo dari rilis lain (TITLE_ID " + titleId + "), tapi berisi " + SaveData.GAME_FILE
                    + ": dipasang sebagai " + SaveData.TITLE + ".");
        }
        if (game && !dir.equals(SaveData.MAIN_DIR) && MAIN_DIR_OF_A_TITLE.matcher(dir).matches()) {
            plan.notes.add("Folder save " + dir + " dipasang sebagai " + SaveData.MAIN_DIR + " (nama yang dibuka game ini).");
            dir = SaveData.MAIN_DIR;
            in.dir = dir;
        }
        if (!validDir(in.dir)) throw new Refused("Nama folder save tidak sah: " + in.dir);
        if (in.files.isEmpty()) throw new Refused("Save di " + in.from + " tidak berisi file data (hanya sce_sys).");
        // param.sfo becomes param.bin; the original stays beside it (with icon0.png, keystone) for a way back to a PS4.
        final long time = Math.max(in.time(), sfoNode.time);
        in.sys.add(new Put("param.sfo", sfoNode, null, 0));
        in.sys.add(new Put("param.bin", SaveData.paramBin(str(sfo.get("MAINTITLE")), str(sfo.get("SUBTITLE")),
                str(sfo.get("DETAIL")), sfo.get("SAVEDATA_LIST_PARAM") instanceof Integer ? (Integer) sfo.get("SAVEDATA_LIST_PARAM") : 0,
                time / 1000), time));
        in.keepCurrentMeta = false;
        if (plan.kind == null) plan.kind = "Save PS4 yang sudah didekripsi (param.sfo: " + (titleId.isEmpty() ? "?" : titleId) + ", "
                + str(sfo.get("SAVEDATA_DIRECTORY")) + ")";
        return in;
    }

    /** `rest` (under root) lies in a folder that is a save of its own (has sce_sys/param.sfo). */
    private static boolean nestedSaveRoot(Map<String, Node> byPath, String root, String rest) {
        for (int at = rest.indexOf('/'); at > 0; at = rest.indexOf('/', at + 1)) {
            if (byPath.containsKey(root + rest.substring(0, at + 1) + "sce_sys/param.sfo")) return true;
        }
        return false;
    }

    /** (c): <title>/<dir>.sce_sys/param.bin and <title>/<dir>/ (krixsan's PC port, this app's user folder). */
    private static Incoming hostSave(Plan plan, Source s, Node paramBin, Map<String, Node> byPath) throws IOException {
        final String metaPath = paramBin.path.substring(0, paramBin.path.length() - "/param.bin".length());
        final int slash = metaPath.lastIndexOf('/');
        final String parent = slash < 0 ? "" : metaPath.substring(0, slash + 1);
        final String dir = metaPath.substring(slash + 1, metaPath.length() - ".sce_sys".length());
        final String title = parent.isEmpty() ? s.name : parent.substring(0, parent.length() - 1).substring(parent.lastIndexOf('/', parent.length() - 2) + 1);
        final Incoming in = new Incoming(dir, parent + dir);
        int skipped = 0;
        for (Node n : s.nodes) {
            if (n.path.startsWith(parent + dir + "/")) {
                final String rest = n.path.substring((parent + dir + "/").length());
                // The PC launcher's copies (BSR4_SUMERAGI.DAT.bak_<date>) and the runtime's half-written temps.
                if (n.name().contains(".bak_") || n.name().endsWith(".bbtmp")) {
                    skipped++;
                    continue;
                }
                in.files.add(new Put(rest, n, null, 0));
            } else if (n.path.startsWith(metaPath + "/")) {
                final String rest = n.path.substring(metaPath.length() + 1);
                if (!rest.contains("/") && !rest.endsWith(".bbtmp") && !rest.endsWith(".tmp")) in.sys.add(new Put(rest, n, null, 0));
            }
        }
        if (paramBin.size != SaveData.PARAM_SIZE) throw new Refused(paramBin.path + " bukan param.bin save (ukurannya " + paramBin.size + " byte).");
        final boolean ours = title.equals(SaveData.TITLE) || title.equals("UNKNOWN") || title.equals("savedata") || !TITLE_ID.matcher(title).matches();
        if (!ours && !in.has(SaveData.GAME_FILE)) {
            throw new Refused("Save " + parent + dir + " milik game lain (" + title + "), bukan " + SaveData.TITLE + ".");
        }
        if (!validDir(dir)) throw new Refused("Nama folder save tidak sah: " + dir);
        if (skipped > 0) plan.notes.add(skipped + " file cadangan (.bak_…) di " + parent + dir + " tidak ikut diimpor.");
        if ((!title.equals(SaveData.TITLE) && TITLE_ID.matcher(title).matches()) || title.equals("UNKNOWN")) {
            plan.notes.add("Save dari folder " + title + ": dipasang sebagai " + SaveData.TITLE + ".");
        }
        if (in.has(SaveData.GAME_FILE) && !dir.equals(SaveData.MAIN_DIR) && MAIN_DIR_OF_A_TITLE.matcher(dir).matches()) {
            plan.notes.add("Folder save " + dir + " dipasang sebagai " + SaveData.MAIN_DIR + " (nama yang dibuka game ini).");
            in.dir = SaveData.MAIN_DIR;
        }
        in.keepCurrentMeta = false;
        // The memory.dat beside the title folder (savedata/<user>/CUSA01159.memory/memory.dat).
        if (!parent.isEmpty() && plan.memory == null) {
            final Node mem = byPath.get(parent.substring(0, parent.length() - 1) + ".memory/memory.dat");
            if (mem != null) plan.memory = new Put("memory.dat", mem, null, 0);
        }
        if (plan.kind == null) {
            plan.kind = parent.toLowerCase(Locale.ROOT).contains("savedata/") || s.name.equalsIgnoreCase("savedata")
                    ? "Folder save port (user/savedata: aplikasi ini atau port PC krixsan)" : "Folder save port (layout runtime_savedata.c)";
        }
        return in;
    }

    /** runtime_savedata.c's valid_name: not empty, under 32 bytes, no '/' or '\', no leading '.' or "..". */
    static boolean validDir(String name) {
        if (name == null || name.isEmpty() || name.getBytes(StandardCharsets.UTF_8).length >= 32) return false;
        for (int i = 0; i < name.length(); i++) {
            final char ch = name.charAt(i);
            if (ch == '/' || ch == '\\' || ch < 0x20 || (ch == '.' && (i == 0 || name.charAt(i - 1) == '.'))) return false;
        }
        return !name.endsWith(".sce_sys") && !name.endsWith(".memory");
    }

    // --- param.sfo ------------------------------------------------------------------------------------------

    /**
     * A PSF (param.sfo): "\0PSF", version, key table offset, data table offset, entry count; then 16-byte entries
     * (key offset u16, format u16, length u32, max length u32, data offset u32), little-endian. Formats: 0x0204 UTF-8
     * text, 0x0404 int32, 0x0004 raw bytes. A PS4 save's: ACCOUNT_ID, ATTRIBUTE, CATEGORY "sd", DETAIL, FORMAT "obs",
     * MAINTITLE, PARAMS, SAVEDATA_BLOCKS, SAVEDATA_DIRECTORY, SAVEDATA_LIST_PARAM, SUBTITLE, TITLE_ID.
     */
    static Map<String, Object> parseSfo(byte[] d) throws Refused {
        if (d.length < 20 || d[0] != 0 || d[1] != 'P' || d[2] != 'S' || d[3] != 'F') throw new Refused("bukan file param.sfo");
        final ByteBuffer b = ByteBuffer.wrap(d).order(ByteOrder.LITTLE_ENDIAN);
        final int keys = b.getInt(8), data = b.getInt(12), count = b.getInt(16);
        if (count < 0 || count > 256 || keys < 20 || data < 0 || keys > d.length || data > d.length || 20 + count * 16 > d.length) {
            throw new Refused("param.sfo rusak");
        }
        final Map<String, Object> out = new LinkedHashMap<>();
        for (int i = 0; i < count; i++) {
            final int at = 20 + i * 16;
            final int keyOff = b.getShort(at) & 0xffff, fmt = b.getShort(at + 2) & 0xffff, len = b.getInt(at + 4), off = b.getInt(at + 12);
            final int k = keys + keyOff, v = data + off;
            if (k >= d.length || v < 0 || len < 0 || v + len > d.length) throw new Refused("param.sfo rusak");
            final String key = SaveData.cString(d, k, d.length - k);
            if (fmt == 0x0404 && len >= 4) out.put(key, b.getInt(v));
            else if (fmt == 0x0204) out.put(key, SaveData.cString(d, v, len));
            else out.put(key, java.util.Arrays.copyOfRange(d, v, v + len));
        }
        return out;
    }

    private static String str(Object o) {
        return o instanceof String ? ((String) o).trim() : "";
    }

    private static byte[] readAll(InputStream in, long max) throws IOException {
        final ByteArrayOutputStream out = new ByteArrayOutputStream();
        final byte[] buf = new byte[1 << 16];
        long n = 0;
        for (int k; (k = in.read(buf)) > 0; ) {
            if ((n += k) > max) throw new Refused("file terlalu besar");
            out.write(buf, 0, k);
        }
        return out.toByteArray();
    }

    // --- putting it in place ----------------------------------------------------------------------------------

    static final class Result {
        final SaveData.Backup backup;
        final List<String> dirs = new ArrayList<>();

        Result(SaveData.Backup backup) {
            this.backup = backup;
        }
    }

    /**
     * The import: an automatic backup of the current saves, the new title tree built in a staging folder beside them
     * (the current dirs the import does not bring are copied in first, unless it is a full restore), then swapped in.
     * A failure before the swap leaves the current saves as they were; the swap undoes itself (SaveData.swapIn).
     */
    static Result apply(Context c, Plan p) throws IOException {
        if (SaveData.gameRunning(c)) throw new IOException("Game masih berjalan. Tutup game dulu.");
        SaveData.recover();
        long total = 0;
        for (Incoming in : p.dirs) total += in.bytes();
        if (total > MAX_ZIP) throw new IOException("save terlalu besar (" + SaveData.size(total) + ")");
        final Result r = new Result(SaveData.autoBackup("sebelum-impor"));
        final File staging = SaveData.newStaging();
        try {
            final File title = new File(staging, SaveData.TITLE);
            if (!title.mkdirs()) throw new IOException("tidak bisa membuat " + title);
            final File cur = SaveData.titleDir();
            if (!p.fullReplace) {
                final List<String> replaced = new ArrayList<>();
                for (Incoming in : p.dirs) replaced.add(in.dir);
                final File[] kids = cur.listFiles();
                if (kids != null) {
                    for (File k : kids) {
                        final String n = k.getName();
                        if (n.startsWith(".") || n.endsWith(".bbtmp")) continue;
                        final String dir = n.endsWith(".sce_sys") ? n.substring(0, n.length() - ".sce_sys".length()) : n;
                        if (!replaced.contains(dir)) SaveData.copyTree(k, new File(title, n));
                    }
                }
            }
            for (Incoming in : p.dirs) {
                final File dir = new File(title, in.dir), meta = new File(title, in.dir + ".sce_sys");
                if (!dir.mkdirs() || !meta.mkdirs()) throw new IOException("tidak bisa membuat " + dir);
                for (Put f : in.files) put(f, new File(dir, f.path));
                for (Put f : in.sys) put(f, new File(meta, f.path));
                final File param = new File(meta, "param.bin");
                if (!param.isFile()) {
                    final File had = new File(cur, in.dir + ".sce_sys");
                    if (in.keepCurrentMeta && new File(had, "param.bin").isFile()) {
                        SaveData.copyTree(new File(had, "param.bin"), param);
                        if (new File(had, "icon0.png").isFile()) SaveData.copyTree(new File(had, "icon0.png"), new File(meta, "icon0.png"));
                    } else {
                        final long t = in.time() > 0 ? in.time() : System.currentTimeMillis();
                        SaveData.writeBytes(param, SaveData.paramBin(SaveData.DEFAULT_TITLE, SaveData.DEFAULT_SUBTITLE, "", 0, t / 1000), t);
                    }
                }
                r.dirs.add(in.dir);
            }
            if (p.memory != null) put(p.memory, new File(new File(staging, SaveData.TITLE + ".memory"), "memory.dat"));
            SaveData.swapIn(staging, p.fullReplace);
        } finally {
            SaveData.deleteTree(staging);
        }
        return r;
    }

    private static void put(Put f, File to) throws IOException {
        final String path = clean(f.path);
        if (path == null) throw new IOException("path tidak sah: " + f.path);
        if (f.data != null) {
            SaveData.writeBytes(to, f.data, f.time);
            return;
        }
        if (f.size > MAX_FILE) throw new IOException(f.path + " terlalu besar untuk sebuah save");
        try (InputStream in = f.node.open()) {
            SaveData.writeFile(in, to, f.node.size >= 0 ? f.node.size : -1, f.sha, f.time);
        }
    }
}
