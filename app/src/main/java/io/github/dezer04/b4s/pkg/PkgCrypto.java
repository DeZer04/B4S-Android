// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.math.BigInteger;
import java.security.GeneralSecurityException;
import java.security.MessageDigest;

import javax.crypto.Cipher;
import javax.crypto.Mac;
import javax.crypto.spec.IvParameterSpec;
import javax.crypto.spec.SecretKeySpec;

/**
 * The one-time key derivation of a fake-signed PS4 package (fPKG): two RSA-2048 decryptions with the
 * published fPKG keysets, SHA-256, AES-128-CBC and HMAC-SHA256. The bulk AES-XTS is in {@link Xts}.
 *
 * <p>The steps follow shadPS4 (GPL-2.0-or-later), src/core/file_format/pkg.cpp and
 * src/core/crypto/crypto.cpp (PKG::Extract, Crypto::RSA2048Decrypt, ivKeyHASH256, aesCbcCfb128Decrypt,
 * PfsGenCryptoKey). The two RSA keysets are the public "fake" keysets every fPKG tool ships
 * (shadPS4 src/core/crypto/keys.h: PkgDerivedKey3Keyset, FakeKeyset); only the modulus and the
 * private exponent are needed here.
 */
final class PkgCrypto {
    private PkgCrypto() {}

    /** PkgDerivedKey3Keyset: decrypts entry_keys.key[3] into dk3. */
    private static final BigInteger DK3_N = new BigInteger(
            "d212fc335f6ddb831609628b0356273782d477853529392d526b8c4c8cfb06c1845be7d4f7bcd24e6245cd2abbd77776"
            + "453655273fb3f5f98eda4befaa59aeb39bea5498d206326a58312ae0d44f90b50a7decf43a9c52672d99318e0c43e682"
            + "fe0746e12e50d41f2d2f7ed908ba06b3bf2e203f4e3ffe44ffaa50435791699449158282e40f4c8d9d2cc95b1d64bf88"
            + "8bd4c594e76547841ee57910fb989347b97d8512a640982cf792bc951932ede890560d65c1aa78c62e54fd5f54a1f67e"
            + "e5e05f61c120b4b9b4330870e4df8956ed012946775f8cb8a9f51e2eb3b9bfe009b78d28d4a6c3b81e1f07ebb4120b95"
            + "b88530fddc3913d07cdc8fedf9c9a3c1", 16);
    private static final BigInteger DK3_D = new BigInteger(
            "32d903908fbdb08f572b285e0b8db3ea5cd17ea890888cdd6a80bbb1dfc1f70daa32f0b77ccb88800e8b64b0be4cd60e"
            + "9b8c1e2a64e1f35cd77601415e935c94fedd4662c31b5ae2a0bc2debc3980aa7b7856970682b644ab31fcc7ddc7c26f4"
            + "77f65cf2ae5a442dd3ab16620419bafb90ffe23050896ecb56b2ebc09116925e308eaec7945dfd35e120f8ad3ebc08bf"
            + "c036749fd5bb5208fd0666f37ab304f475295de95faa1030b20f5a1ac12ab3fecb21ad80ec8f20091cdbc55894c29cc6"
            + "ce82653e5790bca98b06b4f072f677df9864f1ecfe372dbcae8c08811fc3c9891ac742824b2edc8e8d73ceb1cc01d908"
            + "70873c4408ec498f815ae240ff77fc0d", 16);

