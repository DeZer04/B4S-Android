/*
 * B4S-Android (GPL-2.0-or-later): TITLE_ID and APP_VER from a PS4 param.sfo.
 */
package io.github.dezer04.b4s.boot;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;

/** sce_sys/param.sfo: "\0PSF", version, key table, data table, entry count; 16-byte entries. */
final class ParamSfo {
    private ParamSfo() {
    }

    /** {TITLE_ID, APP_VER}; an element is null when it (or the file) cannot be read. */
    static String[] read(File sfo) {
        final String[] out = new String[2];
        try (RandomAccessFile f = new RandomAccessFile(sfo, "r")) {
            final int length = (int) Math.min(f.length(), 1 << 20);
            final byte[] d = new byte[length];
            f.readFully(d);
            if (length < 20 || d[0] != 0 || d[1] != 'P' || d[2] != 'S' || d[3] != 'F') return out;
            final long keys = SelfFile.le32(d, 8) & 0xffffffffL, values = SelfFile.le32(d, 12) & 0xffffffffL;
            final long count = SelfFile.le32(d, 16) & 0xffffffffL;
            for (long i = 0; i < count && 20 + i * 16 + 16 <= length; ++i) {
                final int e = (int) (20 + i * 16);
                final long key = keys + ((d[e] & 0xff) | (d[e + 1] & 0xff) << 8);
                final long len = SelfFile.le32(d, e + 4) & 0xffffffffL, at = values + (SelfFile.le32(d, e + 12) & 0xffffffffL);
                if (key >= length || at + len > length) continue;
                final String name = string(d, (int) key, length);
                if (name.equals("TITLE_ID")) out[0] = string(d, (int) at, (int) (at + len));
                if (name.equals("APP_VER")) out[1] = string(d, (int) at, (int) (at + len));
            }
        } catch (IOException | RuntimeException ignored) {
            // Unreadable: nulls.
        }
        return out;
    }

    private static String string(byte[] d, int at, int limit) {
        int end = at;
        while (end < limit && d[end] != 0) ++end;
        return new String(d, at, end - at, StandardCharsets.UTF_8);
    }
}
