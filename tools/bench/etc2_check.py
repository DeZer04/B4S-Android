# B4S, 2026-12-08: an ETC2/EAC decoder written from the Khronos Data Format Specification (1.3, ETC2 and EAC
# sections), independent of the transcode shaders, for the outputs of tools/bench/bc_transcode_vk_test.cpp
# (docs/research/mali-bc-transcode-2026-12-08.md). For one test run it decodes <prefix>.out and counts the values
# that differ from <prefix>.check (what the encoder meant) and from <prefix>.tc.i16 (lavapipe's decode). Plain
# Python (no numpy): it runs on the build host next to the test.
#   python3 -I tools/bench/etc2_check.py <bc1|bc2|bc3|bc4|bc4s|bc5|bc5s|bc7> <prefix> <width> <height>
import sys
from array import array

EAC = [[-3, -6, -9, -15, 2, 5, 8, 14], [-3, -7, -10, -13, 2, 6, 9, 12], [-2, -5, -8, -13, 1, 4, 7, 12],
       [-2, -4, -6, -13, 1, 3, 5, 12], [-3, -6, -8, -12, 2, 5, 7, 11], [-3, -7, -9, -11, 2, 6, 8, 10],
       [-4, -7, -8, -11, 3, 6, 7, 10], [-3, -5, -8, -11, 2, 4, 7, 10], [-2, -6, -8, -10, 1, 5, 7, 9],
       [-2, -5, -8, -10, 1, 4, 7, 9], [-2, -4, -8, -10, 1, 3, 7, 9], [-2, -5, -7, -10, 1, 4, 6, 9],
       [-3, -4, -7, -10, 2, 3, 6, 9], [-1, -2, -3, -10, 0, 1, 2, 9], [-4, -6, -8, -9, 3, 5, 7, 8],
       [-3, -5, -7, -9, 2, 4, 6, 8]]
# Intensity modifiers by pixel index value (msb, lsb) = 0..3: +small, +large, -small, -large.
ETC1 = [(2, 8), (5, 17), (9, 29), (13, 42), (18, 60), (24, 80), (33, 106), (47, 183)]
DIST = [3, 6, 11, 16, 23, 32, 41, 64]


def clamp(v, lo, hi):
    return lo if v < lo else hi if v > hi else v


def eac(block, kind):
    """16 values (texel 4y + x) of an EAC block: kind 'a8' (RGBA8 alpha), 'r11' or 'r11s'."""
    v = int.from_bytes(block, 'big')
    base, mult, table = v >> 56, (v >> 52) & 15, (v >> 48) & 15
    out = [0] * 16
    for x in range(4):
        for y in range(4):
            idx = (v >> (45 - 3 * (4 * x + y))) & 7
            m = EAC[table][idx]
            if kind == 'a8':
                val = clamp(base + m * mult, 0, 255)
            elif kind == 'r11':
                val = clamp(base * 8 + 4 + (m * mult * 8 if mult else m), 0, 2047)
            else:
                b = base - 256 if base >= 128 else base
                b = max(b, -127)
                val = clamp(b * 8 + (m * mult * 8 if mult else m), -1023, 1023)
            out[4 * y + x] = val
    return out


def ext4(c):
    return (c << 4) | c


def ext5(c):
    return (c << 3) | (c >> 2)


def ext6(c):
    return (c << 2) | (c >> 4)


def ext7(c):
    return (c << 1) | (c >> 6)


def s3(v):
    return v - 8 if v >= 4 else v


