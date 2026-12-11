package io.github.dezer04.b4s;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.LayerDrawable;
import android.util.Log;

import java.io.Closeable;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

import io.github.dezer04.b4s.art.ArtCodec;
import io.github.dezer04.b4s.art.ArtExtractor;
import io.github.dezer04.b4s.art.ArtSource;
import io.github.dezer04.b4s.art.ArtStore;
import io.github.dezer04.b4s.pkg.GamePreparer;
import io.github.dezer04.b4s.pkg.OverlayFs;
import io.github.dezer04.b4s.pkg.PkgFileSystem;
import io.github.dezer04.b4s.pkg.PkgFs;
import io.github.dezer04.b4s.pkg.PkgNode;

/**
 * The game's own pictures for the launcher. They are Capcom's, so neither the APK nor the repository carries them: they are
 * read at run time from the player's own files.
 * B4S, 2026-12-10 (agent LAUNCHER2-ART, docs/research/launcher-ux-2026-12-10.md §10): folded into art/ArtStore (the slots,
 * files/art) and art/ArtExtractor (the decoding). What stays here is the launcher package's side, which the art package
 * cannot see (GameSource, AppFiles are package-private): {@link #GAME}, the chosen game for ArtExtractor (its signature,
 * its files, whether it is ready), installed by B4SApp; the copies of sce_sys/pic0.png, pic1.png and icon0.png next to the
 * index (files/pkg, as before, now with pic0), made when the base .pkg is picked and still read by ArtStore before the art
 * is made; and Beranda's current calls (find, decode, backdropFile, placeholder) until HomePage takes its pictures from
 * ArtStore. With "Gambar dari game" off nothing is copied.
 */
final class GameArt {
    private static final String TAG = "B4S/app";
    /** pic1.png is ~3 MB; anything much larger is not the picture we expect. */
    private static final long MAX_BYTES = 16L << 20;
    /** The sce_sys pictures copied next to the index. */
    static final String[] PICTURES = {"pic1.png", "pic0.png", "icon0.png"};

    private GameArt() {
    }

    // --- the chosen game, for ArtExtractor ------------------------------------------------------------

    static final ArtExtractor.Game GAME = new ArtExtractor.Game() {
        @Override
        public String signature(Context c) {
            return GameArt.signature(c);
        }

        @Override
        public ArtSource open(Context c) throws IOException {
            return GameArt.open(c);
        }

        @Override
        public boolean ready(Context c) {
            return GameArt.ready(c);
        }
    };

    /** Files of a game folder whose sizes are part of its signature (another dump in the same place is another source). */
    private static final String[] FOLDER_SIGNED = {"sce_sys/param.sfo", "sce_sys/pic1.png", ArtCodec.TITLE_ARC, ArtCodec.CONFIG_ARC,
            ArtCodec.CHARSEL_ARC};

    /**
     * What the art is made from: the base game and update packages (their address and size) and the mode, or the game
     * folder (its path and its files' sizes). Add-ons are not part of it (they hold no launcher art). Null without a game.
     */
    static String signature(Context c) {
        final GameSource s = GameSource.load(c);
        switch (s.kind()) {
            case PACKAGES: {
                final GameSource.Pkg b = s.base(), u = s.update();
                if (b == null) return null;
                return "pkg|" + s.mode + "|" + b.uri + ':' + b.size + (u != null ? "|" + u.uri + ':' + u.size : "");
            }
            case FOLDER: {
                final StringBuilder sb = new StringBuilder("folder|").append(s.folder.getPath());
                for (String p : FOLDER_SIGNED) sb.append('|').append(new File(s.folder, p).length());
                return sb.toString();
            }
            case MIXED: { // B4S, 2026-12-11 (mixed source): the layered game's two sides (a package, or a folder and its files' sizes)
                final GameSource.Pkg b = s.base(), u = s.update();
                final StringBuilder sb = new StringBuilder("mixed|");
                if (b != null) {
                    sb.append(b.uri).append(':').append(b.size);
                } else {
                    sb.append(s.folder.getPath());
                    for (String p : FOLDER_SIGNED) sb.append(':').append(new File(s.folder, p).length());
                }
                sb.append('|');
                if (u != null) sb.append(u.uri).append(':').append(u.size);
                else sb.append(s.updateFolder.getPath()).append(':').append(new File(s.updateFolder, "sce_sys/param.sfo").length());
                return sb.toString();
            }
            default:
                return null;
        }
    }

    /** Prepared (packages) or a complete game folder: the art may be made now. */
    static boolean ready(Context c) {
        final GameSource s = GameSource.load(c);
        switch (s.kind()) {
            case PACKAGES:
                return s.base() != null && s.update() != null && s.prepared(c);
            case MIXED:
                return s.prepared(c); // B4S, 2026-12-11
            case FOLDER:
                return true;
            default:
                return false;
        }
    }

