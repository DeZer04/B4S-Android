# B4S, 2026-12-08: test data for the BC -> EAC/ETC2 transcode shaders (docs/research/mali-bc-transcode-2026-12-08.md):
# BC blocks made from game pictures (screenshots of our own phone runs; no game files are read), plus random
# blocks (every BC7 mode, BC1 3-colour blocks: the decoders' edge cases and the encoders' worst case).
#   python -I tools/bench/bc_transcode_data.py <out dir> <screenshot.png> [<screenshot.png> ...]
# Four 512x512 crops of the screenshots are tiled into one 1024x1024 picture, which is encoded as:
#   bc1 (opaque, 4-colour blocks), bc1a (dark texels cut out: 3-colour blocks with transparent texels), bc2, bc3
#   (alpha from the luminance), bc4 / bc4s (luminance), bc5 / bc5s (a normal map from the luminance as a height
#   field), bc7 (mode 6, RGBA); and bc1r, bc3r, bc4r, bc5r, bc7r: 1024x1024 of random blocks (bc7r: each of the 8
#   modes, a few reserved ones).
# Each <name>.bin holds the blocks row by row; <out dir>/sets.txt lists "name format width height".
# The encoders here are plain (endpoints from the block's extremes): they stand in for the game's data.
import os
import sys
import numpy as np
from PIL import Image

SIZE = 1024
CROP = 512


