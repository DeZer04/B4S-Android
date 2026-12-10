package io.github.dezer04.b4s.art;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Random;
import java.util.zip.CRC32;
import java.util.zip.Deflater;
import java.util.zip.Inflater;
import java.util.zip.InflaterInputStream;

import io.github.dezer04.b4s.pkg.OverlayFs;
import io.github.dezer04.b4s.pkg.PkgFileSystem;
import io.github.dezer04.b4s.pkg.PkgFs;

/**
 * B4S, 2026-12-10 (agent LAUNCHER2-ART; docs/research/launcher-ux-2026-12-10.md §10.3): ArtCodec on the PC
 * (tools/app/check_art.py). Every texture here is synthetic, built in the test: BC3 and BC4 blocks in both endpoint orders,
 * the PS4 tile order (Morton inside 8x8-block tiles, padded tiles), YCbCr, the halving, an ARC with a zlib TEX entry, the
 * checks of names, headers and sizes, and the scrim measure. Nothing of the game is in here.
 * <p>
 * Optional: B4S_TEST_DUMP (a game folder, e.g. a dump's uroot, or the base game's .pkg; B4S_TEST_UPDATE an update .pkg over
 * it) runs the extractor's checks and decodes on the player's own data, as the phone does: names, headers, sizes, the logo's
 * checksum, colour sanity, time per texture. Only numbers are printed; no pixel is written anywhere. Skipped when unset.
 * Exit status 1 on any failure.
 */
public final class ArtCodecTest {
    private static int failures, checks;

    private static void check(boolean ok, String what) {
        checks++;
        if (!ok) {
            failures++;
            System.out.println("FAIL " + what);
        }
    }

    public static void main(String[] args) throws Exception {
        bc3Blocks();
        bc4Blocks();
        ycbcr();
        halving();
        detile();
        arcAndTex();
        scrim();
        constants();
        final String dump = System.getenv("B4S_TEST_DUMP");
        if (dump != null && !dump.isEmpty()) dump(new File(dump), System.getenv("B4S_TEST_UPDATE"));
        else System.out.println("dump test: skipped (B4S_TEST_DUMP not set)");
        System.out.println(checks + " checks, " + failures + " failed");
        System.exit(failures == 0 ? 0 : 1);
    }

    // --- blocks ---------------------------------------------------------------------------------------

    /** An 8-byte alpha/BC4 block: the ends and each pixel's 3-bit index. */
    private static byte[] alphaBlock(int a0, int a1, int[] idx) {
        final byte[] b = new byte[8];
        b[0] = (byte) a0;
        b[1] = (byte) a1;
        long bits = 0;
        for (int i = 0; i < 16; i++) bits |= (long) (idx[i] & 7) << (3 * i);
        for (int i = 0; i < 6; i++) b[2 + i] = (byte) (bits >>> (8 * i));
        return b;
    }

    /** A 16-byte BC3 block: the alpha block, then the colour ends (RGB565) and each pixel's 2-bit index. */
    private static byte[] bc3(int a0, int a1, int[] aidx, int c0, int c1, int[] cidx) {
        final byte[] b = new byte[16];
        System.arraycopy(alphaBlock(a0, a1, aidx), 0, b, 0, 8);
        b[8] = (byte) c0;
        b[9] = (byte) (c0 >> 8);
        b[10] = (byte) c1;
        b[11] = (byte) (c1 >> 8);
        int bits = 0;
        for (int i = 0; i < 16; i++) bits |= (cidx[i] & 3) << (2 * i);
        for (int i = 0; i < 4; i++) b[12 + i] = (byte) (bits >>> (8 * i));
        return b;
    }

    private static int[] each(int n) {
        final int[] idx = new int[16];
        for (int i = 0; i < 16; i++) idx[i] = i % n;
        return idx;
    }

    /** The spec's palettes, written out with doubles (an independent statement of the rule). */
    private static int[] alphaSpec(int a0, int a1) {
        final int[] p = new int[8];
        p[0] = a0;
        p[1] = a1;
        if (a0 > a1) {
            for (int k = 1; k <= 6; k++) p[k + 1] = (int) Math.round(((7 - k) * a0 + k * a1) / 7.0);
        } else {
            for (int k = 1; k <= 4; k++) p[k + 1] = (int) Math.round(((5 - k) * a0 + k * a1) / 5.0);
            p[6] = 0;
            p[7] = 255;
        }
        return p;
    }

    private static int[] rgb565(int c) {
        final int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
        return new int[] {(int) Math.round(r * 255 / 31.0), (int) Math.round(g * 255 / 63.0), (int) Math.round(b * 255 / 31.0)};
    }

    /** The 4-colour palette, whatever the ends' order (D3D/GNM BC3). */
    private static int[][] colourSpec(int c0, int c1) {
        final int[] e0 = rgb565(c0), e1 = rgb565(c1);
        final int[][] p = new int[4][3];
        for (int ch = 0; ch < 3; ch++) {
            p[0][ch] = e0[ch];
            p[1][ch] = e1[ch];
            p[2][ch] = (int) Math.round((2 * e0[ch] + e1[ch]) / 3.0);
            p[3][ch] = (int) Math.round((e0[ch] + 2 * e1[ch]) / 3.0);
        }
        return p;
    }

