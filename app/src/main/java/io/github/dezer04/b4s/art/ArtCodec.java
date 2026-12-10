package io.github.dezer04.b4s.art;

import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Map;
import java.util.function.BooleanSupplier;

/**
 * B4S, 2026-12-10 (agent LAUNCHER2-ART; docs/research/launcher-ux-2026-12-10.md §10.3): the game's UI textures as pixels,
 * without Android (tools/app/check_art.py runs it on the PC with synthetic blocks, and against a local dump when one is
 * given). Nothing of the game is in here: the textures are read at run time from the player's own files (ArtExtractor),
 * and this class only knows their layout and the v1.02 names, sizes and checksums it accepts.
 * <ul>
 * <li>ARC v7: "ARC\0", u16 version 7, u16 entry count, then 80-byte entries {name[64], u32 type hash, u32 stored size,
 *     u32 raw size (low 29 bits) + flags, u32 offset}; each entry one zlib stream. Textures have type hash 0x241F5DEB.</li>
 * <li>TEX v0x9D: "TEX\0", then three u32: (a) version 12 bits, flags 12, shift 4, dimension 4; (b) mip count 6 bits,
 *     width 13, height 13; (c) texture count 8 bits, format 8, depth 13. One mip: the pixels start at 0x18.</li>
 * <li>Format 0x2A "BC3-ID" (every _ID_HQ UI texture): BC3 blocks holding luma in A, Cr in R, Cb in B (BT.601, centred
 *     on 128) and the alpha in G. The colour block is always decoded with 4 colours (the D3D/GNM rule; the BC1 rule of
 *     3 colours + black when c0 <= c1 turns into green specks after the YCbCr step).</li>
 * <li>Format 0x19: BC4, one channel (masks).</li>
 * <li>PS4 1D-thin micro-tiling: blocks in tiles of 8x8 blocks in Morton (Z) order, the tiles row-major (padded to whole
 *     tiles); no macro-tiling.</li>
 * </ul>
 * The decoder streams one row of tiles at a time (64 KiB for a 2048-wide BC3 texture) and can halve while decoding (2x2
 * average per block, alpha-weighted), so a 2048² texture costs 4 MB of pixels, not 16; it stops after the rows asked for.
 */
public final class ArtCodec {
    private ArtCodec() {
    }

    // --- ARC ------------------------------------------------------------------------------------------

    public static final int ARC_TEXTURE = 0x241F5DEB;
    public static final int ARC_VERSION = 7;
    /** More entries than any UI archive of the game has (title.arc: 561); a larger count is not an ARC we read. */
    static final int ARC_MAX_ENTRIES = 16384;

    /** Positional reads of one file (fully: fewer bytes are an error). */
    public interface Reader {
        void read(long pos, byte[] b, int off, int len) throws IOException;
    }

    /** One entry of an archive's table. */
    public static final class ArcEntry {
        public final String name;
        public final int type, stored, raw, flags;
        public final long offset;

        ArcEntry(String name, int type, int stored, int raw, int flags, long offset) {
            this.name = name;
            this.type = type;
            this.stored = stored;
            this.raw = raw;
            this.flags = flags;
            this.offset = offset;
        }
    }

    /** An archive's table (only the table is read: 8 + 80 x count bytes). */
    public static final class Arc {
        public final int version, count;
        public final long size;
        final Map<String, ArcEntry> entries;

        Arc(int version, int count, long size, Map<String, ArcEntry> entries) {
            this.version = version;
            this.count = count;
            this.size = size;
            this.entries = entries;
        }

        public ArcEntry get(String name) {
            return entries.get(name);
        }

        /** Where the entries' data may start. */
        public long tableEnd() {
            return 8L + 80L * count;
        }
    }

