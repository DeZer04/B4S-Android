package io.github.dezer04.b4s.art;

import java.io.Closeable;
import java.io.EOFException;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

import io.github.dezer04.b4s.pkg.PkgFs;
import io.github.dezer04.b4s.pkg.PkgNode;

/**
 * B4S, 2026-12-10 (agent LAUNCHER2-ART): the player's own game files the art is read from, by their path in the game folder
 * ("sce_sys/pic1.png", "nativePS4/rom/ui/title.arc"): a game folder (extracted, picked, or pushed by the adb tests) or the
 * chosen packages read in place (PkgFs, the launcher's pkg reader: only the bytes asked for are decrypted and inflated).
 * Without Android: tools/app/check_art.py reads a local dump through it. Not thread-safe except for reads of a package.
 */
public abstract class ArtSource implements Closeable {
    /** The pictures in the base game's entry table (sce_sys): key art, title background, cover. */
    public static final String PIC1 = "sce_sys/pic1.png", PIC0 = "sce_sys/pic0.png", ICON0 = "sce_sys/icon0.png";
    /** The menu movies whose frames are the header bands: cs-bg (Pengaturan), fr-bg (Driver GPU, the gamepad rail). */
    public static final String MOVIE_SETTINGS = "nativePS4/movie/cs-bg_00.mp4", MOVIE_DRIVER = "nativePS4/movie/fr-bg_00.mp4";

    /** The file's size, or -1 when it is not there (or is a folder). */
    public abstract long size(String path);

    /** Reads `len` bytes at `pos`, all of them. */
    public abstract void read(String path, long pos, byte[] b, int off, int len) throws IOException;

    /** The file as a plain file (for MediaMetadataRetriever.setDataSource(path)), or null when it is inside a package. */
    public abstract File file(String path);

    /** For the log. */
    public abstract String describe();

    /** An archive's positional reader. */
    public ArtCodec.Reader reader(String path) {
        return (pos, b, off, len) -> read(path, pos, b, off, len);
    }

    /** A game folder: the paths below it. */
    public static ArtSource folder(File root) {
        return new Folder(root);
    }

    /**
     * Packages: `game` (the update over the base game, OverlayFs) for the game's files and `base` for its sce_sys pictures
     * (the base game's own, as the launcher's icon has always been read). `owned` are closed with this source.
     */
    public static ArtSource packages(PkgFs game, PkgFs base, String name, Closeable... owned) {
        return new Packages(game, base, name, owned);
    }

    private static final class Folder extends ArtSource {
        private final File root;
        private final Map<String, RandomAccessFile> open = new HashMap<>();

        Folder(File root) {
            this.root = root;
        }

        @Override
        public long size(String path) {
            final File f = new File(root, path);
            return f.isFile() ? f.length() : -1;
        }

        @Override
        public void read(String path, long pos, byte[] b, int off, int len) throws IOException {
            RandomAccessFile f = open.get(path);
            if (f == null) {
                f = new RandomAccessFile(new File(root, path), "r");
                open.put(path, f);
            }
            f.seek(pos);
            f.readFully(b, off, len);
        }

        @Override
        public File file(String path) {
            final File f = new File(root, path);
            return f.isFile() ? f : null;
        }

        @Override
        public String describe() {
            return "folder " + root;
        }

        @Override
        public void close() throws IOException {
            IOException first = null;
            for (RandomAccessFile f : open.values()) {
                try {
                    f.close();
                } catch (IOException e) {
                    if (first == null) first = e;
                }
            }
            open.clear();
            if (first != null) throw first;
        }
    }

    private static final class Packages extends ArtSource {
        private final PkgFs game, base;
        private final String name;
        private final List<Closeable> owned = new ArrayList<>();

        Packages(PkgFs game, PkgFs base, String name, Closeable... owned) {
            this.game = game;
            this.base = base != null ? base : game;
            this.name = name;
            for (Closeable c : owned) if (c != null) this.owned.add(c);
        }

        private PkgNode node(String path) {
            final PkgNode n = (path.startsWith("sce_sys/") ? base : game).stat(path);
            return n != null && !n.isDirectory() ? n : null;
        }

        @Override
        public long size(String path) {
            final PkgNode n = node(path);
            return n != null ? n.size() : -1;
        }

        @Override
        public void read(String path, long pos, byte[] b, int off, int len) throws IOException {
            final PkgNode n = node(path);
            if (n == null) throw new IOException(path + ": not in the package");
            final PkgFs fs = path.startsWith("sce_sys/") ? base : game;
            int done = 0;
            while (done < len) {
                final int k = fs.read(n, pos + done, b, off + done, len - done);
                if (k <= 0) throw new EOFException(path + ": ends at " + (pos + done));
                done += k;
            }
        }

        @Override
        public File file(String path) {
            return null;
        }

        @Override
        public String describe() {
            return "packages " + name;
        }

        @Override
        public void close() throws IOException {
            IOException first = null;
            for (int i = owned.size() - 1; i >= 0; i--) {
                try {
                    owned.get(i).close();
                } catch (IOException e) {
                    if (first == null) first = e;
                }
            }
            owned.clear();
            if (first != null) throw first;
        }
    }
}
