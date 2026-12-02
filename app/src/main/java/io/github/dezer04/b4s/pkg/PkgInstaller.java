// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Game-level operations: check that the packages belong together, then install them into
 * {@code <root>/<TITLE_ID>} (e.g. /sdcard/B4S/CUSA01159) or open them in place.
 */
public final class PkgInstaller {
    private PkgInstaller() {}

    /** Written next to the game folder after a complete install: {@code <root>/<TITLE_ID>.pkginstall}. */
    public static File markerFile(File root, String titleId) {
        return new File(root, titleId + ".pkginstall");
    }

    /**
     * Opens a base game (and optionally its update) for reading in place, merged as an installed game
     * would be. Close the result when done (closes the packages).
     *
     * @param expectedTitleId e.g. "CUSA01159", or null to accept any
     */
    public static PkgFs openGame(File basePkg, File updatePkg, String expectedTitleId) throws IOException {
        final PkgFileSystem base = PkgFileSystem.open(basePkg);
        PkgFileSystem upd = null;
        try {
            check(base.info(), null, expectedTitleId);
            if (updatePkg == null) return base;
            upd = PkgFileSystem.open(updatePkg);
            check(base.info(), upd.info(), expectedTitleId);
            return new OverlayFs(base, upd, true);
        } catch (IOException | RuntimeException e) {
            base.close();
            if (upd != null) upd.close();
            throw e;
        }
    }

    /**
     * Installs a base game, with its update laid over it when given, into {@code <root>/<TITLE_ID>}.
     * Existing files are overwritten (other files there are kept). A marker file is written when done
     * ({@link #markerFile}); it is removed first, so a missing marker means an unfinished install.
     *
     * @return the game folder
     * @throws PkgException WRONG_TYPE, WRONG_TITLE, NOT_PKG, NOT_FAKE, DISK_FULL, CANCELLED, CORRUPT, IO
     */
    public static File install(File basePkg, File updatePkg, File root, String expectedTitleId, PkgProgress progress,
            AtomicBoolean cancel, PkgExtractor.Options options) throws IOException {
        try (PkgFs game = openGame(basePkg, updatePkg, expectedTitleId)) {
            final PkgInfo bi = layerInfo(game, true);
            final File dir = new File(root, bi.titleId);
            final File marker = markerFile(root, bi.titleId);
            if (marker.exists() && !marker.delete()) throw new PkgException(PkgException.Kind.IO, "cannot remove " + marker);
            final long bytes = PkgExtractor.extract(game, dir, progress, cancel, options);
            writeMarker(marker, bi, layerInfo(game, false), bytes);
            return dir;
        }
    }

    /**
     * Lays an update over a game folder installed earlier (the same result as installing both at
     * once): the base's sce_sys/param.sfo is renamed param.base.sfo (unless that exists already), then
     * the update's files are written.
     */
    public static void installUpdate(File updatePkg, File gameDir, String expectedTitleId, PkgProgress progress,
            AtomicBoolean cancel, PkgExtractor.Options options) throws IOException {
        try (PkgFileSystem upd = PkgFileSystem.open(updatePkg)) {
            final PkgInfo ui = upd.info();
            if (!ui.isPatch()) throw new PkgException(PkgException.Kind.WRONG_TYPE, ui.fileName + " is not an update package");
            if (expectedTitleId != null && !expectedTitleId.equals(ui.titleId)) {
                throw new PkgException(PkgException.Kind.WRONG_TITLE, ui.fileName + " is for " + ui.titleId + ", not " + expectedTitleId);
            }
            if (!new File(gameDir, "eboot.bin").isFile()) {
                throw new PkgException(PkgException.Kind.WRONG_TYPE, gameDir + " has no installed game");
            }
            final File sfo = new File(gameDir, OverlayFs.PARAM_SFO);
            final File baseSfo = new File(sfo.getParentFile(), OverlayFs.PARAM_BASE_SFO);
            if (sfo.isFile() && !baseSfo.exists() && !sfo.renameTo(baseSfo)) {
                throw new PkgException(PkgException.Kind.IO, "cannot rename " + sfo);
            }
            PkgExtractor.extract(OverlayFs.updateOnly(upd, false), gameDir, progress, cancel, options);
        }
    }

    /** Checks the type and title of a base and an optional update. */
    public static void check(PkgInfo base, PkgInfo update, String expectedTitleId) throws PkgException {
        if (!base.isGame()) {
            throw new PkgException(PkgException.Kind.WRONG_TYPE, base.fileName + " is not a base game package ("
                    + (base.isPatch() ? "it is an update" : "category " + base.category) + ")");
        }
        if (expectedTitleId != null && !expectedTitleId.equals(base.titleId)) {
            throw new PkgException(PkgException.Kind.WRONG_TITLE, base.fileName + " is " + base.titleId + ", not " + expectedTitleId);
        }
        if (update != null) {
            if (!update.isPatch()) throw new PkgException(PkgException.Kind.WRONG_TYPE, update.fileName + " is not an update package");
            if (!update.titleId.equals(base.titleId)) {
                throw new PkgException(PkgException.Kind.WRONG_TITLE, update.fileName + " is for " + update.titleId + ", the game is " + base.titleId);
            }
        }
    }

    private static PkgInfo layerInfo(PkgFs game, boolean base) {
        if (game instanceof PkgFileSystem) return base ? ((PkgFileSystem) game).info() : null;
        final OverlayFs o = (OverlayFs) game;
        final PkgFs l = base ? o.lower() : o.upper();
        return l instanceof PkgFileSystem ? ((PkgFileSystem) l).info() : null;
    }

    private static void writeMarker(File marker, PkgInfo base, PkgInfo update, long bytes) throws IOException {
        final StringBuilder sb = new StringBuilder();
        sb.append("title=").append(base.titleId).append('\n');
        sb.append("installed=").append(new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT).format(new Date())).append('\n');
        sb.append("base=").append(base.fileName).append(" size=").append(base.fileSize).append(" app_ver=").append(base.appVersion).append('\n');
        if (update != null) {
            sb.append("update=").append(update.fileName).append(" size=").append(update.fileSize).append(" app_ver=").append(update.appVersion).append('\n');
        }
        sb.append("bytes_written=").append(bytes).append('\n');
        try (OutputStream os = new FileOutputStream(marker)) {
            os.write(sb.toString().getBytes(StandardCharsets.UTF_8));
        }
    }
}