    public static Arc readArc(Reader r, long size) throws IOException {
        if (size < 8) throw new BadData("not an ARC file (" + size + " bytes)");
        final byte[] h = new byte[8];
        r.read(0, h, 0, 8);
        if (h[0] != 'A' || h[1] != 'R' || h[2] != 'C' || h[3] != 0) throw new BadData("not an ARC file");
        final int version = u16(h, 4), count = u16(h, 6);
        if (version != ARC_VERSION) throw new BadData("ARC version " + version);
        if (count == 0 || count > ARC_MAX_ENTRIES || 8L + 80L * count > size) throw new BadData("ARC table of " + count);
        final byte[] t = new byte[80 * count];
        r.read(8, t, 0, t.length);
        final Map<String, ArcEntry> map = new HashMap<>(count * 2);
        for (int k = 0; k < count; k++) {
            final int o = 80 * k;
            int n = 0;
            while (n < 64 && t[o + n] != 0) n++;
            final String name = new String(t, o, n, StandardCharsets.ISO_8859_1);
            final int raw = s32(t, o + 72);
            final ArcEntry e = new ArcEntry(name, s32(t, o + 64), s32(t, o + 68), raw & 0x1FFFFFFF, raw >>> 29, s32(t, o + 76) & 0xFFFFFFFFL);
            map.putIfAbsent(name, e); // the first of a name, as the game's own lookup
        }
        return new Arc(version, count, size, map);
    }

    // --- the textures the launcher uses, as v1.02 has them ---------------------------------------------

    public static final int FMT_BC3_ID = 0x2A, FMT_BC4 = 0x19;
    public static final int TEX_HEADER = 0x18;
    public static final int TEX_VERSION = 0x9D;

    public static final String TITLE_ARC = "nativePS4/rom/ui/title.arc";
    public static final String CONFIG_ARC = "nativePS4/rom/ui/config.arc";
    public static final String CHARSEL_ARC = "nativePS4/rom/ui/charSelTex.arc";

    /**
     * What an entry must be: its archive and name, format, size and raw size; for the logo (the only texture used that
     * carries text, and composed with fixed rectangles) also the stored size and the CRC-32 of the stored bytes, so a fan
     * patch's replaced title (another language, another layout) falls back instead of being cut wrong.
     */
    public static final class Expect {
        public final String arc, name;
        public final int format, width, height, raw;
        /** 0: any. */
        public final int stored, crc;

        Expect(String arc, String name, int format, int width, int height, int stored, int crc) {
            this.arc = arc;
            this.name = name;
            this.format = format;
            this.width = width;
            this.height = height;
            this.raw = TEX_HEADER + tiledBytes(format, width, height);
            this.stored = stored;
            this.crc = crc;
        }

        /** The name's last part, for the log. */
        public String shortName() {
            return name.substring(name.lastIndexOf('\\') + 1);
        }
    }

    /** "戦国BASARA4" (title_000: the logo 1980x784 over a touchpad/© line that is left out). */
    public static final Expect LOGO_MAIN = new Expect(TITLE_ARC, "ui\\tex\\jpn\\title\\title_000_ID_HQ_ps4", FMT_BC3_ID, 2048, 1024,
            602133, 0x42856F82);
    /** "SUMERAGI" and 皇 (title_005). */
    public static final Expect LOGO_SUB = new Expect(TITLE_ARC, "ui\\tex\\jpn\\title\\title_005_ID_HQ_ps4", FMT_BC3_ID, 1024, 1024,
            141166, 0x396F9D50);
    /** The title screen's wheel (BC4 mask; ArtExtractor.ORNAMENT). */
    public static final Expect WHEEL = new Expect(TITLE_ARC, "ui\\tex\\jpn\\title\\title_007_MM_NOMIP_ps4", FMT_BC4, 1024, 1024, 0, 0);

    /** The 40 warlords' numbers (026 and 040 are absent in every per-character set). */
    public static final String[] WARLORDS;

    static {
        final String[] w = new String[40];
        int n = 0;
        for (int i = 0; i <= 41; i++) if (i != 26 && i != 40) w[n++] = String.format(java.util.Locale.ROOT, "%03d", i);
        WARLORDS = w;
    }

    public static boolean isWarlord(String id) {
        return id != null && Arrays.asList(WARLORDS).contains(id);
    }

    /** A warlord's face (512², the top half in colour, the bottom half grey). */
    public static Expect face(String id) {
        if (!isWarlord(id)) throw new IllegalArgumentException("warlord " + id);
        return new Expect(CONFIG_ARC, "ui\\tex\\jpn\\list_face\\list_face_" + id + "_ID_HQ_ps4", FMT_BC3_ID, 512, 512, 0, 0);
    }

    /** A warlord's full-body character-select art (2048²). */
    public static Expect body(String id) {
        if (!isWarlord(id)) throw new IllegalArgumentException("warlord " + id);
        return new Expect(CHARSEL_ARC, "ui\\tex\\jpn\\charasele_02\\charasele_02_" + id.substring(1) + "_ID_HQ_ps4", FMT_BC3_ID, 2048,
                2048, 0, 0);
    }

