// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;

/**
 * Quick look at a package (header, entry table, param.sfo, key check) without indexing the PFS: a few
 * KB read, fast enough to list every .pkg in a folder. For the file count and install size, open a
 * {@link PkgFileSystem} and use {@link PkgFileSystem#info()}.
 */
public final class PkgReader {
    private PkgReader() {}

    /**
     * @throws PkgException NOT_PKG (not a PS4 package, or a PS3/Vita one), NOT_FAKE (retail/debug
     *                      package: the fPKG keys do not open it), CORRUPT (truncated)
     */
    public static PkgInfo open(File pkg) throws IOException {
        try (RandomAccessFile raf = new RandomAccessFile(pkg, "r")) {
            return open(raf.getChannel(), pkg.getName());
        } catch (PkgException e) {
            throw e;
        } catch (IOException e) {
            throw new PkgException(PkgException.Kind.IO, "cannot read " + pkg + ": " + e.getMessage(), e);
        }
    }

    /** Same for a channel with positional reads (not closed here). */
    public static PkgInfo open(final FileChannel ch, String displayName) throws IOException {
        final long size = ch.size();
        final PkgHeader h = PkgHeader.read((pos, b, off, len) -> {
            final ByteBuffer bb = ByteBuffer.wrap(b, off, len);
            long p = pos;
            while (bb.hasRemaining()) {
                final int k = ch.read(bb, p);
                if (k < 0) throw new PkgException(PkgException.Kind.CORRUPT, displayName + ": unexpected end of file");
                p += k;
            }
        }, displayName, size, true);
        return new PkgInfo(displayName, size, h.contentId, h.contentType, h.contentFlags, h.sfo, h.pfsImageSize, -1, -1);
    }
}