    private static void bc3Blocks() {
        final int[] px = new int[16], pal = new int[12];
        final int[][] ends = {{0xF800, 0x001F}, {0x001F, 0xF800}, {0x07E0, 0x0821}, {0x0821, 0x07E0}, {0x4A69, 0x4A69}, {0xFFFF, 0}};
        final int[][] alphas = {{200, 40}, {40, 200}, {255, 0}, {0, 255}, {77, 77}};
        for (int[] e : ends) {
            for (int[] a : alphas) {
                final int[] aidx = each(8), cidx = each(4);
                ArtCodec.bc3Block(bc3(a[0], a[1], aidx, e[0], e[1], cidx), 0, px, pal);
                final int[] as = alphaSpec(a[0], a[1]);
                final int[][] cs = colourSpec(e[0], e[1]);
                for (int i = 0; i < 16; i++) {
                    final int[] want = cs[cidx[i]];
                    final int got = px[i];
                    final boolean ok = (got >>> 24) == as[aidx[i]] && Math.abs(((got >> 16) & 255) - want[0]) <= 1
                            && Math.abs(((got >> 8) & 255) - want[1]) <= 1 && Math.abs((got & 255) - want[2]) <= 1;
                    check(ok, String.format(Locale.ROOT, "BC3 c0=%04x c1=%04x a0=%d a1=%d pixel %d: %08x, want a=%d rgb=%d,%d,%d", e[0],
                            e[1], a[0], a[1], i, got, as[aidx[i]], want[0], want[1], want[2]));
                }
            }
        }
        // c0 <= c1 must stay 4-colour: index 3 is two thirds of the way to c1, not black (the BC1 rule).
        ArtCodec.bc3Block(bc3(255, 255, new int[16], 0x001F, 0xF800, new int[] {3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2}), 0, px, pal);
        check((px[0] & 0xFFFFFF) != 0 && ((px[0] >> 16) & 255) >= 160, String.format("c0<=c1 index 3 is %06x (black: the 3-colour rule)",
                px[0] & 0xFFFFFF));
        check(((px[1] >> 16) & 255) <= 90 && (px[1] & 255) >= 160, String.format("c0<=c1 index 2 is %06x (not the 1/3 point)",
                px[1] & 0xFFFFFF));
        // Expansion of the ends: 6-bit green 63 -> 255, 32 -> 130; 5-bit 16 -> 132.
        check(ArtCodec.expand6(63) == 255 && ArtCodec.expand6(32) == 130 && ArtCodec.expand5(16) == 132 && ArtCodec.expand5(31) == 255,
                "565 expansion");
    }

    private static void bc4Blocks() {
        final int[] px = new int[16], pal = new int[12];
        for (int[] a : new int[][] {{210, 20}, {20, 210}, {0, 0}, {255, 254}, {254, 255}}) {
            final int[] idx = each(8);
            ArtCodec.bc4Block(alphaBlock(a[0], a[1], idx), 0, px, pal);
            final int[] as = alphaSpec(a[0], a[1]);
            for (int i = 0; i < 16; i++) {
                check(px[i] == (as[idx[i]] << 24 | 0xFFFFFF), String.format("BC4 a0=%d a1=%d pixel %d: %08x, want %d", a[0], a[1], i,
                        px[i], as[idx[i]]));
            }
        }
        // a0 <= a1: indices 6 and 7 are 0 and 255 whatever the ends.
        ArtCodec.bc4Block(alphaBlock(100, 150, new int[] {6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7}), 0, px, pal);
        check(px[0] >>> 24 == 0 && px[1] >>> 24 == 255, "BC4 a0<=a1: 0 and 255");
    }

    // --- YCbCr ------------------------------------------------------------------------------------------

    /** Raw channels of BC3-ID: luma in the alpha block's place, Cr in R, the alpha in G, Cb in B. */
    private static int raw(int y, int cb, int cr, int alpha) {
        return y << 24 | cr << 16 | alpha << 8 | cb;
    }

