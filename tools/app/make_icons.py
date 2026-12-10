"""The app's icons from the owner's logo (B4S, 2026-12-11, agent LOGO; docs/research/launcher-ux-2026-12-10.md §6): the
kabuto with the mitsudomoe crest, the project's own logo, made by the owner (logo-normal.png, logo-lite.png: 1254 px on a
flat background; Lite's carries a "lite" banner). The sources stay outside the repository; this writes what the APK carries:

  res/mipmap-{m,h,xh,xxh,xxxh}dpi/ic_launcher_foreground.webp   the adaptive icon's 108 dp foreground (108 .. 432 px)
  res/mipmap-{m,h,xh,xxh,xxxh}dpi/ic_launcher_monochrome.webp   its Android 13 themed-icon layer (alpha only)
  res/drawable-{xxh,xxxh}dpi/b4s_emblem.webp                    the emblem alone, 84 dp (252, 336 px) (Ui.emblem)

into app/src/main/res (normal) and app/src/lite/res (Lite), all lossless WebP. The adaptive icon's background is the logo's
own flat colour (@color/ic_launcher_background in each edition's values/colors.xml); the colours found are printed.

  1. The background: the median of an 8 px border, made transparent by a flood fill from the image's edges over the pixels
     within 0.4 of the way from it to the emblem's dark outline (sampled 3-4 px inside the first fill), so nothing inside
     the outline is reached. Within 3 px of that edge alpha follows the distance from the background colour and the colour
     is unmixed from it: no dark fringe of the old background.
  2. The safe zone: the emblem's smallest enclosing circle (pixels at alpha >= 0.1, horn tips and Lite's banner included)
     is centred in the 108 dp layer with a 33 dp radius, the 66 dp circle that every launcher mask (circle, squircle,
     rounded square, teardrop) leaves whole. The in-app emblem is the square around the same circle.
  3. The monochrome layer: the emblem's coloured parts (gold and red, brightest channel >= 50) as one silhouette, its dark
     outline and the helmet's dark bowl cut out (opened by 2 px, so noise and hairlines go), the mitsudomoe kept.

    python -I tools/app/make_icons.py [--src F:/basara_work/B4S-logo] [--preview <folder>]

--preview also writes each edition's icon as launchers draw it (48 dp at 1x and 3x under the circle, squircle and
rounded-square masks, and themed) as PNGs into <folder>, outside the repository. Needs Pillow (with WebP) and numpy. After
a change, tools/app/check_no_game_art.py's ALLOW takes the sha256 printed here.
"""
import argparse
import hashlib
import math
import random
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

REPO = Path(__file__).resolve().parents[2]
EDITIONS = {'normal': ('logo-normal.png', REPO / 'app/src/main/res'), 'lite': ('logo-lite.png', REPO / 'app/src/lite/res')}
DENSITIES = {'mdpi': 1, 'hdpi': 1.5, 'xhdpi': 2, 'xxhdpi': 3, 'xxxhdpi': 4}
LAYER_DP, SAFE_DP = 108, 33           # the adaptive icon's layer and its safe circle's radius
EMBLEM_DP, EMBLEM_DENSITIES = 84, ('xxhdpi', 'xxxhdpi')


def dilate(m):
    o = m.copy()
    o[1:] |= m[:-1]
    o[:-1] |= m[1:]
    o[:, 1:] |= m[:, :-1]
    o[:, :-1] |= m[:, 1:]
    return o


def erode(m):
    return ~dilate(~m)


def flood(cand):
    """The pixels of `cand` connected (4-way) to the image's edges."""
    cur = np.zeros_like(cand)
    cur[0, :], cur[-1, :], cur[:, 0], cur[:, -1] = cand[0, :], cand[-1, :], cand[:, 0], cand[:, -1]
    while True:
        nxt = cur
        for _ in range(16):
            nxt = dilate(nxt) & cand
        if (nxt == cur).all():
            return cur
        cur = nxt


