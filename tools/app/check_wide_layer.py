"""Checks the app's "Layar lebar" patch layer (B4S, 2026-12-08, agent WIDEFEX; docs/research/widescreen-fex-2026-12-08.md).

The app makes the layer itself for the phone's screen (AppFiles.widePatch(w, h), laid over the preset's file by
AppFiles.patchLayers / layerPatches). This script:

  1. compares AppFiles.widePatch with tools/bbprobe/make_patches.py --wide-layer, byte for byte, for every size given
     (the Java method is cut out of AppFiles.java and run with the JDK's javac/java; --java-home or JAVA_HOME);
  2. checks that only the render size writes (the three sRender setup functions, run once at start) differ between the
     sizes: the code bytes of the per-frame functions are the same for every W x H, so one module variant each serves
     every phone (B4S, 2026-12-11: since --hud-proj-viewport the layer has no HUD design width float any more, 13 writes;
     docs/research/splitscreen-gauges-2026-12-11.md);
  3. with --layered DIR: writes the files the app would load (preset [+ patches-noshadow.bin] + wide layer +
     patches-cheats.bin + patches-litehud.bin, for each preset of the size's height) and, with --module, runs
     tools/bbprobe/check_patches.py on them and on the bundled files, and requires the three per-frame functions the layer changes (0x1d8bc0,
     0xaea780, 0xb394e0) to run natively in every layered file, and (B4S, 2026-12-09, --gui-center) the anchor points
     0xaec2d0 to have a native variant: the GUI scale's lift calls it directly, so without one the menus stay at the left;
  4. with --lift-inputs DIR: writes each preset with the layer minus its render size writes, the --patches files a
     module lift needs to hold the per-frame variants (size-free: the sRender setup functions keep the preset's bytes).
  B4S, 2026-12-10 (plan 1.2 Q4, docs/research/wide-tier-2026-12-10.md): --tier lower pairs each size in 3. with the presets
  one tier above its height, as AppFiles.wideTier does for "Resolusi layar lebar" Lebih ringan or env.txt
  B4S_WIDE_TIER=lower (Seimbang + 1060x480).
  B4S, 2026-12-10 (owner's 2K decisions, docs/research/res-2k-2026-12-10.md section 15): compares AppFiles.menuResPatch with
  make_patches.py --menu-res-layer; in 3. the 2K file (made without --menu-res) gets that layer after the wide one, as
  AppFiles.patchLayers does (menuResLayer), and every layered file must end with the menus' scene texture following the
  render size (the --menu-res code at 0xd5230b), so no wide stack shows the 16:9 menu background stretched.

    python -I tools/app/check_wide_layer.py <game dir> [--sizes 1060x480,1560x720,800x360,1120x540]
        [--java-home E:/Installers/andr/jbr] [--layered DIR --boot build/out/boot-linked.bin --module librecomp.so]
        [--tier same|lower] [--lift-inputs DIR]

Exit status 1 when the two makers differ, a code byte depends on the size, check_patches fails or a per-frame
function would run under FEX.
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
APPFILES = REPO / 'app/src/main/java/io/github/dezer04/b4s/AppFiles.java'
BOOT_ASSETS = REPO / 'app/src/main/assets/boot'
MAKE_PATCHES = REPO / 'tools/bbprobe/make_patches.py'
CHECK_PATCHES = REPO / 'tools/bbprobe/check_patches.py'
# The size writes: everything else in the layer must be the same bytes for every size (B4S, 2026-12-11: the design width
# slot 0x1063e4c of 1.1.1-dev is gone, --hud-proj-viewport's block reads the viewport's region instead).
SIZE_DEPENDENT = {0xdbc322, 0xdbc32d, 0xdbc362, 0xdbcbeb, 0xdbd21d, 0xdbd227, 0xdbd28a, 0xdbd294}
RENDER_SIZE_WRITES = SIZE_DEPENDENT
# The functions the layer's code writes land in, run every frame: the GUI scale, the HUD projection, uMotionCamera's
# projection. With --module each layered file must have all three native (the HUD projection's block since 2026-12-11:
# g_1d8bc0_p91579c9b, modules 16c8326d v8.2 / 29c84551 ARMv8.0).
PER_FRAME = (0x1d8bc0, 0xaea780, 0xb394e0)
# B4S, 2026-12-09 (--gui-center, docs/research/widescreen-2026-12-08.md section 14): cGUI's anchor points, run only when a
# layout's screen rect changes, but called straight from the GUI scale's lifts (3 B/BL in the module): a module without its
# variant keeps the old anchors there (menus at the left), so it must be native too.
NEEDS_VARIANT = (0xaec2d0,)
# AppFiles.baseRenderSize: a preset file's height from its name.
# B4S, 2026-12-10 (agent RES2K): the 1080p and 2K presets (AppFiles.RENDER_TIERS' 1080 and 1440).
HEIGHT_TAGS = (('270p', 280), ('360p', 360), ('480p', 480), ('540p', 540), ('720p', 720), ('1080p', 1080),
               ('1440p', 1440))
NO_SHADOW, CHEATS = 'patches-noshadow.bin', 'patches-cheats.bin'
LITE_HUD = 'patches-litehud.bin'  # B4S, 2026-12-09: after the cheats, as AppFiles.patchLayers
# B4S, 2026-12-10: AppFiles.menuResLayer: the preset file without --menu-res that takes the menu layer with Layar lebar (2K),
# and where the --menu-res write lands (rSceneTexture's load 0xd522b0).
MENU_RES_PRESETS = ('patches-1440p.bin',)
MENU_RES_AT = 0xd5230b


def read_patches(data):
    magic = data[:8]
    base, count = struct.unpack_from('<QQ', data, 8)
    pos, writes = 24, []
    for _ in range(count):
        off, n = struct.unpack_from('<QQ', data, pos)
        writes.append((off, data[pos + 16:pos + 16 + n]))
        pos += 16 + n
    if pos != len(data):
        raise SystemExit('trailing bytes in a patch file')
    return magic, base, writes


def layer(files):
    """AppFiles.layerPatches: the first file's magic, one base, the counts added, the bodies one after the other."""
    heads = [read_patches(d) for d in files]
    if len({b for _, b, _ in heads}) != 1:
        raise SystemExit('patch files with different bases')
    return (files[0][:8] + struct.pack('<QQ', heads[0][1], sum(len(w) for _, _, w in heads)) +
            b''.join(d[24:] for d in files))


