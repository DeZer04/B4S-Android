"""Checks the app's "Kualitas bayangan" patch layer (B4S, 2026-12-09, agent SHADOWRES; docs/research/shadow-quality-2026-12-09.md).

The app makes the layer itself (AppFiles.shadowPatch(size, bias)) and AppFiles.patchLayers lays it right after the preset's file
when the chosen size differs from the preset's own (or the caster bias is on), never with "Bayangan" off. This script:

  1. compares AppFiles.shadowPatch with tools/bbprobe/make_patches.py --shadow-layer, byte for byte, for 512, 1024 and 2048 with
     and without the bias (the Java method is cut out of AppFiles.java and run with the JDK's javac/java);
  2. writes the files the app would load: every preset of AppFiles.PRESET_FILES and every Kustom choice (PATCH_FILES, "no
     patch" included) x Kualitas bayangan (Otomatis, 512, 1024, 2048) x caster bias (off, on) x Layar lebar (off, on; the
     presets only, as AppFiles.wideSize) + Bayangan Mati, each with patches-cheats.bin and patches-litehud.bin, in
     AppFiles.patchLayers' order, and checks in each final image the shadow map size, the setter and the bias block;
  3. with --module: runs tools/bbprobe/check_patches.py on them (the loader's checks and the module's candidates) and
     requires the shadow functions the layer writes (constructor 0xb487f0, setter 0xb4a140, ShadowCast setup 0xb4b0d0) to run
     natively, and the layer to put no function under FEX that the same stack without it does not;
  4. checks that the layer's writes and the bias constants it reads (16 B each, read-only data) overlap no write of the
     "Layar lebar", cheats and "HUD minimal" layers, and of the preset files only at the two size sites;
  5. with --regen: makes the bundled preset files again with their make_patches.py commands (PRESET_COMMANDS) and compares
     them with app/src/main/assets/boot (byte for byte, or the same writes in another order).

    python -I tools/app/check_shadow_layer.py <game dir> [--java-home E:/Installers/andr/jbr]
        [--layered DIR] [--boot build/out/boot-linked.bin] [--module librecomp.so] [--regen]

Exit status 1 when the two makers differ, a final image is not what the choice asks for, a write overlaps, check_patches
fails, a shadow function would not run natively or a bundled preset file does not come out of its command.
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(REPO / 'tools/bbprobe'))
import check_wide_layer as wl  # noqa: E402  (read_patches, layer, java_method, preset_files, python_layer)
import check_patches  # noqa: E402

APPFILES = wl.APPFILES
BOOT_ASSETS = wl.BOOT_ASSETS
MAKE_PATCHES = wl.MAKE_PATCHES
CTOR_IMM, SETTER, BIAS_CODE, BIAS_LEN = 0xb48a12, 0xb4a151, 0xb4b21a, 41
BIAS_CONSTANT = {512: (0x109702c, 4.0), 1024: (0x1066130, 2.0)}
SHADOW_FUNCTIONS = {0xb487f0: 'constructor', 0xb4a140: 'size setter', 0xb4b0d0: 'ShadowCast setup'}
SIZES = (512, 1024, 2048)
CHOICES = (0, 512, 1024, 2048)  # AppFiles.SHADOW_QUALITY_SIZES (0: Otomatis, the preset's own)
# The wide size per preset height on a 2712x1220 screen (AppFiles.wideSize: height * 2712 / 1220 in whole 20 px tiles).
WIDE = {280: 620, 360: 800, 480: 1060, 540: 1200, 720: 1600, 1080: 2400, 1440: 3200}  # 1080, 1440: B4S, 2026-12-10
# The bundled preset files' make_patches.py commands (docs/research/graphics-presets.md, docs/release/CHECKLIST.md,
# docs/research/mali-lowend-2026-12-08.md; the water reflection at a quarter since 1.0).
_MAX = ['--water-reflection-quarter', '--motion-blur', 'off', '--skip-filters', 'dof,bokeh,bloom,godrays', '--menu-res',
        '--effect-cull-max', '6000', '--no-stage-fog', '--actor-lod-scale', '0.7']
PRESET_COMMANDS = {
    'patches-540p-shadow512.bin': ['--resolution', '540p', '--shadow-size', '512', '--menu-res'],
    'patches-540p-shadow512-mobile.bin': ['--resolution', '540p', '--shadow-size', '512', '--water-reflection-quarter',
                                          '--motion-blur', 'simple', '--menu-res'],
    'patches-480p-shadow512-mobile-max.bin': ['--resolution', '480p', '--shadow-size', '512', *_MAX, '--effect-volume',
                                              'medium', '--model-lod-scale', '0.7'],
    'patches-720p.bin': ['--resolution', '720p', '--menu-res'],
    'patches-1080p.bin': ['--resolution', '1080p', '--menu-res'],  # B4S, 2026-12-10 (agent RES2K)
    # B4S, 2026-12-10 (owner, res-2k-2026-12-10.md section 15): 2K without --menu-res (its menus keep the 1920x1080 scene
    # texture); with Layar lebar the app adds the menu layer (AppFiles.menuResLayer, the stacks below).
    'patches-1440p.bin': ['--resolution', '1440p'],
    'patches-360p-shadow512-mobile-max.bin': ['--resolution', '360p', '--shadow-size', '512', *_MAX, '--effect-volume', 'low',
                                              '--model-lod-scale', '0.5'],
    'patches-270p-shadow512-mobile-max.bin': ['--resolution', '270p', '--shadow-size', '512', *_MAX, '--effect-volume', 'low',
                                              '--model-lod-scale', '0.5'],
    # B4S, 2026-12-10 (agent LOWEND, docs/research/lowend-2026-12-10.md): Kentang, Ultra Ringan with effects culled at 30 m,
    # their LOD distances halved, no stage overlay planes and the stage models' LOD x0.35 (--effect-cull-max comes twice:
    # argparse keeps the last, 3000).
    'patches-270p-shadow512-kentang.bin': ['--resolution', '270p', '--shadow-size', '512', *_MAX, '--effect-volume', 'low',
                                           '--effect-cull-max', '3000', '--effect-lod-scale', '0.5', '--no-stage-image-filter',
                                           '--model-lod-scale', '0.35'],
    'patches-540p-shadow1024.bin': ['--resolution', '540p', '--shadow-size', '1024'],
    'patches-540p-views.bin': ['--resolution', '540p', '--scene-views'],
    'patches-540p.bin': ['--resolution', '540p'],
    'patches-480p.bin': ['--resolution', '480p'],
    'patches-noshadow.bin': ['--no-canary', '--shadow-size', '512', '--no-shadows'],
}


def appfiles_list(name):
    """The quoted names of an AppFiles String[] (PRESET_FILES, PATCH_FILES); null entries left out."""
    import re
    src = APPFILES.read_text(encoding='utf-8')
    block = re.search(r'static final String\[\] ' + name + r' = \{(.*?)\};', src, re.S).group(1)
    return re.findall(r'"([^"]*)"', block)


def preset_size(name):
    """AppFiles.presetShadowSize."""
    return 512 if 'shadow512' in name else 1024 if 'shadow1024' in name else 2048


def java_layers(specs, java_home):
    """{(size, bias): AppFiles.shadowPatch(size, bias) bytes}, run on the PC."""
    src = APPFILES.read_text(encoding='utf-8')
    body = '\n'.join(wl.java_method(src, s) for s in ('static byte[] shadowPatch(int size, boolean bias)',
                                                       'private static byte[] hex(String s)'))
    main = ('public static void main(String[] a) {\n'
            '    for (String s : a) {\n'
            '        final String[] sb = s.split(":");\n'
            '        final StringBuilder o = new StringBuilder(s).append(\' \');\n'
            '        for (byte x : shadowPatch(Integer.parseInt(sb[0]), sb[1].equals("1"))) o.append(String.format("%02x", x));\n'
            '        System.out.println(o);\n'
            '    }\n'
            '}\n')
    bin_dir = Path(java_home) / 'bin' if java_home else None
    javac = str(bin_dir / 'javac') if bin_dir else 'javac'
    java = str(bin_dir / 'java') if bin_dir else 'java'
    args = [f'{size}:{int(bias)}' for size, bias in specs]
    with tempfile.TemporaryDirectory() as tmp:
        (Path(tmp) / 'ShadowCheck.java').write_text(
            'import java.nio.charset.StandardCharsets;\n\npublic class ShadowCheck {\n' + body + '\n\n' + main + '}\n',
            encoding='utf-8')
        subprocess.run([javac, '-encoding', 'UTF-8', '-d', tmp, str(Path(tmp) / 'ShadowCheck.java')], check=True)
        out = subprocess.run([java, '-cp', tmp, 'ShadowCheck', *args], check=True, capture_output=True, text=True).stdout
    found = {}
    for line in out.splitlines():
        if line.strip():
            spec, data = line.split()
            size, bias = spec.split(':')
            found[(int(size), bias == '1')] = bytes.fromhex(data)
    return found


def make_patches(game, args, pc_repo):
    """make_patches.py <game> <out> args: the file's bytes."""
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / 'out.bin'
        cmd = [sys.executable, '-I', str(MAKE_PATCHES), game, str(out), *args]
        if pc_repo:
            cmd += ['--pc-repo', pc_repo]
        subprocess.run(cmd, check=True, capture_output=True)
        return out.read_bytes()