def matte(path):
    """The logo with its background made transparent: float RGB (straight), alpha 0..1, the background colour."""
    rgb = np.asarray(Image.open(path).convert('RGB')).astype(np.float64)
    border = np.concatenate([rgb[:8].reshape(-1, 3), rgb[-8:].reshape(-1, 3), rgb[:, :8].reshape(-1, 3), rgb[:, -8:].reshape(-1, 3)])
    bg = np.median(border, 0)
    dist = np.sqrt(((rgb - bg) ** 2).sum(2))
    noise = np.percentile(np.sqrt(((border - bg) ** 2).sum(1)), 99.9)
    # The outline's colour: 3-4 px inside a first, tight fill.
    first = flood(dist <= 2 * noise + 4)
    rings, grown = [], first
    for _ in range(4):
        nxt = dilate(grown)
        rings.append(nxt & ~grown)
        grown = nxt
    outline = np.median(rgb[rings[2] | rings[3]], 0)
    span = float(np.linalg.norm(outline - bg))
    out = flood(dist <= 0.4 * span)
    near, far = out.copy(), ~out
    for _ in range(3):
        near, far = dilate(near), dilate(far)
    band = near & far
    alpha = np.where(out, 0.0, 1.0)
    soft = np.clip((dist - noise) / (0.85 * span - noise), 0, 1)
    alpha[band] = soft[band]
    part = (alpha > 0) & (alpha < 1)
    rgb[part] = np.clip(bg + (rgb[part] - bg) / alpha[part][:, None], 0, 255)
    inside = (dist <= 0.4 * span) & ~out
    return rgb, alpha, bg, {'outline': outline, 'span': span, 'noise': noise, 'cleared': int(out.sum()),
                            'kept_bg_coloured': int(inside.sum())}


def hull(points):
    pts = sorted(set(points))
    if len(pts) < 3:
        return pts

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])
    lower, upper = [], []
    for p in pts:
        while len(lower) >= 2 and cross(lower[-2], lower[-1], p) <= 0:
            lower.pop()
        lower.append(p)
    for p in reversed(pts):
        while len(upper) >= 2 and cross(upper[-2], upper[-1], p) <= 0:
            upper.pop()
        upper.append(p)
    return lower[:-1] + upper[:-1]


def enclosing_circle(mask):
    """The smallest circle around the mask's pixels (their corners): (cx, cy, r) in pixels."""
    ys, xs = np.nonzero(mask)
    pts = []
    for y in np.unique(ys):
        row = xs[ys == y]
        for x in (row.min(), row.max() + 1):
            pts += [(float(x), float(y)), (float(x), float(y + 1))]
    pts = hull(pts)
    random.Random(0).shuffle(pts)

    def inside(c, p):
        return c is not None and math.hypot(p[0] - c[0], p[1] - c[1]) <= c[2] + 1e-7

    def two(a, b):
        return ((a[0] + b[0]) / 2, (a[1] + b[1]) / 2, math.hypot(a[0] - b[0], a[1] - b[1]) / 2)

    def three(a, b, c):
        d = 2 * (a[0] * (b[1] - c[1]) + b[0] * (c[1] - a[1]) + c[0] * (a[1] - b[1]))
        if abs(d) < 1e-12:
            return max((two(a, b), two(a, c), two(b, c)), key=lambda k: k[2])
        ux = ((a[0] ** 2 + a[1] ** 2) * (b[1] - c[1]) + (b[0] ** 2 + b[1] ** 2) * (c[1] - a[1]) + (c[0] ** 2 + c[1] ** 2) * (a[1] - b[1])) / d
        uy = ((a[0] ** 2 + a[1] ** 2) * (c[0] - b[0]) + (b[0] ** 2 + b[1] ** 2) * (a[0] - c[0]) + (c[0] ** 2 + c[1] ** 2) * (b[0] - a[0])) / d
        return ux, uy, math.hypot(a[0] - ux, a[1] - uy)
    c = None
    for i, p in enumerate(pts):
        if inside(c, p):
            continue
        c = (p[0], p[1], 0.0)
        for j in range(i):
            if inside(c, pts[j]):
                continue
            c = two(p, pts[j])
            for k in range(j):
                if not inside(c, pts[k]):
                    c = three(p, pts[j], pts[k])
    return c


def monochrome(rgb, alpha):
    """The themed-icon silhouette's alpha: the coloured parts, the dark outline and bowl cut out."""
    solid = alpha > 0.5
    dark = (rgb.max(2) < 50) & solid
    for _ in range(2):
        dark = erode(dark)
    for _ in range(2):
        dark = dilate(dark)
    light = solid & ~dark
    for _ in range(2):
        light = erode(light)
    for _ in range(2):
        light = dilate(light)
    soft = np.asarray(Image.fromarray((light * 255).astype(np.uint8), 'L').filter(ImageFilter.GaussianBlur(1.0)))
    return soft.astype(np.float64) / 255 * alpha


def scaled(planes, box, size):
    """Premultiplied 0..1 planes (alpha last) cut to `box` (source pixels, may leave the image), resized to size x size."""
    x0, y0, x1, y1 = box
    h, w = planes[0].shape
    pad = int(math.ceil(max(0, -x0, -y0, x1 - w, y1 - h))) + 4
    out = []
    for p in planes:
        big = np.zeros((h + 2 * pad, w + 2 * pad), np.float32)
        big[pad:pad + h, pad:pad + w] = p
        im = Image.fromarray(big, 'F').resize((size, size), Image.LANCZOS, box=(x0 + pad, y0 + pad, x1 + pad, y1 + pad))
        out.append(np.asarray(im).astype(np.float64))
    a = np.clip(out[-1], 0, 1)
    return [np.clip(c, 0, a) for c in out[:-1]] + [a]


