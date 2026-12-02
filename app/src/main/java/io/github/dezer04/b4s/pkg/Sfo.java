// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * A parsed param.sfo (PSF): keys to String or Integer values. Format: "\0PSF" magic, version, key
 * table offset, data table offset, entry count, then 16-byte entries (key offset u16, format u16,
 * length u32, max length u32, data offset u32), all little-endian; format 0x0404 is an int32, the
 * others are UTF-8 strings (NUL-terminated).
 */
public final class Sfo {
    private final Map<String, Object> values;

    private Sfo(Map<String, Object> values) {
        this.values = Collections.unmodifiableMap(values);
    }

    public static Sfo parse(byte[] data) throws PkgException {
        try {
            final ByteBuffer b = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN);
            if (data.length < 20 || b.getInt(0) != 0x46535000) {
                throw new PkgException(PkgException.Kind.CORRUPT, "param.sfo: bad magic");
            }
            final int keyTable = b.getInt(8);
            final int dataTable = b.getInt(12);
            final int count = b.getInt(16);
            final Map<String, Object> out = new LinkedHashMap<>();
            for (int i = 0; i < count; i++) {
                final int e = 20 + i * 16;
                final int keyOff = b.getShort(e) & 0xFFFF;
                final int fmt = b.getShort(e + 2) & 0xFFFF;
                final int len = b.getInt(e + 4);
                final int dataOff = b.getInt(e + 12);
                final String key = cstr(data, keyTable + keyOff, data.length - keyTable - keyOff);
                final int p = dataTable + dataOff;
                if (fmt == 0x0404) {
                    out.put(key, b.getInt(p));
                } else {
                    out.put(key, cstr(data, p, len));
                }
            }
            return new Sfo(out);
        } catch (IndexOutOfBoundsException e) {
            throw new PkgException(PkgException.Kind.CORRUPT, "param.sfo: truncated", e);
        }
    }

    private static String cstr(byte[] d, int off, int max) {
        int end = off;
        final int lim = Math.min(d.length, off + Math.max(0, max));
        while (end < lim && d[end] != 0) end++;
        return new String(d, off, end - off, StandardCharsets.UTF_8);
    }

    public Map<String, Object> values() {
        return values;
    }

    /** A string value, or null. */
    public String getString(String key) {
        final Object v = values.get(key);
        return v instanceof String ? (String) v : null;
    }

    /** An int value, or {@code def}. */
    public int getInt(String key, int def) {
        final Object v = values.get(key);
        return v instanceof Integer ? (Integer) v : def;
    }
}