def etc2_rgb(block, punch):
    """16 RGBA tuples (texel 4y + x) of an ETC2 RGB8 (punch False) or RGB8A1 (punch True) block, and its mode."""
    b = block
    lo = int.from_bytes(b[4:8], 'big')
    bit1 = (b[3] >> 1) & 1
    diff = True if punch else bool(bit1)
    opaque = bool(bit1) if punch else True

    def index(x, y):
        p = 4 * x + y
        return (((lo >> (16 + p)) & 1) << 1) | ((lo >> p) & 1)

    out = [None] * 16
    r, g, bl = b[0] >> 3, b[1] >> 3, b[2] >> 3
    dr, dg, db = s3(b[0] & 7), s3(b[1] & 7), s3(b[2] & 7)
    if not diff:
        mode = 'individual'
        bases = [(ext4(b[0] >> 4), ext4(b[1] >> 4), ext4(b[2] >> 4)),
                 (ext4(b[0] & 15), ext4(b[1] & 15), ext4(b[2] & 15))]
    elif not 0 <= r + dr <= 31:
        mode = 'T'
        c1 = (ext4((((b[0] >> 3) & 3) << 2) | (b[0] & 3)), ext4(b[1] >> 4), ext4(b[1] & 15))
        c2 = (ext4(b[2] >> 4), ext4(b[2] & 15), ext4(b[3] >> 4))
        d = DIST[(((b[3] >> 2) & 3) << 1) | (b[3] & 1)]
        paints = [c1, tuple(clamp(c + d, 0, 255) for c in c2), c2, tuple(clamp(c - d, 0, 255) for c in c2)]
    elif not 0 <= g + dg <= 31:
        mode = 'H'
        c1 = (ext4((b[0] >> 3) & 15), ext4(((b[0] & 7) << 1) | ((b[1] >> 4) & 1)),
              ext4((b[1] & 8) | ((b[1] & 3) << 1) | (b[2] >> 7)))
        c2 = (ext4((b[2] >> 3) & 15), ext4(((b[2] & 7) << 1) | (b[3] >> 7)), ext4((b[3] >> 3) & 15))
        v1 = (c1[0] << 16) | (c1[1] << 8) | c1[2]
        v2 = (c2[0] << 16) | (c2[1] << 8) | c2[2]
        d = DIST[(b[3] & 4) | ((b[3] & 1) << 1) | (1 if v1 >= v2 else 0)]
        paints = [tuple(clamp(c + d, 0, 255) for c in c1), tuple(clamp(c - d, 0, 255) for c in c1),
                  tuple(clamp(c + d, 0, 255) for c in c2), tuple(clamp(c - d, 0, 255) for c in c2)]
    elif not 0 <= bl + db <= 31:
        mode = 'planar'
        v = int.from_bytes(b, 'big')
        # O, H, V (R 6, G 7, B 6 bits) at the spec's bit positions of the 64-bit block, around the bits the mode
        # detection reads.
        ro = (v >> 57) & 63
        go = (((v >> 56) & 1) << 6) | ((v >> 49) & 63)
        bo = (((v >> 48) & 1) << 5) | (((v >> 43) & 3) << 3) | ((v >> 39) & 7)
        rh = (((v >> 34) & 31) << 1) | ((v >> 32) & 1)
        gh = (v >> 25) & 127
        bh = (v >> 19) & 63
        rv = (v >> 13) & 63
        gv = (v >> 6) & 127
        bv = v & 63
        o = (ext6(ro), ext7(go), ext6(bo))
        h = (ext6(rh), ext7(gh), ext6(bh))
        vv = (ext6(rv), ext7(gv), ext6(bv))
        for y in range(4):
            for x in range(4):
                out[4 * y + x] = tuple(clamp((x * (h[c] - o[c]) + y * (vv[c] - o[c]) + 4 * o[c] + 2) >> 2, 0, 255)
                                       for c in range(3)) + (255,)
        return out, mode
    else:
        mode = 'differential'
        bases = [(ext5(r), ext5(g), ext5(bl)), (ext5(r + dr), ext5(g + dg), ext5(bl + db))]

    if mode in ('individual', 'differential'):
        tables = [(b[3] >> 5) & 7, (b[3] >> 2) & 7]
        flip = b[3] & 1
        for y in range(4):
            for x in range(4):
                idx = index(x, y)
                if punch and not opaque and idx == 2:
                    out[4 * y + x] = (0, 0, 0, 0)
                    continue
                half = (y >> 1) if flip else (x >> 1)
                small, large = ETC1[tables[half]]
                if punch and not opaque:
                    m = [0, large, 0, -large][idx]
                else:
                    m = [small, large, -small, -large][idx]
                out[4 * y + x] = tuple(clamp(c + m, 0, 255) for c in bases[half]) + (255,)
    else:
        for y in range(4):
            for x in range(4):
                idx = index(x, y)
                if punch and not opaque and idx == 2:
                    out[4 * y + x] = (0, 0, 0, 0)
                else:
                    out[4 * y + x] = paints[idx] + (255,)
    return out, mode


def load(path, code):
    a = array(code)
    with open(path, 'rb') as f:
        a.frombytes(f.read())
    if sys.byteorder != 'little':
        a.byteswap()
    return a


def main():
    fmt, prefix, width, height = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
    with open(prefix + '.out', 'rb') as f:
        data = f.read()
    bw, bh = width // 4, height // 4
    is_eac = fmt.startswith('bc4') or fmt.startswith('bc5')
    signed = fmt.endswith('s')
    channels = (2 if fmt.startswith('bc5') else 1) if is_eac else 4
    tc = load(prefix + '.tc.i16', 'h')  # texel (y * width + x) * channels + c
    check = load(prefix + '.check', 'i' if is_eac else 'I')
    block_bytes = 8 * channels if is_eac else (8 if fmt == 'bc1' else 16)
    differ_meant = differ_driver = values = 0
    modes = {}
    for k in range(bw * bh):
        blk = data[k * block_bytes:(k + 1) * block_bytes]
        by, bx = divmod(k, bw)

        def driver(i, c):
            return tc[((by * 4 + (i >> 2)) * width + bx * 4 + (i & 3)) * channels + c]

        if is_eac:
            for c in range(channels):
                vals = eac(blk[8 * c:8 * c + 8], 'r11s' if signed else 'r11')
                for i in range(16):
                    values += 1
                    differ_meant += vals[i] != check[(k * channels + c) * 16 + i]
                    differ_driver += vals[i] != driver(i, c)
            continue
        if fmt == 'bc1':
            rgba, mode = etc2_rgb(blk, True)
        else:
            rgb, mode = etc2_rgb(blk[8:16], False)
            alpha = eac(blk[0:8], 'a8')
            rgba = [rgb[i][:3] + (alpha[i],) for i in range(16)]
        modes[mode] = modes.get(mode, 0) + 1
        for i in range(16):
            meant = check[k * 16 + i]
            for c in range(4):
                values += 1
                differ_meant += rgba[i][c] != (meant >> (8 * c)) & 255
                differ_driver += rgba[i][c] != driver(i, c)
    total = sum(modes.values())
    mode_text = ', '.join('%s %.1f%%' % (m, 100.0 * n / total) for m, n in sorted(modes.items())) if modes else ''
    print("%s %s: %d values; %d differ from what the encoder meant, %d from lavapipe's decode%s" %
          (fmt, prefix.split('/')[-1], values, differ_meant, differ_driver,
           ('; modes: ' + mode_text) if mode_text else ''))


if __name__ == '__main__':
    main()