    private static void ycbcr() {
        check(ArtCodec.idToArgb(raw(128, 128, 128, 255)) == 0xFF808080, "neutral grey");
        check(ArtCodec.idToArgb(raw(0, 128, 128, 0)) == 0x00000000, "transparent black");
        check(ArtCodec.idToArgb(raw(255, 128, 128, 77)) == (77 << 24 | 0xFFFFFF), "white, alpha from G");
        // Pure colours through a BT.601 encoder and back.
        final int[][] colours = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {220, 180, 60}, {40, 70, 200}, {200, 30, 40}};
        for (int[] c : colours) {
            final double y = 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2];
            final int cb = (int) Math.round(128 + (c[2] - y) / 1.772), cr = (int) Math.round(128 + (c[0] - y) / 1.402);
            final int got = ArtCodec.idToArgb(raw((int) Math.round(y), clamp(cb), clamp(cr), 255));
            final boolean ok = Math.abs(((got >> 16) & 255) - c[0]) <= 3 && Math.abs(((got >> 8) & 255) - c[1]) <= 3
                    && Math.abs((got & 255) - c[2]) <= 3 && got >>> 24 == 255;
            check(ok, String.format("YCbCr round trip %d,%d,%d -> %08x", c[0], c[1], c[2], got));
        }
        // Against the formula in doubles, on random values (clamped).
        final Random r = new Random(7);
        for (int i = 0; i < 20000; i++) {
            final int y = r.nextInt(256), cb = r.nextInt(256), cr = r.nextInt(256), a = r.nextInt(256);
            final int got = ArtCodec.idToArgb(raw(y, cb, cr, a));
            final int wr = clamp((int) Math.round(y + 1.402 * (cr - 128))), wg = clamp((int) Math.round(y - 0.344 * (cb - 128) - 0.714 * (cr - 128)));
            final int wb = clamp((int) Math.round(y + 1.772 * (cb - 128)));
            if (Math.abs(((got >> 16) & 255) - wr) > 1 || Math.abs(((got >> 8) & 255) - wg) > 1 || Math.abs((got & 255) - wb) > 1
                    || got >>> 24 != a) {
                check(false, String.format("YCbCr y=%d cb=%d cr=%d: %08x, want %d,%d,%d", y, cb, cr, got, wr, wg, wb));
                break;
            }
        }
        check(true, "YCbCr formula");
    }

    private static int clamp(int v) {
        return Math.max(0, Math.min(255, v));
    }

    private static void halving() {
        // A transparent pixel's colour does not bleed into the mean.
        final int red = 0xFFFF0000, clearBlue = 0x000000FF;
        final int m = ArtCodec.average4(red, clearBlue, clearBlue, clearBlue);
        check(m == 0x40FF0000, String.format("alpha-weighted mean %08x, want 40ff0000", m));
        check(ArtCodec.average4(0, 0, 0, 0) == 0, "all transparent");
        check(ArtCodec.average4(0xFF000000, 0xFFFFFFFF, 0xFF000000, 0xFFFFFFFF) == 0xFF808080, "opaque mean");
    }

    // --- tiling -----------------------------------------------------------------------------------------

    /** The k of block (x, y) inside its 8x8 tile: x in the even bits, y in the odd ones (the inverse of the decoder's table). */
    private static int morton(int x, int y) {
        int k = 0;
        for (int b = 0; b < 3; b++) k |= ((x >> b) & 1) << (2 * b) | ((y >> b) & 1) << (2 * b + 1);
        return k;
    }

    /** Blocks laid out as the PS4 does: 8x8-block tiles row-major (padded), Morton order inside. */
    private static byte[] tile(byte[][] blocks, int bw, int bh, int bsize) {
        final int tw = (bw + 7) / 8, th = (bh + 7) / 8;
        final byte[] out = new byte[tw * th * 64 * bsize];
        for (int by = 0; by < bh; by++) {
            for (int bx = 0; bx < bw; bx++) {
                final int t = (by / 8) * tw + bx / 8;
                final int at = (t * 64 + morton(bx % 8, by % 8)) * bsize;
                System.arraycopy(blocks[by * bw + bx], 0, out, at, bsize);
            }
        }
        return out;
    }

    private static int blockValue(int bx, int by) {
        return (bx * 37 + by * 11 + 5) & 255;
    }

    /** Header bytes of a one-mip 2D texture. */
    private static byte[] texHeader(int format, int w, int h) {
        final byte[] b = new byte[ArtCodec.TEX_HEADER];
        b[0] = 'T';
        b[1] = 'E';
        b[2] = 'X';
        final int a = ArtCodec.TEX_VERSION | 0xA << 12 | 2 << 28;
        final int m = 1 | w << 6 | h << 19;
        final int c = 1 | format << 8 | 1 << 16;
        le32(b, 4, a);
        le32(b, 8, m);
        le32(b, 12, c);
        le32(b, 16, ArtCodec.TEX_HEADER);
        return b;
    }

    private static void le32(byte[] b, int o, int v) {
        for (int i = 0; i < 4; i++) b[o + i] = (byte) (v >>> (8 * i));
    }

    /** Decodes into one int[] (rows x width of the output). */
    private static int[] decodeAll(byte[] tiled, int format, int w, int h, int rows, boolean half, int[] size, InputStream wrap)
            throws IOException {
        final ArtCodec.TexHeader hd = ArtCodec.header(texHeader(format, w, h));
        final int ow = half ? w / 2 : w, n = Math.min(rows, h), oh = half ? (n + 1) / 2 : n;
        final int[] out = new int[ow * oh];
        final int[] seen = {0};
        ArtCodec.decode(wrap != null ? wrap : new ByteArrayInputStream(tiled), hd, rows, half, (y, argb, width, count) -> {
            check(width == ow, "strip width " + width);
            for (int r = 0; r < count; r++) System.arraycopy(argb, r * width, out, (y + r) * ow, ow);
            seen[0] = Math.max(seen[0], y + count);
        }, null);
        size[0] = ow;
        size[1] = seen[0];
        return out;
    }

    private static void detile() throws IOException {
        // BC4, 64x64 (2x2 tiles) and 40x24 (one row of 2 tiles, padded), each block one value.
        for (int[] dim : new int[][] {{64, 64}, {40, 24}, {128, 32}}) {
            final int w = dim[0], h = dim[1], bw = w / 4, bh = h / 4;
            final byte[][] blocks = new byte[bw * bh][];
            for (int by = 0; by < bh; by++) for (int bx = 0; bx < bw; bx++) blocks[by * bw + bx] = alphaBlock(blockValue(bx, by), 0, new int[16]);
            final byte[] tiled = tile(blocks, bw, bh, 8);
            check(tiled.length == ArtCodec.tiledBytes(ArtCodec.FMT_BC4, w, h), "tiled size " + w + "x" + h);
            for (boolean half : new boolean[] {false, true}) {
                final int[] size = new int[2];
                final int[] px = decodeAll(tiled, ArtCodec.FMT_BC4, w, h, h, half, size, null);
                final int side = half ? 2 : 4;
                check(size[1] == (half ? h / 2 : h), "rows " + size[1]);
                int bad = 0;
                for (int y = 0; y < size[1]; y++) {
                    for (int x = 0; x < size[0]; x++) {
                        if (px[y * size[0] + x] >>> 24 != blockValue(x / side, y / side)) bad++;
                    }
                }
                check(bad == 0, "BC4 detile " + w + "x" + h + (half ? " halved" : "") + ": " + bad + " pixels off");
            }
        }
        // BC3-ID, 64x32: each block a flat colour (index 0, ends equal) and luma; YCbCr applied.
        {
            final int w = 64, h = 32, bw = 16, bh = 8;
            final byte[][] blocks = new byte[bw * bh][];
            for (int by = 0; by < bh; by++) {
                for (int bx = 0; bx < bw; bx++) {
                    final int c = (bx & 31) << 11 | 63 << 5 | (by & 31); // Cr = bx-ish, alpha 255, Cb = by-ish
                    blocks[by * bw + bx] = bc3(blockValue(bx, by), blockValue(bx, by), new int[16], c, c, new int[16]);
                }
            }
            final byte[] tiled = tile(blocks, bw, bh, 16);
            final int[] size = new int[2];
            final int[] px = decodeAll(tiled, ArtCodec.FMT_BC3_ID, w, h, h, false, size, null);
            int bad = 0;
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) {
                    final int bx = x / 4, by = y / 4;
                    final int want = ArtCodec.idToArgb(raw(blockValue(bx, by), ArtCodec.expand5(by & 31), ArtCodec.expand5(bx & 31), 255));
                    if (px[y * w + x] != want) bad++;
                }
            }
            check(bad == 0, "BC3-ID detile 64x32: " + bad + " pixels off");
        }
        // Only the rows asked for: 32 of 128 rows read one row of tiles and no more.
        {
            final int w = 64, h = 128, bw = 16, bh = 32;
            final byte[][] blocks = new byte[bw * bh][];
            for (int by = 0; by < bh; by++) for (int bx = 0; bx < bw; bx++) blocks[by * bw + bx] = alphaBlock(blockValue(bx, by), 0, new int[16]);
            final byte[] tiled = tile(blocks, bw, bh, 8);
            final int[] read = {0};
            final InputStream counting = new FilterInputStream(new ByteArrayInputStream(tiled)) {
                @Override
                public int read(byte[] b, int off, int len) throws IOException {
                    final int n = super.read(b, off, len);
                    if (n > 0) read[0] += n;
                    return n;
                }
            };
            final int[] size = new int[2];
            decodeAll(tiled, ArtCodec.FMT_BC4, w, h, 32, false, size, counting);
            check(size[1] == 32 && read[0] == 2 * 64 * 8, "rows limit: " + size[1] + " rows, " + read[0] + " bytes read");
            final int[] half = decodeAll(tiled, ArtCodec.FMT_BC4, w, h, 50, true, size, null);
            check(size[1] == 25 && half.length == 32 * 25, "halved rows limit: " + size[1]);
        }
        // Stop between strips.
        {
            final byte[] tiled = new byte[ArtCodec.tiledBytes(ArtCodec.FMT_BC4, 64, 64)];
            boolean stopped = false;
            try {
                ArtCodec.decode(new ByteArrayInputStream(tiled), ArtCodec.header(texHeader(ArtCodec.FMT_BC4, 64, 64)), 64, false,
                        (y, a, wd, c) -> { }, () -> true);
            } catch (ArtCodec.Stopped e) {
                stopped = true;
            }
            check(stopped, "stop");
            boolean shortData = false;
            try {
                ArtCodec.decode(new ByteArrayInputStream(new byte[100]), ArtCodec.header(texHeader(ArtCodec.FMT_BC4, 64, 64)), 64, false,
                        (y, a, wd, c) -> { }, null);
            } catch (ArtCodec.BadData e) {
                shortData = true;
            }
            check(shortData, "short data is BadData");
        }
    }

    // --- ARC and TEX checks -----------------------------------------------------------------------------

    /** An ARC v7 with the given entries (name, type, raw bytes), each zlib-compressed. */
    private static byte[] arc(List<Object[]> entries) throws IOException {
        final List<byte[]> data = new ArrayList<>();
        for (Object[] e : entries) data.add(zlib((byte[]) e[2]));
        final ByteArrayOutputStream out = new ByteArrayOutputStream();
        final byte[] head = new byte[8 + 80 * entries.size()];
        head[0] = 'A';
        head[1] = 'R';
        head[2] = 'C';
        head[4] = 7;
        head[6] = (byte) entries.size();
        int offset = head.length;
        for (int k = 0; k < entries.size(); k++) {
            final Object[] e = entries.get(k);
            final byte[] name = ((String) e[0]).getBytes(StandardCharsets.ISO_8859_1);
            System.arraycopy(name, 0, head, 8 + 80 * k, name.length);
            le32(head, 8 + 80 * k + 64, (Integer) e[1]);
            le32(head, 8 + 80 * k + 68, data.get(k).length);
            le32(head, 8 + 80 * k + 72, ((byte[]) e[2]).length | 2 << 29);
            le32(head, 8 + 80 * k + 76, offset);
            offset += data.get(k).length;
        }
        out.write(head);
        for (byte[] d : data) out.write(d);
        return out.toByteArray();
    }

    private static byte[] zlib(byte[] raw) {
        final Deflater d = new Deflater(6);
        d.setInput(raw);
        d.finish();
        final ByteArrayOutputStream out = new ByteArrayOutputStream();
        final byte[] buf = new byte[1 << 16];
        while (!d.finished()) out.write(buf, 0, d.deflate(buf));
        d.end();
        return out.toByteArray();
    }

    private static void arcAndTex() throws IOException {
        final ArtCodec.Expect face = ArtCodec.face("038");
        // A synthetic face texture: 512x512 BC3-ID, a top half of flat orange (opaque), the bottom half transparent.
        final int bw = 128, bh = 128;
        final byte[][] blocks = new byte[bw * bh][];
        final double yy = 0.299 * 230 + 0.587 * 140 + 0.114 * 40;
        final int cb = clamp((int) Math.round(128 + (40 - yy) / 1.772)), cr = clamp((int) Math.round(128 + (230 - yy) / 1.402));
        final int opaque = (cr >> 3) << 11 | 63 << 5 | (cb >> 3), clear = (cr >> 3) << 11 | (cb >> 3);
        for (int by = 0; by < bh; by++) {
            for (int bx = 0; bx < bw; bx++) {
                final int c = by < bh / 2 ? opaque : clear;
                blocks[by * bw + bx] = bc3((int) yy, (int) yy, new int[16], c, c, new int[16]);
            }
        }
        final byte[] tiled = tile(blocks, bw, bh, 16);
        final ByteArrayOutputStream tex = new ByteArrayOutputStream();
        tex.write(texHeader(ArtCodec.FMT_BC3_ID, 512, 512));
        tex.write(tiled);
        final byte[] raw = tex.toByteArray();
        check(raw.length == face.raw, "face raw size " + raw.length + " vs " + face.raw);
        final List<Object[]> entries = new ArrayList<>();
        entries.add(new Object[] {"ui\\tex\\jpn\\list_face\\other_ps4", 0x12345678, new byte[64]});
        entries.add(new Object[] {face.name, ArtCodec.ARC_TEXTURE, raw});
        entries.add(new Object[] {ArtCodec.face("039").name, 0x12345678, raw});
        entries.add(new Object[] {ArtCodec.face("041").name, ArtCodec.ARC_TEXTURE, new byte[1000]});
        final byte[] file = arc(entries);
        final ArtCodec.Arc a = ArtCodec.readArc((pos, b, off, len) -> System.arraycopy(file, (int) pos, b, off, len), file.length);
        check(a.count == 4 && a.version == 7, "ARC table");
        check(ArtCodec.check(a, face) == null, "face entry: " + ArtCodec.check(a, face));
        check("missing".equals(ArtCodec.check(a, ArtCodec.face("000"))), "missing entry");
        check(String.valueOf(ArtCodec.check(a, ArtCodec.face("039"))).startsWith("type"), "wrong type");
        check(String.valueOf(ArtCodec.check(a, ArtCodec.face("041"))).startsWith("raw size"), "wrong raw size");
        // The logo's stored size is pinned: a same-sized entry with another stored size is "changed".
        final ArtCodec.Expect logo = ArtCodec.LOGO_SUB;
        final List<Object[]> l = new ArrayList<>();
        l.add(new Object[] {logo.name, ArtCodec.ARC_TEXTURE, new byte[logo.raw]});
        final byte[] lf = arc(l);
        final ArtCodec.Arc la = ArtCodec.readArc((pos, b, off, len) -> System.arraycopy(lf, (int) pos, b, off, len), lf.length);
        check(String.valueOf(ArtCodec.check(la, logo)).contains("changed"), "logo stored size pinned: " + ArtCodec.check(la, logo));
        // An entry pointing outside the file.
        final byte[] bent = file.clone();
        le32(bent, 8 + 80 + 76, file.length - 10);
        final ArtCodec.Arc ba = ArtCodec.readArc((pos, b, off, len) -> System.arraycopy(bent, (int) pos, b, off, len), bent.length);
        check(String.valueOf(ArtCodec.check(ba, face)).startsWith("entry out of place"), "entry out of the file");
        // Not an ARC / another version.
        boolean bad = false;
        try {
            ArtCodec.readArc((pos, b, off, len) -> System.arraycopy(new byte[16], 0, b, off, len), 16);
        } catch (ArtCodec.BadData e) {
            bad = true;
        }
        check(bad, "not an ARC");
        final byte[] v8 = file.clone();
        v8[4] = 8;
        bad = false;
        try {
            ArtCodec.readArc((pos, b, off, len) -> System.arraycopy(v8, (int) pos, b, off, len), v8.length);
        } catch (ArtCodec.BadData e) {
            bad = true;
        }
        check(bad, "ARC version 8");

        // As ArtExtractor.texture does it: stored bytes, inflate, header, check, decode the top half halved.
        final ArtCodec.ArcEntry e = a.get(face.name);
        final byte[] stored = new byte[e.stored];
        System.arraycopy(file, (int) e.offset, stored, 0, stored.length);
        final Inflater inf = new Inflater();
        try (InputStream in = new InflaterInputStream(new ByteArrayInputStream(stored), inf, 1 << 16)) {
            final byte[] head = new byte[ArtCodec.TEX_HEADER];
            ArtCodec.readFully(in, head, head.length);
            final ArtCodec.TexHeader h = ArtCodec.header(head);
            check(ArtCodec.check(h, face) == null, "face header: " + ArtCodec.check(h, face));
            check(ArtCodec.check(h, ArtCodec.body("038")) != null, "a face is not a body");
            final int[] count = {0, 0};
            ArtCodec.decode(in, h, 256, true, (y, argb, width, n) -> {
                for (int i = 0; i < width * n; i++) {
                    count[0]++;
                    final int p = argb[i];
                    if (p >>> 24 == 255 && Math.abs(((p >> 16) & 255) - 230) <= 12 && Math.abs(((p >> 8) & 255) - 140) <= 12
                            && Math.abs((p & 255) - 40) <= 12) count[1]++;
                }
            }, null);
            check(count[0] == 256 * 128 && count[1] == count[0], "face top half: " + count[1] + " of " + count[0] + " orange");
        } finally {
            inf.end();
        }
        // Header checks.
        check(ArtCodec.check(ArtCodec.header(texHeader(ArtCodec.FMT_BC4, 512, 512)), face) != null, "format checked");
        check(ArtCodec.check(ArtCodec.header(texHeader(ArtCodec.FMT_BC3_ID, 512, 256)), face) != null, "height checked");
        final byte[] mips = texHeader(ArtCodec.FMT_BC3_ID, 512, 512);
        mips[8] = (byte) ((mips[8] & 0xC0) | 10);
        check(ArtCodec.check(ArtCodec.header(mips), face) != null, "mip count checked");
    }

    // --- scrim ------------------------------------------------------------------------------------------

    private static void scrim() {
        final int page = 0xFF0C0A0B, text = 0xFFF2F3F5;
        final int[] white = new int[40 * 20];
        java.util.Arrays.fill(white, 0xFFFFFFFF);
        final float a = ArtCodec.scrimFor(white, 40, 20, 0, 0, 1, 1, page, page, text, 4.5, 0.3f);
        // Independently: the least alpha in hundredths over white.
        int want = 100;
        for (int k = 0; k <= 100; k++) {
            if (ArtCodec.contrast(text, ArtCodec.blend(page, 0xFFFFFFFF, k / 100.0)) >= 4.5) {
                want = k;
                break;
            }
        }
        check(Math.abs(a - want / 100f) < 0.005f && a > 0.5f, "scrim over white " + a + ", want " + want / 100f);
        final int[] black = new int[40 * 20];
        java.util.Arrays.fill(black, 0xFF000000);
        check(ArtCodec.scrimFor(black, 40, 20, 0, 0, 1, 1, page, page, text, 4.5, 0.3f) == 0.3f, "black needs only the floor");
        // Only the area counts: white on the right half, text on the left.
        final int[] split = new int[40 * 20];
        for (int y = 0; y < 20; y++) for (int x = 0; x < 40; x++) split[y * 40 + x] = x < 20 ? 0xFF101010 : 0xFFFFFFFF;
        check(ArtCodec.scrimFor(split, 40, 20, 0, 0, 0.5f, 1, page, page, text, 4.5, 0.2f) == 0.2f, "area");
        // Transparent pixels count as the page.
        final int[] clear = new int[40 * 20];
        java.util.Arrays.fill(clear, 0x00FFFFFF);
        check(ArtCodec.scrimFor(clear, 40, 20, 0, 0, 1, 1, page, page, text, 4.5, 0f) == 0f, "transparent is the page");
        check(Math.abs(ArtCodec.contrast(0xFFFFFFFF, 0xFF000000) - 21.0) < 1e-6, "contrast 21:1");
    }

    private static void constants() {
        check(ArtCodec.LOGO_MAIN.raw == 2097176 && ArtCodec.LOGO_SUB.raw == 1048600 && ArtCodec.WHEEL.raw == 524312, "logo/wheel raw sizes");
        check(ArtCodec.face("000").raw == 262168 && ArtCodec.body("041").raw == 4194328, "face/body raw sizes");
        check(ArtCodec.body("038").name.endsWith("charasele_02_38_ID_HQ_ps4") && ArtCodec.face("007").name.endsWith("list_face_007_ID_HQ_ps4"),
                "names");
        check(ArtCodec.WARLORDS.length == 40 && !ArtCodec.isWarlord("026") && !ArtCodec.isWarlord("040") && ArtCodec.isWarlord("041"),
                "40 warlords without 026 and 040");
        final int[] crop = ArtCodec.LOGO_MAIN_CROP;
        check(crop[3] <= ArtCodec.LOGO_MAIN_ROWS && ArtCodec.LOGO_KOU_CROP[3] <= ArtCodec.LOGO_SUB_ROWS
                && ArtCodec.LOGO_SUMERAGI_CROP[3] <= ArtCodec.LOGO_SUB_ROWS, "logo rows cover the crops");
        for (int k = 0; k < 64; k++) check(morton(ArtCodec.MORTON_X[k], ArtCodec.MORTON_Y[k]) == k, "Morton table " + k);
    }

    // --- optional: the player's own data (never written anywhere) ---------------------------------------

    private static void dump(File where, String updatePkg) throws IOException {
        final ArtSource src;
        boolean official;
        if (where.isDirectory()) {
            src = ArtSource.folder(where);
            official = updatePkg == null;
        } else {
            final PkgFileSystem b = PkgFileSystem.open(where, 16);
            PkgFileSystem u = null;
            if (updatePkg != null && !updatePkg.isEmpty()) u = PkgFileSystem.open(new File(updatePkg), 4);
            final PkgFs game = u != null ? new OverlayFs(b, u, false) : b;
            src = ArtSource.packages(game, b, where.getName(), u, b);
            official = u == null || new File(updatePkg).getName().matches(".*Update-v1\\.02-\\(.*");
        }
        System.out.println("dump test: " + src.describe() + (updatePkg != null ? " + " + updatePkg : ""));
        // Our dedup Lite data keeps the big archives in b4s-dedup packs (no Java reader, by decision): they fall back.
        if (src.size("b4s-dedup/index.b4sd") >= 0) {
            System.out.println("  b4s-dedup: a dedup Lite copy, its archive art is expected to fall back");
            official = false;
        }
        // B4S_TEST_REPORT=1: another region, version or a fan update: fallbacks are reported, not failures.
        if ("1".equals(System.getenv("B4S_TEST_REPORT"))) official = false;
        if (!official) System.out.println("  (report only: fallbacks are not failures)");
        try {
            // sce_sys pictures: PNG, their size.
            for (String p : new String[] {ArtSource.PIC1, ArtSource.PIC0, ArtSource.ICON0}) {
                final long n = src.size(p);
                if (n < 33) {
                    System.out.println("  " + p + ": missing");
                    check(!official, p + " missing");
                    continue;
                }
                final byte[] h = new byte[33];
                src.read(p, 0, h, 0, 33);
                final int w = be32(h, 16), ht = be32(h, 20);
                final boolean png = h[1] == 'P' && h[2] == 'N' && h[3] == 'G';
                final boolean shape = p.endsWith("icon0.png") ? w == ht && w >= 256 : w * 9 == ht * 16 && w >= 960;
                System.out.println("  " + p + ": " + n + " bytes, PNG " + w + "x" + ht);
                check(png && shape, p + " shape");
            }
            for (String p : new String[] {ArtSource.MOVIE_SETTINGS, ArtSource.MOVIE_DRIVER}) {
                final long n = src.size(p);
                if (n < 12) {
                    System.out.println("  " + p + ": missing");
                    continue;
                }
                final byte[] h = new byte[12];
                src.read(p, 0, h, 0, 12);
                System.out.println("  " + p + ": " + n + " bytes, " + new String(h, 4, 4, StandardCharsets.ISO_8859_1));
                check(new String(h, 4, 4, StandardCharsets.ISO_8859_1).equals("ftyp"), p + " is MP4");
            }
            final List<ArtCodec.Expect> all = new ArrayList<>();
            all.add(ArtCodec.LOGO_MAIN);
            all.add(ArtCodec.LOGO_SUB);
            all.add(ArtCodec.WHEEL);
            for (String id : ArtCodec.WARLORDS) all.add(ArtCodec.face(id));
            for (String id : ArtCodec.WARLORDS) all.add(ArtCodec.body(id));
            final java.util.Map<String, ArtCodec.Arc> arcs = new java.util.HashMap<>();
            int ok = 0, fallback = 0;
            final long[] ms = new long[3];
            final int[] count = new int[3];
            for (ArtCodec.Expect x : all) {
                ArtCodec.Arc a = arcs.get(x.arc);
                if (a == null && !arcs.containsKey(x.arc)) {
                    final long size = src.size(x.arc);
                    try {
                        a = size < 0 ? null : ArtCodec.readArc(src.reader(x.arc), size);
                    } catch (ArtCodec.BadData e) {
                        System.out.println("  " + x.arc + ": " + e.getMessage());
                    }
                    arcs.put(x.arc, a);
                    System.out.println("  " + x.arc + ": " + (a == null ? "missing or unreadable, its slots fall back" : a.count + " entries"));
                }
                if (a == null) {
                    fallback++;
                    check(!official, x.shortName() + ": archive missing");
                    continue;
                }
                final String why = ArtCodec.check(a, x);
                if (why != null) {
                    System.out.println("  " + x.shortName() + ": " + why + " -> fallback");
                    fallback++;
                    check(!official, x.shortName() + ": " + why);
                    continue;
                }
                final ArtCodec.ArcEntry e = a.get(x.name);
                final long t0 = System.nanoTime();
                final byte[] stored = new byte[e.stored];
                src.read(x.arc, e.offset, stored, 0, stored.length);
                if (x.crc != 0) {
                    final CRC32 crc = new CRC32();
                    crc.update(stored, 0, stored.length);
                    if ((int) crc.getValue() != x.crc) {
                        System.out.println("  " + x.shortName() + ": changed (CRC-32) -> fallback");
                        fallback++;
                        check(!official, x.shortName() + " CRC");
                        continue;
                    }
                }
                final boolean isLogo = x == ArtCodec.LOGO_MAIN || x == ArtCodec.LOGO_SUB;
                final int rows = x == ArtCodec.LOGO_MAIN ? ArtCodec.LOGO_MAIN_ROWS : x == ArtCodec.LOGO_SUB ? ArtCodec.LOGO_SUB_ROWS
                        : x.arc.equals(ArtCodec.CONFIG_ARC) ? 256 : x.height;
                final long[] st = new long[5]; // pixels, opaque, blue, gold, red
                final int[] box = {Integer.MAX_VALUE, Integer.MAX_VALUE, -1, -1};
                final Inflater inf = new Inflater();
                try (InputStream in = new InflaterInputStream(new ByteArrayInputStream(stored), inf, 1 << 16)) {
                    final byte[] head = new byte[ArtCodec.TEX_HEADER];
                    ArtCodec.readFully(in, head, head.length);
                    final ArtCodec.TexHeader h = ArtCodec.header(head);
                    final String hw = ArtCodec.check(h, x);
                    if (hw != null) {
                        System.out.println("  " + x.shortName() + ": " + hw + " -> fallback");
                        fallback++;
                        check(!official, x.shortName() + " header");
                        continue;
                    }
                    ArtCodec.decode(in, h, rows, true, (y, argb, width, n) -> {
                        for (int r = 0; r < n; r++) {
                            for (int i = 0; i < width; i++) {
                                final int p = argb[r * width + i];
                                st[0]++;
                                if (p >>> 24 < 128) continue;
                                st[1]++;
                                box[0] = Math.min(box[0], i);
                                box[1] = Math.min(box[1], y + r);
                                box[2] = Math.max(box[2], i);
                                box[3] = Math.max(box[3], y + r);
                                final int R = (p >> 16) & 255, G = (p >> 8) & 255, B = p & 255;
                                if (B > R + 40 && B > G) st[2]++;
                                if (R > B + 60 && G > B + 30 && R > 120) st[3]++;
                                if (R > G + 80 && R > B + 80) st[4]++;
                            }
                        }
                    }, null);
                } finally {
                    inf.end();
                }
                final long took = System.nanoTime() - t0;
                final int kind = isLogo || x == ArtCodec.WHEEL ? 0 : x.arc.equals(ArtCodec.CONFIG_ARC) ? 1 : 2;
                ms[kind] += took;
                count[kind]++;
                ok++;
                final double opaque = st[1] / (double) Math.max(1, st[0]);
                if (isLogo || x == ArtCodec.WHEEL) {
                    System.out.println(String.format(Locale.ROOT, "  %s: ok, %.1f ms, opaque %.1f %%, blue %.1f %%, gold %.1f %%, red %.1f %% of it",
                            x.shortName(), took / 1e6, 100 * opaque, 100.0 * st[2] / Math.max(1, st[1]), 100.0 * st[3] / Math.max(1, st[1]),
                            100.0 * st[4] / Math.max(1, st[1])));
                }
                if (official) {
                    if (x == ArtCodec.LOGO_MAIN) {
                        // The decoded logo has its colours: blue BASARA, gold laurel, red 4 (the YCbCr channel order).
                        check(st[1] > 50000 && st[2] > st[1] / 100 && st[3] > st[1] / 100 && st[4] > st[1] / 200, "logo colours");
                    } else if (x == ArtCodec.LOGO_SUB) {
                        check(st[1] > 10000 && st[3] > st[1] / 10, "SUMERAGI/皇 gold");
                    } else if (x.arc.equals(ArtCodec.CONFIG_ARC)) {
                        check(opaque > 0.2, x.shortName() + " opaque " + opaque);
                    } else if (x.arc.equals(ArtCodec.CHARSEL_ARC)) {
                        check(box[2] - box[0] > 64 && box[3] - box[1] > 64, x.shortName() + " figure box");
                    }
                }
            }
            final String[] kinds = {"title", "faces", "bodies"};
            for (int k = 0; k < 3; k++) {
                if (count[k] > 0) {
                    System.out.println(String.format(Locale.ROOT, "  %s: %d decoded, %.1f ms each (read + inflate + detile + BC + YCbCr, halved; PC JVM)",
                            kinds[k], count[k], ms[k] / 1e6 / count[k]));
                }
            }
            System.out.println("  " + ok + " textures ok, " + fallback + " fall back");
            if (official) check(ok == all.size(), "every texture of the official data");
        } finally {
            src.close();
        }
    }

    private static int be32(byte[] b, int o) {
        return (b[o] & 255) << 24 | (b[o + 1] & 255) << 16 | (b[o + 2] & 255) << 8 | (b[o + 3] & 255);
    }
}
