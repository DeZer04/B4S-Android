// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.IOException;

/**
 * An update package over a base game, as one game folder. The rules reproduce the game folder the
 * runtime was validated with (F:/PS4/CUSA01159/uroot on the PC, see docs/research/pkg-install.md):
 * <ul>
 * <li>PFS files and folders of the update replace or add to the base's (folders are merged);</li>
 * <li>sce_sys files from the PKG entry tables stay the base's (icons, trophies, playgo-chunk.dat ...),
 *     except param.sfo, which comes from the update; the base's param.sfo is kept as
 *     sce_sys/param.base.sfo. The update's other entry files (changeinfo, its playgo data) are left out.</li>
 * </ul>
 * With no base ({@link #updateOnly}), the view holds just what an update writes over an installed game.
 * Thread-safe; reads go to the layer that owns each file.
 *
 * <p>B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): either layer may be an extracted folder
 * ({@link DirFs}) and the same rules hold: an update folder's sce_sys files are taken as its PKG entries (only its
 * param.sfo goes over the base's), and a base folder's own param.sfo is not kept as param.base.sfo (a folder's file is
 * read by its own path; nothing reads param.base.sfo).
 */
public final class OverlayFs implements PkgFs {
    static final String PARAM_SFO = "sce_sys/param.sfo";
    static final String PARAM_BASE_SFO = "param.base.sfo";

    private final PkgFs lower;
    private final PkgFs upper;
    private final boolean closeLayers;
    private final PkgNode root;

    /**
     * @param closeLayers whether {@link #close()} closes both layers
     */
    public OverlayFs(PkgFs base, PkgFs update, boolean closeLayers) {
        this.lower = base;
        this.upper = update;
        this.closeLayers = closeLayers;
        final PkgNode r = base != null ? copyDir(base.root()) : PkgNode.newDir(this, "", "", 0);
        merge(r, update.root());
        this.root = r;
    }

    /** The files an update adds or replaces, for installing it over an extracted game. */
    public static OverlayFs updateOnly(PkgFs update, boolean closeLayer) {
        return new OverlayFs(null, update, closeLayer);
    }

    private PkgNode copyDir(PkgNode src) {
        final PkgNode d = PkgNode.newDir(this, src.name, src.path, src.mtime);
        for (PkgNode c : src.children()) d.put(c.dir ? copyDir(c) : c);
        return d;
    }

    /**
     * B4S, 2026-12-11 (mixed source): a file the package would have in its PKG entry table: the entries themselves, and an
     * extracted folder's sce_sys files (an extractor writes the entries there).
     */
    private static boolean entryFile(PkgNode x) {
        return x.isPkgEntry() || x.owner instanceof DirFs && x.path.startsWith("sce_sys/");
    }

    private void merge(PkgNode into, PkgNode src) {
        for (PkgNode x : src.children()) {
            if (!x.dir && entryFile(x) && !x.path.equals(PARAM_SFO)) continue;
            final PkgNode have = into.kidMap().get(x.name);
            if (x.dir) {
                if (have != null && have.dir) {
                    merge(have, x);
                } else {
                    final PkgNode d = PkgNode.newDir(this, x.name, x.path, x.mtime);
                    merge(d, x);
                    // a folder made up only for skipped entry files (sce_sys/changeinfo) is left out
                    if (!d.kidMap().isEmpty() || x.firstBlock >= 0) into.put(d);
                }
                continue;
            }
            if (x.path.equals(PARAM_SFO) && have != null && !have.dir && !into.kidMap().containsKey(PARAM_BASE_SFO)
                    && !(have.owner instanceof DirFs)) {
                into.put(have.renamed(PARAM_BASE_SFO, "sce_sys/" + PARAM_BASE_SFO));
            }
            into.put(x);
        }
    }

    @Override
    public PkgNode root() {
        return root;
    }

    /** The base layer (null for {@link #updateOnly}). */
    public PkgFs lower() {
        return lower;
    }

    /** The update layer. */
    public PkgFs upper() {
        return upper;
    }

    @Override
    public int read(PkgNode file, long pos, byte[] buf, int off, int len) throws IOException {
        if (file.owner == this || file.owner == null) throw new PkgException(PkgException.Kind.IO, file.path + " is a folder");
        return file.owner.read(file, pos, buf, off, len);
    }

    @Override
    public void close() throws IOException {
        if (!closeLayers) return;
        try {
            upper.close();
        } finally {
            if (lower != null) lower.close();
        }
    }
}
