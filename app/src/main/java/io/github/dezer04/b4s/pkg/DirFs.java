// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.file.DirectoryStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.Locale;
import java.util.Set;

/**
 * B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): an extracted game folder as a {@link PkgFs}: the
 * player's base game folder (any version) under the update .pkg, or an extracted update folder ("CUSA01159-patch") over
 * the base game .pkg, or both folders. {@link OverlayFs} lays one over the other with the packages' rules and
 * {@link PkgIndex} writes it as a folder layer, which runtime/b4s/pkgfs.c reads by path. Read only: nothing in the folder
 * is written, moved or deleted. The tree is taken once when it is opened (a folder changed afterwards is caught by the
 * index's checks and the launcher's signature).
 */
public final class DirFs implements PkgFs {
    /** Folders deeper than this are left out (a loop of links). */
    private static final int MAX_DEPTH = 32;

    private final File dir;
    private final String name;
    private final PkgNode root;
    private final PkgInfo info;
    private final Set<PkgNode> own = Collections.newSetFromMap(new IdentityHashMap<PkgNode, Boolean>());
    private int files;
    private long bytes;

    private DirFs(File dir, String name) throws IOException {
        this.dir = dir;
        this.name = name;
        if (!dir.isDirectory()) throw new PkgException(PkgException.Kind.IO, dir + " is not a folder");
        this.root = PkgNode.newDir(this, "", "", dir.lastModified() / 1000);
        scan(root, dir, 0);
        final File sfo = new File(dir, OverlayFs.PARAM_SFO);
        PkgInfo i = null;
        if (sfo.isFile() && sfo.length() <= (1 << 20)) {
            final Sfo s = Sfo.parse(Files.readAllBytes(sfo.toPath()));
            final String id = s.getString("CONTENT_ID");
            i = new PkgInfo(name, 0, id != null ? id : "", 0, 0, s, 0, files, bytes);
        }
        this.info = i;
    }

    /** The folder's tree (a few seconds for a whole game on a phone's storage); `name` is for messages and the log. */
    public static DirFs open(File dir, String name) throws IOException {
        return new DirFs(dir, name);
    }

    /** The tree below `d` (one directory read and one attribute read per entry: a whole game is ~8,000 files). */
    private void scan(PkgNode into, File d, int depth) throws IOException {
        try (DirectoryStream<Path> list = Files.newDirectoryStream(d.toPath())) {
            for (Path k : list) {
                final String n = k.getFileName().toString();
                if (n.isEmpty() || n.equals(".") || n.equals("..")) continue;
                final BasicFileAttributes a;
                try {
                    a = Files.readAttributes(k, BasicFileAttributes.class); // a link is followed
                } catch (IOException e) {
                    continue; // a broken link
                }
                final String path = into.path.isEmpty() ? n : into.path + "/" + n;
                final long mtime = a.lastModifiedTime().toMillis() / 1000;
                if (a.isDirectory()) {
                    if (depth >= MAX_DEPTH) continue;
                    final PkgNode c = PkgNode.newDir(this, n, path, mtime);
                    own.add(c);
                    into.put(c);
                    scan(c, k.toFile(), depth + 1);
                } else if (a.isRegularFile()) {
                    final PkgNode c = new PkgNode(this, n, path, false, a.size(), mtime, -1, null, -1, 0);
                    own.add(c);
                    into.put(c);
                    files++;
                    bytes += c.size;
                }
            }
        } catch (PkgException e) {
            throw e;
        } catch (IOException | RuntimeException e) {
            throw new PkgException(PkgException.Kind.IO, "cannot list " + d + ": " + e.getMessage(), e);
        }
    }

    @Override
    public PkgNode root() {
        return root;
    }

    /** The folder. */
    public File folder() {
        return dir;
    }

    /** What its sce_sys/param.sfo says (TITLE_ID from its CONTENT_ID, CATEGORY, APP_VER); null without one. */
    public PkgInfo info() {
        return info;
    }

    public int fileCount() {
        return files;
    }

    public long totalBytes() {
        return bytes;
    }

    /** A node of this folder as it was found (not one renamed by an overlay: its path is not the file's). */
    boolean owns(PkgNode n) {
        return own.contains(n);
    }

    @Override
    public int read(PkgNode file, long pos, byte[] buf, int off, int len) throws IOException {
        if (file.dir || !owns(file)) throw new PkgException(PkgException.Kind.IO, file.path + " is not a file of " + dir);
        if (len == 0) return 0;
        if (pos >= file.size) return -1;
        final int want = (int) Math.min(len, file.size - pos);
        try (RandomAccessFile f = new RandomAccessFile(new File(dir, file.path), "r")) {
            f.seek(pos);
            int done = 0;
            while (done < want) {
                final int k = f.read(buf, off + done, want - done);
                if (k < 0) {
                    throw new PkgException(PkgException.Kind.CORRUPT, file.path + " in " + dir + " is shorter than when the folder "
                            + "was read (it changed)");
                }
                done += k;
            }
        }
        return want;
    }

    @Override
    public void close() {
        // nothing held open
    }

    @Override
    public String toString() {
        return String.format(Locale.ROOT, "folder %s (%s): %d files, %d bytes%s", dir, name, files, bytes,
                info != null ? ", " + info : ", no sce_sys/param.sfo");
    }
}
