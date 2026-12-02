// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.Closeable;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/**
 * A read-only game folder: one package ({@link PkgFileSystem}) or an update over a base game
 * ({@link OverlayFs}). Thread-safe: any number of threads may read at once.
 */
public interface PkgFs extends Closeable {
    /** The game folder (the PFS "uroot" plus the PKG's sce_sys entries). */
    PkgNode root();

    /**
     * Reads up to {@code len} bytes of {@code file} at {@code pos}. Reads fully: returns
     * {@code min(len, size - pos)}, or -1 when {@code pos >= size} (and {@code len > 0}).
     */
    int read(PkgNode file, long pos, byte[] buf, int off, int len) throws IOException;

    /** A node by path ("" or "/" is the root; '/' or '\\' separators; exact case first, then ignoring case). Null if missing. */
    default PkgNode stat(String path) {
        PkgNode n = root();
        if (path == null) return n;
        int i = 0;
        final int len = path.length();
        while (n != null && i < len) {
            int j = i;
            while (j < len && path.charAt(j) != '/' && path.charAt(j) != '\\') j++;
            if (j > i) {
                final String part = path.substring(i, j);
                if (!part.equals(".")) n = n.child(part);
            }
            i = j + 1;
        }
        return n;
    }

    /** The children of a folder, or an empty list if {@code path} is not a folder. */
    default List<PkgNode> listDir(String path) {
        final PkgNode n = stat(path);
        return n == null ? Collections.<PkgNode>emptyList() : n.children();
    }

    /** Every file below the root (depth first, sorted by name within each folder). */
    default List<PkgNode> allFiles() {
        final List<PkgNode> out = new ArrayList<>();
        final ArrayList<PkgNode> stack = new ArrayList<>();
        stack.add(root());
        while (!stack.isEmpty()) {
            final PkgNode d = stack.remove(stack.size() - 1);
            final List<PkgNode> kids = d.children();
            for (int k = kids.size() - 1; k >= 0; k--) {
                final PkgNode c = kids.get(k);
                if (c.isDirectory()) stack.add(c);
                else out.add(c);
            }
        }
        return out;
    }

    /** A stream over one file (for icons, param.sfo, ...). */
    default InputStream openStream(final PkgNode file) {
        return new InputStream() {
            private long pos;

            @Override
            public int read() throws IOException {
                final byte[] b = new byte[1];
                return read(b, 0, 1) < 0 ? -1 : b[0] & 0xFF;
            }

            @Override
            public int read(byte[] b, int off, int len) throws IOException {
                if (len == 0) return 0;
                final int n = PkgFs.this.read(file, pos, b, off, len);
                if (n > 0) pos += n;
                return n;
            }

            @Override
            public long skip(long n) {
                final long s = Math.max(0, Math.min(n, file.size() - pos));
                pos += s;
                return s;
            }

            @Override
            public int available() {
                return (int) Math.min(Integer.MAX_VALUE, Math.max(0, file.size() - pos));
            }
        };
    }
}