def load_picture(paths):
    crops = []
    for k in range(4):
        im = np.asarray(Image.open(paths[k % len(paths)]).convert('RGB'), dtype=np.float64)
        h, w, _ = im.shape
        # Different places in each picture: centre, then towards the corners.
        cx = [w // 2, w // 3, 2 * w // 3, w // 2][k]
        cy = [h // 2, h // 2, h // 2, h // 3][k] if len(paths) > 1 else [h // 2, h // 3, 2 * h // 3, h // 2][k]
        x0 = min(max(cx - CROP // 2, 0), w - CROP)
        y0 = min(max(cy - CROP // 2, 0), h - CROP)
        crops.append(im[y0:y0 + CROP, x0:x0 + CROP])
    top = np.concatenate([crops[0], crops[1]], axis=1)
    bottom = np.concatenate([crops[2], crops[3]], axis=1)
    return np.concatenate([top, bottom], axis=0)


def to_blocks(img):
    """(H, W, C) -> (N, 16, C): blocks row by row, texels 4y + x."""
    h, w, c = img.shape
    return img.reshape(h // 4, 4, w // 4, 4, c).transpose(0, 2, 1, 3, 4).reshape(-1, 16, c)


def luma(rgb):
    return rgb[..., 0] * 0.299 + rgb[..., 1] * 0.587 + rgb[..., 2] * 0.114


# ---- BC1 colour blocks ----

def to565(c):
    c = np.clip(np.rint(c), 0, 255).astype(np.int64)
    r = (c[..., 0] * 31 + 127) // 255
    g = (c[..., 1] * 63 + 127) // 255
    b = (c[..., 2] * 31 + 127) // 255
    return (r << 11) | (g << 5) | b


def from565(v):
    r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
    return np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], axis=-1).astype(np.float64)


def principal_extremes(rgb, weight):
    """Per block, the texels at both ends of the colour's principal axis (weighted: transparent texels 0)."""
    w = weight[..., None]
    n = np.maximum(w.sum(axis=1), 1e-9)
    mean = (rgb * w).sum(axis=1) / n
    d = (rgb - mean[:, None, :]) * w
    cov = np.einsum('nki,nkj->nij', d, d)
    axis = np.ones((rgb.shape[0], 3)) / np.sqrt(3)
    for _ in range(8):
        axis = np.einsum('nij,nj->ni', cov, axis)
        axis /= np.maximum(np.linalg.norm(axis, axis=1, keepdims=True), 1e-9)
    proj = np.einsum('nki,ni->nk', rgb - mean[:, None, :], axis)
    proj_hi = np.where(weight > 0, proj, -np.inf)
    proj_lo = np.where(weight > 0, proj, np.inf)
    hi = np.take_along_axis(rgb, proj_hi.argmax(axis=1)[:, None, None], axis=1)[:, 0]
    lo = np.take_along_axis(rgb, proj_lo.argmin(axis=1)[:, None, None], axis=1)[:, 0]
    return hi, lo


def bc1_color(rgb, transparent=None, force_four=False):
    """BC1 colour blocks (N, 8 bytes as two uint32): 4-colour mode, or 3-colour mode for blocks with transparent
    texels (index 3)."""
    n = rgb.shape[0]
    if transparent is None:
        transparent = np.zeros((n, 16), dtype=bool)
    has_t = np.zeros(n, dtype=bool) if force_four else transparent.any(axis=1)
    hi, lo = principal_extremes(rgb, (~transparent).astype(np.float64))
    c_hi, c_lo = to565(hi), to565(lo)
    # 4-colour blocks want c0 > c1, 3-colour blocks c0 <= c1.
    c0 = np.where(has_t, np.minimum(c_hi, c_lo), np.maximum(c_hi, c_lo))
    c1 = np.where(has_t, np.maximum(c_hi, c_lo), np.minimum(c_hi, c_lo))
    p0, p1 = from565(c0), from565(c1)
    four = (c0 > c1) | force_four
    pal = np.stack([p0, p1,
                    np.where(four[:, None], (2 * p0 + p1) / 3, (p0 + p1) / 2),
                    np.where(four[:, None], (p0 + 2 * p1) / 3, 0.0)], axis=1)  # (N, 4, 3)
    d = ((rgb[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(axis=-1)  # (N, 16, 4)
    d[:, :, 3] = np.where(four[:, None], d[:, :, 3], np.inf)  # 3-colour blocks: index 3 only for transparency
    idx = d.argmin(axis=2)
    idx = np.where(transparent, 3, idx)
    words = np.zeros((n, 2), dtype=np.uint32)
    words[:, 0] = (c0 | (c1 << 16)).astype(np.uint32)
    words[:, 1] = (idx.astype(np.uint64) << (2 * np.arange(16, dtype=np.uint64))).sum(axis=1).astype(np.uint32)
    return words


# ---- BC4 blocks (8-bit unsigned or signed) ----

def bc4(values, signed=False):
    """values (N, 16) in 0..255 (unsigned) or -127..127 (signed): (N, 2) uint32."""
    v = np.clip(np.rint(values), -127 if signed else 0, 127 if signed else 255).astype(np.int64)
    r0, r1 = v.max(axis=1), v.min(axis=1)
    w = np.array([7, 0, 6, 5, 4, 3, 2, 1], dtype=np.float64) / 7.0
    pal = r0[:, None] * w[None, :] + r1[:, None] * (1 - w[None, :])
    idx = np.abs(values[:, :, None] - pal[:, None, :]).argmin(axis=2).astype(np.uint64)
    bits = (idx << (3 * np.arange(16, dtype=np.uint64))).sum(axis=1)  # 48 bits
    lo = (r0 & 0xff).astype(np.uint64) | ((r1 & 0xff).astype(np.uint64) << 8) | ((bits & 0xffff) << 16)
    words = np.zeros((v.shape[0], 2), dtype=np.uint32)
    words[:, 0] = lo.astype(np.uint32)
    words[:, 1] = (bits >> 16).astype(np.uint32)
    return words


# ---- BC7 mode 6 ----

W4 = np.array([0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64], dtype=np.int64)


def bc7_mode6(rgba):
    """(N, 16, 4) in 0..255 -> (N, 4) uint32: endpoints from the per-channel extremes, 7 bits + a p-bit."""
    n = rgba.shape[0]
    ends = [np.rint(rgba.min(axis=1)).astype(np.int64), np.rint(rgba.max(axis=1)).astype(np.int64)]
    v7, p, full = [], [], []
    for e in ends:
        pb = ((e & 1).sum(axis=1) >= 2).astype(np.int64)
        q = np.clip((e - pb[:, None] + 1) // 2, 0, 127)
        v7.append(q)
        p.append(pb)
        full.append((q << 1) | pb[:, None])
    e0, e1 = full
    interp = ((64 - W4)[None, None, :] * e0[:, :, None] + W4[None, None, :] * e1[:, :, None] + 32) >> 6  # N,4,16
    d = ((rgba[:, :, None, :] - interp.transpose(0, 2, 1)[:, None, :, :]) ** 2).sum(axis=-1)  # N,16,16
    idx = d.argmin(axis=2)
    swap = idx[:, 0] >= 8  # texel 0's index has 3 bits: its top bit must be 0
    idx = np.where(swap[:, None], 15 - idx, idx)
    v0 = np.where(swap[:, None], v7[1], v7[0])
    v1 = np.where(swap[:, None], v7[0], v7[1])
    p0 = np.where(swap, p[1], p[0])
    p1 = np.where(swap, p[0], p[1])
    out = np.zeros((n, 4), dtype=np.uint32)
    for k in range(n):
        bits = 1 << 6
        pos = 7
        for c in range(4):
            for e in (v0[k, c], v1[k, c]):
                bits |= int(e) << pos
                pos += 7
        bits |= int(p0[k]) << pos
        bits |= int(p1[k]) << (pos + 1)
        pos += 2
        for i in range(16):
            nb = 3 if i == 0 else 4
            bits |= int(idx[k, i]) << pos
            pos += nb
        assert pos == 128
        for w in range(4):
            out[k, w] = (bits >> (32 * w)) & 0xffffffff
    return out


def main():
    if len(sys.argv) < 3:
        print(__doc__ if __doc__ else 'usage: bc_transcode_data.py <out dir> <png> [<png> ...]')
        sys.exit(2)
    out_dir = sys.argv[1]
    os.makedirs(out_dir, exist_ok=True)
    rgb = load_picture(sys.argv[2:])
    blocks = to_blocks(rgb)  # (N, 16, 3)
    y = luma(blocks)  # (N, 16)
    sets = []

    def save(name, fmt, words):
        words.astype('<u4').tofile(os.path.join(out_dir, name + '.bin'))
        sets.append((name, fmt))

    save('bc1', 'bc1', bc1_color(blocks))
    save('bc1a', 'bc1', bc1_color(blocks, transparent=y < 48.0))
    alpha = np.clip(y * 1.6 - 60.0, 0, 255)  # soft edges, flat 0 and 255 areas
    bc3_alpha = bc4(alpha)
    color4 = bc1_color(blocks, force_four=True)
    save('bc3', 'bc3', np.concatenate([bc3_alpha, color4], axis=1))
    a4 = np.clip(np.rint(alpha / 17.0), 0, 15).astype(np.uint64)
    a4bits = (a4 << (4 * np.arange(16, dtype=np.uint64))).sum(axis=1)
    bc2_alpha = np.stack([(a4bits & 0xffffffff), (a4bits >> 32)], axis=1).astype(np.uint32)
    save('bc2', 'bc2', np.concatenate([bc2_alpha, color4], axis=1))
    save('bc4', 'bc4', bc4(y))
    save('bc4s', 'bc4s', bc4(y - 128.0, signed=True))
    # A normal map from the luminance as a height field.
    lum = luma(rgb)
    dx = np.gradient(lum, axis=1) / 32.0
    dy = np.gradient(lum, axis=0) / 32.0
    nz = 1.0 / np.sqrt(1.0 + dx * dx + dy * dy)
    nrm = np.stack([-dx * nz, -dy * nz], axis=-1)  # -1..1
    nb = to_blocks(nrm)
    save('bc5', 'bc5', np.concatenate([bc4((nb[:, :, 0] + 1) * 127.5), bc4((nb[:, :, 1] + 1) * 127.5)], axis=1))
    save('bc5s', 'bc5s', np.concatenate([bc4(nb[:, :, 0] * 127, True), bc4(nb[:, :, 1] * 127, True)], axis=1))
    rgba = np.concatenate([blocks, np.where(np.arange(blocks.shape[0])[:, None, None] % 2 == 0,
                                            255.0, alpha[:, :, None])], axis=2)
    save('bc7', 'bc7', bc7_mode6(rgba))

    rng = np.random.default_rng(20261208)
    n = blocks.shape[0]
    save('bc1r', 'bc1', rng.integers(0, 2 ** 32, size=(n, 2), dtype=np.uint64).astype(np.uint32))
    save('bc3r', 'bc3', rng.integers(0, 2 ** 32, size=(n, 4), dtype=np.uint64).astype(np.uint32))
    save('bc4r', 'bc4', rng.integers(0, 2 ** 32, size=(n, 2), dtype=np.uint64).astype(np.uint32))
    save('bc5r', 'bc5s', rng.integers(0, 2 ** 32, size=(n, 4), dtype=np.uint64).astype(np.uint32))
    r7 = rng.integers(0, 2 ** 32, size=(n, 4), dtype=np.uint64)
    mode = np.arange(n) % 8
    low = r7[:, 0] & np.uint64(0xffffff00)
    # Byte 0: the mode's bit set, the bits below it clear, random bits above it.
    mode_bit = np.uint64(1) << mode.astype(np.uint64)
    byte0 = (rng.integers(0, 256, size=n).astype(np.uint64) & ~((mode_bit << np.uint64(1)) - np.uint64(1))) | mode_bit
    byte0[::997] = 0  # reserved
    r7[:, 0] = low | byte0
    save('bc7r', 'bc7', r7.astype(np.uint32))

    with open(os.path.join(out_dir, 'sets.txt'), 'w') as f:
        for name, fmt in sets:
            f.write('%s %s %d %d\n' % (name, fmt, SIZE, SIZE))
    print('wrote', ', '.join(name for name, _ in sets), 'to', out_dir)


if __name__ == '__main__':
    main()
