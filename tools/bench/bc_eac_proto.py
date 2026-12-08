# B4S, 2026-12-08: BC4/BC5 -> EAC R11/RG11 transcode, reference model of the compute shader
# (docs/research/mali-lowend-2026-12-08.md section 3). Measures the transcode's error on real picture content:
# each channel of the input PNG is compressed to BC4 (the stand-in for the game's BC4/BC5 data), decoded as the
# GPU would (what PanVK shows today, stored as R8/RG8), transcoded block by block to EAC R11 (unsigned and signed),
# decoded again, and compared with the BC4 decode.
#   python -I tools/bench/bc_eac_proto.py <image.png> [--mults 3] [--bases 3]   (needs numpy and Pillow)
import sys
import time
import numpy as np
from PIL import Image

# ETC2/EAC modifier tables (Khronos Data Format 1.3, table "Intensity modifier sets for alpha component").
EAC_TABLES = np.array([
    [-3, -6, -9, -15, 2, 5, 8, 14], [-3, -7, -10, -13, 2, 6, 9, 12], [-2, -5, -8, -13, 1, 4, 7, 12],
    [-2, -4, -6, -13, 1, 3, 5, 12], [-3, -6, -8, -12, 2, 5, 7, 11], [-3, -7, -9, -11, 2, 6, 8, 10],
    [-4, -7, -8, -11, 3, 6, 7, 10], [-3, -5, -8, -11, 2, 4, 7, 10], [-2, -6, -8, -10, 1, 5, 7, 9],
    [-2, -5, -8, -10, 1, 4, 7, 9], [-2, -4, -8, -10, 1, 3, 7, 9], [-2, -5, -7, -10, 1, 4, 6, 9],
    [-3, -4, -7, -10, 2, 3, 6, 9], [-1, -2, -3, -10, 0, 1, 2, 9], [-4, -6, -8, -9, 3, 5, 7, 8],
    [-3, -5, -7, -9, 2, 4, 6, 8]], dtype=np.int32)


def blocks_of(channel):
    """(N, 16) blocks of a 2D array (height and width multiples of 4), texels row-major in the block."""
    h, w = channel.shape
    b = channel.reshape(h // 4, 4, w // 4, 4).transpose(0, 2, 1, 3).reshape(-1, 16)
    return b


def bc4_encode_decode(blocks):
    """A plain BC4 encoder (endpoints = block max/min, 8-value mode) and the GPU's decode (float palette).
    Returns the decoded values in [0, 1] (N, 16), what a BC4 texture samples as."""
    r0 = blocks.max(axis=1).astype(np.float64)
    r1 = blocks.min(axis=1).astype(np.float64)
    w = np.array([7, 0, 6, 5, 4, 3, 2, 1], dtype=np.float64) / 7.0  # weight of r0 per palette entry
    palette = r0[:, None] * w[None, :] + r1[:, None] * (1 - w[None, :])  # (N, 8)
    d = np.abs(blocks[:, :, None].astype(np.float64) - palette[:, None, :])
    idx = d.argmin(axis=2)
    return np.take_along_axis(palette, idx, axis=1) / 255.0


def eac_encode(values, signed, mult_tries=3, base_tries=3):
    """EAC R11 blocks for `values` (N, 16) in [0, 1] (unsigned) or [-1, 1] (signed): base codeword, multiplier,
    table, indices. The search: per table, the multiplier that spans the block's range (and its neighbours), the
    base that centres it (and its neighbours), each texel's nearest modifier. Returns the decoded values too."""
    scale = 1023.0 if signed else 2047.0
    t = values * scale
    n = t.shape[0]
    tmin, tmax = t.min(axis=1), t.max(axis=1)
    best_err = np.full(n, np.inf)
    best = np.zeros((n, 16))
    best_code = np.zeros((n, 3), dtype=np.int32)
    lo_b, hi_b = (-127, 127) if signed else (0, 255)
    for table in range(16):
        mods = EAC_TABLES[table].astype(np.float64)
        span = mods.max() - mods.min()
        m0 = np.clip(np.rint((tmax - tmin) / (8.0 * span)), 1, 15)
        mult_list = [m0 + k for k in range(-(mult_tries // 2), mult_tries - mult_tries // 2)]
        mult_list.append(np.zeros(n))  # multiplier 0: modifiers taken as they are (flat blocks)
        for m in mult_list:
            m = np.clip(m, 0, 15)
            step = np.where(m == 0, 1.0, 8.0 * m)  # the spec's "modifier * multiplier * 8", or "modifier" at 0
            centre = (tmax + tmin) / 2 - step * (mods.max() + mods.min()) / 2 - (0 if signed else 4)
            b0 = np.rint(centre / 8.0)
            for k in range(-(base_tries // 2), base_tries - base_tries // 2):
                base = np.clip(b0 + k, lo_b, hi_b)
                pal = base[:, None] * 8.0 + (0 if signed else 4) + step[:, None] * mods[None, :]  # (N, 8)
                pal = np.clip(pal, -1023 if signed else 0, 1023 if signed else 2047)
                d = (t[:, :, None] - pal[:, None, :]) ** 2
                idx = d.argmin(axis=2)
                dec = np.take_along_axis(pal, idx, axis=1)
                err = ((dec - t) ** 2).sum(axis=1)
                better = err < best_err
                best_err = np.where(better, err, best_err)
                best[better] = dec[better]
                best_code[better] = np.stack([base, m, np.full(n, table)], axis=1)[better].astype(np.int32)
    return best / scale, best_code


def psnr(a, b, peak):
    mse = np.mean((a - b) ** 2)
    return float('inf') if mse == 0 else 10 * np.log10(peak * peak / mse)


def main():
    path = sys.argv[1]
    mults = int(sys.argv[sys.argv.index('--mults') + 1]) if '--mults' in sys.argv else 3
    bases = int(sys.argv[sys.argv.index('--bases') + 1]) if '--bases' in sys.argv else 3
    img = np.asarray(Image.open(path).convert('RGB'))
    h, w = (img.shape[0] // 4) * 4, (img.shape[1] // 4) * 4
    img = img[:h, :w]
    for ch, name in ((0, 'R'), (1, 'G')):
        src = blocks_of(img[:, :, ch])
        bc4 = bc4_encode_decode(src)  # what the game's BC4/BC5 texture samples as (the reference)
        t0 = time.time()
        eac_u, _ = eac_encode(bc4, signed=False, mult_tries=mults, base_tries=bases)
        t1 = time.time()
        eac_s, _ = eac_encode(bc4 * 2 - 1, signed=True, mult_tries=mults, base_tries=bases)
        eac_s = (eac_s + 1) / 2
        print(f'{name}: {src.shape[0]} blocks; BC4 vs source {psnr(bc4 * 255, src, 255):.1f} dB; '
              f'EAC R11 vs BC4 {psnr(eac_u * 255, bc4 * 255, 255):.1f} dB (max error {np.abs(eac_u - bc4).max() * 255:.2f}/255), '
              f'signed {psnr(eac_s * 255, bc4 * 255, 255):.1f} dB; {1e6 * (t1 - t0) / src.shape[0]:.1f} us/block (numpy)')


if __name__ == '__main__':
    main()