    /** FakeKeyset: decrypts the image key into EKPFS. */
    private static final BigInteger FAKE_N = new BigInteger(
            "c6cf71e7e59af0d12a2c458bf92a0ec143058bc37117801dcd497dde359d259ba0d7a0f27d6c087eaa5502682b23c644"
            + "b84418eb56cf16a24803c9e74f87eb3d30c31588bf20e79dff770cde1d241e63a94f8abf5bbe601968333bfced9f474e"
            + "5ff8eacb3d00bd6701f92c6dc6ac1364e76714f3dc52696ab9832c4230131bb2d8a5020d79ed96b10df8cc0cdf81954f"
            + "035809570e80692efeff5277ea7528a8fbc9bebf9fbbb7798e1805e180bd50349481d353c269a2d24ccf6cf4572c104a"
            + "3ffb22fd8b97e2c95ba62bcdd61b6bdb687f4bc2a05034c005e58def2467ff9340cf2d62a2a050b1f13aa83dfd80d1f9"
            + "b80522afc8354590588ee33a7cbd3e27", 16);
    private static final BigInteger FAKE_D = new BigInteger(
            "7f76cd0ee2d4de051cc6d9a80e8dfa7bca1eaa271a40f8f1228735dddbfdeef8c2bcbd01fb8be23e63b2b1225c56496e"
            + "11be07440b9a2666d1492c8fd31bcfa4a1b8d1fba49ed2212883098af6a00ba3d60f9b6368ccbc0c4e145b27a4a9f42b"
            + "b9b87bc0e651ad1d77d46bb9ce20d126667e5e9ea2e96b90f373b8528f4411030c1397393d132258d5438249da6e7ca1"
            + "c58ca5b009e0ce3ddff49d3c9715e26ac72b3c509323dbba4a226644ac78bb0e1a2743b57167aff4ab48469373d042ab"
            + "9363e56c9ade5024c0237d99793f2207e0c148561bdf830912b42d456bc9c06885999079961ad7f54d1f3783404aec39"
            + "37a680927dc580c7d66ffe8a7989c6b1", 16);

    static byte[] decryptDk3(byte[] cipher256) throws PkgException {
        return rsaPkcs1Decrypt(cipher256, DK3_N, DK3_D, "dk3");
    }

    static byte[] decryptEkpfs(byte[] cipher256) throws PkgException {
        return rsaPkcs1Decrypt(cipher256, FAKE_N, FAKE_D, "ekpfs");
    }

    /**
     * RSAES-PKCS1-v1_5 decryption (00 02 PS 00 M). A failure to unpad means the package was not made
     * with the fake keys (a retail or debug package).
     */
    private static byte[] rsaPkcs1Decrypt(byte[] c, BigInteger n, BigInteger d, String what) throws PkgException {
        final BigInteger m = new BigInteger(1, c).modPow(d, n);
        final byte[] raw = m.toByteArray();
        final byte[] em = new byte[256];
        final int copy = Math.min(raw.length, 256);
        System.arraycopy(raw, raw.length - copy, em, 256 - copy, copy);
        if (em[0] != 0 || em[1] != 2) {
            throw new PkgException(PkgException.Kind.NOT_FAKE,
                    "not a fake-signed (fPKG) package: the " + what + " key does not decrypt with the fPKG keyset");
        }
        int i = 2;
        while (i < 256 && em[i] != 0) i++;
        if (i >= 256 || i < 10) {
            throw new PkgException(PkgException.Kind.NOT_FAKE, "not a fake-signed (fPKG) package: bad " + what + " padding");
        }
        final byte[] out = new byte[256 - i - 1];
        System.arraycopy(em, i + 1, out, 0, out.length);
        if (out.length < 32) {
            throw new PkgException(PkgException.Kind.NOT_FAKE, "not a fake-signed (fPKG) package: short " + what + " key");
        }
        return out;
    }

    static byte[] sha256(byte[]... parts) {
        try {
            final MessageDigest md = MessageDigest.getInstance("SHA-256");
            for (byte[] p : parts) md.update(p);
            return md.digest();
        } catch (GeneralSecurityException e) {
            throw new IllegalStateException(e);
        }
    }

    static byte[] hmacSha256(byte[] key, byte[] msg) {
        try {
            final Mac mac = Mac.getInstance("HmacSHA256");
            mac.init(new SecretKeySpec(key, "HmacSHA256"));
            return mac.doFinal(msg);
        } catch (GeneralSecurityException e) {
            throw new IllegalStateException(e);
        }
    }

    static byte[] aesCbcDecrypt(byte[] key16, byte[] iv16, byte[] data) {
        try {
            final Cipher c = Cipher.getInstance("AES/CBC/NoPadding");
            c.init(Cipher.DECRYPT_MODE, new SecretKeySpec(key16, "AES"), new IvParameterSpec(iv16));
            return c.doFinal(data);
        } catch (GeneralSecurityException e) {
            throw new IllegalStateException(e);
        }
    }
}