    /** Null when the archive's entry is what `x` expects, else why not (for the log; the slot falls back). */
    public static String check(Arc arc, Expect x) {
        final ArcEntry e = arc.get(x.name);
        if (e == null) return "missing";
        if (e.type != ARC_TEXTURE) return String.format(java.util.Locale.ROOT, "type %08x", e.type);
        if (e.raw != x.raw) return "raw size " + e.raw + ", expected " + x.raw;
        if (e.stored <= 0 || e.stored > x.raw + 4096 || e.offset < arc.tableEnd() || e.offset + e.stored > arc.size) {
            return "entry out of place (" + e.stored + " bytes at " + e.offset + ")";
        }
        if (x.stored != 0 && e.stored != x.stored) return "stored size " + e.stored + ", expected " + x.stored + " (changed)";
        return null;
    }

    // --- TEX ------------------------------------------------------------------------------------------

    public static final class TexHeader {
        public final int version, flags, shift, dim, mips, width, height, count, format, depth;

        TexHeader(int a, int b, int c) {
            version = a & 0xFFF;
            flags = (a >>> 12) & 0xFFF;
            shift = (a >>> 24) & 0xF;
            dim = a >>> 28;
            mips = b & 0x3F;
            width = (b >>> 6) & 0x1FFF;
            height = (b >>> 19) & 0x1FFF;
            count = c & 0xFF;
            format = (c >>> 8) & 0xFF;
            depth = (c >>> 16) & 0x1FFF;
        }

        @Override
        public String toString() {
            return String.format(java.util.Locale.ROOT, "TEX v%x fmt %02x %dx%d mips %d count %d depth %d dim %d", version, format,
                    width, height, mips, count, depth, dim);
        }
    }

    /** The header at the start of a raw texture (at least 16 bytes). */
    public static TexHeader header(byte[] b) throws IOException {
        if (b.length < 16 || b[0] != 'T' || b[1] != 'E' || b[2] != 'X' || b[3] != 0) throw new BadData("not a TEX file");
        return new TexHeader(s32(b, 4), s32(b, 8), s32(b, 12));
    }

    /** Null when the header is what `x` expects: one 2D 0x9D texture, one mip, the format and size. */
    public static String check(TexHeader h, Expect x) {
        if (h.version != TEX_VERSION || h.dim != 2 || h.mips != 1 || h.count != 1 || h.depth != 1) return "unexpected " + h;
        if (h.format != x.format || h.width != x.width || h.height != x.height) return "unexpected " + h;
        return null;
    }

    /** Bytes of one tiled mip: whole 8x8-block tiles. */
    public static int tiledBytes(int format, int width, int height) {
        final int bw = (width + 3) / 4, bh = (height + 3) / 4;
        return ((bw + 7) / 8) * 8 * ((bh + 7) / 8) * 8 * blockBytes(format);
    }

    static int blockBytes(int format) {
        if (format == FMT_BC4) return 8;
        if (format == FMT_BC3_ID) return 16;
        throw new IllegalArgumentException("format " + format);
    }

    // --- decoding -------------------------------------------------------------------------------------

    /** Rows of ARGB pixels (not premultiplied): `count` rows of `width` from `argb`, the first at output row `y`. */
    public interface RowSink {
        void rows(int y, int[] argb, int width, int count) throws IOException;
    }

    /** The data is not what the reader expects (not an ARC, a TEX or the texture's length): the slot falls back. */
    public static final class BadData extends IOException {
        private static final long serialVersionUID = 1L;

        public BadData(String message) {
            super(message);
        }
    }

    /** The decoding was asked to stop (ArtExtractor.stop, a cancel). */
    public static final class Stopped extends IOException {
        private static final long serialVersionUID = 1L;

        public Stopped() {
            super("stopped");
        }
    }

    /** Morton order inside a tile: the k-th block's x and y. */
    static final int[] MORTON_X = new int[64], MORTON_Y = new int[64];

    static {
        for (int k = 0; k < 64; k++) {
            MORTON_X[k] = (k & 1) | ((k >> 1) & 2) | ((k >> 2) & 4);
            MORTON_Y[k] = ((k >> 1) & 1) | ((k >> 2) & 2) | ((k >> 3) & 4);
        }
    }