def java_method(src, signature):
    """The source of one method of AppFiles.java, from its signature to its closing brace."""
    start = src.index(signature)
    depth, k = 0, src.index('{', start)
    for k in range(k, len(src)):
        depth += {'{': 1, '}': -1}.get(src[k], 0)
        if depth == 0:
            return src[start:k + 1]
    raise SystemExit(f'{signature}: no closing brace')


def java_layers(sizes, java_home):
    """{size: AppFiles.widePatch(w, h) bytes}, run on the PC; 'menures': AppFiles.menuResPatch() (B4S, 2026-12-10)."""
    src = APPFILES.read_text(encoding='utf-8')
    body = '\n'.join(java_method(src, s) for s in ('static byte[] widePatch(int w, int h)', 'static byte[] menuResPatch()',
                                                    'private static byte[] hex(String s)'))
    main = ('public static void main(String[] a) {\n'
            '    for (String s : a) {\n'
            '        final StringBuilder o = new StringBuilder(s).append(\' \');\n'
            '        if (s.equals("menures")) {\n'
            '            for (byte x : menuResPatch()) o.append(String.format("%02x", x));\n'
            '            System.out.println(o);\n'
            '            continue;\n'
            '        }\n'
            '        final String[] wh = s.split("x");\n'
            '        for (byte x : widePatch(Integer.parseInt(wh[0]), Integer.parseInt(wh[1]))) o.append(String.format("%02x", x));\n'
            '        System.out.println(o);\n'
            '    }\n'
            '}\n')
    bin_dir = Path(java_home) / 'bin' if java_home else None
    javac = str(bin_dir / 'javac') if bin_dir else 'javac'
    java = str(bin_dir / 'java') if bin_dir else 'java'
    with tempfile.TemporaryDirectory() as tmp:
        (Path(tmp) / 'WideCheck.java').write_text(
            'import java.nio.charset.StandardCharsets;\n\npublic class WideCheck {\n' + body + '\n\n' + main + '}\n',
            encoding='utf-8')
        subprocess.run([javac, '-encoding', 'UTF-8', '-d', tmp, str(Path(tmp) / 'WideCheck.java')], check=True)
        out = subprocess.run([java, '-cp', tmp, 'WideCheck', *sizes], check=True, capture_output=True, text=True).stdout
    return {line.split()[0]: bytes.fromhex(line.split()[1]) for line in out.splitlines() if line.strip()}


