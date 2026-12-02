// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.security.GeneralSecurityException;

import javax.crypto.Cipher;
import javax.crypto.spec.SecretKeySpec;

/**
 * AES-128-XTS decryption of whole 0x1000-byte sectors, as the PS4 PFS uses it: the tweak is the
 * little-endian sector number (counted from the start of the PFS image) encrypted with the tweak key,
 * multiplied by x in GF(2^128) for each 16-byte unit (IEEE P1619; shadPS4 Crypto::decryptPFS and
 * xtsMult do the same one unit at a time).
 *
 * <p>Batched for speed: one ECB call encrypts the tweaks of every sector in the buffer, one ECB call
 * decrypts the whole buffer (AES-NI / ARMv8 crypto through the platform provider), and the tweak XOR
 * runs as plain loops. Two XOR variants: 8-byte {@link ByteBuffer} accesses, which HotSpot turns into
 * single loads (2.2 GB/s on the test PC), and byte loops, which ART's loop vectorizer handles and
 * which avoid ART's non-intrinsic heap-ByteBuffer accessors. Not thread-safe: one instance per thread
 * (the file system keeps a pool).
 */
final class Xts {
    static final int SECTOR = 0x1000;
    /** Byte-loop XOR on Android (ART); 8-byte accesses on desktop JVMs. */
    static final boolean BYTE_LOOPS = isAndroid();

    private final Cipher dec;
    private final Cipher tweakEnc;
    private final boolean byteLoops;
    private byte[] tin = new byte[0];
    private byte[] tout = new byte[0];
    private long[] tw = new long[0];
    private byte[] twb = new byte[0];

    Xts(byte[] dataKey, byte[] tweakKey) {
        this(dataKey, tweakKey, BYTE_LOOPS);
    }

    Xts(byte[] dataKey, byte[] tweakKey, boolean byteLoops) {
        this.byteLoops = byteLoops;
        try {
            dec = Cipher.getInstance("AES/ECB/NoPadding");
            dec.init(Cipher.DECRYPT_MODE, new SecretKeySpec(dataKey, "AES"));
            tweakEnc = Cipher.getInstance("AES/ECB/NoPadding");
            tweakEnc.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(tweakKey, "AES"));
        } catch (GeneralSecurityException e) {
            throw new IllegalStateException(e);
        }
    }

    private static boolean isAndroid() {
        final String vm = System.getProperty("java.vm.name", "");
        final String vendor = System.getProperty("java.vendor", "");
        return vm.contains("Dalvik") || vm.contains("ART") || vendor.contains("Android");
    }

    /** Decrypts {@code len} bytes (a multiple of 0x1000) in place; the byte at {@code off} starts {@code sector}. */
    void decrypt(byte[] buf, int off, int len, long sector) {
        if ((len & (SECTOR - 1)) != 0) throw new IllegalArgumentException("len " + len);
        if (len == 0) return;
        final int n = len >>> 12;
        if (tin.length < n * 16) {
            tin = new byte[n * 16];
            tout = new byte[n * 16];
        }
        final byte[] tin = this.tin;
        for (int i = 0; i < n; i++) {
            putLong(tin, i * 16, sector + i); // bytes 8..15 stay zero
        }
        try {
            if (tweakEnc.update(tin, 0, n * 16, tout, 0) != n * 16) throw new IllegalStateException("tweak");
        } catch (GeneralSecurityException e) {
            throw new IllegalStateException(e);
        }
        if (byteLoops) {
            decryptBytes(buf, off, len, n);
        } else {
            decryptLongs(buf, off, len, n);
        }
    }

    private void decryptLongs(byte[] buf, int off, int len, int n) {
        if (tw.length < len >>> 3) tw = new long[len >>> 3];
        final long[] tw = this.tw;
        final byte[] tout = this.tout;
        int t = 0;
        for (int i = 0; i < n; i++) {
            long lo = getLong(tout, i * 16);
            long hi = getLong(tout, i * 16 + 8);
            for (int j = 0; j < SECTOR / 16; j++) {
                tw[t++] = lo;
                tw[t++] = hi;
                final long carry = (hi >> 63) & 0x87;
                hi = (hi << 1) | (lo >>> 63);
                lo = (lo << 1) ^ carry;
            }
        }
        final ByteBuffer b = ByteBuffer.wrap(buf).order(ByteOrder.LITTLE_ENDIAN);
        final int words = len >>> 3;
        for (int k = 0, p = off; k < words; k++, p += 8) b.putLong(p, b.getLong(p) ^ tw[k]);
        aes(buf, off, len);
        for (int k = 0, p = off; k < words; k++, p += 8) b.putLong(p, b.getLong(p) ^ tw[k]);
    }

    private void decryptBytes(byte[] buf, int off, int len, int n) {
        if (twb.length < len) twb = new byte[len];
        final byte[] w = this.twb;
        final byte[] tout = this.tout;
        int t = 0;
        for (int i = 0; i < n; i++) {
            long lo = getLong(tout, i * 16);
            long hi = getLong(tout, i * 16 + 8);
            for (int j = 0; j < SECTOR / 16; j++) {
                putLong(w, t, lo);
                putLong(w, t + 8, hi);
                t += 16;
                final long carry = (hi >> 63) & 0x87;
                hi = (hi << 1) | (lo >>> 63);
                lo = (lo << 1) ^ carry;
            }
        }
        for (int k = 0; k < len; k++) buf[off + k] ^= w[k];
        aes(buf, off, len);
        for (int k = 0; k < len; k++) buf[off + k] ^= w[k];
    }

    private void aes(byte[] buf, int off, int len) {
        try {
            if (dec.update(buf, off, len, buf, off) != len) throw new IllegalStateException("aes");
        } catch (GeneralSecurityException e) {
            throw new IllegalStateException(e);
        }
    }

    static long getLong(byte[] b, int p) {
        return (b[p] & 0xFFL) | (b[p + 1] & 0xFFL) << 8 | (b[p + 2] & 0xFFL) << 16 | (b[p + 3] & 0xFFL) << 24
                | (b[p + 4] & 0xFFL) << 32 | (b[p + 5] & 0xFFL) << 40 | (b[p + 6] & 0xFFL) << 48
                | (b[p + 7] & 0xFFL) << 56;
    }

    static void putLong(byte[] b, int p, long v) {
        b[p] = (byte) v;
        b[p + 1] = (byte) (v >>> 8);
        b[p + 2] = (byte) (v >>> 16);
        b[p + 3] = (byte) (v >>> 24);
        b[p + 4] = (byte) (v >>> 32);
        b[p + 5] = (byte) (v >>> 40);
        b[p + 6] = (byte) (v >>> 48);
        b[p + 7] = (byte) (v >>> 56);
    }
}