    /**
     * The game's files: the game folder; the extracted folder (packages, extract mode); or the packages read in place
     * (the update over the base game; the sce_sys pictures from the base game's entry table).
     */
    static ArtSource open(Context c) throws IOException {
        final GameSource s = GameSource.load(c);
        switch (s.kind()) {
            case FOLDER:
                return ArtSource.folder(s.folder);
            case PACKAGES:
                break;
            case MIXED:
                return openLayered(c, s);
            default:
                return null;
        }
        if (s.mode == GamePreparer.MODE_EXTRACT) return ArtSource.folder(AppFiles.gameDir());
        final GameSource.Pkg base = s.base(), update = s.update();
        if (base == null) return null;
        FileInputStream bi = null, ui = null;
        PkgFileSystem b = null, u = null;
        try {
            bi = LauncherActivity.stream(base.open(c));
            b = PkgFileSystem.open(bi.getChannel(), base.name, 16);
            if (update != null) {
                ui = LauncherActivity.stream(update.open(c));
                u = PkgFileSystem.open(ui.getChannel(), update.name, 4);
            }
            final PkgFs game = u != null ? new OverlayFs(b, u, false) : b;
            return ArtSource.packages(game, b, base.name, bi, b, ui, u);
        } catch (IOException | RuntimeException e) {
            for (Closeable x : new Closeable[] {u, ui, b, bi}) closeQuietly(x);
            throw e;
        }
    }

    /**
     * B4S, 2026-12-11 (mixed source): a layered game's files: the update (its .pkg or folder) over the base game (its .pkg or
     * the game folder), as the game reads them; the sce_sys pictures from the base game. Folders are only read.
     */
    private static ArtSource openLayered(Context c, GameSource s) throws IOException {
        final java.util.List<Closeable> owned = new java.util.ArrayList<>();
        try {
            final PkgFs b = side(c, s.base(), s.folder, 16, owned), u = side(c, s.update(), s.updateFolder, 4, owned);
            return ArtSource.packages(new OverlayFs(b, u, false), b, s.base() != null ? s.base().name : s.folder.getName(),
                    owned.toArray(new Closeable[0]));
        } catch (IOException | RuntimeException e) {
            for (int i = owned.size() - 1; i >= 0; i--) closeQuietly(owned.get(i));
            throw e;
        }
    }

    /** One side: the chosen package, else the folder (io.github.dezer04.b4s.pkg.DirFs); what is opened goes in `owned`. */
    private static PkgFs side(Context c, GameSource.Pkg pkg, File folder, int cacheBlocks, java.util.List<Closeable> owned)
            throws IOException {
        if (pkg == null) {
            final PkgFs fs = io.github.dezer04.b4s.pkg.DirFs.open(folder, folder.getName());
            owned.add(fs);
            return fs;
        }
        final FileInputStream in = LauncherActivity.stream(pkg.open(c));
        owned.add(in);
        final PkgFileSystem fs = PkgFileSystem.open(in.getChannel(), pkg.name, cacheBlocks);
        owned.add(fs);
        return fs;
    }

    // --- the copies next to the index (files/pkg) -------------------------------------------------------

    /** The cached background (app-private). */
    static File backdropFile(Context c) {
        return new File(AppFiles.pkgDir(c), "pic1.png");
    }

    /**
     * B4S, 2026-12-10: sce_sys/pic1.png, pic0.png and icon0.png of a just-picked base game (its entry table) next to the
     * index, for the screens before the game is prepared (LauncherActivity.checkPicked). Nothing with the switch off.
     */
    static void copyFromPackage(Context c, PkgFs base) {
        if (!ArtStore.enabled(c)) return;
        for (String name : PICTURES) {
            final PkgNode n = base.stat("sce_sys/" + name);
            if (n == null || n.isDirectory() || n.size() <= 0 || n.size() > MAX_BYTES) continue;
            try (InputStream in = base.openStream(n)) {
                copy(in, new File(AppFiles.pkgDir(c), name));
            } catch (IOException | RuntimeException e) {
                Log.w(TAG, "game art " + name + ": " + e);
            }
        }
    }

