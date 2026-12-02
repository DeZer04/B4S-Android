// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * The PKG header (big-endian, 0x1000 bytes; field offsets as shadPS4 src/core/file_format/pkg.h
 * PKGHeader), the entry table, param.sfo and the EKPFS key derivation.
 */
final class PkgHeader {
    /** One 32-byte entry table record: id, name offset, flags1, flags2, offset, size, padding. */
    static final class Entry {
        final int id;
        final int flags1;
        final int flags2;
        final long offset;
        final long size;
        final byte[] raw;

        Entry(byte[] raw) {
            final ByteBuffer b = ByteBuffer.wrap(raw);
            this.raw = raw;
            id = b.getInt(0);
            flags1 = b.getInt(8);
            flags2 = b.getInt(12);
            offset = b.getInt(16) & 0xFFFFFFFFL;
            size = b.getInt(20) & 0xFFFFFFFFL;
        }

        boolean encrypted() {
            return (flags1 & 0x80000000) != 0;
        }
    }

    String contentId;
    int contentType;
    int contentFlags;
    long pfsImageOffset;
    long pfsImageSize;
    long pkgSize;
    final List<Entry> entries = new ArrayList<>();
    Sfo sfo;
    byte[] ekpfs;

    interface Source {
        void readFully(long pos, byte[] b, int off, int len) throws IOException;
    }

    /** Reads the header and entries; with {@code keys}, also derives EKPFS (checks it is an fPKG). */
    static PkgHeader read(Source src, String name, long fileSize, boolean keys) throws IOException {
        if (fileSize < 0x1000) throw new PkgException(PkgException.Kind.NOT_PKG, name + ": too small for a PS4 package");
        final byte[] hb = new byte[0x1000];
        src.readFully(0, hb, 0, hb.length);
        final ByteBuffer h = ByteBuffer.wrap(hb).order(ByteOrder.BIG_ENDIAN);
        final int magic = h.getInt(0);
        if (magic != PkgFileSystem.PKG_MAGIC) {
            if (magic == 0x7F504B47) {
                throw new PkgException(PkgException.Kind.NOT_PKG, name + ": a PS3/PS Vita package (\\x7FPKG), not a PS4 one");
            }
            throw new PkgException(PkgException.Kind.NOT_PKG, name + ": not a PS4 package");
        }
        final PkgHeader p = new PkgHeader();
        final int count = h.getInt(0x10);
        final long tableOff = h.getInt(0x18) & 0xFFFFFFFFL;
        p.contentId = new String(hb, 0x40, 0x24, StandardCharsets.US_ASCII).trim();
        int z = p.contentId.indexOf('\0');
        if (z >= 0) p.contentId = p.contentId.substring(0, z);
        p.contentType = h.getInt(0x74);
        p.contentFlags = h.getInt(0x78);
        p.pfsImageOffset = h.getLong(0x410);
        p.pfsImageSize = h.getLong(0x418);
        p.pkgSize = h.getLong(0x430);
        if (count <= 0 || count > 10000 || tableOff + count * 32L > fileSize) {
            throw new PkgException(PkgException.Kind.CORRUPT, name + ": bad entry table");
        }
        if (p.pkgSize > fileSize) {
            throw new PkgException(PkgException.Kind.CORRUPT, String.format(
                    "%s: file is %d bytes, the header says %d (incomplete download?)", name, fileSize, p.pkgSize));
        }
        final byte[] tb = new byte[count * 32];
        src.readFully(tableOff, tb, 0, tb.length);
        Entry keysEntry = null;
        Entry imageKey = null;
        for (int i = 0; i < count; i++) {
            final Entry e = new Entry(Arrays.copyOfRange(tb, i * 32, i * 32 + 32));
            p.entries.add(e);
            if (e.offset + e.size > fileSize) throw new PkgException(PkgException.Kind.CORRUPT, name + ": entry past the end of the file");
            if (e.id == PkgEntryNames.ENTRY_KEYS) keysEntry = e;
            if (e.id == PkgEntryNames.IMAGE_KEY) imageKey = e;
            if (e.id == PkgEntryNames.PARAM_SFO && e.size > 0 && e.size < 0x100000 && !e.encrypted()) {
                final byte[] sb = new byte[(int) e.size];
                src.readFully(e.offset, sb, 0, sb.length);
                p.sfo = Sfo.parse(sb);
            }
        }
        if (keys) {
            if (keysEntry == null || imageKey == null || keysEntry.size < 32 + 7 * 32 + 7 * 256 || imageKey.size < 256) {
                throw new PkgException(PkgException.Kind.NOT_FAKE, name + ": no key entries (not a game package?)");
            }
            // entry_keys: seed digest[32], digests[7][32], keys[7][256]; key 3 → dk3
            final byte[] k3 = new byte[256];
            src.readFully(keysEntry.offset + 32 + 7 * 32 + 3 * 256, k3, 0, 256);
            final byte[] dk3 = PkgCrypto.decryptDk3(k3);
            // image_key: AES-CBC with SHA-256(entry record ‖ dk3) = IV[16] ‖ key[16]
            final byte[] ivKey = PkgCrypto.sha256(imageKey.raw, Arrays.copyOf(dk3, 32));
            final byte[] ik = new byte[256];
            src.readFully(imageKey.offset, ik, 0, 256);
            final byte[] dec = PkgCrypto.aesCbcDecrypt(Arrays.copyOfRange(ivKey, 16, 32), Arrays.copyOfRange(ivKey, 0, 16), ik);
            p.ekpfs = Arrays.copyOf(PkgCrypto.decryptEkpfs(dec), 32);
        }
        return p;
    }
}
