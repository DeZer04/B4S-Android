package io.github.dezer04.b4s;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.LayerDrawable;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

import io.github.dezer04.b4s.pkg.PkgFileSystem;
import io.github.dezer04.b4s.pkg.PkgNode;

/**
 * The game's own pictures for Beranda's header: the PS4 background (sce_sys/pic1.png, 1920x1080) and the icon
 * (sce_sys/icon0.png). They are Capcom's, so neither the APK nor the repository carries them: they are read at
 * run time from the player's own files (the prepared small files, the game folder, or the base .pkg through the
 * launcher's pkg reader) and kept in the app's private files next to the index (files/pkg/pic1.png, icon0.png:
 * AppFiles.iconFile). Without them a plain backdrop drawn in code stands in (placeholder).
 */
final class GameArt {
    private static final String TAG = "B4S/app";
    /** pic1.png is ~2 MB; anything much larger is not the picture we expect. */
    private static final long MAX_BYTES = 16L << 20;

    private GameArt() {
    }

    /** The cached background (app-private). */
    static File backdropFile(Context c) {
        return new File(AppFiles.pkgDir(c), "pic1.png");
    }

    /**
     * Finds the background and the icon among the player's files when they are not cached yet, and copies them
     * next to the index. Off the main thread: a .pkg is opened and its sce_sys entries decrypted (fake-signed).
     * True when a picture was found now.
     */
    static boolean find(Context c) {
        boolean found = false;
        for (String name : new String[] {"pic1.png", "icon0.png"}) {
            final File out = name.equals("pic1.png") ? backdropFile(c) : AppFiles.iconFile(c);
            if (out.isFile() && out.length() > 0) continue;
            // Read mode keeps both next to the index (GamePreparer.SMALL_FILES); a folder or an unpacked game has them.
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
}