    /**
     * Decodes the first `rows` pixel rows of a tiled BC3-ID or BC4 texture from `in` (positioned after the header), halved
     * when `half` (output rows then (rows + 1) / 2, width / 2). BC3-ID gives colour through YCbCr; BC4 gives white with the
     * mask as alpha. The sink gets strips of up to 32 rows (16 halved); `stop` is asked between strips.
     */
    public static void decode(InputStream in, TexHeader h, int rows, boolean half, RowSink sink, BooleanSupplier stop) throws IOException {
        final boolean bc4 = h.format == FMT_BC4;
        if (!bc4 && h.format != FMT_BC3_ID) throw new BadData("format " + h.format);
        final int bsize = blockBytes(h.format);
        final int bw = (h.width + 3) / 4, bh = (h.height + 3) / 4;
        final int tw = (bw + 7) / 8, th = (bh + 7) / 8;
        final byte[] tile = new byte[tw * 64 * bsize];
        final int side = half ? 2 : 4; // output pixels per block side
        final int outW = bw * side;
        final int stripRows = 8 * side;
        final int[] strip = new int[outW * stripRows];
        final int[] px = new int[16];
        final int[] pal = new int[12];
        final int want = Math.max(0, Math.min(rows, h.height));
        final int outRows = half ? (want + 1) / 2 : want;
        for (int ty = 0; ty < th && ty * stripRows < outRows; ty++) {
            if (stop != null && stop.getAsBoolean()) throw new Stopped();
            readFully(in, tile, tile.length);
            Arrays.fill(strip, 0);
            int p = 0;
            for (int tx = 0; tx < tw; tx++) {
                for (int k = 0; k < 64; k++, p += bsize) {
                    final int bx = tx * 8 + MORTON_X[k], by = ty * 8 + MORTON_Y[k];
                    if (bx >= bw || by >= bh) continue;
                    if (bc4) {
                        bc4Block(tile, p, px, pal);
                    } else {
                        bc3Block(tile, p, px, pal);
                        for (int i = 0; i < 16; i++) px[i] = idToArgb(px[i]);
                    }
                    final int row0 = MORTON_Y[k] * side;
                    if (half) {
                        for (int sy = 0; sy < 2; sy++) {
                            final int o = (row0 + sy) * outW + bx * 2;
                            final int i = sy * 8;
                            strip[o] = average4(px[i], px[i + 1], px[i + 4], px[i + 5]);
                            strip[o + 1] = average4(px[i + 2], px[i + 3], px[i + 6], px[i + 7]);
                        }
                    } else {
                        for (int r = 0; r < 4; r++) System.arraycopy(px, r * 4, strip, (row0 + r) * outW + bx * 4, 4);
                    }
                }
            }
            final int y = ty * stripRows;
            sink.rows(y, strip, outW, Math.min(stripRows, outRows - y));
        }
    }

    /**
     * One BC3 block's 16 pixels as raw channels: the alpha block's value in bits 24-31, the colour block's R, G, B below.
     * The colour block always takes 4 colours, whichever endpoint is larger. `pal` is scratch (12 ints).
     */
    static void bc3Block(byte[] s, int o, int[] out, int[] pal) {
        alphaPalette(s[o] & 255, s[o + 1] & 255, pal);
        final long ab = bits48(s, o + 2);
        final int c0 = (s[o + 8] & 255) | (s[o + 9] & 255) << 8, c1 = (s[o + 10] & 255) | (s[o + 11] & 255) << 8;
        final int r0 = expand5(c0 >>> 11), g0 = expand6((c0 >>> 5) & 63), b0 = expand5(c0 & 31);
        final int r1 = expand5(c1 >>> 11), g1 = expand6((c1 >>> 5) & 63), b1 = expand5(c1 & 31);
        pal[8] = r0 << 16 | g0 << 8 | b0;
        pal[9] = r1 << 16 | g1 << 8 | b1;
        pal[10] = ((2 * r0 + r1 + 1) / 3) << 16 | ((2 * g0 + g1 + 1) / 3) << 8 | (2 * b0 + b1 + 1) / 3;
        pal[11] = ((r0 + 2 * r1 + 1) / 3) << 16 | ((g0 + 2 * g1 + 1) / 3) << 8 | (b0 + 2 * b1 + 1) / 3;
        final int ci = (s[o + 12] & 255) | (s[o + 13] & 255) << 8 | (s[o + 14] & 255) << 16 | (s[o + 15] & 255) << 24;
        for (int i = 0; i < 16; i++) out[i] = pal[(int) (ab >>> (3 * i)) & 7] << 24 | pal[8 + ((ci >>> (2 * i)) & 3)];
    }

