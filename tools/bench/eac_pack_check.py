# B4S, 2026-12-08 (docs/research/mali-lowend-2026-12-08.md section 3.3): a line-by-line mirror of
# runtime/gpu/shadps4/video_core/host_shaders/bc45_to_eac.comp (DecodeBc4/EncodeEac, the same integer packing), checked
# against an independent EAC R11 decoder written from the Khronos Data Format layout, on random BC4 blocks (unsigned and
# signed): every block must decode to the values the encoder chose. Random blocks are the worst case for the error.
#   python -I tools/bench/eac_pack_check.py
import random
import struct
import sys
sys.path.insert(0, str(__import__('pathlib').Path(__file__).resolve().parent))
from bc_eac_proto import EAC_TABLES  # noqa: E402

T = EAC_TABLES.tolist()


def bswap(v):
    return struct.unpack('<I', struct.pack('>I', v & 0xffffffff))[0]


def bfe_s8(word, off):
    b = (word >> off) & 0xff
    return b - 256 if b >= 128 else b


def decode_bc4(x, y, signed):
    # The 8-value mode is r0 > r1 as stored (2026-12-08: SNORM -127 > -128 is the 8-value mode, though both are -1).
    if signed:
        eight = bfe_s8(x, 0) > bfe_s8(x, 8)
        r0 = max(bfe_s8(x, 0), -127) / 127.0
        r1 = max(bfe_s8(x, 8), -127) / 127.0
    else:
        eight = (x & 0xff) > ((x >> 8) & 0xff)
        r0 = (x & 0xff) / 255.0
        r1 = ((x >> 8) & 0xff) / 255.0
    p = [r0, r1] + [0.0] * 6
    if eight:
        for i in range(2, 8):
            p[i] = ((8 - i) * r0 + (i - 1) * r1) / 7.0
    else:
        for i in range(2, 6):
            p[i] = ((6 - i) * r0 + (i - 1) * r1) / 5.0
        p[6] = -1.0 if signed else 0.0
        p[7] = 1.0
    scale = 1023.0 if signed else 2047.0
    bits = x | (y << 32)
    return [p[(bits >> (16 + 3 * i)) & 7] * scale for i in range(16)]


def rnd(v):  # GLSL round(): halfway may go either way; numpy/py round-half-even is close enough for a check
    return int(round(v))


def encode_eac(t, signed):
    lo, hi = min(t), max(t)
    bias = 0.0 if signed else 4.0
    vmin, vmax = (-1023.0, 1023.0) if signed else (0.0, 2047.0)
    bmin, bmax = (-127, 127) if signed else (0, 255)
    best = (1e30, 0, 0, 0)
    for table in range(16):
        mod_lo, mod_hi = float(T[table][3]), float(T[table][7])
        for p in range(2):
            mult = min(max(rnd((hi - lo) / (8.0 * (mod_hi - mod_lo))), 1), 15) if p == 0 else 0
            step = 1.0 if mult == 0 else 8.0 * mult
            centre = (hi + lo) * 0.5 - step * (mod_hi + mod_lo) * 0.5 - bias
            base = min(max(rnd(centre / 8.0), bmin), bmax)
            err = 0.0
            for i in range(16):
                err += min((min(max(base * 8.0 + bias + step * T[table][m], vmin), vmax) - t[i]) ** 2 for m in range(8))
            if err < best[0]:
                best = (err, base, mult, table)
    _, base, mult, table = best
    step = 1.0 if mult == 0 else 8.0 * mult
    hi_bits = ((base & 0xff) << 24) | (mult << 20) | (table << 16)
    lo_bits = 0
    for x in range(4):
        for y in range(4):
            target = t[4 * y + x]
            vals = [min(max(base * 8.0 + bias + step * T[table][m], vmin), vmax) for m in range(8)]
            index = min(range(8), key=lambda m: (vals[m] - target) ** 2)
            bit = 45 - 3 * (4 * x + y)
            if bit >= 32:
                hi_bits |= index << (bit - 32)
            elif bit + 3 <= 32:
                lo_bits |= index << bit
            else:
                lo_bits |= (index << bit) & 0xffffffff
                hi_bits |= index >> (32 - bit)
    return bswap(hi_bits), bswap(lo_bits & 0xffffffff)


def decode_eac(w0, w1, signed):
    """Independent decoder from the spec: 8 bytes in memory, big-endian 64-bit block."""
    data = struct.pack('<II', w0, w1)
    v = int.from_bytes(data, 'big')
    base = (v >> 56) & 0xff
    mult = (v >> 52) & 0xf
    table = (v >> 48) & 0xf
    out = [0.0] * 16
    for x in range(4):
        for y in range(4):
            idx = (v >> (45 - 3 * (4 * x + y))) & 7
            mod = T[table][idx]
            if signed:
                b = base - 256 if base >= 128 else base
                b = max(b, -127)
                val = b * 8 + (mod * mult * 8 if mult else mod)
                val = min(max(val, -1023), 1023)
            else:
                val = base * 8 + 4 + (mod * mult * 8 if mult else mod)
                val = min(max(val, 0), 2047)
            out[4 * y + x] = float(val)
    return out


random.seed(1)
for signed in (False, True):
    worst = 0.0
    total = 0.0
    mismatched = 0
    n = 1500
    for k in range(n):
        if k % 3 == 0:  # smooth blocks: endpoints close together
            a = random.randrange(256); b = min(255, max(0, a + random.randrange(-12, 13)))
        else:
            a, b = random.randrange(256), random.randrange(256)
        x = a | (b << 8) | (random.getrandbits(16) << 16)
        y = random.getrandbits(32)
        t = decode_bc4(x, y, signed)
        w0, w1 = encode_eac(t, signed)
        d = decode_eac(w0, w1, signed)
        span = 2046.0 if signed else 2047.0  # the value range in EAC units, mapped to 0..255 below
        err = max(abs(d[i] - t[i]) for i in range(16)) / span * 255
        mse = sum((d[i] - t[i]) ** 2 for i in range(16)) / 16 / (span * span) * 255 * 255
        # The packing: the decoded values are exactly the encoder's choice (nearest modifier at its code).
        v = int.from_bytes(struct.pack('<II', w0, w1), 'big')
        base, mult, table = (v >> 56) & 0xff, (v >> 52) & 0xf, (v >> 48) & 0xf
        if signed and base >= 128:
            base -= 256
        step = 1.0 if mult == 0 else 8.0 * mult
        lo, hi = (-1023, 1023) if signed else (0, 2047)
        vals = [min(max(base * 8.0 + (0.0 if signed else 4.0) + step * T[table][m], lo), hi) for m in range(8)]
        want = [min(vals, key=lambda q: (q - ti) ** 2) for ti in t]
        mismatched += any(abs(a - b) > 1e-9 for a, b in zip(want, d))
        worst = max(worst, err)
        total += mse
    import math
    print(f'{"signed" if signed else "unsigned"}: {n} random BC4 blocks, packed and decoded independently: '
          f'max error {worst:.2f}/255, PSNR {10 * math.log10(255 * 255 / (total / n)):.1f} dB; '
          f'{mismatched} decode differently from the encoder choice')
    if mismatched:
        sys.exit(1)