def python_layer(game, size, bias, pc_repo):
    return make_patches(game, ['--shadow-layer', '--shadow-size', str(size)]
                        + (['--shadow-bias-scale', 'both'] if bias else []), pc_repo)


def apply(image, writes):
    patched = bytearray(image)
    for off, data in writes:
        patched[off:off + len(data)] = data
    return patched


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game')
    ap.add_argument('--java-home', default=os.environ.get('JAVA_HOME') or
                    ('E:/Installers/andr/jbr' if Path('E:/Installers/andr/jbr').is_dir() else None))
    ap.add_argument('--pc-repo', help='make_patches.py --pc-repo (krixsan\'s PC port clone)')
    ap.add_argument('--layered', help='folder for the layered files the app would load')
    ap.add_argument('--boot', default=str(REPO / 'build/out/boot-linked.bin'))
    ap.add_argument('--module', help='librecomp.so: check_patches.py --module on the layered files, the shadow functions native')
    ap.add_argument('--regen', action='store_true', help='make the bundled preset files again and compare them')
    a = ap.parse_args()
    ok = True

    # 1. The two makers.
    specs = [(s, b) for s in SIZES for b in (False, True)]
    java = java_layers(specs, a.java_home)
    layers = {}
    for size, bias in specs:
        py = python_layer(a.game, size, bias and size < 2048, a.pc_repo)
        layers[(size, bias)] = py
        same = java.get((size, bias)) == py
        ok &= same
        print(f'shadowPatch({size}, {str(bias).lower()}): {len(java.get((size, bias), b""))} B, make_patches --shadow-layer '
              f'{len(py)} B ({len(wl.read_patches(py)[2])} writes): {"identical" if same else "DIFFERENT"}')

    segments, _, image = check_patches.boot_image(a.boot)
    original_setter = image[SETTER:SETTER + 6]
    original_bias = image[BIAS_CODE:BIAS_CODE + BIAS_LEN]
    if original_setter != bytes.fromhex('83 c6 1f 83 e6 e0') or image[CTOR_IMM:CTOR_IMM + 4] != (2048).to_bytes(4, 'little'):
        raise SystemExit(f'{a.boot}: the shadow size sites are not v1.02\'s')

    # 4. Overlaps: the layer's writes and its constants against the other layers and the preset files.
    bundled = {p.name: p.read_bytes() for p in sorted(BOOT_ASSETS.glob('patches-*.bin'))}
    wide_any = wl.python_layer(a.game, '1060x480', a.pc_repo)
    menu_layer = wl.python_menu_layer(a.game, a.pc_repo)  # B4S, 2026-12-10: over 2K with Layar lebar
    others = {'"Layar lebar"': wl.read_patches(wide_any)[2], wl.CHEATS: wl.read_patches(bundled[wl.CHEATS])[2],
              wl.LITE_HUD: wl.read_patches(bundled[wl.LITE_HUD])[2], 'menu layer': wl.read_patches(menu_layer)[2]}
    spans = []
    for (size, bias), data in layers.items():
        spans += [(o, o + len(d), f'shadow{size}{"-bias" if bias else ""} write') for o, d in wl.read_patches(data)[2]]
    for size, (const, k) in BIAS_CONSTANT.items():
        spans.append((const, const + 16, f'bias constant x{k:g}'))
        if struct.unpack_from('<2f', image, const) != (k, k):
            print(f'bias constant {const:#x}: not ({k}, {k})')
            ok = False
        seg = [s for s in segments if s[0] <= const and const + 16 <= s[0] + s[1]]
        if len(seg) != 1 or seg[0][2] & 2:
            print(f'bias constant {const:#x}: not in a read-only segment')
            ok = False
    for what, writes in others.items():
        hits = [(o, s, e, w) for o, d in writes for s, e, w in spans if o < e and s < o + len(d)]
        ok &= not hits
        print(f'{what}: {len(writes)} writes, ' + ('; '.join(f'OVERLAP {o:#x} with the {w} {s:#x}..{e:#x}' for o, s, e, w in hits)
                                                   if hits else 'no overlap with the layer or its constants'))
    size_sites = {(CTOR_IMM, CTOR_IMM + 4), (SETTER, SETTER + 6)}
    presets = appfiles_list('PRESET_FILES')
    kustom = appfiles_list('PATCH_FILES')
    for name in sorted({n for n in presets + kustom if n}):
        writes = wl.read_patches(bundled[name])[2]
        hits = [(o, s, e, w) for o, d in writes for s, e, w in spans
                if o < e and s < o + len(d) and (o, o + len(d)) not in size_sites]
        ok &= not hits
        print(f'{name}: ' + ('; '.join(f'OVERLAP {o:#x} with the {w} {s:#x}..{e:#x}' for o, s, e, w in hits) if hits
                             else 'writes the layer\'s sites only at the two size sites' if any(
                                 (o, o + len(d)) in size_sites for o, d in writes) else 'no shadow size writes'))

    # 2. The files the app would load.
    heights = wl.preset_files()
    stacks = []  # (stem, [files], (expected size, bias) or None for Bayangan Mati, the stack without the shadow layer)
    for name in presets + [n for n in kustom if n not in presets]:
        base = [bundled[name]] if name else []
        is_preset = name in presets
        wides = [None] + ([WIDE[heights[name]]] if is_preset and name in heights and heights[name] in WIDE else [])
        stem0 = (name[:-4] if name else 'none') + ('' if is_preset else '[kustom]')
        for w in wides:
            wide = [wl.python_layer(a.game, f'{w}x{heights[name]}', a.pc_repo)] if w else []
            # B4S, 2026-12-10: the menu layer after the wide one over 2K (AppFiles.menuResLayer).
            menu = bool(w) and name in wl.MENU_RES_PRESETS
            if menu:
                wide.append(menu_layer)
            tail = wide + [bundled[wl.CHEATS], bundled[wl.LITE_HUD]]
            wide_tag = (f'+wide-{w}x{heights[name]}' + ('+menures' if menu else '')) if w else ''
            stacks.append((f'{stem0}+noshadow{wide_tag}+cheats+litehud [Bayangan Mati]', base + [bundled[wl.NO_SHADOW]] + tail,
                           None, base + tail))
            for choice in CHOICES:
                for bias in (False, True):
                    size = choice or preset_size(name)
                    scaled = bias and size < 2048
                    if choice and choice == preset_size(name) and not bias:
                        continue  # the same stack as Otomatis
                    if not choice and bias and not scaled:
                        continue  # Otomatis at 2048: the bias never applies, the same stack as without it
                    lay = [layers[(size, scaled)]] if size != preset_size(name) or scaled else []
                    tag = f'+shadow{size}{"-bias" if scaled else ""}' if lay else ''
                    label = f'{"auto" if not choice else choice}{"-bias" if bias else ""}'
                    stacks.append((f'{stem0}{tag}{wide_tag}+cheats+litehud [{label}]', base + lay + tail,
                                   (size, scaled), base + tail))
    out = Path(a.layered) if a.layered else Path(tempfile.mkdtemp(prefix='shadowlayer-'))
    out.mkdir(parents=True, exist_ok=True)
    files, bad = [], 0
    for k, (stem, parts, want, without) in enumerate(stacks):
        data = wl.layer(parts)
        writes = wl.read_patches(data)[2]
        final = apply(image, writes)
        size, scaled = want if want else (512, False)
        expect = (size.to_bytes(4, 'little'),
                  original_setter if size == 2048 else bytes([0xbe]) + size.to_bytes(4, 'little') + b'\x90',
                  wl.read_patches(layers[(size, True)])[2][2][1] if scaled else original_bias)
        got = (bytes(final[CTOR_IMM:CTOR_IMM + 4]), bytes(final[SETTER:SETTER + 6]), bytes(final[BIAS_CODE:BIAS_CODE + BIAS_LEN]))
        if got != expect:
            bad += 1
            print(f'{stem}: final image {[g.hex() for g in got]}, expected {[e.hex() for e in expect]}')
        f = out / f'{k:03d}.bin'
        f.write_bytes(data)
        files.append((f, stem, writes, want, without))
    ok &= not bad
    print(f'{len(files)} layered files in {out} (index in {out / "index.txt"}): final shadow size, setter and bias block '
          + ('as chosen in every one' if not bad else f'WRONG in {bad}'))
    (out / 'index.txt').write_text(''.join(f'{f.name} {stem}\n' for f, stem, _, _, _ in files), encoding='utf-8')

    # 3. The module.
    if a.module:
        sys.stdout.flush()
        r = subprocess.run([sys.executable, '-I', str(REPO / 'tools/bbprobe/check_patches.py'), a.boot,
                            *(str(f) for f, *_ in files), '--module', a.module], capture_output=True, text=True)
        lines = r.stdout.splitlines()
        failed = [ln for ln in lines if not ln.endswith(': OK')]
        print(f'check_patches.py --module: {len(lines) - len(failed)} of {len(files)} files OK'
              + ''.join(f'\n  {ln}' for ln in failed))
        ok &= r.returncode == 0
        tables = check_patches.module_tables(a.module)
        slow = 0
        for f, stem, writes, want, without in files:
            native, fex, bypass, _ = check_patches.module_check(*tables, image, writes)
            _, fex0, bypass0, _ = check_patches.module_check(*tables, image, wl.read_patches(wl.layer(without))[2]) \
                if without else ([], [], [], {})
            touched = {fn for fn in SHADOW_FUNCTIONS if fn in native + fex + bypass}
            problems = [f'{SHADOW_FUNCTIONS[fn]} {fn:#x} not native' for fn in sorted(touched) if fn not in native]
            problems += [f'{fn:#x} under FEX only with the layer' for fn in fex + bypass if fn not in fex0 + bypass0]
            if problems:
                slow += 1
                print(f'{f.name} {stem}: ' + '; '.join(problems))
        ok &= not slow
        print('shadow functions (' + ', '.join(f'{fn:#x} {w}' for fn, w in SHADOW_FUNCTIONS.items()) + '): '
              + ('native wherever written, and no function under FEX that the stack without the layer runs natively'
                 if not slow else f'PROBLEMS in {slow} files'))

    # 5. The bundled preset files from their commands.
    if a.regen:
        for name, args in PRESET_COMMANDS.items():
            made = make_patches(a.game, args, a.pc_repo)
            if made == bundled[name]:
                print(f'regen {name}: byte for byte')
                continue
            same_set = sorted(wl.read_patches(made)[2]) == sorted(wl.read_patches(bundled[name])[2])
            print(f'regen {name}: ' + ('the same writes in another order (the same final image)' if same_set else 'DIFFERENT'))
            ok &= same_set
    print('OK' if ok else 'FAILED')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