    /** One BC4 block's 16 values as white pixels with the value as alpha. `pal` is scratch. */
    static void bc4Block(byte[] s, int o, int[] out, int[] pal) {
        alphaPalette(s[o] & 255, s[o + 1] & 255, pal);
        final long ab = bits48(s, o + 2);
        for (int i = 0; i < 16; i++) out[i] = pal[(int) (ab >>> (3 * i)) & 7] << 24 | 0xFFFFFF;
    }

    /** BC3/BC4's 8 values: 6 between the ends when a0 > a1; else 4 between them, then 0 and 255. */
    static void alphaPalette(int a0, int a1, int[] pal) {
        pal[0] = a0;
        pal[1] = a1;
        if (a0 > a1) {
            for (int k = 1; k <= 6; k++) pal[k + 1] = ((7 - k) * a0 + k * a1 + 3) / 7;
        } else {
            for (int k = 1; k <= 4; k++) pal[k + 1] = ((5 - k) * a0 + k * a1 + 2) / 5;
            pal[6] = 0;
            pal[7] = 255;
        }
    }

    /**
     * BC3-ID's raw channels (luma in bits 24-31, Cr in R, alpha in G, Cb in B) to ARGB: R = Y + 1.402 Cr, G = Y - 0.344 Cb
     * - 0.714 Cr, B = Y + 1.772 Cb (BT.601, Cb and Cr centred on 128), each clamped to 0..255.
     */
    static int idToArgb(int raw) {
        final int y = raw >>> 24, cr = ((raw >> 16) & 255) - 128, a = (raw >> 8) & 255, cb = (raw & 255) - 128;
        final int r = clamp(y + ((91881 * cr + 32768) >> 16));
        final int g = clamp(y + ((-22544 * cb - 46793 * cr + 32768) >> 16));
        final int b = clamp(y + ((116130 * cb + 32768) >> 16));
        return a << 24 | r << 16 | g << 8 | b;
    }

    /** The alpha-weighted mean of four ARGB pixels (a transparent pixel's colour does not bleed in). */
    static int average4(int p, int q, int r, int s) {
        final int ap = p >>> 24, aq = q >>> 24, ar = r >>> 24, as = s >>> 24;
        final int sum = ap + aq + ar + as;
        if (sum == 0) return 0;
        final int half = sum >> 1;
        final int red = (((p >> 16) & 255) * ap + ((q >> 16) & 255) * aq + ((r >> 16) & 255) * ar + ((s >> 16) & 255) * as + half) / sum;
        final int green = (((p >> 8) & 255) * ap + ((q >> 8) & 255) * aq + ((r >> 8) & 255) * ar + ((s >> 8) & 255) * as + half) / sum;
        final int blue = ((p & 255) * ap + (q & 255) * aq + (r & 255) * ar + (s & 255) * as + half) / sum;
        return ((sum + 2) >> 2) << 24 | red << 16 | green << 8 | blue;
    }

    static int expand5(int v) {
        return v << 3 | v >> 2;
    }

    static int expand6(int v) {
        return v << 2 | v >> 4;
    }

    private static int clamp(int v) {
        return v < 0 ? 0 : v > 255 ? 255 : v;
    }

    private static long bits48(byte[] s, int o) {
        long v = 0;
        for (int i = 0; i < 6; i++) v |= (long) (s[o + i] & 255) << (8 * i);
        return v;
    }

    // --- the logo: our composition of title_000 and title_005 (§10.4) -----------------------------------

    /** title_000's logo without the line below it: x0, y0, x1, y1 (full-size texture pixels). */
    public static final int[] LOGO_MAIN_CROP = {4, 0, 1984, 784};
    /** title_005's "SUMERAGI". */
    public static final int[] LOGO_SUMERAGI_CROP = {56, 9, 966, 119};
    /** title_005's 皇. */
    public static final int[] LOGO_KOU_CROP = {14, 134, 531, 652};
    /** The canvas they are placed on, as on the cover (icon0.png): x, y, width, height each; 皇 first, under the rest. */
    public static final int LOGO_CANVAS_W = 2400, LOGO_CANVAS_H = 1000;
    public static final int[] LOGO_KOU_AT = {1640, 400, 579, 580};
    public static final int[] LOGO_MAIN_AT = {0, 0, 1980, 784};
    public static final int[] LOGO_SUMERAGI_AT = {330, 735, 1183, 143};
    /** Rows of each texture the composition reads (the decoder stops there). */
    public static final int LOGO_MAIN_ROWS = 784, LOGO_SUB_ROWS = 652;