def to_rgba(planes):
    *rgb, a = planes
    safe = np.where(a > 0, a, 1)
    px = np.dstack([np.clip(c / safe, 0, 1) * 255 for c in rgb] + [a * 255])
    return Image.fromarray(px.round().astype(np.uint8), 'RGBA')


def save_webp(img, path):
    path.parent.mkdir(parents=True, exist_ok=True)
    img.save(path, 'WEBP', lossless=True, quality=100, method=6)
    return path


# --- previews (outside the repository) --------------------------------------------------------------------------------

def bezier_path(d, size):
    """An AOSP icon-mask path (100 x 100 viewport, M/L/C/Z only) as a polygon at `size`."""
    tok = d.replace(',', ' ').replace('M', ' M ').replace('L', ' L ').replace('C', ' C ').replace('Z', ' Z ').split()
    poly, i, cur, cmd = [], 0, (0, 0), None
    while i < len(tok):
        if tok[i] in 'MLCZ':
            cmd = tok[i]
            i += 1
            if cmd == 'Z':
                continue
        if cmd in 'ML':
            cur = (float(tok[i]), float(tok[i + 1]))
            poly.append(cur)
            i += 2
        elif cmd == 'C':
            p1, p2, p3 = [(float(tok[i + 2 * k]), float(tok[i + 2 * k + 1])) for k in range(3)]
            for t in np.linspace(0, 1, 33)[1:]:
                u = 1 - t
                poly.append((u ** 3 * cur[0] + 3 * u * u * t * p1[0] + 3 * u * t * t * p2[0] + t ** 3 * p3[0],
                             u ** 3 * cur[1] + 3 * u * u * t * p1[1] + 3 * u * t * t * p2[1] + t ** 3 * p3[1]))
            cur = p3
            i += 6
    return [(x * size / 100, y * size / 100) for x, y in poly]


MASKS = {  # AOSP's icon shape overlays (frameworks/base/packages/overlays/IconShape*Overlay)
    'circle': None,
    'squircle': 'M50,0 C10,0 0,10 0,50 C0,90 10,100 50,100 C90,100 100,90 100,50 C100,10 90,0 50,0 Z',
    'rounded': 'M50,0 L88,0 C94.4,0 100,5.4 100,12 L100,88 C100,94.6 94.6,100 88,100 L12,100 C5.4,100 0,94.6 0,88 '
               'L0,12 C0,5.4 5.4,0 12,0 L50,0 Z',
}


def mask_image(shape, size, ss=8):
    big = Image.new('L', (size * ss, size * ss), 0)
    draw = ImageDraw.Draw(big)
    if MASKS[shape] is None:
        draw.ellipse((0, 0, size * ss - 1, size * ss - 1), fill=255)
    else:
        draw.polygon(bezier_path(MASKS[shape], size * ss), fill=255)
    return big.resize((size, size), Image.LANCZOS)