def python_layer(game, size, pc_repo):
    """make_patches.py --wide-layer for one size."""
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / 'wide.bin'
        cmd = [sys.executable, '-I', str(MAKE_PATCHES), game, str(out), '--resolution', size, '--wide-layer']
        if pc_repo:
            cmd += ['--pc-repo', pc_repo]
        subprocess.run(cmd, check=True, capture_output=True)
        return out.read_bytes()


def python_menu_layer(game, pc_repo):
    """make_patches.py --menu-res-layer (B4S, 2026-12-10)."""
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / 'menures.bin'
        cmd = [sys.executable, '-I', str(MAKE_PATCHES), game, str(out), '--menu-res-layer']
        if pc_repo:
            cmd += ['--pc-repo', pc_repo]
        subprocess.run(cmd, check=True, capture_output=True)
        return out.read_bytes()


def wide_height(height, tier):
    """AppFiles.wideTier: the height Layar lebar starts from, the preset's or with tier 'lower' the next one below it."""
    below = [h for _, h in HEIGHT_TAGS if h < height]
    return max(below) if tier == 'lower' and below else height


def preset_files():
    """AppFiles.PRESET_FILES with a size (Kustom left out) and their heights (AppFiles.baseRenderSize)."""
    src = APPFILES.read_text(encoding='utf-8')
    block = re.search(r'static final String\[\] PRESET_FILES = \{(.*?)\};', src, re.S).group(1)
    names = re.findall(r'"([^"]+)"', block)
    return {n: next(h for tag, h in HEIGHT_TAGS if tag in n) for n in names if any(t in n for t, _ in HEIGHT_TAGS)}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game')
    ap.add_argument('--sizes', default='1060x480,1560x720,800x360,1120x540,1200x540,620x280')
    ap.add_argument('--java-home', default=os.environ.get('JAVA_HOME') or
                    ('E:/Installers/andr/jbr' if Path('E:/Installers/andr/jbr').is_dir() else None))
    ap.add_argument('--pc-repo', help='make_patches.py --pc-repo (krixsan\'s PC port clone)')
    ap.add_argument('--layered', help='folder for the layered files the app would load')
    ap.add_argument('--boot', default=str(REPO / 'build/out/boot-linked.bin'))
    ap.add_argument('--module', help='librecomp.so: check_patches.py --module on the layered and the bundled files')
    ap.add_argument('--tier', choices=('same', 'lower'), default='same',
                    help='with --layered: the presets each size goes over (AppFiles.wideTier, env.txt B4S_WIDE_TIER)')
    ap.add_argument('--lift-inputs', help='folder for the module lift inputs (each preset + the layer minus the sizes)')
    a = ap.parse_args()

    sizes = [s.strip() for s in a.sizes.split(',') if s.strip()]
    ok = True
    java = java_layers(sizes + ['menures'], a.java_home)
    menu_layer = python_menu_layer(a.game, a.pc_repo)
    same = java.get('menures') == menu_layer
    ok &= same
    menu_code = read_patches(menu_layer)[2]
    ok &= [o for o, _ in menu_code] == [MENU_RES_AT]
    print(f'AppFiles.menuResPatch {len(java.get("menures", b""))} B, make_patches --menu-res-layer {len(menu_layer)} B '
          f'({", ".join(f"{o:#x}+{len(d)}" for o, d in menu_code)}): {"identical" if same else "DIFFERENT"}')
    layers = {}
    for size in sizes:
        py = python_layer(a.game, size, a.pc_repo)
        layers[size] = py
        same = java.get(size) == py
        ok &= same
        print(f'{size}: AppFiles.widePatch {len(java.get(size, b""))} B, make_patches --wide-layer {len(py)} B: '
              f'{"identical" if same else "DIFFERENT"}')

    # The code bytes must not depend on the size.
    per_size = {s: read_patches(d)[2] for s, d in layers.items()}
    first = sizes[0]
    for size in sizes[1:]:
        a_w, b_w = per_size[first], per_size[size]
        if [o for o, _ in a_w] != [o for o, _ in b_w]:
            print(f'{size}: other write offsets than {first}')
            ok = False
            continue
        varying = sorted(o for (o, x), (_, y) in zip(a_w, b_w) if x != y)
        bad = [o for o in varying if o not in SIZE_DEPENDENT]
        ok &= not bad
        print(f'{size} vs {first}: {len(varying)} writes differ ({", ".join(hex(o) for o in varying)})'
              + (f'; SIZE-DEPENDENT CODE: {", ".join(hex(o) for o in bad)}' if bad else '; code writes identical'))

    presets = preset_files()
    bundled = {p.name: p.read_bytes() for p in sorted(BOOT_ASSETS.glob('patches-*.bin'))}
    if a.lift_inputs:
        out = Path(a.lift_inputs)
        out.mkdir(parents=True, exist_ok=True)
        magic, base, w = read_patches(layers[first])
        code = [(o, d) for o, d in w if o not in RENDER_SIZE_WRITES]
        code_layer = magic + struct.pack('<QQ', base, len(code)) + b''.join(
            struct.pack('<QQ', o, len(d)) + d for o, d in code)
        for name in presets:
            f = out / (name[:-4] + '+widecode.bin')
            f.write_bytes(layer([bundled[name], code_layer]))
            print(f'lift input {f.name}: {len(read_patches(f.read_bytes())[2])} writes')
    if a.layered:
        out = Path(a.layered)
        out.mkdir(parents=True, exist_ok=True)
        made, stretched = [], 0
        for size in sizes:
            h = int(size.split('x')[1])
            for name, ph in presets.items():
                if wide_height(ph, a.tier) != h:
                    continue
                menu = [menu_layer] if name in MENU_RES_PRESETS else []  # AppFiles.menuResLayer
                for shadows in (True, False):
                    files = ([bundled[name]] + ([] if shadows else [bundled[NO_SHADOW]]) + [layers[size]] + menu
                             + [bundled[CHEATS], bundled[LITE_HUD]])
                    stem = (name[:-4] + ('' if shadows else '+noshadow') + f'+wide-{size}' + ('+menures' if menu else '')
                            + '+cheats+litehud')
                    f = out / (stem + '.bin')
                    data = layer(files)
                    f.write_bytes(data)
                    made.append(f)
                    # B4S, 2026-12-10: the menus' scene texture follows the (wide) render size in every wide stack.
                    final = dict(read_patches(data)[2])
                    if final.get(MENU_RES_AT) != menu_code[0][1]:
                        stretched += 1
                        print(f'{f.name}: NO --menu-res write at {MENU_RES_AT:#x}: the 16:9 menu background would be stretched')
        ok &= not stretched
        print(f'{len(made)} layered files in {out}: the menu scene texture follows the render size in '
              + ('every one' if not stretched else f'{len(made) - stretched} (NOT in {stretched})'))
        if a.module:
            sys.stdout.flush()
            r = subprocess.run([sys.executable, '-I', str(CHECK_PATCHES), a.boot,
                                *map(str, made), *(str(BOOT_ASSETS / n) for n in bundled), '--module', a.module])
            ok &= r.returncode == 0
            # The point of the module variants: the per-frame functions the layer changes run natively.
            sys.path.insert(0, str(CHECK_PATCHES.parent))
            import check_patches  # noqa: E402
            _, _, image = check_patches.boot_image(a.boot)
            tables = check_patches.module_tables(a.module)
            for f in made:
                native, fex, bypass, _ = check_patches.module_check(*tables, image, read_patches(f.read_bytes())[2])
                slow = [x for x in PER_FRAME + NEEDS_VARIANT if x not in native]
                ok &= not slow
                print(f'{f.name}: per-frame {", ".join(hex(x) for x in PER_FRAME)} and anchors '
                      f'{", ".join(hex(x) for x in NEEDS_VARIANT)}: '
                      + (f'NOT NATIVE {", ".join(hex(x) for x in slow)}' if slow else 'native')
                      + f'; under FEX: {", ".join(hex(x) for x in fex + bypass) or "none"}')
    print('OK' if ok else 'FAILED')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