    // --- readability: the scrim the text needs (§10.5) ---------------------------------------------------

    private static final double[] LINEAR = new double[256];

    static {
        for (int i = 0; i < 256; i++) {
            final double s = i / 255.0;
            LINEAR[i] = s <= 0.04045 ? s / 12.92 : Math.pow((s + 0.055) / 1.055, 2.4);
        }
    }

    /** WCAG relative luminance of an sRGB colour. */
    public static double luminance(int rgb) {
        return 0.2126 * LINEAR[(rgb >> 16) & 255] + 0.7152 * LINEAR[(rgb >> 8) & 255] + 0.0722 * LINEAR[rgb & 255];
    }

    /** WCAG contrast ratio of two colours (1..21). */
    public static double contrast(int a, int b) {
        final double la = luminance(a), lb = luminance(b);
        return (Math.max(la, lb) + 0.05) / (Math.min(la, lb) + 0.05);
    }

    /** `top` at `alpha` (0..1) over `bottom`, both opaque, blended in sRGB as Android draws it. */
    static int blend(int top, int bottom, double alpha) {
        int out = 0xFF000000;
        for (int sh = 0; sh <= 16; sh += 8) {
            final double v = alpha * ((top >> sh) & 255) + (1 - alpha) * ((bottom >> sh) & 255);
            out |= (int) Math.round(v) << sh;
        }
        return out;
    }

    /**
     * The least alpha (0..1, in steps of 0.01, at least `floor`) of a `scrim` colour laid over the area x0..x1, y0..y1
     * (fractions of the picture) so that `text` reaches `ratio` against at least 98 % of the area's pixels. The picture
     * (`argb`, `w` x `h`, a small sample of the art) is first put over `page` where it is not opaque.
     */
    public static float scrimFor(int[] argb, int w, int h, float x0, float y0, float x1, float y1, int page, int scrim, int text,
                                 double ratio, float floor) {
        final int ax = Math.max(0, (int) Math.floor(x0 * w)), bx = Math.min(w, (int) Math.ceil(x1 * w));
        final int ay = Math.max(0, (int) Math.floor(y0 * h)), by = Math.min(h, (int) Math.ceil(y1 * h));
        if (bx <= ax || by <= ay) return floor;
        final int[] need = new int[(bx - ax) * (by - ay)];
        int n = 0;
        for (int y = ay; y < by; y++) {
            for (int x = ax; x < bx; x++) {
                final int p = argb[y * w + x];
                final int opaque = blend(p | 0xFF000000, page, (p >>> 24) / 255.0);
                // The least step k (alpha k/100) that reads; contrast only grows with the alpha (the scrim is darker).
                int lo = 0, hi = 100;
                if (contrast(text, blend(scrim, opaque, 1.0)) < ratio) {
                    need[n++] = 100; // even a solid scrim does not reach it: the text colour is the problem
                    continue;
                }
                while (lo < hi) {
                    final int mid = (lo + hi) >>> 1;
                    if (contrast(text, blend(scrim, opaque, mid / 100.0)) >= ratio) hi = mid;
                    else lo = mid + 1;
                }
                need[n++] = lo;
            }
        }
        Arrays.sort(need, 0, n);
        final int k = need[Math.min(n - 1, (int) Math.floor(n * 0.98))];
        return Math.max(floor, k / 100f);
    }

    // --- little-endian helpers --------------------------------------------------------------------------

    static int u16(byte[] b, int o) {
        return (b[o] & 255) | (b[o + 1] & 255) << 8;
    }

    static int s32(byte[] b, int o) {
        return (b[o] & 255) | (b[o + 1] & 255) << 8 | (b[o + 2] & 255) << 16 | (b[o + 3] & 255) << 24;
    }

    static void readFully(InputStream in, byte[] b, int len) throws IOException {
        int done = 0;
        while (done < len) {
            final int n = in.read(b, done, len - done);
            if (n < 0) throw new BadData("texture data ends early");
            done += n;
        }
    }
}