    /**
     * Finds the pictures among the player's files when they are not cached yet, and copies them next to the index. Off
     * the main thread: a .pkg is opened and its sce_sys entries decrypted (fake-signed). True when a picture was found now.
     */
    static boolean find(Context c) {
        if (!ArtStore.enabled(c)) return false;
        boolean found = false;
        for (String name : PICTURES) {
            final File out = new File(AppFiles.pkgDir(c), name);
            if (out.isFile() && out.length() > 0) continue;
            // Read mode keeps them next to the index (GamePreparer.SMALL_FILES); a folder or an unpacked game has them.
            final File[] places = AppFiles.hasFileAccess()
                    ? new File[] {new File(AppFiles.smallDir(c), "sce_sys/" + name), new File(AppFiles.folderDir(c), "sce_sys/" + name),
                            new File(AppFiles.gameDir(), "sce_sys/" + name)}
                    : new File[] {new File(AppFiles.smallDir(c), "sce_sys/" + name)};
            boolean copied = false;
            for (File f : places) {
                if (!f.isFile() || f.length() == 0 || f.length() > MAX_BYTES) continue;
                try (InputStream in = new FileInputStream(f)) {
                    copy(in, out);
                    copied = true;
                    break;
                } catch (IOException e) {
                    Log.w(TAG, "game art " + f + ": " + e);
                }
            }
            if (!copied) copied = fromPackage(c, name, out);
            found |= copied;
        }
        return found;
    }

    /** sce_sys/<name> from the chosen base game .pkg (its entry table), as the launcher's icon has been read. */
    private static boolean fromPackage(Context c, String name, File out) {
        final GameSource s = GameSource.load(c);
        final GameSource.Pkg base = s.base();
        if (base == null) return false;
        try (FileInputStream in = LauncherActivity.stream(base.open(c));
             PkgFileSystem fs = PkgFileSystem.open(in.getChannel(), "base", 4)) {
            final PkgNode n = fs.stat("sce_sys/" + name);
            if (n == null) return false;
            try (InputStream s2 = fs.openStream(n)) {
                copy(s2, out);
            }
            return true;
        } catch (IOException | RuntimeException e) {
            Log.w(TAG, "game art from " + base.name + ": " + e);
            return false;
        }
    }

    /** A picture decoded no wider than about `widthPx` (pic1 is 1920 wide; the header is a phone's width). */
    static Bitmap decode(File f, int widthPx) {
        if (!f.isFile() || f.length() == 0 || f.length() > MAX_BYTES) return null;
        final BitmapFactory.Options bounds = new BitmapFactory.Options();
        bounds.inJustDecodeBounds = true;
        BitmapFactory.decodeFile(f.getPath(), bounds);
        if (bounds.outWidth <= 0) return null;
        final BitmapFactory.Options o = new BitmapFactory.Options();
        o.inSampleSize = 1;
        while (bounds.outWidth / (o.inSampleSize * 2) >= Math.max(widthPx, 1)) o.inSampleSize *= 2;
        return BitmapFactory.decodeFile(f.getPath(), o);
    }

    /**
     * The stand-in drawn in code (no game art): a dark crimson glow from the top left over the page's
     * background, with a thin ring at the right, in the launcher's colours (B4S, 2026-12-09: gold in B4S Lite, Ui.GLOW).
     */
    static Drawable placeholder(Context c) {
        final GradientDrawable glow = new GradientDrawable(GradientDrawable.Orientation.TL_BR,
                new int[] {Ui.GLOW, Ui.GLOW_DEEP, Ui.BG});
        final GradientDrawable ring = new GradientDrawable();
        ring.setShape(GradientDrawable.OVAL);
        ring.setColor(0);
        ring.setStroke(Ui.dp(c, 2), Ui.ACCENT_SUBTLE);
        final GradientDrawable inner = new GradientDrawable();
        inner.setShape(GradientDrawable.OVAL);
        inner.setColor(Ui.ACCENT & 0x00FFFFFF | 0x14000000); // the accent, faint
        final LayerDrawable layers = new LayerDrawable(new Drawable[] {glow, ring, inner});
        // The ring's box: a square near the right edge (layer gravity keeps it square at any width), the
        // smaller disc in its middle.
        final int size = Ui.dp(c, 200);
        layers.setLayerSize(1, size, size);
        layers.setLayerGravity(1, android.view.Gravity.END | android.view.Gravity.CENTER_VERTICAL);
        layers.setLayerInsetEnd(1, Ui.dp(c, 24));
        layers.setLayerSize(2, size / 2, size / 2);
        layers.setLayerGravity(2, android.view.Gravity.END | android.view.Gravity.CENTER_VERTICAL);
        layers.setLayerInsetEnd(2, Ui.dp(c, 24) + size / 4);
        return layers;
    }

    private static void copy(InputStream in, File out) throws IOException {
        final File dir = out.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        final File tmp = new File(out.getPath() + ".tmp");
        try (OutputStream o = new FileOutputStream(tmp)) {
            final byte[] buf = new byte[1 << 16];
            long total = 0;
            for (int n; (n = in.read(buf)) > 0; ) {
                o.write(buf, 0, n);
                if ((total += n) > MAX_BYTES) throw new IOException("too large");
            }
        }
        if (!tmp.renameTo(out)) throw new IOException("cannot rename " + tmp);
    }

    private static void closeQuietly(Closeable c) {
        if (c == null) return;
        try {
            c.close();
        } catch (IOException ignored) {
            // read-only
        }
    }
}