def preview(name, fg, mono, bg, out):
    """48 dp icons at 1x and 3x: the 108 dp layer shown at 72 dp, its centre 48 dp under each mask; themed too."""
    files = []
    bgc = tuple(int(round(v)) for v in bg)
    for scale in (1, 3):
        layer = 72 * scale
        crop = ((layer - 48 * scale) // 2, (layer - 48 * scale) // 2, (layer + 48 * scale) // 2, (layer + 48 * scale) // 2)
        full = Image.new('RGBA', (layer, layer), bgc + (255,))
        full.alpha_composite(fg.resize((layer, layer), Image.LANCZOS))
        icon = full.crop(crop)
        mo = mono.getchannel('A').resize((layer, layer), Image.LANCZOS).crop(crop)
        themed = Image.new('RGBA', icon.size, (0xD7, 0xE8, 0xCD, 255))  # a Material You light tone
        themed.paste(Image.new('RGBA', icon.size, (0x1F, 0x35, 0x1E, 255)), (0, 0), mo)
        for shape in MASKS:
            m = mask_image(shape, 48 * scale)
            for kind, src in (('', icon), ('-themed', themed)):
                img = Image.new('RGBA', icon.size, (0, 0, 0, 0))
                img.paste(src, (0, 0), m)
                p = out / f'{name}-{shape}{kind}-{scale}x.png'
                img.save(p)
                files.append(p)
    return files


def sheet(out, names):
    """All previews on a light and a dark wallpaper, 3x as drawn and 1x enlarged 3x (nearest), for a quick look."""
    shapes = list(MASKS)
    cell = 144 + 24
    img = Image.new('RGBA', (cell * len(shapes) * 2 + 24, (cell * 2 + 12) * len(names) * 2 + 24), (0, 0, 0, 0))
    y = 12
    for wall in ((0xEE, 0xEA, 0xE6, 255), (0x16, 0x14, 0x18, 255)):
        for name in names:
            row = Image.new('RGBA', (img.width, cell * 2), wall)
            for i, shape in enumerate(shapes):
                for j, (kind, scale) in enumerate((('', 3), ('', 1), ('-themed', 3), ('-themed', 1))):
                    p = Image.open(out / f'{name}-{shape}{kind}-{scale}x.png')
                    if scale == 1:
                        p = p.resize((144, 144), Image.NEAREST)
                    col, line = (i * 2 + j % 2), j // 2
                    row.alpha_composite(p, (12 + col * cell, 12 + line * cell))
            img.paste(row, (0, y))
            y += cell * 2 + 12
    img.save(out / 'sheet.png')
    return out / 'sheet.png'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--src', default='F:/basara_work/B4S-logo')
    ap.add_argument('--preview')
    a = ap.parse_args()
    written = []
    for name, (file, res) in EDITIONS.items():
        src = Path(a.src) / file
        rgb, alpha, bg, info = matte(src)
        cx, cy, r = enclosing_circle(alpha >= 0.1)
        hexed = lambda c: '#' + ''.join(f'{int(round(v)):02X}' for v in c)
        print(f'{name}: {src.name} sha256 {hashlib.sha256(src.read_bytes()).hexdigest()[:8]}; background {hexed(bg)};'
              f' outline {hexed(info["outline"])}, cleared {info["cleared"]} px (tolerance {0.4 * info["span"]:.1f}),'
              f' {info["kept_bg_coloured"]} background-coloured px inside kept')
        ys, xs = np.nonzero(alpha >= 0.1)
        w, h, scale = xs.max() - xs.min() + 1, ys.max() - ys.min() + 1, SAFE_DP / r
        print(f'  emblem {w} x {h} px, enclosing circle r {r:.1f} at ({cx:.1f}, {cy:.1f}); in the layer: {scale * w:.1f} x'
              f' {scale * h:.1f} dp, content scale {SAFE_DP * 2 / LAYER_DP:.3f} of the layer ({2 * SAFE_DP} of {LAYER_DP} dp)')
        mono = monochrome(rgb, alpha)
        planes = [rgb[..., k] / 255 * alpha for k in range(3)] + [alpha]
        half = r * (LAYER_DP / 2) / SAFE_DP
        layer_box = (cx - half, cy - half, cx + half, cy + half)
        for dens, k in DENSITIES.items():
            size = int(round(LAYER_DP * k))
            fg = to_rgba(scaled(planes, layer_box, size))
            # The safe zone, checked at the size drawn (the resampling's faint spill, alpha < 0.1, aside).
            fa = np.asarray(fg)[..., 3]
            yy, xx = np.nonzero(fa >= 26)
            reach = np.sqrt((xx + 0.5 - size / 2) ** 2 + (yy + 0.5 - size / 2) ** 2).max() / k
            assert reach <= SAFE_DP + 0.5, (name, dens, reach)
            written.append(save_webp(fg, res / f'mipmap-{dens}/ic_launcher_foreground.webp'))
            m = scaled([mono], layer_box, size)[0]
            mimg = Image.new('RGBA', (size, size), (255, 255, 255, 0))
            mimg.putalpha(Image.fromarray((m * 255).round().astype(np.uint8), 'L'))
            written.append(save_webp(mimg, res / f'mipmap-{dens}/ic_launcher_monochrome.webp'))
            print(f'  {dens}: {size} px, farthest pixel (alpha >= 0.1) {reach:.2f} dp from the centre (safe: {SAFE_DP})')
            if dens == 'xxxhdpi':
                big_fg, big_mono = fg, mimg
        side = r * 1.02
        for dens in EMBLEM_DENSITIES:
            size = int(round(EMBLEM_DP * DENSITIES[dens]))
            em = to_rgba(scaled(planes, (cx - side, cy - side, cx + side, cy + side), size))
            written.append(save_webp(em, res / f'drawable-{dens}/b4s_emblem.webp'))
        if a.preview:
            out = Path(a.preview)
            out.mkdir(parents=True, exist_ok=True)
            preview(name, big_fg, big_mono, bg, out)
    if a.preview:
        print('preview:', sheet(Path(a.preview), list(EDITIONS)))
    print('written (for check_no_game_art.py ALLOW):')
    for p in written:
        print(f"    '{p.relative_to(REPO).as_posix()}':  # {p.stat().st_size} B")
        print(f"        '{hashlib.sha256(p.read_bytes()).hexdigest()}',")


if __name__ == '__main__':
    main()
