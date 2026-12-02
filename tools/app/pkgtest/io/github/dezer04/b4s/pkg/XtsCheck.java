// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.util.Arrays;
import java.util.Random;

import javax.crypto.Cipher;
import javax.crypto.spec.SecretKeySpec;

/** Harness check (same package for access): both batched XTS variants against a one-unit-at-a-time reference, plus speed. */
public final class XtsCheck {
    private XtsCheck() {}

    /** Straightforward XTS decryption, one 16-byte unit per AES call (the shape of shadPS4's decryptPFS). */
    static void reference(byte[] dk, byte[] tk, byte[] src, byte[] dst, long sector) throws Exception {
        final Cipher e = Cipher.getInstance("AES/ECB/NoPadding");
        e.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(tk, "AES"));
        final Cipher d = Cipher.getInstance("AES/ECB/NoPadding");
        d.init(Cipher.DECRYPT_MODE, new SecretKeySpec(dk, "AES"));
        for (int i = 0; i < src.length; i += 4096) {
            final long cs = sector + i / 4096;
            final byte[] t = new byte[16];
            for (int k = 0; k < 8; k++) t[k] = (byte) (cs >>> (8 * k));
            final byte[] et = e.doFinal(t);
            for (int p = 0; p < 4096; p += 16) {
                final byte[] x = new byte[16];
                for (int k = 0; k < 16; k++) x[k] = (byte) (src[i + p + k] ^ et[k]);
                final byte[] y = d.doFinal(x);
                for (int k = 0; k < 16; k++) dst[i + p + k] = (byte) (y[k] ^ et[k]);
                int fb = 0;
                for (int k = 0; k < 16; k++) {
                    final int tmp = (et[k] >> 7) & 1;
                    et[k] = (byte) ((et[k] << 1) + fb);
                    fb = tmp;
                }
                if (fb != 0) et[0] ^= (byte) 0x87;
            }
        }
    }

    public static boolean run() throws Exception {
        final Random r = new Random(42);
        boolean ok = true;
        for (int round = 0; round < 8; round++) {
            final byte[] dk = new byte[16], tk = new byte[16];
            r.nextBytes(dk);
            r.nextBytes(tk);
            final byte[] src = new byte[4096 * (1 + r.nextInt(40))];
            r.nextBytes(src);
            final long sector = r.nextInt() & 0xFFFFFFFFL;
            final byte[] want = new byte[src.length];
            reference(dk, tk, src, want, sector);
            for (boolean bytes : new boolean[] {false, true}) {
                final byte[] got = new byte[src.length + 4096];
                System.arraycopy(src, 0, got, 4096, src.length);
                new Xts(dk, tk, bytes).decrypt(got, 4096, src.length, sector);
                if (!Arrays.equals(want, Arrays.copyOfRange(got, 4096, got.length))) {
                    System.out.println("MISMATCH round " + round + (bytes ? " byte loops" : " long accesses"));
                    ok = false;
                }
            }
        }
        System.out.println("xts: both variants match the reference: " + ok + " (this JVM uses " + (Xts.BYTE_LOOPS ? "byte loops" : "8-byte accesses") + ")");
        final byte[] big = new byte[2 << 20];
        r.nextBytes(big);
        for (boolean bytes : new boolean[] {false, true}) {
            final Xts x = new Xts(new byte[16], new byte[16], bytes);
            for (int i = 0; i < 300; i++) x.decrypt(big, 0, big.length, i);
            final long t0 = System.nanoTime();
            int n = 0;
            while (System.nanoTime() - t0 < 2_000_000_000L) {
                x.decrypt(big, 0, big.length, n);
                n++;
            }
            System.out.printf("xts %s: %.0f MB/s (1 thread)%n", bytes ? "byte loops" : "8-byte accesses",
                    n * (double) big.length / 1e6 / ((System.nanoTime() - t0) / 1e9));
        }
        return ok;
    }
}
