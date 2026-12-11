"""Writes patches.bin (G3PATCH2) for the Android loader's --patches, with krixsan's patch
generator (launcher/basara4_patches.py in the read-only PC port clone, GPL-2.0-or-later):
  - the game's internal render resolution (MT Framework constants; 360p .. 4K, "native" = none)
  - the font stack canary fix (Japanese dialogue crash), on by default
  - the frame limiter removal, off by default (phones keep the game's 60 FPS limiter)
  - B4S: the scene view sizes (--scene-views) and the shadow map size (--shadow-size)
  - B4S (2026-12-01, from Razz's tree, below): the 2D effect position fix for GUI nodes (with any
    resolution patch; --no-e2d leaves it out) and render sizes rounded to whole 20 px motion blur
    tiles (480p renders at 860x480)
  - B4S (2026-12-01 night, mobile preset, opt-in and untested on the phone): water without its dynamic
    reflection, motion blur without reconstruction or off, and post filters not drawn
    (docs/research/mobile-preset.md)
  - B4S (2026-12-02, opt-in and untested on the phone): the spot/point shadow map cache forced off
    (--no-shadow-cache) and the shadow casters' bias scaled with a smaller map (--shadow-bias-scale;
    docs/research/shadow-512-black-ground.md)
  - B4S (2026-12-06): the launcher's graphics presets are three of these files; their commands are in
    docs/research/graphics-presets.md, and tools/bbprobe/check_patches.py checks a new file as the loader and
    the recompiled module take it
  - B4S (2026-12-07, agent SHADOW): --no-shadows, the shadow units neither drawn nor handed to the receivers
    (vtable slots only, no code changed; docs/research/shadows-60fps-720p.md). The launcher layers
    patches-noshadow.bin (--no-canary --shadow-size 512 --no-shadows) on top of any preset's file
  - B4S (2026-12-07, agent MENURES, opt-in, untested on the phone): --menu-res, the menus' (title, main menu, character select)
    1920x1080 3D scene texture at the render size (docs/research/menu-resolution.md)
  - B4S (2026-12-07, agent MAPFX-PATCH, opt-in, untested on the phone): map and stage effects
    (docs/research/map-effects-patches.md): --effect-volume medium|low, --effect-cull-max, --effect-lod-scale (written by
    aMission's battle start block 0x16b3b0, which runs under FEX until the module has a variant of 0x16b010),
    --no-stage-fog and --no-stage-image-filter (vtable slots only, native)
  - B4S (2026-12-07, agent LODMOD, opt-in, untested on the phone): --model-lod-scale and --actor-lod-scale, the
    model LOD distances times K at the seven places the game picks a model's LOD (docs/research/model-lod-patch.md;
    the patched functions need a module lifted with such a file, else check_patches.py --module fails)
  - B4S (2026-12-08, agent WIDESCREEN, opt-in prototype; docs/research/widescreen-2026-12-08.md): --resolution WxH, any
    render size (each side rounded up to whole 20 px motion blur tiles), e.g. 1060x480 for a 20:9 phone; the game's
    cameras take their aspect from the render size, so a wider size is Hor+ by itself. --hor-plus-motion-camera:
    uMotionCamera's horizontal-FOV mode (mFovType) keeps the 16:9 vertical FOV instead of the horizontal one.
    --gui-uniform: HUD elements keep their shape on a wide render size (GUI modes 3/4 uniform, HUD projection widened)
  - B4S (2026-12-08, agent WIDEFEX; docs/research/widescreen-fex-2026-12-08.md): --wide-layer, only the app's "Layar lebar"
    layer for --resolution WxH (AppFiles.widePatch, byte for byte; tools/app/check_wide_layer.py compares the two)
  - B4S (2026-12-09, agent WIDEMENU; docs/research/widescreen-2026-12-08.md section 14): --gui-center (with --gui-uniform),
    the menus' LeftTop-anchored 16:9 layouts centred on a wide screen (GUI anchor points 0xaec2d0 rewritten; the battle
    HUD units keep the left edge); part of --wide-layer
  - B4S (2026-12-11, agent SPLITGAUGE; docs/research/splitscreen-gauges-2026-12-11.md): --hud-proj-viewport (with
    --gui-uniform; part of --wide-layer, 13 writes, since the modules 16c8326d / 29c84551 have its variant): the enemy
    gauges and names in the right place in 2-player split screen with "Layar lebar" (the HUD projection 0x1d8bc0 fitted
    to each viewport at the uniform scale); --hud-proj-slot gives 1.1.1-dev's 14-write layer (the 1080 * W / H slot)
  - B4S (2026-12-09, "HUD minimal"; docs/research/lite-edition-2026-12-09.md part A): --lite-hud, only the layer
    patches-litehud.bin: the battle's dialog box, battle reports and notices not drawn while the loader's flag byte
    says so (vtable draw slots and a code cave, no game function changed; the in-game menu switches it live)
  - B4S (2026-12-09, agent SHADOWRES; docs/research/shadow-quality-2026-12-09.md): --shadow-layer, only the app's "Kualitas
    bayangan" layer (AppFiles.shadowPatch, byte for byte; tools/app/check_shadow_layer.py compares the two): the shadow map
    size (512, 1024, or 2048 as the game's own bytes) and with --shadow-bias-scale both the casters' bias, over any preset
  - B4S (2026-12-10, agent RES2K; docs/research/res-2k-2026-12-10.md): --resolution 1080p (the game's own size: the fixes
    without the 8 render size writes, for the "1080p" preset); above 1080p krixsan's uGUIIcon integer-scale bypass only
    from 3840/2160 on (a factor of 1 below) and his 3.5 GiB Garlic heap only with --garlic-heap (no module variant)
  - B4S (2026-12-10, owner's 2K decisions; docs/research/res-2k-2026-12-10.md section 15): --menu-res-layer, only the
    --menu-res write as the layer the app lays over 2K with "Layar lebar" (AppFiles.menuResPatch; 2K's own file has no
    --menu-res, so its menus keep the 1920x1080 scene texture)
The eboot image comes from game/eboot.bin through prepare.parse_self (fake-signed SELF or ELF).

    python tools/bbprobe/make_patches.py <game dir> <out patches.bin> [--resolution 540p|1060x480]
        [--hor-plus-motion-camera] [--gui-uniform [--gui-center] [--hud-proj-viewport]] [--wide-layer [--hud-proj-slot]]
        [--menu-res-layer] [--lite-hud [--against ...] [--list]]
        [--shadow-layer --shadow-size 512|1024|2048 [--shadow-bias-scale both]]
        [--scene-views] [--shadow-size 1024] [--shadow-bias-scale depth|both] [--no-shadow-cache]
        [--no-shadows] [--menu-res] [--no-canary] [--no-e2d] [--unlimited-fps] [--garlic-heap]
        [--no-water-reflection | --water-reflection-quarter] [--motion-blur full|simple|off] [--skip-filters dof,bokeh,...]
        [--effect-volume high|medium|low] [--effect-cull-max 6000] [--effect-lod-scale 0.5]
        [--no-stage-fog] [--no-stage-image-filter] [--model-lod-scale 0.7] [--actor-lod-scale 0.7]
        [--pc-repo F:/basara_work/Basara-4-Sumeragi-Native-PC]
"""
import argparse
import functools
import glob
import operator
import re
import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import prepare  # noqa: E402

PT_LOAD = 1

# B4S (experimental, --scene-views): four more 1920x1080 writes that basara4_patches.py leaves alone:
# mov dword [rax+0x80], 1920; mov dword [rax+0x84], 1080 on [obj+0x100] of scene objects (next to
# their view flags at [obj+0x10]; instructions at 0x40cbe9, 0x40da92, 0x475a07, 0x49e5f2 in v1.02).
# Untested on the phone yet.
# Some 3D passes stay at 1920x1080 with the resolution patch alone (menu, battle).
# 2026-12-01 (eboot RE): these are not render views. The objects are uBasaraGUI units (the next call,
# 0x1d8610, is in the module of the HUD projection 0x1d8bc0 and the 2D effect fix 0x1d9604), and
# [obj+0x100] is the cGUI layout config whose +0x80/+0x84 cGUI reads as its reference size
# (0xaea89e: scale = screen rect / that size, the function Razz's GUI unclamp patches at 0xaea909).
# The world projection puts names and HP bars in 1920x1080 design space (HUD_PROJ_CLAMP), so with
# 960x540 written here they land at twice their offset from the top-left corner: the enemy names
# away from their owners in battle (user screenshot). Leave --scene-views off.
SCENE_VIEW_PAT = "c7 80 80 00 00 00 80 07 00 00 c7 80 84 00 00 00 38 04 00 00"

# B4S (experimental, --shadow-size): the shadow class's mMapSize (the side of each shadow map /
# cascade; 2048 on PS4: 2048x2048 x2 cascades cost ~7 ms of the Adreno 710's frame in battle).
# Found 2026-11-30 from its property list (the strings "mShadowMapType", "mMapSize"; getter
# mov eax,[rdi+0xac]): the constructor's default (v1.02 image offset 0xb48a0a,
# mov dword [r12+0xac], 0x800) and the setter that scene data goes through (0xb4a14e: rounds the
# value up to 32, then recreates the maps when it changed). The patch writes the default and makes
# the setter store the chosen size whatever it is given (idempotent: a property copied from one
# object to another stays at that size). Untested on the phone yet.
SHADOW_CTOR_PAT = ("41 c7 84 24 10 01 00 00 17 b7 d1 38 41 c7 84 24 0c 01 00 00 00 00 80 40 "
                   "41 c7 84 24 ac 00 00 00 00 08 00 00")
SHADOW_CTOR_IMM = 32  # the 0x800 of the mov to [r12+0xac]
SHADOW_SETTER_PAT = "49 89 ff 83 c6 1f 83 e6 e0 41 39 b7 ac 00 00 00"
SHADOW_SETTER_AT = 3  # add esi,0x1f; and esi,0xffffffe0 (6 bytes) after mov r15,rdi


def shadow_setter_bytes(size):
    """mov esi, size; nop - in place of the setter's rounding (6 bytes)."""
    return bytes([0xbe]) + size.to_bytes(4, 'little') + bytes([0x90])


# B4S (2026-12-02, docs/research/shadow-512-black-ground.md; opt-in, untested on the phone).
#
# --no-shadow-cache: uShadow's ShadowMapCacheEnable (bool +0x17c; constructor 0xb48ad6 sets 0; its setter
# 0xb4a670 is the only other writer, and stage/event data reaches it through the property list). Only
# uSpotShadow (0xb59870) and uPointShadow (0xb5c1d0) read it: with it on, static casters go to cache maps
# (+0x60/+0x68, created at mMapSize) that CopyShadowMapCache (0xb5a3d0, 0xb5cf20) copies back each frame.
# The patch makes the setter take false whatever it is given (mov r14d,esi -> xor r14d,r14d): the setter
# then sees no change and returns, so the cache stays off.
SHADOW_CACHE_SETTER_PAT = "55 48 89 e5 41 56 53 41 89 f6 48 89 fb 0f b6 83 7c 01 00 00 41 0f b6 ce 39 c8"
SHADOW_CACHE_SETTER_AT = 7
SHADOW_CACHE_SETTER_BYTES = bytes.fromhex('45 31 f6')  # xor r14d,r14d (was mov r14d,esi)

# --shadow-bias-scale depth|both: the casters' constant block (0xb4b0d0, the "ShadowCast" setup every
# shadow class runs before its casters) gets mShadowDepthBias (+0xec), mShadowSlopeScaledDepthBias (+0xf0)
# and mAlphaThreshold (+0xfc) as they are. The values come from stage and event data (the event lights of
# demo/evm and demo/evf SDL files set them per cut, 0x2100xx) and were tuned for 2048 texels; a smaller
# map has larger texels and the same bias leaves surfaces shadowing themselves (acne; a dark, blurred
# ground with the R32F shadow maps). The patch loads both biases as one pair and multiplies them by
# 2048/size from a read-only vector constant of the eboot: (k, k) for "both", (k, 1) for "depth".
#   vmovsd xmm0,[r14+0xec]; vmulps xmm0,xmm0,[rip+K]; vmovsd [rax],xmm0;
#   vmovss xmm0,[r14+0xfc]; vmovss [rax+8],xmm0; 6-byte nop                          (41 bytes as before)
SHADOW_CAST_BIAS_PAT = ("c4 c1 7a 10 86 ec 00 00 00 c5 fa 11 00 c4 c1 7a 10 86 f0 00 00 00 c5 fa 11 40 04 "
                        "c4 c1 7a 10 86 fc 00 00 00 c5 fa 11 40 08")
SHADOW_CAST_BIAS_LEN = 41


def shadow_cast_bias_patch(bp, image, size, mode):
    """[(image offset, bytes)] and a note: the casters' depth (and slope) bias times 2048/size."""
    at = one_site(bp, image, SHADOW_CAST_BIAS_PAT, 'shadow caster bias block')
    k = 2048.0 / size
    pair = struct.pack('<ff', k, k if mode == 'both' else 1.0)
    # The first 4-aligned (k, k|1) pair after the code site: rodata of the read-only segment. vmulps
    # reads 16 bytes there (the upper two lanes are not stored).
    const = image.find(pair, at)
    while const != -1 and const % 4:
        const = image.find(pair, const + 1)
    if const == -1 or const + 16 > len(image):
        raise SystemExit(f'shadow bias constant ({k}, {k if mode == "both" else 1.0}) not found')
    code = (bytes.fromhex('c4 c1 7b 10 86 ec 00 00 00') +                     # vmovsd xmm0,[r14+0xec]
            bytes.fromhex('c5 f8 59 05') + struct.pack('<i', const - (at + 17)) +  # vmulps xmm0,xmm0,[rip+K]
            bytes.fromhex('c5 fb 11 00') +                                    # vmovsd [rax],xmm0
            bytes.fromhex('c4 c1 7a 10 86 fc 00 00 00') +                     # vmovss xmm0,[r14+0xfc]
            bytes.fromhex('c5 fa 11 40 08') +                                 # vmovss [rax+8],xmm0
            bytes.fromhex('66 0f 1f 44 00 00'))                               # 6-byte nop
    assert len(code) == SHADOW_CAST_BIAS_LEN
    return [(at, code)], f'shadow caster bias x{k:g} ({mode}; code {at:#x}, constant {const:#x})'


# B4S (2026-12-09, agent SHADOWRES; docs/research/shadow-quality-2026-12-09.md): --shadow-layer, only the app's "Kualitas
# bayangan" layer (AppFiles.shadowPatch, byte for byte; tools/app/check_shadow_layer.py compares the two), laid over any
# preset's file after it, so the loader takes its bytes where both write. The map size's two writes as --shadow-size
# writes them (the constructor's default 0xb48a12 and the setter 0xb4a151), and at 2048 the game's own bytes there (over a
# 512 preset: PS4's size, and the setter rounding the value it is given again). With --shadow-bias-scale both (512, 1024)
# also the casters' bias block 0xb4b21a. Every function it touches then has bytes the module already holds a lift for
# (the 512 and 1024 variants from the 12-02 files, the original at 2048): no new variant.
def shadow_layer(bp, image, size, bias):
    """AppFiles.shadowPatch's writes, in its order: the size (constructor, setter), then the bias block when asked."""
    ctor = one_site(bp, image, SHADOW_CTOR_PAT, 'shadow constructor') + SHADOW_CTOR_IMM
    setter = one_site(bp, image, SHADOW_SETTER_PAT, 'shadow map size setter') + SHADOW_SETTER_AT
    if bias not in ('off', 'both'):
        raise SystemExit('--shadow-layer: --shadow-bias-scale off or both (the module has variants for "both" only)')
    if size == 2048:
        if bias != 'off':
            raise SystemExit('--shadow-bias-scale needs --shadow-size 1024 or 512')
        writes = [(ctor, image[ctor:ctor + 4]), (setter, image[setter:setter + len(shadow_setter_bytes(size))])]
        if writes[0][1] != (2048).to_bytes(4, 'little') or writes[1][1] != bytes.fromhex('83 c6 1f 83 e6 e0'):
            raise SystemExit('shadow map size: the v1.02 bytes differ')
        return writes
    writes = [(ctor, size.to_bytes(4, 'little')), (setter, shadow_setter_bytes(size))]
    if bias != 'off':
        writes += shadow_cast_bias_patch(bp, image, size, bias)[0]
    return writes


# B4S (2026-12-01 night, mobile preset; opt-in, untested on the phone; docs/research/mobile-preset.md).
#
# --no-water-reflection: uWater's mDynamicReflection (bool +0x2b5, also used by uBasaraWater) is an
# accessor property; its setter (v1.02 0xb78940) creates the reflection target at half or a quarter of
# the screen (mode +0x2c4) with its depth, water depth and blur targets, and the water draws
# (0xb7aef7, 0xb7bfca, 0xb7d40b, 0xb7e370, 0x1f91c9...) render the scene again into it. The constructor
# leaves it off (0xb7259c), so only stage data turns it on through the setter. The patch makes the
# setter take false whatever it is given (movzx eax,sil -> xor esi,esi; xor eax,eax): the water then
# uses its static environment map. Likely the battle profile's 480x270 pass with the main scene's
# vertex shader (3.2 ms of GPU at 540p, plus its draws on the CPU).
WATER_REFL_SETTER_PAT = ("55 48 89 e5 41 57 41 56 41 54 53 48 83 ec 30 48 89 fb 40 0f b6 c6 0f b6 8b b5 02 00 00 "
                         "39 c8 0f 84 ?? ?? ?? ?? 40 88 b3 b5 02 00 00")
WATER_REFL_SETTER_AT = 18
WATER_REFL_SETTER_BYTES = bytes.fromhex('31 f6 31 c0')  # xor esi,esi; xor eax,eax (was movzx eax,sil)

# B4S (2026-12-08, the presets below Tinggi): --water-reflection-quarter keeps the live reflection, at a quarter
# of the screen instead of half (1/16 of the pixels instead of 1/4). --no-water-reflection shows black water
# on stages whose water has no static map: with +0x2b5 false the draws (0xb7d40b, 0xb7e370...) take
# uWater+0x58 instead, and those stages leave it empty (testers: black water on Seimbang and below).
# uWater's mode (+0x2c4: 1 half, the constructor's default; 0 quarter, uBasaraWater's default; else full) is
# read where the reflection targets are made: the reflection setter (0xb7898b), the screen size change
# (0xb78c8f) and the mode setter (0xb794a8). Each "cmp mode,1; jne" becomes a jump to the quarter branch; the
# stored mode stays. These load-time functions run under FEX until a module is lifted with the file.
WATER_QUARTER_PATS = (
    # (pattern, offset of the cmp, jne size): mov eax,[rbx+2c4h]; mov r15,r14; cmp eax,1; jne; then the half branch
    ("8b 83 c4 02 00 00 4d 89 f7 83 f8 01 0f 85 ?? ?? ?? ?? 44 89 f0 d1 e8 49 c1 ef 21", 9, 6),
    ("41 8b 84 24 c4 02 00 00 4d 89 f7 83 f8 01 0f 85 ?? ?? ?? ?? 44 89 f0 d1 e8 49 c1 ef 21", 11, 6),
    ("4c 8b b0 b8 00 00 00 4d 89 f7 83 fe 01 75 ?? 44 89 f0 d1 e8 49 c1 ef 21", 10, 2),
)
NOPS = {0: b'', 1: b'\x90', 2: b'\x66\x90', 3: b'\x0f\x1f\x00', 4: b'\x0f\x1f\x40\x00', 7: b'\x0f\x1f\x80\x00\x00\x00\x00'}


def water_quarter_patches(bp, image):
    """[(image offset, bytes)] and a note for --water-reflection-quarter (above)."""
    writes = []
    for pattern, cmp_at, jne_len in WATER_QUARTER_PATS:
        cmp = one_site(bp, image, pattern, 'water reflection size') + cmp_at
        end = cmp + 3 + jne_len
        rel = struct.unpack_from('<i' if jne_len == 6 else '<b', image, end - (4 if jne_len == 6 else 1))[0]
        other = end + rel  # test mode,mode; jne full; then the quarter branch
        quarter = other + 4
        if image[other] != 0x85 or image[other + 2] != 0x75 or image[quarter:quarter + 6] != bytes.fromhex('44 89 f0 c1 e8 02'):
            raise SystemExit(f'water reflection size {cmp:#x}: no quarter branch at {quarter:#x}')
        short = quarter - (cmp + 2)
        jmp = bytes([0xeb, short]) if short < 0x80 else b'\xe9' + struct.pack('<i', quarter - (cmp + 5))
        writes.append((cmp, jmp + NOPS[end - cmp - len(jmp)]))
    return writes, 'water reflection at a quarter of the screen (' + ', '.join(f'{at:#x}' for at, _ in writes) + ')'

# --motion-blur simple|off: uMotionBlurFilter. mReconstructBlur (bool +0x93, constructor 0xaa9cf0 sets 1,
# setter 0xab0690 stores it and marks the targets for re-creation) selects the reconstruction filter:
# tile max and neighbour max at 20 px tiles (the 48x27 A2B10G10R10 pass, 1.3 ms at 540p) and the
# reconstruction gather; without it the draw (0xaaa3f0) takes the filter's simpler path (0xaad020).
# "simple" makes the constructor and the setter store 0. "off" returns from the draw at its entry, the
# same as its own early-out when an input is missing (0xaacffb).
MBLUR_CTOR_PAT = "c6 83 90 00 00 00 01 c6 83 91 00 00 00 00 c6 83 92 00 00 00 00 c6 83 93 00 00 00 01"
MBLUR_CTOR_AT = 27  # the imm8 of mov byte [rbx+0x93], 1
MBLUR_SETTER_PAT = "40 88 b7 93 00 00 00 c7 87 a8 00 00 00 ff ff ff ff c3"
MBLUR_SETTER_BYTES = bytes.fromhex('c6 87 93 00 00 00 00')  # mov byte [rdi+0x93], 0 (was ..., sil)
MBLUR_DRAW_PAT = "80 bf 93 00 00 00 00 74 05 e9 12 00 00 00 e9 ?? ?? ?? ??"

# --skip-filters: post filters whose draw (vtable slot 12, (cDraw*) -> void) returns at its entry. DOF,
# bokeh, blur, bloom, god rays and outline already skip themselves when a global render flag is set
# (sRender +0x1067979, cleared by the constructor at 0xdbd336, setter 0xdc30b0 never called), so
# skipping them is a state the engine supports; ssao has only the missing-input early-out. Outline
# changes the art style (character edges); radial blur (0xaa5f00) is left alone.
FILTER_DRAW_PATS = {
    'dof': "80 7f 59 00 74 05 e9 05 00 00 00 e9 ?? ?? ?? ?? 55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec "
           "58 01 00 00 48 89 f3",  # uDOFFilter 0xa99ec0
    'bokeh': "55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec 88 03 00 00 49 89 f5 48 8b 15 ?? ?? ?? ?? "
             "48 8b 02 48 89 45 d0 49 8b 85 10 03 00 00 48 85 c0 0f 84 ?? ?? ?? ?? 48 8d 0d ?? ?? ?? ?? "
             "48 8b 09 80 b9 79 79 06 01 00",  # uBokehFilter 0xad11f0
    'blur': "55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec 28 01 00 00 49 89 f5 49 89 fe 4c 8b 3d ?? ?? ?? ?? "
            "49 8b 07 48 89 45 d0 4d 8b a5 10 03 00 00 4d 85 e4 0f 84 ?? ?? ?? ?? 48 8d 05 ?? ?? ?? ?? 48",
            # uBlurFilter 0xab5430
    'bloom': "48 89 f8 48 83 be 10 03 00 00 00 74 17 c5 fa 10 05 ?? ?? ?? ?? 48 8d 50 50 48 89 f7 48 89 c6 "
             "e9 0c 00 00 00 c3 66 66 2e 0f 1f 84 00 00 00 00 00 55 48 89 e5 41 57 41 56 41 55 41 54 53 "
             "48 83 ec 78 c5 f8 28 d8",  # uBloomFilter 0xabcc00 (uRadialBlurFilter's thunk is the same)
    'godrays': "48 89 f8 80 b8 30 01 00 00 00 74 01 c3 c5 fa 10 05 ?? ?? ?? ?? 48 8d 50 50 48 89 f7 48 89 c6 "
               "e9 0c 00 00 00",  # uGodRaysFilter 0xad75c0
    'outline': "55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec 88 00 00 00 49 89 f6 49 89 fc 4c 8b 1d "
               "?? ?? ?? ?? 49 8b 03 48 89 45 d0 49 83 be 10 03 00 00 00 0f 84 ?? ?? ?? ?? 48 8d 05",
               # uOutlineFilter 0xacd2b0
    'ssao': "55 48 89 e5 41 57 41 56 41 55 41 54 53 48 83 ec 58 49 89 f4 49 89 fe 4c 8b 2d ?? ?? ?? ?? "
            "49 8b 45 00 48 89 45 d0 49 8b 9c 24 10 03 00 00 48 85 db 0f 84 ?? ?? ?? ?? 48 83 bb f0 04 00 00 00",
            # uAmbientOcclusionFilter 0xac4d70
}


# B4S (2026-12-07, agent SHADOW; docs/research/shadows-60fps-720p.md): --no-shadows. Every shadow class (uShadow and
# its uLightSpaceShadow, uStableShadow, uUniformShadow, uSpotShadow, uPointShadow; vtables 0x13d6ab0 + 0x120 * k)
# reaches the frame through two virtual functions only:
#   - slot +0x60, the unit's draw (0xb4af20, shared): in the scene pass (cDraw +0x260 bit 48) and unless mStandBy, it
#     tail-calls the class draw (+0xc8): the "ShadowCast" passes (0xb4b0d0: the casters into the 512x512 R32F maps,
#     ~118 draws a frame at Osaka), the cache copies and the deferred shadow (0xb4dab0). No other caller reaches +0xc8.
#   - slot +0x90, the light kind (0xfed850: *kind = 4, *sub = 0): the light list (0xdd1120) sorts its units by kind,
#     and every receiver finds its shadow in the kind-4 range only (+0x58/+0x5c: 0xdd44b0 forward models, 0xdd4520
#     multiple shadows, 0xdd4850 counts, 0xdd48b0 light-mapped shadows of deferred lights).
# The patch points both slots of the six vtables at cUnit's own defaults: an empty draw (0xf17d10, ret; the +0x60 of
# 97 vtables) and "not a light" (0xa709f0: *kind = 9, *sub = 0; the +0x90 of 549 of the 595 unit vtables, the value
# every caller of +0x90 presets). The casters are then never
# drawn, and the receivers find no shadow, so they take the game's own no-shadow path (0xa7ade5: no shadow technique,
# sRender's default texture +0x6a40 in the shadow slot), as in a scene without shadow units: lit, no stale map.
# Only pointer slots change (whole RELATIVE relocation slots: the loader rebases them), no code: every function keeps
# its bytes, so the recompiled module runs them natively (check_patches.py --module).
SHADOW_UNIT_DRAW_PAT = ("55 48 89 e5 41 56 53 48 89 f3 49 89 fe 48 0f ba a3 60 02 00 00 30 73 0a "
                        "41 80 be b0 00 00 00 00 74 05")  # 0xb4af20: bt [cDraw+0x260], 48; cmp mStandBy, 0
SHADOW_LIGHT_KIND = bytes.fromhex('c7 06 04 00 00 00 c7 02 00 00 00 00 c3')  # mov [rsi], 4; mov [rdx], 0; ret
UNIT_LIGHT_KIND = bytes.fromhex('c7 06 09 00 00 00 c7 02 00 00 00 00 c3')    # mov [rsi], 9; mov [rdx], 0; ret
UNIT_DRAW_SLOT, LIGHT_KIND_SLOT = 0x60, 0x90


def pointer_slots(game):
    """{slot: target} (image offsets) of the eboot's pointer relocations into the image: R_X86_64_RELATIVE, and the
    64-bit relocations of symbols the eboot defines (as prepare.prepare turns them into image-relative ones)."""
    elf, _, ph, _, _ = prepare.parse_self((Path(game) / 'eboot.bin').read_bytes())
    dp = next(p for p in ph if p['type'] == prepare.PT_DYNAMIC)
    tags = {}
    for pos in range(dp['offset'], dp['offset'] + dp['filesz'], 16):
        tag, value = struct.unpack_from('<QQ', elf, pos)
        if not tag:
            break
        tags.setdefault(tag, value)
    lp = next(p for p in ph if p['type'] == prepare.PT_SCE_DYNLIBDATA)
    blob = elf[lp['offset']:lp['offset'] + lp['filesz']]
    symtab = blob[tags[0x61000039]:tags[0x61000039] + tags[0x6100003F]]
    slots = {}
    for table_at, table_size in ((0x61000029, 0x6100002D), (0x6100002F, 0x61000031)):
        table = blob[tags[table_at]:tags[table_at] + tags[table_size]]
        for pos in range(0, len(table), 24):
            target, info, addend = struct.unpack_from('<QQq', table, pos)
            kind = info & 0xFFFFFFFF
            if kind == 8:  # R_X86_64_RELATIVE
                slots[target] = addend
            elif kind in (1, 6, 7):  # R_X86_64_64, GLOB_DAT, JUMP_SLOT of a symbol the eboot defines
                _, _, _, section, value, _ = struct.unpack_from('<IBBHQQ', symtab, 24 * (info >> 32))
                if section and section != 0xFFF1:
                    slots[target] = value + addend
    return slots


def no_shadow_patches(bp, image, game):
    """[(image offset, 8-byte pointer at the patches' base)] and a note: the shadow classes' unit draw and light kind
    slots pointed at cUnit's defaults (see above)."""
    draw = one_site(bp, image, SHADOW_UNIT_DRAW_PAT, 'shadow unit draw')
    slots = pointer_slots(game)
    vtables = sorted(s - UNIT_DRAW_SLOT for s, t in slots.items() if t == draw)
    kinds = {slots.get(vt + LIGHT_KIND_SLOT) for vt in vtables}
    if len(vtables) != 6 or len(kinds) != 1:
        raise SystemExit(f'shadow vtables: {len(vtables)} hold the shadow unit draw (need 6), {len(kinds)} light kinds')
    kind = kinds.pop()
    if kind is None or image[kind:kind + len(SHADOW_LIGHT_KIND)] != SHADOW_LIGHT_KIND:
        raise SystemExit(f'shadow light kind at {kind} is not "kind 4"')
    unit_kind, unit_draw = unit_defaults(image, slots)
    base = bp.EBOOT_BASE  # the loader rebases a whole pointer slot from the patches' base
    writes = []
    for vt in vtables:
        writes.append((vt + UNIT_DRAW_SLOT, struct.pack('<Q', base + unit_draw)))
        writes.append((vt + LIGHT_KIND_SLOT, struct.pack('<Q', base + unit_kind)))
    note = (f'no shadows ({len(vtables)} vtables from {vtables[0]:#x}: unit draw {draw:#x} -> {unit_draw:#x}, '
            f'light kind {kind:#x} -> {unit_kind:#x})')
    return writes, note


def unit_defaults(image, slots):
    """cUnit's defaults (image offsets): the "not a light" function most vtables hold, and the empty draw most of
    those vtables hold."""
    counts = {}
    for s, t in slots.items():
        if image[t:t + len(UNIT_LIGHT_KIND)] == UNIT_LIGHT_KIND:
            counts[t] = counts.get(t, 0) + 1
    if not counts:
        raise SystemExit('the default light kind ("kind 9") was not found')
    unit_kind = max(counts, key=counts.get)
    unit_vtables = [s - LIGHT_KIND_SLOT for s, t in slots.items() if t == unit_kind]
    draws = {}
    for vt in unit_vtables:
        t = slots.get(vt + UNIT_DRAW_SLOT)
        if t is not None and t < len(image) and image[t] == 0xC3:
            draws[t] = draws.get(t, 0) + 1
    if not draws:
        raise SystemExit('the default (empty) unit draw was not found')
    return unit_kind, max(draws, key=draws.get)


# B4S (2026-12-07, agent MENURES; docs/research/menu-resolution.md): --menu-res. The title, main menu and character select
# draw their 3D background (nebula, brush strokes; 33-55 draws) through sCamera's viewport 0 into a scene texture,
# the rSceneTexture "ui\scene\scene_tex" of ui\title.arc (requested at 0x162404 and 0x162b9a, put on the viewport by
# 0xd90060, shown on the screen by a uImagePlaneFilter). Its data asks for an absolute 1920x1080 (mAttributes 0x10,
# mWidth 1920, mHeight 1080, rates 1.0), so its nDraw::Scene (colour, D32S8 depth, R32F linear depth, the scene's
# filters) stays 1920x1080 under every resolution patch: 34-48 ms of the Poco X6's 49-67 ms menu frame
# (20261206-t23-kq-gp). rSceneTexture's load (0xd522b0, reached only through its vtable +0x58) takes the size from
# the screen (sRender +0xb8, the size the resolution patch writes) times mWidthRate/mHeightRate only with mAttributes
# 0x100, which no stex of v1.02 has (15 in the arcs: the title's and 14 demo images of 512x256 to 1024x512, none
# 1920 wide). The patch puts
# "mWidth == 1920" in place of that test: a full-HD scene texture follows the render size, as it matched the screen
# on the PS4 (the rtex loader already fits render target textures to the screen the same way, 0xd51700). 19 bytes:
#   cmp dword [rbx+0x10c], 1920; jne <keep the size>; mov rax, [rip+sRender]
#   (was: test byte [rbx+0x109], 1; je <keep>; lea rax, [rip+sRender]; mov rax, [rax])
# Code: 0xd522b0 has no variant in the all6c module, so it runs under FEX (once per stex load; check_patches.py
# --module reports it). Nothing calls it directly (vtable only), so the bridge's FEX routing covers every call.
STEX_SIZE_PAT = ("f6 83 09 01 00 00 01 74 ?? 48 8d 05 ?? ?? ?? ?? 48 8b 00 48 8b 80 b8 00 00 00 "
                 "c5 fa 2a c0 c5 fa 59 83 14 01 00 00")  # test mAttributes 0x100; size = sRender screen x rate
STEX_SIZE_LEN = 19
STEX_FULL_HD_WIDTH = 1920


def menu_res_patch(bp, image):
    """[(image offset, bytes)] and a note: rSceneTexture's 1920-wide scene textures sized from the screen (above)."""
    at = one_site(bp, image, STEX_SIZE_PAT, 'scene texture size code')
    keep = at + 9 + struct.unpack_from('<b', image, at + 8)[0]     # the je's target: create the scene as sized
    srender = _rip_target(image, at + 12, at + 16)                  # lea rax, [rip+sRender pointer]
    code = (bytes.fromhex('81 bb 0c 01 00 00') + struct.pack('<I', STEX_FULL_HD_WIDTH) +  # cmp dword [rbx+0x10c], 1920
            b'\x75' + struct.pack('<b', keep - (at + 12)) +                                 # jne keep
            bytes.fromhex('48 8b 05') + struct.pack('<i', srender - (at + STEX_SIZE_LEN)))  # mov rax, [rip+sRender]
    assert len(code) == STEX_SIZE_LEN
    return [(at, code)], f'menu scene texture at the render size (code {at:#x}, sRender pointer {srender:#x})'


# B4S (2026-12-07, agent MAPFX-PATCH; docs/research/map-effects-patches.md, opt-in, untested on the phone): map and stage
# effects through sEffect, MT Framework's effect manager (singleton pointer 0x1521ad8, property list 0xd97ae0).
#
# --effect-volume medium|low: EffectVolume (+0x1a0, EFC_VOLUME_LOW 0 / MEDIUM 1 / HIGH 2; the constructor 0xd970d0
#   sets 2 at 0xd97336). A new effect unit takes min(EffectVolume, 2) as its mParticleVolume (uEffect +0x130 bits 8-11,
#   0xb8af73), and the setter 0xb8c970 (child effects: 0xb90417, 0xc478e6, 0xc7c9e1) clamps every request to it: the
#   engine's own effect quality tier (inferred: the elements an effect list authors for a higher volume are left out; the
#   consumer, via the generators' +0x78 bits 28-31 at 0xcfd1a2, was not traced to the end).
# --effect-cull-max N: the eight effect cull distances (+0x278 + 8 * group, each followed by its square; 20000, 15000,
#   10000, 5000, 4000, 3000, 2000, 1000 units, 1 unit = 1 cm) capped at N. A particle generator of an effect with a
#   culling group (uEffect mCullingGroup, +0x130 bits 4-7; 8 = none) takes the group's square when it is set up
#   (0xc8f7cf and four more readers) and is not drawn beyond that distance from the camera.
# --effect-lod-scale K: the near and far distances (+0x234 + 8 * type: 2000 and 5000) of the three LOD types whose detail
#   falls with distance (HML, HMM, HHM; sEffect::GetLODLevel 0xd99e80, table 0x1097c60) times K. The reversed types
#   (LMH, MMH, MHH: more detail far away) are left alone, so no effect gets more detail.
# Where: no stage data sets these (the stage schedulers' sEffect track keys only EnvColorScale). The constructor sets them
# at boot, but it is called directly from native code (0x1a813, 0x1a949, 0xd97073): a write there needs a module variant
# lifted with the file, or the native callers run the unpatched lift and the switch silently does nothing. The game sets
# the cull distances once more itself, in aMission's battle start (0x16b010, vtable 0x12ef138, no direct callers): stages
# 14 and 49 get all eight at 20000 (0x16b3b0..0x16b472, 194 bytes). The patch rewrites that block so that it also
# applies these switches, on every stage, before the stage's effects are set up (the moment the game picked for its own
# override). 0x16b010 has no variant in the module and no direct B/BL to its lift, so the bridge runs it, patched, under
# FEX (once per battle start); check_patches.py --module reports it. The block (rcx and rdx are free: neither is read
# before it is written again or the function returns):
#   mov rax,[r12]; mov eax,[rax+0x40db8]           ; the stage number (inferred), not rewritten
#   mov rcx,[rip+sEffect pointer]                  ; the sEffect object (the game: lea rax,[rip+..]; mov rax,[rax])
#   [mov dword [rcx+0x1a0], volume]
#   [movabs rdx,(near, far) * K; mov [rcx+0x234+8*type],rdx]          x3
#   movabs rdx,(cull, cull^2)       ; min(20000, N), or 20000 without --effect-cull-max (the game's own override)
#   cmp eax,14; je all; cmp eax,49; jne capped
#   all:    mov [rcx+0x278+8*group],rdx for the groups the cap leaves alone (all eight without --effect-cull-max)
#   capped: mov [rcx+0x278+8*group],rdx for the groups longer than N
#   nop padding to 0x16b472
EFFECT_VOLUMES = {'high': 2, 'medium': 1, 'low': 0}
BATTLE_EFFECT_PAT = ('49 8b 04 24 8b 80 b8 0d 04 00 83 f8 0e 74 09 83 f8 31 0f 85 aa 00 00 00 48 8d 05 ?? ?? ?? ?? '
                     '48 8b 00 ' + ' '.join(f'c7 80 {0x78 + 4 * i:02x} 02 00 00 ?? ?? ?? ??' for i in range(16)))
BATTLE_EFFECT_LEN = 0xc2
BATTLE_EFFECT_KEEP = 10  # mov rax,[r12]; mov eax,[rax+0x40db8]: not rewritten
BATTLE_EFFECT_STAGES = (14, 49)  # the stages whose battle start sets every cull distance to 20000
EFFECT_LOD_PAT = ' '.join(f'c7 83 {0x34 + 4 * i:02x} 02 00 00 ?? ?? ?? ??' for i in range(12))  # constructor, +0x234..
EFFECT_LOD_FORWARD_TYPES = 3  # HML, HMM, HHM: (near, far) at +0x234 + 8 * type
EFFECT_CULL_PAT = ('48 b8 ?? ?? ?? ?? ?? ?? ?? ?? 48 89 83 74 02 00 00 ' +  # constructor: mChildUnitLevel | group 0
                   ' '.join(f'48 b8 ?? ?? ?? ?? ?? ?? ?? ?? 48 89 83 {0x7c + 8 * i:02x} 02 00 00' for i in range(7)) +
                   ' c7 83 b4 02 00 00 ?? ?? ?? ??')  # (square k-1, distance k) per movabs; group 7's square last
EFFECT_CULL_GROUPS = 8


def effect_patches(bp, image, volume, cull_max, lod_scale):
    """[(image offset, bytes)] and notes for --effect-volume, --effect-cull-max and --effect-lod-scale: aMission's battle
    start block rewritten (above). The constructor's defaults are only read."""
    if volume == 'high' and cull_max is None and lod_scale is None:
        return [], []
    at = one_site(bp, image, BATTLE_EFFECT_PAT, 'battle start effect block')
    seffect = _rip_target(image, at + 27, at + 31)  # lea rax,[rip+sEffect pointer]
    over = [struct.unpack_from('<f', image, at + 34 + 20 * k + 6)[0] for k in range(EFFECT_CULL_GROUPS)]
    if len(set(over)) != 1:
        raise SystemExit(f'battle start effect block: cull distances {over} are not one value')
    ctor = one_site(bp, image, EFFECT_CULL_PAT, 'sEffect cull distances (constructor)')
    defaults = []
    for k in range(EFFECT_CULL_GROUPS):
        dist, = struct.unpack_from('<f', image, ctor + 17 * k + 6)
        square, = struct.unpack_from('<f', image, ctor + 17 * (k + 1) + 2 if k < 7 else ctor + 17 * 8 + 6)
        if square != dist * dist:
            raise SystemExit(f'sEffect cull group {k}: {square} is not {dist} squared')
        defaults.append(dist)
    if defaults != sorted(defaults, reverse=True):
        raise SystemExit(f'sEffect cull distances {defaults} are not longest first')
    code = bytearray(bytes.fromhex('49 8b 04 24 8b 80 b8 0d 04 00'))      # mov rax,[r12]; mov eax,[rax+0x40db8]
    # mov rcx,[rip+sEffect pointer]: the object itself, as the game's lea rax,[rip+..]; mov rax,[rax]. B4S, 2026-12-07:
    # dev35 dereferenced it once more (mov rcx,[rcx]), so the stores below went into whatever the object's first qword
    # points to; a Redmi Note 13 Pro's dev35 log died hashing a "string" pointer that held (6000.0f, 36e6f).
    code += bytes.fromhex('48 8b 0d') + struct.pack('<i', seffect - (at + len(code) + 7))
    notes = []
    if volume != 'high':
        code += bytes.fromhex('c7 81 a0 01 00 00') + struct.pack('<I', EFFECT_VOLUMES[volume])
        notes.append(f'EffectVolume {volume.upper()}')
    if lod_scale is not None:
        if not 0.1 <= lod_scale <= 1.0:
            raise SystemExit('--effect-lod-scale: 0.1..1.0')
        lod = one_site(bp, image, EFFECT_LOD_PAT, 'sEffect LOD distances (constructor)')
        for t in range(EFFECT_LOD_FORWARD_TYPES):
            near, = struct.unpack_from('<f', image, lod + 20 * t + 6)
            far, = struct.unpack_from('<f', image, lod + 20 * t + 16)
            code += b'\x48\xba' + struct.pack('<ff', near * lod_scale, far * lod_scale)   # movabs rdx
            code += bytes.fromhex('48 89 91') + struct.pack('<I', 0x234 + 8 * t)          # mov [rcx+..],rdx
        notes.append(f'effect LOD distances (HML/HMM/HHM) x{lod_scale:g}')
    if cull_max is not None and not 100 <= cull_max <= over[0]:
        raise SystemExit(f'--effect-cull-max: 100..{over[0]:g} units (1 unit = 1 cm)')
    cull = over[0] if cull_max is None else float(cull_max)
    capped = [k for k in range(EFFECT_CULL_GROUPS) if cull_max is not None and defaults[k] > cull]
    rest = [k for k in range(EFFECT_CULL_GROUPS) if k not in capped]
    stores = [bytes.fromhex('48 89 91') + struct.pack('<I', 0x278 + 8 * k) for k in range(EFFECT_CULL_GROUPS)]
    code += b'\x48\xba' + struct.pack('<ff', cull, cull * cull)            # movabs rdx,(cull, cull^2)
    code += bytes([0x83, 0xf8, BATTLE_EFFECT_STAGES[0], 0x74, 5])          # cmp eax,14; je all (skip the next 5)
    code += bytes([0x83, 0xf8, BATTLE_EFFECT_STAGES[1], 0x75, 7 * len(rest)])  # cmp eax,49; jne capped
    for k in rest + capped:
        code += stores[k]
    if len(code) > BATTLE_EFFECT_LEN:
        raise SystemExit(f'battle start effect block: {len(code)} bytes, {BATTLE_EFFECT_LEN} available')
    code += b'\x90' * (BATTLE_EFFECT_LEN - len(code))
    if cull_max is not None:
        groups = ', '.join(f'{k}: {defaults[k]:g}' for k in capped) or 'none'
        notes.append(f'effect cull distances capped at {cull_max} (groups {groups}; stages 14/49: all {cull:g})')
    # The first two instructions (mov rax,[r12]; mov eax,[rax+0x40db8]) stay as they are: the write starts after them.
    keep = BATTLE_EFFECT_KEEP
    if code[:keep] != image[at:at + keep]:
        raise SystemExit('battle start effect block: its first two instructions differ')
    return [(at + keep, bytes(code[keep:]))], [f'{", ".join(notes)} (battle start block {at:#x}, sEffect pointer '
                                               f'{seffect:#x})']


# --no-stage-fog, --no-stage-image-filter (B4S 2026-12-07, agent MAPFX-PATCH): stage units whose draw is pointed at
# cUnit's empty draw in their vtables (slot +0x60, as --no-shadows does): pointer slots only, no code changes, so the
# recompiled module runs everything natively.
#   - Fog: uBasaraFog (vtable 0x12f0d60; in all 335 stage schedulers that place units) and its base uColorFog (0x13d3990,
#     placed by no data) share the draw 0xae32e0: a full-screen pass over the scene's depth. It returns at its start
#     when the scene has no depth input ([cDraw+0x310]/[+0x4f0]), so "fog not drawn" is a state the engine has. The
#     other fog/scattering/haze classes (uColorFogFilter, uNoiseFogFilter, uLightScatteringFilter/Fog, uHazeFilter,
#     uVolumeNoiseFilter) are placed by no file of the game (all 6,224 archives searched): nothing to skip.
#   - uBasaraImagePlaneFilter (vtable 0x12f1210; 131 mission schedulers): the stage's screen overlay planes (a texture
#     such as st\textures\imflter00, light position, front/back/left/right colours). Its draw 0x1db450 returns at its
#     start without a texture. uImagePlaneFilter (the menus' scene texture) is another class and stays.
STAGE_FOG_DRAW_PAT = ("55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 e4 e0 ff ff ff 48 81 ec 60 01 00 00 49 89 f4 "
                      "48 89 fb 48 89 5c 24 30 48 8b 0d ?? ?? ?? ?? 48 8b 01 48 89 84 24 40 01 00 00 "
                      "80 bb f4 02 00 00 00 0f 85 ?? ?? ?? ?? 49 8b 84 24 10 03 00 00 48 85 c0")
STAGE_IMAGE_FILTER_DRAW_PAT = ("55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec a8 01 00 00 49 89 f7 49 89 fe "
                               "48 8b 1d ?? ?? ?? ?? 48 8b 03 48 89 45 d0 e8 ?? ?? ?? ?? c4 c1 78 10 46 50 "
                               "c5 f8 29 85 00 ff ff ff 49 83 7e 60 00 0f 84")


def unit_draw_skip(bp, image, slots, pattern, what, count):
    """[(image offset, 8-byte pointer)] and a note: every vtable slot holding the draw found by pattern pointed at
    cUnit's empty draw. count: the number of vtables expected to hold it."""
    draw = one_site(bp, image, pattern, f'{what} draw')
    held = sorted(s for s, t in slots.items() if t == draw)
    if len(held) != count:
        raise SystemExit(f'{what}: {len(held)} vtable slots hold its draw {draw:#x} (need {count})')
    _, empty = unit_defaults(image, slots)
    writes = [(s, struct.pack('<Q', bp.EBOOT_BASE + empty)) for s in held]
    return writes, (f'no {what} (draw {draw:#x} -> {empty:#x} in the vtables at '
                    f'{", ".join(hex(s - UNIT_DRAW_SLOT) for s in held)})')


# --model-lod-scale K, --actor-lod-scale K (B4S 2026-12-07, agent LODMOD; docs/research/model-lod-patch.md, opt-in,
# untested on the phone): every model's LOD distances times K (0.25..1), so lower LODs come K times as near.
#   Each uModel carries mLODLowDist (+0x178) and mLODMidDist (+0x17c): floats from the model file's two integers (rModel
#   +0x124 and +0x120, copied by uModel's model setter 0xa77360; the constructor 0xa76b60 sets 1000 and 3000) or from the
#   property list (0xa78aef, 0xa78bbb). Unless mLODType (bits 41-44 of +0x120; the constructor sets -1, "by distance")
#   forces a level, the draw picks the parts' LOD mask m from the camera distance d, first truncated to whole units:
#     vcvttss2si r32,xmm1; vcvtsi2ss xmm1,xmm0,r32           ; d = (float)(int)d
#     vucomiss xmm1,[reg+0x178]; mov m,4; ja done            ; beyond mLODLowDist: low (4)
#     mov m,2; vucomiss xmm1,[reg+0x17c]; ja done; mov m,1   ; beyond mLODMidDist: mid (2), else high (1)
#   A part is drawn only when its LOD bits (0xa7c4e0: the top byte of its first qword) share a bit with m, so parts made
#   only for the nearer levels also drop out beyond those distances.
# Seven functions carry the choice (v1.02: every "+0x178 then +0x17c" compare pair in the eboot's code):
#   --model-lod-scale: the uModel draw 0xa7c240 (site 0xa7c36b; vtable +0xe0 of the uModel / uBaseModel family, which by
#     their DTI initialisers include uBasaraSdlBaseModel, uGroundMdl and uModelSky, and the fallback of the classes below)
#     and 0xa7cbd0 (site 0xa7cc4f, xmm0, 12 bytes with a vxorps between; called from 0xa7dbb0);
#   --actor-lod-scale: their own copies in the draws of uBasaraModel (0x1e18f0, the +0xe0 of 692 vtables: characters,
#     horses, item boxes, SDL models with collision), uActorModel/uDemoModel (0xb12860), uSynchroModel (0xb2bce0),
#     uSwingModel (0xb6de80, view depth instead of distance) and uSwingJointModel (0xb6f730).
# The patch puts vmulss xmm1,xmm1,[rip+slot] (8 bytes; xmm0 and a 4-byte nop at 0xa7cc4f) in place of the truncation
# pair: d / K is compared with the same distances. In all seven the integer register and the xmm register's upper lanes
# are written again before any read after the choice, and vmulss leaves the flags alone as the pair does.
# The factor 1/K is a float the patch writes into a slot of zero padding: the zero run 0x1063e11..0x1064220 of the
# read-only segment, after krixsan's font canary trampoline (0x1063e20..0x1063e3e, which already lives in it; only an
# address compare at 0xdb774 and no relocation reach the run). The code bytes therefore do not depend on K: one module variant per function serves every
# K (the module hashes a function's own bytes). Two slots: --model-lod-scale's, then --actor-lod-scale's.
# Module: none of the seven has a variant in all6c-sr, and native code calls 0xa7c240 (4 B/BL), 0xa7cbd0, 0xb12860 and
# 0xb2bce0 (1 each) directly. Without a module lifted with such a file those calls run the unpatched lift.
MODEL_LOD_SLOTS = 0x1063e40
MODEL_LOD_SCALES = (0.25, 1.0)
MODEL_LOD_BASE_PAT = ('c5 f2 5c 8f 94 02 00 00 c5 ea 5c 97 98 02 00 00 c5 e2 5c 9f 9c 02 00 00 c5 ea 59 d2 c5 f2 59 c9 '
                      'c5 e2 59 db c5 f2 58 ca c5 f2 58 cb c5 fa 51 c9 c5 fa 2c c1 c5 fa 2a c8 c4 c1 78 2e 8f 78 01 00 00')
MODEL_LOD_BASE_AT = 48  # the uModel draw's truncation pair (0xa7c36b)
MODEL_LOD_BASE2_PAT = 'c5 fa 51 c0 c5 fa 2c c0 c5 f8 57 c0 c5 fa 2a c0 c4 c1 78 2e 85 78 01 00 00 bb 04 00 00 00 77 15'
MODEL_LOD_BASE2_AT = 4  # vcvttss2si eax,xmm0; vxorps xmm0,xmm0,xmm0; vcvtsi2ss xmm0,xmm0,eax (0xa7cc4f)
MODEL_LOD_PAIRS = 6     # 8-byte truncation pairs: the uModel draw's and the five copies


def model_lod_pairs(image):
    """Offsets of every vcvttss2si r32,xmm1; vcvtsi2ss xmm1,xmm0,r32 whose result goes straight into
    vucomiss xmm1,[reg+0x178], with a vucomiss xmm1,[reg+0x17c] within 24 bytes after (the LOD choice above)."""
    def compare(p, disp):  # vucomiss xmm1,[r8-r15 + disp32]: its length, else 0
        if image[p:p + 4] != b'\xc4\xc1\x78\x2e' or image[p + 4] >> 3 != 0x11:
            return 0
        q = p + 5 + (image[p + 4] & 7 == 4)  # r12 takes a SIB byte
        return q + 4 - p if struct.unpack_from('<I', image, q)[0] == disp else 0
    found = []
    at = image.find(b'\xc5\xfa\x2c')
    while at != -1:
        m1, m2 = image[at + 3], image[at + 7]
        if (m1 & 0xC7 == 0xC1 and image[at + 4:at + 7] == b'\xc5\xfa\x2a' and m2 & 0xF8 == 0xC8
                and m2 & 7 == (m1 >> 3) & 7):
            n = compare(at + 8, 0x178)
            if n and any(compare(q, 0x17c) for q in range(at + 8 + n, at + 8 + n + 24)):
                found.append(at)
        at = image.find(b'\xc5\xfa\x2c', at + 1)
    return found


def model_lod_patches(bp, image, game, model_scale, actor_scale):
    """[(image offset, bytes)] and notes for --model-lod-scale and --actor-lod-scale (above)."""
    if model_scale is None and actor_scale is None:
        return [], []
    lo, hi = MODEL_LOD_SCALES
    for name, k in (('--model-lod-scale', model_scale), ('--actor-lod-scale', actor_scale)):
        if k is not None and not lo <= k <= hi:
            raise SystemExit(f'{name}: {lo:g}..{hi:g}')
    base = one_site(bp, image, MODEL_LOD_BASE_PAT, 'uModel draw LOD choice') + MODEL_LOD_BASE_AT
    base2 = one_site(bp, image, MODEL_LOD_BASE2_PAT, 'second uModel LOD choice') + MODEL_LOD_BASE2_AT
    pairs = model_lod_pairs(image)
    if len(pairs) != MODEL_LOD_PAIRS or base not in pairs:
        raise SystemExit(f'model LOD choice: {len(pairs)} truncation pairs (need {MODEL_LOD_PAIRS}, '
                         f'one of them at {base:#x})')
    # The slots: zero padding in a read-only segment from the canary trampoline's end on, under no relocation.
    _, _, ph, _, _ = prepare.parse_self((Path(game) / 'eboot.bin').read_bytes())
    seg = [p for p in ph if p['type'] == PT_LOAD and p['vaddr'] <= MODEL_LOD_SLOTS < p['vaddr'] + p['filesz'] - 8]
    pad = bp.CANARY_TRAMPOLINE + len(bp.CANARY_TRAMPOLINE_BYTES)
    if len(seg) != 1 or seg[0]['flags'] & 2 or not pad <= MODEL_LOD_SLOTS or any(image[pad:MODEL_LOD_SLOTS + 24]):
        raise SystemExit(f'model LOD slots at {MODEL_LOD_SLOTS:#x}: not zero padding of a read-only segment')
    if any(MODEL_LOD_SLOTS - 8 < s < MODEL_LOD_SLOTS + 8 for s in pointer_slots(game)):
        raise SystemExit(f'model LOD slots at {MODEL_LOD_SLOTS:#x}: under a relocation')
    writes, notes = [], []
    for what, k, sites, slot in (('model', model_scale, [base, base2], MODEL_LOD_SLOTS),
                                 ('actor', actor_scale, [p for p in pairs if p != base], MODEL_LOD_SLOTS + 4)):
        if k is None:
            continue
        for at in sites:
            if at == base2:  # vmulss xmm0,xmm0,[rip+slot]; nop dword [rax+0]
                code = bytes.fromhex('c5 fa 59 05') + struct.pack('<i', slot - (at + 8)) + bytes.fromhex('0f 1f 40 00')
            else:            # vmulss xmm1,xmm1,[rip+slot]
                code = bytes.fromhex('c5 f2 59 0d') + struct.pack('<i', slot - (at + 8))
            writes.append((at, code))
        writes.append((slot, struct.pack('<f', 1.0 / k)))
        notes.append(f'{what} LOD distances x{k:g} (choice at {", ".join(hex(s) for s in sites)}; '
                     f'1/K = {struct.unpack("<f", struct.pack("<f", 1.0 / k))[0]:.7g} at {slot:#x})')
    return writes, notes


# B4S (2026-12-08, agent WIDESCREEN; docs/research/widescreen-2026-12-08.md, opt-in prototype): --hor-plus-motion-camera.
# Every perspective camera of the game is a uCamera (mFarPlane +0x40, mNearPlane +0x44, mAspect +0x48, mFov +0x4c in
# degrees). sCamera's update (0xd91ee0) writes mAspect from its viewport each frame: the region's width / height, and the
# region is the render size (sRender +0xb8/+0xbc, which the resolution patch writes; 0xd90990), the scene texture's size
# for a viewport with one, or mVirtualRect (2x the render size) in mode 0xa. The projections (camera vtable +0xa8: the
# game's camera 0x1d2ca0, MT's 0xae8a50, uMotionCamera's 0xb394e0) call the perspective builder 0x9d9d50, which takes mFov
# as the VERTICAL field of view (m11 = 1/tan(fov/2), m00 = m11/aspect). A wider render size is therefore Hor+ already.
# The exception: uMotionCamera (event and cutscene cameras that play an rCameraList) with mFovType (+0xe4) set multiplies
# m00 and m11 by mAspect after the builder, which makes mFov the HORIZONTAL field of view: on a wider screen that keeps
# the width and cuts the top and bottom (Vert-). The patch multiplies by 16/9 instead of mAspect (a float in the zero
# padding after the model LOD slots), so such a camera shows the vertical field it showed on the PS4 and more at the
# sides. The block (0xb3954c, 43 bytes, after the cmp of mFovType):
#   vmovss xmm0,[rip+K]; vmulss xmm1,xmm0,[r14]; vmovss [r14],xmm1; vmulss xmm0,xmm0,[r14+0x14]; vmovss [r14+0x14],xmm0
#   (was: vmovss xmm0,[rbx+0x48]; xmm1 = 1/xmm0; m00 = m00 / xmm1; m11 = m11 * xmm0); 13 bytes of nop
# Module: 0xb394e0 is reached through vtables only; without a lifted variant it runs under FEX (once per motion camera
# per frame; check_patches.py --module reports it). The block's bytes do not depend on the size (16/9 lives in the
# slot): the module of 2026-12-08 (agent WIDEFEX, build/recomp-wide, docs/research/widescreen-fex-2026-12-08.md) has
# its variant g_b394e0_p667f7efd, native for every render size.
MOTION_CAM_HFOV_PAT = ('c5 fa 10 43 48 c5 fa 10 0d ?? ?? ?? ?? c5 f2 5e c8 c4 c1 7a 10 16 c5 ea 5e c9 c4 c1 7a 11 0e '
                       'c4 c1 7a 59 46 14 c4 c1 7a 11 46 14 4c 89 f0')
MOTION_CAM_HFOV_LEN = 43
MOTION_CAM_FOVTYPE_PAT = '83 bb e4 00 00 00 00 74 2b'  # cmp dword [rbx+0xe4], 0; je (the block) - right before it
WIDE_ASPECT_SLOT = 0x1063e48  # after MODEL_LOD_SLOTS' two floats, in the same zero run
WIDE_ASPECT = 16.0 / 9.0


def motion_camera_hor_plus(bp, image, game):
    """[(image offset, bytes)] and a note: uMotionCamera's horizontal-FOV mode keeps the 16:9 vertical FOV (above)."""
    at = one_site(bp, image, MOTION_CAM_HFOV_PAT, 'uMotionCamera horizontal FOV block')
    if image[at - 9:at] != bytes.fromhex(MOTION_CAM_FOVTYPE_PAT):
        raise SystemExit(f'uMotionCamera horizontal FOV block at {at:#x}: not right after the mFovType test')
    _, _, ph, _, _ = prepare.parse_self((Path(game) / 'eboot.bin').read_bytes())
    seg = [p for p in ph if p['type'] == PT_LOAD and p['vaddr'] <= WIDE_ASPECT_SLOT < p['vaddr'] + p['filesz'] - 4]
    if len(seg) != 1 or seg[0]['flags'] & 2 or any(image[WIDE_ASPECT_SLOT:WIDE_ASPECT_SLOT + 8]):
        raise SystemExit(f'16/9 slot at {WIDE_ASPECT_SLOT:#x}: not zero padding of a read-only segment')
    if any(WIDE_ASPECT_SLOT - 8 < s < WIDE_ASPECT_SLOT + 4 for s in pointer_slots(game)):
        raise SystemExit(f'16/9 slot at {WIDE_ASPECT_SLOT:#x}: under a relocation')
    code = (bytes.fromhex('c5 fa 10 05') + struct.pack('<i', WIDE_ASPECT_SLOT - (at + 8)) +  # vmovss xmm0,[rip+K]
            bytes.fromhex('c4 c1 7a 59 0e') +                                                 # vmulss xmm1,xmm0,[r14]
            bytes.fromhex('c4 c1 7a 11 0e') +                                                 # vmovss [r14],xmm1
            bytes.fromhex('c4 c1 7a 59 46 14') +                                              # vmulss xmm0,xmm0,[r14+0x14]
            bytes.fromhex('c4 c1 7a 11 46 14'))                                               # vmovss [r14+0x14],xmm0
    code += b'\x90' * (MOTION_CAM_HFOV_LEN - len(code))
    return ([(at, code), (WIDE_ASPECT_SLOT, struct.pack('<f', WIDE_ASPECT))],
            f'uMotionCamera horizontal FOV kept at the 16:9 vertical FOV (block {at:#x}, 16/9 at {WIDE_ASPECT_SLOT:#x})')


# B4S (2026-12-08, agent WIDESCREEN; docs/research/widescreen-2026-12-08.md, opt-in prototype): --gui-uniform, for a render
# size wider than 16:9. cGUI's scale table (0xaea860: sx = screen width / 1920, sy = screen height / 1080; 11
# ResolutionAdjust modes) after krixsan's unclamp (GUI_SCALE_CLAMP_PAT) gives modes 3 and 4 the per-axis (sx, sy): the
# HUD roots of the game's .gui files use mode 3 with an Alignment anchor (LeftTop, CenterCenter, RightTop; read from the
# files), so on a 20:9 screen every HUD element is drawn 1.24x wider than tall. The switch puts min(sx, sy) in modes 3 and
# 4 as well (the same bytes as krixsan's, xmm9..xmm12 from xmm2): identical at 16:9, shape kept and anchored to the
# screen's corners when wider. The world-to-HUD projection (0x1d8bc0, HUD_PROJ_CLAMP_PAT) maps x into a 1920-wide design
# space, which a uniform scale would squeeze into the left 16:9 part; with this switch its width constant is
# 1080 * W / H (a float in the zero padding after the 16/9 slot), so x covers the whole wide screen at scale sy.
# Module: both functions then match no variant of the 1.0 module and run under FEX (0xaea860 per GUI layout update;
# check_patches). The code bytes do not depend on the size (the width lives in the slot): the module of 2026-12-08
# (agent WIDEFEX, build/recomp-wide, docs/research/widescreen-fex-2026-12-08.md) has g_aea780_pfc2c9ac0 and
# g_1d8bc0_p9b09ed89 for them, native for every render size.
GUI_SCALE_UNIFORM = (bytes.fromhex('c5 78 28 c4 c5 f8 28 ec') +                # xmm8, xmm5 = max(x, y) (as krixsan)
                     bytes.fromhex('c5 78 28 ca c5 78 28 d2 c5 78 28 da c5 78 28 e2') +  # xmm9..xmm12 = min(x, y)
                     bytes.fromhex('c5 f8 28 fa c5 f8 28 da') +                # xmm7, xmm3 = min(x, y) (as krixsan)
                     bytes.fromhex('0f 1f 84 00 00 00 00 00'))
WIDE_DESIGN_W_SLOT = 0x1063e4c  # after WIDE_ASPECT_SLOT


def gui_uniform_patches(bp, image, game, w, h, viewport=False):
    """[(image offset, bytes)] and a note: --gui-uniform (above); with viewport, --hud-proj-viewport's block (below) in
    place of the design width slot."""
    if len(GUI_SCALE_UNIFORM) != len(bp.GUI_SCALE_UNCLAMP):
        raise SystemExit('GUI uniform scale: not the length of the unclamp')
    gui = one_site(bp, image, bp.GUI_SCALE_CLAMP_PAT, 'GUI scale clamp')
    if viewport:
        vw, vn = hud_proj_viewport_patch(bp, image)
        return [(gui, GUI_SCALE_UNIFORM)] + vw, f'GUI modes 3/4 uniform (code {gui:#x}), {vn}'
    proj = one_site(bp, image, bp.HUD_PROJ_CLAMP_PAT, 'HUD projection clamp')
    if any(image[WIDE_DESIGN_W_SLOT:WIDE_DESIGN_W_SLOT + 4]) or any(
            WIDE_DESIGN_W_SLOT - 8 < s < WIDE_DESIGN_W_SLOT + 4 for s in pointer_slots(game)):
        raise SystemExit(f'design width slot at {WIDE_DESIGN_W_SLOT:#x}: not free zero padding')
    width = 1080.0 * w / h
    return ([(gui, GUI_SCALE_UNIFORM),
             (proj + 4, struct.pack('<i', WIDE_DESIGN_W_SLOT - (proj + 8))),  # vmovss xmm4,[rip+slot] (was 1920.0)
             (WIDE_DESIGN_W_SLOT, struct.pack('<f', width))],
            f'GUI modes 3/4 uniform (code {gui:#x}), HUD projection {width:g} wide (code {proj:#x}, '
            f'slot {WIDE_DESIGN_W_SLOT:#x})')


# B4S (2026-12-11, agent SPLITGAUGE; docs/research/splitscreen-gauges-2026-12-11.md): --hud-proj-viewport, with --gui-uniform.
# The world-to-HUD projection 0x1d8bc0 (rdi the result, rdx the world point, ecx the sCamera viewport: the overhead gauges'
# uGUILifeGauge 0x4764b0 -> 0x477420/0x47a3c0/0x47aa70/0x47b5d0, uGUICannonGauge 0x40ff40, a uGUIMultiGauge 0x49e6a0)
# returns the point in a design space Dw x Dh over the viewport, x = Dw * (ndc x + 1) / 2, y = Dh * (1 - ndc y) / 2, without
# the viewport's offset: the GUI unit draws inside the viewport, its layout rect is the viewport's region (cDraw +0x134,
# 0xaea650 -> 0xaea780) and cGUI scales the gauge roots (ResolutionAdjust 3) by that rect / 1920x1080. --gui-uniform makes
# that scale min(sx, sy) and Dw the full screen's 1080 * W / H (the slot): right for the full screen, but a 2-player
# viewport (sCamera mMode 2/3: the top or bottom half, W x H/2) is twice as wide for its height, so its scale is sy of the
# half and every gauge lands at half its x (towards the viewport's left edge; y right): the owner's screenshot of
# 2026-12-11. This block makes the design space the viewport's own at the uniform scale, Dw = Wv / s, Dh = Hv / s with
# s = max(min(Wv / 1920, Hv / 1080), FLT_EPSILON) from the region it reads anyway: the slot's 1080 * W / H for the full
# screen, 1080 * W / (H / 2) for a half, and also right for a viewport narrower than 16:9. It replaces the region's
# conversion and krixsan's clamp (0x1d8f35..0x1d8f6f, 58 bytes; the region load before it and everything after stay):
#   vpshufd xmm4,xmm3,0x44; vpsubd xmm4,xmm3,xmm4; vcvtdq2ps xmm4,xmm4          (0, 0, Wv, Hv)
#   vdivps xmm5,xmm4,[rip+K]                                                    K = (FLT_EPSILON, 1, 1920, 1080) at 0x10b4c98:
#                                                                               (0, 0, sx, sy), no lane divides by zero
#   vpshufd xmm6,xmm5,0xb4; vminps xmm6,xmm5,xmm6                               s in lanes 2 and 3
#   vbroadcastss xmm7,[rip+FLT_EPSILON]; vmaxps xmm6,xmm6,xmm7                  an empty region gives 0, not NaN
#   vdivps xmm4,xmm4,xmm6; vmovhlps xmm1,xmm4,xmm4; vpshufd xmm3,xmm4,0xff      xmm1 = Dw, xmm3 = Dh (as the clamp left them)
# The constants are the game's own (the clamp's 1920 and 1080 and the w test's epsilon), so no slot and the same bytes for
# every size. Module: 0x1d8bc0 has variants (krixsan's clamp, --gui-uniform's g_1d8bc0_p9b09ed89), so a module without one
# for these bytes runs it under FEX for every gauge every frame (right, slow; check_patches.py --module reports it). The
# modules of 2026-12-11 (v8.2 LDAPR 16c8326d, ARMv8.0 29c84551; the docs' section 10) have g_1d8bc0_p91579c9b, and since
# then the block is part of --wide-layer / AppFiles.widePatch (13 writes: the block in place of the rel32 and the slot).
HUD_PROJ_REGION_PAT = ('c5 f9 6f 9d 50 ff ff ff c4 e3 79 16 d8 02 c5 f9 7e d9 29 c8 c5 fa 2a c8 '
                       'c4 e3 79 16 d8 03 c4 e3 79 16 d9 01 29 c8 c5 fa 2a d8')  # region load, r - l, b - t as floats
HUD_PROJ_REGION_LOAD = 8   # vmovdqa xmm3, [rbp-0xb0] (l, t, r, b) stays
HUD_PROJ_CONSTS = 0x10b4c98  # FLT_EPSILON, 1.0, 1920.0, 1080.0 (rodata of the projection)


def hud_proj_viewport_patch(bp, image):
    """[(image offset, bytes)] and a note: --hud-proj-viewport (above)."""
    proj = one_site(bp, image, bp.HUD_PROJ_CLAMP_PAT, 'HUD projection clamp')
    region = proj - len(bytes.fromhex(HUD_PROJ_REGION_PAT.replace(' ', '')))
    if image[region:proj] != bytes.fromhex(HUD_PROJ_REGION_PAT):
        raise SystemExit(f'HUD projection at {proj:#x}: not after its region conversion')
    end = proj + len(bytes.fromhex(bp.HUD_PROJ_CLAMP_PAT.replace(' ', '')))
    if struct.unpack_from('<4f', image, HUD_PROJ_CONSTS) != (struct.unpack('<f', b'\0\0\0\x34')[0], 1.0, 1920.0, 1080.0):
        raise SystemExit(f'HUD projection constants at {HUD_PROJ_CONSTS:#x}: not epsilon, 1, 1920, 1080')
    at = region + HUD_PROJ_REGION_LOAD
    a = _LiteAsm(at)
    a.raw('c5 f9 70 e3 44 c5 e1 fa e4 c5 f8 5b e4')   # vpshufd xmm4,xmm3,0x44; vpsubd xmm4,xmm3,xmm4; vcvtdq2ps xmm4,xmm4
    a.rip('c5 d8 5e 2d', HUD_PROJ_CONSTS)             # vdivps xmm5,xmm4,[rip+K]
    a.raw('c5 f9 70 f5 b4 c5 d0 5d f6')               # vpshufd xmm6,xmm5,0xb4; vminps xmm6,xmm5,xmm6
    a.rip('c4 e2 79 18 3d', HUD_PROJ_CONSTS)          # vbroadcastss xmm7,[rip+FLT_EPSILON]
    a.raw('c5 c8 5f f7 c5 d8 5e e6')                  # vmaxps xmm6,xmm6,xmm7; vdivps xmm4,xmm4,xmm6
    a.raw('c5 d8 12 cc c5 f9 70 dc ff')               # vmovhlps xmm1,xmm4,xmm4; vpshufd xmm3,xmm4,0xff
    code = a.done()
    if len(code) > end - at:
        raise SystemExit(f'HUD projection block: {len(code)} B, more than {end - at}')
    pad = end - at - len(code)
    code += bytes.fromhex('66 90') if pad == 2 else b'\x90' * pad  # one 2-byte nop (56 + 2 bytes in v1.02)
    return ([(at, code)], f'HUD projection in the viewport\'s own design space (code {at:#x}..{end:#x})')


# B4S (2026-12-09, agent WIDEMENU; docs/research/widescreen-2026-12-08.md section 14): --gui-center, with --gui-uniform on
# a render size wider than 16:9: the menus in the middle of the screen instead of the left 16:9 part.
# Every full-screen menu layout (title, titlemenu, charasele00/01, kassen_menu, stage_sel_free, menu_bg, button, settei,
# weplist, pllist, result_general, gallery_*... read from the .gui files in rom/ui/*.arc) hangs its whole 1280x720 design
# under one root "n_LeftTop" with Alignment 1 (LeftTop) and ResolutionAdjust 3. cGUI places such a root at its LeftTop
# anchor point: the rect's left-top corner. With --gui-uniform's scale (min(sx, sy) = sy on a wide screen) the design
# then covers x = 0 .. H * 16/9, the left 16:9 part. Alignment 0 elements (the battle gauges, hud00's n_LeftBottom and
# n_EmGauge) take their parent's position, not an anchor; the minimap (icon) uses RightTop, the pause menu, dialogs and
# banners CenterCenter. The anchor points come from one function, 0xaec2d0 (rdi the uGUI unit, rsi its screen rect),
# which the GUI scale 0xaea780 calls only when the rect changes. The switch rewrites it in place: the same nine points
# with the same float operations, except LeftTop's x, which moves right by dx = max(0, (W - H * w / h) / 2) (w x h the
# layout's reference size, rGUI +0x80/+0x84, 1920x1080): the left edge of the 16:9 layout centred on the screen. At
# 16:9 or narrower dx is 0. The battle HUD keeps the left edge: the units uGUIHud (hud00: its LeftTop roots hold the
# seal / dice icons next to the gauge as well as the centre banner) and uGUICannonGauge (cannon, next to the gauge) are
# left out by their vtables, so the battle screen draws as before.
# Module: 0xaec2d0 has no variant in the 1.0 module nor in the 2026-12-08 widescreen one (838971e3, 1.0.1 to 1.1.0) and
# the GUI scale's lifts call it directly (3 B/BL), so with those modules the patch does nothing (the native lift keeps
# the old anchors). It needs the variant g_aec2d0_p94995ff8 (module of 2026-12-09, build/recomp-widemenu; lift input:
# tools/app/check_wide_layer.py --lift-inputs); the bytes do not depend on the size. Checked natively against the
# original by tools/bbprobe/gui_center_test.c.
GUI_ANCHORS = 0xaec2d0
GUI_ANCHORS_PAT = '48 81 c7 d4 01 00 00 31 c0 4c 8d 05 40 01 00 00 c5 fa 10 05 ?? ?? ?? ?? eb 10'
GUI_ANCHORS_LEN = 0x150  # up to its jump table at 0xaec420 (left as it is; the module hashes 372 bytes, table included)
GUI_ANCHOR_BASE = 0x1d0  # cGUI +0x1d0 + 8 * Alignment: (x, y) floats, Alignment 0..9 (0: none, then LT CT RT LC CC ...)
GUI_CENTER_KEEP = {'uGUIHud': 0x135b3b0, 'uGUICannonGauge': 0x1356030}  # units whose LeftTop stays at the left edge


def gui_center_patch(bp, image, game):
    """[(image offset, bytes)] and a note: --gui-center (above)."""
    at = one_site(bp, image, GUI_ANCHORS_PAT, 'GUI anchor points')
    if at != GUI_ANCHORS:
        raise SystemExit(f'GUI anchor points at {at:#x}, not {GUI_ANCHORS:#x}')
    table = at + GUI_ANCHORS_LEN
    if not all(at <= table + e < table for e in struct.unpack_from('<9i', image, table)):
        raise SystemExit(f'GUI anchor points: no jump table at {table:#x}')
    slots = pointer_slots(game)
    for cls, vt in GUI_CENTER_KEEP.items():
        if slots.get(vt + UNIT_DRAW_SLOT) != GUI_DRAW:
            raise SystemExit(f'{cls}: vtable {vt:#x} slot +{UNIT_DRAW_SLOT:#x} is not the GUI draw {GUI_DRAW:#x}')
    a = _LiteAsm(at)
    a.raw('8b 06 8b 4e 08 8b 56 04 44 8b 46 0c')    # eax = l; ecx = r; edx = t; r8d = b
    a.raw('29 c1 41 29 d0')                         # ecx = r - l; r8d = b - t
    a.raw('c5 f2 2a c8 c5 ea 2a d1 c5 e2 2a da c4 c1 5a 2a e0')  # xmm1 L, xmm2 W, xmm3 T, xmm4 H (vcvtsi2ss)
    a.raw('b8 00 00 00 3f c5 f9 6e c0')             # xmm0 = 0.5
    a.raw('c5 ea 59 e8 c5 f2 58 ed')                # xmm5 = L + W * 0.5 (centre x, as the original computes it)
    a.raw('c5 da 59 f0 c5 e2 58 f6')                # xmm6 = T + H * 0.5 (middle y)
    a.raw('c5 c0 57 ff')                            # xmm7 = dx = 0
    for vt in GUI_CENTER_KEEP.values():
        a.rip('48 8d 05', vt)                       # lea rax, [rip + vtable]
        a.raw('48 39 07'); a.j8(0x74, 'keep')       # cmp [rdi], rax; je keep
    a.raw('48 8b 87 00 01 00 00')                   # mov rax, [rdi + 0x100]: the rGUI
    a.raw('48 85 c0'); a.j8(0x74, 'keep')
    a.raw('8b 88 84 00 00 00')                      # mov ecx, [rax + 0x84]: reference height
    a.raw('85 c9'); a.j8(0x7E, 'keep')              # test ecx, ecx; jle keep
    a.raw('c5 3a 2a 80 80 00 00 00')                # vcvtsi2ss xmm8, xmm8, [rax + 0x80]: reference width
    a.raw('c5 32 2a c9 c4 41 3a 5e c1')             # xmm8 = w / h
    a.raw('c5 3a 59 c4 c4 41 6a 5c c0 c5 3a 59 c0')  # xmm8 = (W - H * w / h) * 0.5
    a.raw('c5 ba 5f ff')                            # vmaxss xmm7, xmm8, xmm7: dx = max(that, 0)
    a.label('keep')
    a.raw('c5 f2 58 d2 c5 e2 58 e4')                # xmm2 = L + W (right), xmm4 = T + H (bottom)
    a.raw('c5 f2 58 ff')                            # xmm7 = L + dx
    a.raw('48 c7 87 ' + struct.pack('<I', GUI_ANCHOR_BASE).hex() + ' 00 00 00 00')  # anchor 0 (none) = (0, 0)
    xmm = {'LT': 7, 'L': 1, 'C': 5, 'R': 2, 'T': 3, 'M': 6, 'B': 4}
    for k, (x, y) in enumerate((('LT', 'T'), ('C', 'T'), ('R', 'T'), ('L', 'M'), ('C', 'M'), ('R', 'M'),
                                ('L', 'B'), ('C', 'B'), ('R', 'B')), start=1):
        for half, reg in ((0, xmm[x]), (4, xmm[y])):  # vmovss [rdi + disp32], xmm
            a.raw('c5 fa 11 ' + f'{0x87 | reg << 3:02x} ' + struct.pack('<I', GUI_ANCHOR_BASE + 8 * k + half).hex())
    a.raw('c3')
    code = a.done()
    if len(code) > GUI_ANCHORS_LEN:
        raise SystemExit(f'GUI anchor points: {len(code)} B, more than the function\'s {GUI_ANCHORS_LEN}')
    code += b'\xcc' * (GUI_ANCHORS_LEN - len(code))
    return ([(at, code)], f'GUI LeftTop anchor at the centred 16:9 layout (code {at:#x}, {len(code)} B; '
                          f'{" and ".join(GUI_CENTER_KEEP)} keep the left edge)')


# B4S (2026-12-08, agent WIDEFEX; docs/research/widescreen-fex-2026-12-08.md): --wide-layer. The app makes the "Layar lebar"
# layer itself for the phone's screen (AppFiles.widePatch, laid over the preset's file): krixsan's 8 render size writes, then
# --gui-uniform's three and --hor-plus-motion-camera's two (B4S, 2026-12-09: then --gui-center's one, the anchor points;
# B4S, 2026-12-11: --gui-uniform's HUD projection rel32 and design width slot replaced by --hud-proj-viewport's block, so
# 13 writes). Only the render size writes (and with --hud-proj-slot the design width float, a data slot) depend on the size; the code bytes of the per-frame functions (the GUI scale 0xaea780, the HUD projection 0x1d8bc0
# and uMotionCamera's projection 0xb394e0) are the same for every W x H, so one module variant each serves every phone. The
# three sRender setup functions with the size writes run once at start (under FEX: no variant can hold every size).
def wide_layer(bp, image, game, name, viewport=True):
    """AppFiles.widePatch's 13 writes, in its order, for the render size RESOLUTION_SIZES[name] (B4S, 2026-12-11: the HUD
    projection block of --hud-proj-viewport); viewport=False: 1.1.1-dev's 14, the rel32 and the design width slot."""
    w, h = bp.RESOLUTION_SIZES[name]
    res = bp.resolution_patches(image, name)
    gui = one_site(bp, image, bp.GUI_SCALE_CLAMP_PAT, 'GUI scale clamp')
    size = res[:next((k for k, (off, _) in enumerate(res) if off == gui), len(res))]  # krixsan's groups 1-5
    if len(size) != 8:
        raise SystemExit(f'render size writes: {len(size)} (need 8)')
    gw, _ = gui_uniform_patches(bp, image, game, w, h, viewport)
    hw, _ = motion_camera_hor_plus(bp, image, game)
    cw, _ = gui_center_patch(bp, image, game)
    return size + gw + hw + cw


# B4S (2026-12-10, agent RES2K; docs/research/res-2k-2026-12-10.md): krixsan's resolution writes, as the presets take them.
#   - A write that carries the game's own bytes is left out (1080p: the 8 render size writes are 1920/1080 already;
#     check_bundled.py refuses a write equal to the game's bytes, and it would change nothing).
#   - Above 1080p krixsan adds three more (his group 9). Two of them, in uGUIIcon's two screen-to-icon functions (0x4a3170,
#     0x4a85d0), jump over "if (W > 1920) x *= W / 1920; if (H > 1080) y *= H / 1080" in integer division: the factor is 1
#     for every width below 3840 and height below 2160, so they are kept only from 3840 / 2160 on. Both functions have no
#     module variant and the module calls their lifts directly (46 and 1 B/BL), so the writes would not apply natively anyway.
#   - The third raises the Garlic heap (MT's "Garlic" heap, the last of the boot heaps 0x54d0 makes: 0x80000000 at 0x56c0)
#     to 3.5 GiB. 0x54d0 has no module variant and one direct BL to its lift, so natively the heap stays 2 GiB whatever the
#     file says; with Mode aman (FEX only) it would grow. Left out unless --garlic-heap, so both paths run the same heap.
ICON_INTEGER_SCALE_FROM = (3840, 2160)  # floor(W / 1920) or floor(H / 1080) is 2 from here on


def resolution_writes(bp, image, name, garlic_heap):
    """(writes, notes): bp.resolution_patches for `name`, minus the writes above (see the comment)."""
    w, h = bp.RESOLUTION_SIZES[name]
    writes = bp.resolution_patches(image, name)
    notes = []
    same = [(o, d) for o, d in writes if image[o:o + len(d)] == d]
    if same:
        notes.append(f'{len(same)} writes of the game\'s own bytes left out')
    writes = [(o, d) for o, d in writes if image[o:o + len(d)] != d]
    if w > 1920 or h > 1080:
        icon = {o + 6 for o in bp.find(image, bp.ICON_SCALE_W_PAT)} | {o + 5 for o in bp.find(image, bp.ICON_SCALE_H_PAT)}
        garlic = {o + 6 for o in bp.find(image, bp.GARLIC_PAT)}
        if w < ICON_INTEGER_SCALE_FROM[0] and h < ICON_INTEGER_SCALE_FROM[1] and icon:
            writes = [(o, d) for o, d in writes if o not in icon]
            notes.append(f'uGUIIcon integer scale left as the game\'s (x{w // 1920}, x{h // 1080}: '
                         f'{", ".join(hex(o) for o in sorted(icon))})')
        if not garlic_heap and garlic:
            writes = [(o, d) for o, d in writes if o not in garlic]
            notes.append(f'Garlic heap 2 GiB as the game\'s ({", ".join(hex(o) for o in sorted(garlic))}; --garlic-heap: 3.5 GiB)')
    return writes, notes


def one_site(bp, image, pattern, what):
    """The single image offset of pattern; SystemExit unless there is exactly one."""
    sites = bp.find(image, pattern)
    if len(sites) != 1:
        raise SystemExit(f'{what}: code found {len(sites)} times (need 1)')
    return sites[0]


def mobile_patches(bp, image, water_reflection, motion_blur, skip_filters):
    """[(image offset, bytes)] and notes for the mobile preset switches (B4S, see above)."""
    writes, notes = [], []
    if not water_reflection:
        at = one_site(bp, image, WATER_REFL_SETTER_PAT, 'water reflection setter')
        writes.append((at + WATER_REFL_SETTER_AT, WATER_REFL_SETTER_BYTES))
        notes.append(f'no water reflection (setter {at:#x})')
    if motion_blur in ('simple', 'off'):
        ctor = one_site(bp, image, MBLUR_CTOR_PAT, 'motion blur constructor')
        setter = one_site(bp, image, MBLUR_SETTER_PAT, 'motion blur setter')
        writes.append((ctor + MBLUR_CTOR_AT, b'\x00'))
        writes.append((setter, MBLUR_SETTER_BYTES))
        note = f'motion blur without reconstruction (constructor {ctor:#x}, setter {setter:#x})'
        if motion_blur == 'off':
            draw = one_site(bp, image, MBLUR_DRAW_PAT, 'motion blur draw')
            writes.append((draw, b'\xc3'))
            note = f'no motion blur (draw {draw:#x})'
        notes.append(note)
    for name in skip_filters:
        if name not in FILTER_DRAW_PATS:
            raise SystemExit(f'unknown filter {name}: {", ".join(FILTER_DRAW_PATS)}')
        at = one_site(bp, image, FILTER_DRAW_PATS[name], f'{name} filter draw')
        writes.append((at, b'\xc3'))
        notes.append(f'no {name} filter (draw {at:#x})')
    return writes, notes


# --- From launcher/basara4_patches.py of razzconnect/basara4-native-pc, commit 2101b12 (Razz;
# commits 22c4460, fc1ff3f, f0fff97 of 2026-11-16). That file's header: "Basara 4 PC - by Razz.
# Copyright (C) 2026 Razz. GPL-2.0-or-later (NOTICE.md)." B4S, 2026-12-01: taken as is, with
# krixsan's find() (identical to Razz's) and errors reported through make_patches' exit.

# uBasaraGUI's helper that places a 2D effect on a GUI node (the pause menu cursor glow, and the
# highlights of the restart sub-menu, confirmation popup, gallery tabs, game over and setup menus)
# converts the node's screen position to the effect's 1280x720 space as (x + x) / 3.0 and
# (y + y) / 3.0, i.e. x 1280/1920: right only on a 1920x1080 screen. Elsewhere the effect lands at
# position x W/1920 (720p: 0.67, 1440p: 1.33). The site, 56 bytes:
#   vmovss xmm0,[rbx+40h]; vmovss xmm1,[rbx+44h]; vaddss xmm0,xmm0,xmm0; vmovss xmm2,[rip+3.0];
#   vdivss xmm0,xmm0,xmm2; vmovd eax,xmm0; vaddss xmm0,xmm1,xmm1; vdivss xmm0,xmm0,xmm2;
#   vmovd ecx,xmm0; shl rcx,20h; or rax,rcx; mov [r14+148h],rax        (then pop rbx)
E2D_NODE_POS_PAT = ("c5 fa 10 43 40 c5 fa 10 4b 44 c5 fa 58 c0 c5 fa 10 15 ?? ?? ?? ?? c5 fa 5e c2 "
                    "c5 f9 7e c0 c5 f2 58 c1 c5 fa 5e c2 c5 f9 7e c1 48 c1 e1 20 48 09 c8 "
                    "49 89 86 48 01 00 00")
E2D_NODE_POS_LEN = 56
# uBasaraGUI's own 1280x720-to-screen scale, only read: lea rax,[rip+viewport pointer];
# mov rax,[rax]; vcvtdq2ps xmm0,[rax+0D30h] (the screen rect the render size patches fill);
# vmovhlps xmm1,xmm0,xmm0; vdivss xmm1,xmm1,[rip+1280.0] (720.0 follows it); vmovss [rdi],xmm1.
UBGUI_SCALE_PAT = ("48 8d 05 ?? ?? ?? ?? 48 8b 00 c5 f8 5b 80 30 0d 00 00 c5 f8 12 c8 "
                   "c5 f2 5e 0d ?? ?? ?? ?? c5 fa 11 0f")


def _rip_target(image, disp_at, next_ip):
    """The image offset a rip-relative operand points at (its rel32 at disp_at)."""
    return next_ip + struct.unpack_from('<i', image, disp_at)[0]


def _f32_at(image, at):
    if not 0 <= at <= len(image) - 4:
        raise ValueError(f'2D effect position patch: constant at image offset {at:#x} outside the image')
    return struct.unpack_from('<f', image, at)[0]


def e2d_node_pos_patch(bp, image):
    """[(image offset, bytes)] that place 2D effects on GUI nodes with the screen's real size:
    effect = node / (W / 1280, H / 720), W x H from the screen rect, per axis. [] when this eboot
    does not have the code; ValueError when it has it but not as expected (nothing is written)."""
    sites = bp.find(image, E2D_NODE_POS_PAT)
    if not sites:
        return []
    if len(sites) > 1:
        raise ValueError(f'2D effect position code found {len(sites)} times')
    scales = bp.find(image, UBGUI_SCALE_PAT)
    if len(scales) != 1:
        raise ValueError(f'GUI screen scale code found {len(scales)} times (need 1)')
    a, u = sites[0], scales[0]
    if _f32_at(image, _rip_target(image, a + 18, a + 22)) != 3.0:
        raise ValueError(f'2D effect position code at {a:#x} does not divide by 3.0')
    viewport = _rip_target(image, u + 3, u + 7)  # a pointer in .bss, filled at run time
    rect = image[u + 14:u + 18]  # the game's own displacement of the screen rect (vcvtdq2ps)
    const = _rip_target(image, u + 26, u + 30)
    if (_f32_at(image, const), _f32_at(image, const + 4)) != (1280.0, 720.0):
        raise ValueError(f'GUI screen scale code at {u:#x} does not divide by 1280/720')
    if a + E2D_NODE_POS_LEN >= len(image) or image[a + E2D_NODE_POS_LEN] != 0x5b:
        raise ValueError(f'2D effect position code at {a:#x} is not followed by pop rbx')

    def rel32(target, next_ip):
        return struct.pack('<i', target - next_ip)

    code = (b'\x48\x8d\x05' + rel32(viewport, a + 7) +                 # lea rax,[rip+viewport ptr]
            b'\x48\x8b\x00' +                                          # mov rax,[rax]
            b'\xc5\xf8\x5b\x90' + rect +                               # vcvtdq2ps xmm2,[rax+rect]
            b'\xc5\xe8\x12\xd2' +                                      # vmovhlps xmm2,xmm2,xmm2: W, H
            b'\xc5\xe8\x5e\x15' + rel32(const, a + 30) +               # vdivps xmm2,xmm2,[1280, 720]
            b'\xc5\xfa\x7e\x43\x40' +                                  # vmovq xmm0,[rbx+40h]: x, y
            b'\xc5\xf8\x5e\xc2' +                                      # vdivps xmm0,xmm0,xmm2
            b'\xc4\xc1\x79\xd6\x86\x48\x01\x00\x00' +                  # vmovq [r14+148h],xmm0
            b'\xc4\xe1\xf9\x7e\xc0' +                                  # vmovq rax,xmm0 (as before)
            b'\x0f\x1f\x00')                                           # 3-byte nop
    assert len(code) == E2D_NODE_POS_LEN
    return [(a, code)]


# The game's motion blur (uMotionBlurFilter) splits the render target into 20x20 pixel tiles and
# rounds the tile count up, (W + 19) / 20 x (H + 19) / 20: a side that is not a whole number of tiles
# leaves the last tile partly outside the image, where it reads motion that is not there and blurs a
# band along that edge (854x480: every column from 820). Every render size is therefore whole tiles.
RENDER_TILE = 20


def render_size(width, height):
    """The render size for a target screen size: each side rounded up to whole RENDER_TILE tiles."""
    return (-(-width // RENDER_TILE) * RENDER_TILE, -(-height // RENDER_TILE) * RENDER_TILE)

# --- end of Razz's code


# B4S, 2026-12-09 (docs/research/lite-edition-2026-12-09.md part A, the owner's decisions of the same day): --lite-hud,
# only the "HUD minimal" layer (app/src/main/assets/boot/patches-litehud.bin), which the launcher lays over every preset
# after patches-cheats.bin (AppFiles.patchLayers). The battle's GUI units draw through their vtable slot +0x60
# (uBasaraGUI's 0x1d77f0: the unit's switches +0x2cd/+0x2ce, then uGUI's draw 0xaea650, whose tree walk 0xc25380 draws an
# instance only while (flags +0x54 & 9) == 9 and skips its children otherwise). The layer points four classes' slot at
# stubs in the zero run after the cheats' caves. Each stub tests its bit of the flag byte LITE_HUD_FLAGS; clear, it
# jumps to the class's own draw and does nothing else. Set:
#   - uGUIPlInfo (item / skill acquired) and uGUIGate (the gate-open banner): the unit is not drawn;
#   - uGUIHud (ui\gui\hud\hud00) and uGUIGuide (hud01): a shared routine clears Visible (bit 0 of +0x54) on the listed
#     instances that have it (by record index in the unit's instance table [unit+0x110], below the count in its rGUI's
#     header [[unit+0x100]+0x70]+0x44), calls the draw, and sets the bit again on exactly those. The game's update
#     (0xc252b0, which never reads Visible), its sequences, timers, voice tags and its own Visible setter see no change.
# Bit 1 dialog: hud00 [37] n_CenterCenter (SerihuM, the dialog box with a portrait; SenkyoM, battle reports; TasseiM,
# "achieved"; 1P and 2P). Bit 2 notice: uGUIPlInfo, uGUIGate and hud01's notices (item, level up, new skill, stat up,
# money). The owner keeps the over-head names and HP bars (uGUILifeGauge, vtable 0x135c6d0, draw 0x47bba0: ally bars
# matter in escort missions) and the enemy general's bar (hud00 [17] n_EmGauge): bits 4 (tags) and 8 (boss) are
# reserved, and the file has neither.
# The flag byte lies after the eboot's data segment, beside the cheats' flags (make_cheats.FLAGS), where no patch can
# write: the loader sets it (b4s/loader.c setup_lite_hud, B4S_LITE_HUD) and the in-game menu flips it. Only pointer
# slots (whole RELATIVE slots, rebased by the loader as --no-shadows' are) and bytes in a zero run change, no function's
# bytes, so the recompiled module keeps every function native (check_patches.py --module); the stubs run under FEX
# (reached through the slots by b4s_recomp_call) and call the native draw.
LITE_HUD_FLAGS = 0x153df08     # one byte after the data segment's end, on its last page (the cheats' flags: 0x153df00..02)
LITE_HUD_CAVE = 0x10640e0      # after patches-cheats.bin's caves (make_cheats.CAVE_BASE 0x1063f00 + 480 B)
LITE_HUD_CAVE_END = 0x1064220  # the end of that zero run (make_cheats.CAVE_RUN_END)
LITE_HUD_DIALOG, LITE_HUD_NOTICE = 1, 2
GUI_DRAW = 0x1d77f0
GUI_DRAW_BYTES = '80 bf cd 02 00 00 00 75 09 80 bf ce 02 00 00 00 74 05 e9'  # cmp [rdi+0x2cd], 0; jne; ...; jmp 0xaea650
GUI_TYPE = 0x22948394          # rGUI's type hash in an .arc entry
# class: (vtable, its draw in slot +0x60, the hidden part: [(instance index, its name in the .gui file, bit)] or the bit
# of the whole unit, the .gui file in ui\game.arc). v1.02, from the class names (name -> DTI -> constructor -> vtable).
LITE_HUD_UNITS = {
    'uGUIHud': (0x135b3b0, GUI_DRAW, [(37, 'n_CenterCenter', LITE_HUD_DIALOG)], 'hud00'),
    'uGUIGuide': (0x135aae0, GUI_DRAW, [(3, 'Item', LITE_HUD_NOTICE), (5, 'LevelUp', LITE_HUD_NOTICE),
                                        (6, 'a_Arts', LITE_HUD_NOTICE), (9, 'ParaUp00', LITE_HUD_NOTICE),
                                        (10, 'ParaUp01', LITE_HUD_NOTICE), (11, 'ParaUp02', LITE_HUD_NOTICE),
                                        (12, 'ParaUp03', LITE_HUD_NOTICE), (14, 'MoneyPlus', LITE_HUD_NOTICE),
                                        (15, 'MoneyPlus2', LITE_HUD_NOTICE)], 'hud01'),
    'uGUIPlInfo': (0x1362330, GUI_DRAW, LITE_HUD_NOTICE, None),
    'uGUIGate': (0x135a8d0, GUI_DRAW, LITE_HUD_NOTICE, None),
}
LITE_HUD_MAX_HIDDEN = 16       # instances one draw hides at most (the routine's stack array)


class _LiteAsm:
    """x86-64 bytes at a known image offset: rel8 jumps to labels, rel32 jumps and rip-relative operands to offsets."""

    def __init__(self, at):
        self.at, self.b, self.labels, self.fixups = at, bytearray(), {}, []

    def here(self):
        return self.at + len(self.b)

    def raw(self, text):
        self.b += bytes.fromhex(text)

    def rip(self, before, target, after=''):
        """An instruction whose rip-relative disp32 lies between `before` and `after` (an immediate)."""
        b, a = bytes.fromhex(before), bytes.fromhex(after)
        self.b += b + struct.pack('<i', target - (self.here() + len(b) + 4 + len(a))) + a

    def rel32(self, opcode, target):
        """jmp (e9) or jcc (0f 8x) rel32 to an image offset."""
        o = bytes.fromhex(opcode)
        self.b += o + struct.pack('<i', target - (self.here() + len(o) + 4))

    def j8(self, opcode, label):
        self.b += bytes([opcode, 0])
        self.fixups.append((len(self.b) - 1, label))

    def label(self, name):
        self.labels[name] = self.here()

    def done(self):
        for pos, name in self.fixups:
            rel = self.labels[name] - (self.at + pos + 1)
            if not -128 <= rel <= 127:
                raise SystemExit(f'lite HUD cave: short jump to {name} out of range')
            self.b[pos] = rel & 0xFF
        return bytes(self.b)


def _lite_hud_hide_routine(a):
    """The shared routine: rdi the unit, rsi the draw context, r10 the list ((index, bit) byte pairs ending in 0xff),
    r11 the class's draw. Clears Visible on the listed instances whose bit is set in the flag byte, calls the draw, sets
    Visible again on those; the draw's rax comes back as is."""
    a.label('hide')
    a.raw('55 48 89 e5 53 41 54 41 55 41 56 41 57')  # push rbp; mov rbp, rsp; push rbx, r12, r13, r14, r15
    a.raw('48 81 ec 88 00 00 00')                   # sub rsp, 0x88: 16 pointers; rsp 16-byte aligned for the call
    a.raw('49 89 fc 49 89 f5 4d 89 de 31 db')       # mov r12, rdi; mov r13, rsi; mov r14, r11; xor ebx, ebx
    a.raw('4c 8b bf 10 01 00 00')                   # mov r15, [rdi+0x110]: the instance table
    a.raw('4d 85 ff'); a.j8(0x74, 'draw')           # test r15, r15; jz draw
    a.raw('4c 8b 87 00 01 00 00')                   # mov r8, [rdi+0x100]: the rGUI
    a.raw('4d 85 c0'); a.j8(0x74, 'draw')
    a.raw('4d 8b 40 70')                            # mov r8, [r8+0x70]: its file header
    a.raw('4d 85 c0'); a.j8(0x74, 'draw')
    a.raw('45 8b 40 44')                            # mov r8d, [r8+0x44]: the instance count
    a.rip('0f b6 05', LITE_HUD_FLAGS)               # movzx eax, byte [rip+LITE_HUD_FLAGS]
    a.label('next')
    a.raw('41 0f b6 0a')                            # movzx ecx, byte [r10]
    a.raw('81 f9 ff 00 00 00'); a.j8(0x74, 'draw')  # cmp ecx, 0xff; je draw (the list's end)
    a.raw('41 0f b6 52 01 49 83 c2 02')             # movzx edx, byte [r10+1]; add r10, 2
    a.raw('85 d0'); a.j8(0x74, 'next')              # test eax, edx; jz next (its bit is clear)
    a.raw('44 39 c1'); a.j8(0x73, 'next')           # cmp ecx, r8d; jae next (not in this unit's table)
    a.raw('49 8b 14 cf')                            # mov rdx, [r15+rcx*8]
    a.raw('48 85 d2'); a.j8(0x74, 'next')
    a.raw('f6 42 54 01'); a.j8(0x74, 'next')        # test byte [rdx+0x54], 1 (Visible); jz next
    a.raw('80 62 54 fe')                            # and byte [rdx+0x54], 0xfe
    a.raw('48 89 14 dc ff c3')                      # mov [rsp+rbx*8], rdx; inc ebx
    a.raw(f'83 fb {LITE_HUD_MAX_HIDDEN:02x}'); a.j8(0x72, 'next')  # cmp ebx, 16; jb next
    a.label('draw')
    a.raw('4c 89 e7 4c 89 ee 41 ff d6')             # mov rdi, r12; mov rsi, r13; call r14
    a.label('restore')
    a.raw('85 db'); a.j8(0x74, 'out')               # test ebx, ebx; jz out
    a.raw('ff cb 48 8b 14 dc 80 4a 54 01')          # dec ebx; mov rdx, [rsp+rbx*8]; or byte [rdx+0x54], 1
    a.j8(0xEB, 'restore')
    a.label('out')
    a.raw('48 81 c4 88 00 00 00 41 5f 41 5e 41 5d 41 5c 5b 5d c3')  # add rsp, 0x88; pop ...; ret


def lite_hud_cave():
    """(cave bytes at LITE_HUD_CAVE, {class: its stub's image offset}): the shared routine, one stub per class, then
    the instance lists."""
    a = _LiteAsm(LITE_HUD_CAVE)
    _lite_hud_hide_routine(a)
    stubs, lists = {}, []
    for cls, (_, draw, hide, _) in LITE_HUD_UNITS.items():
        stubs[cls] = a.here()
        mask = hide if isinstance(hide, int) else functools.reduce(operator.or_, (bit for _, _, bit in hide))
        a.rip('f6 05', LITE_HUD_FLAGS, f'{mask:02x}')  # test byte [rip+LITE_HUD_FLAGS], mask
        a.rel32('0f 84', draw)                          # jz draw: the bit clear, the game's own draw
        if isinstance(hide, int):
            a.raw('c3')                                 # the whole unit hidden: no draw
            continue
        lists.append((len(a.b), bytes(b for i, _, bit in hide for b in (i, bit)) + b'\xff'))
        a.raw('4c 8d 15 00 00 00 00')                   # lea r10, [rip+list] (placed below)
        a.rip('4c 8d 1d', draw)                         # lea r11, [rip+draw]
        a.rel32('e9', a.labels['hide'])                 # jmp hide
    for pos, entries in lists:
        a.b[pos + 3:pos + 7] = struct.pack('<i', a.here() - (a.at + pos + 7))
        a.b += entries
    return a.done(), stubs


def gui_instance_names(game, stems):
    """{stem: [instance names by record index]} of the rGUI files ui\\gui\\hud\\<stem>_ps4 in the player's
    nativePS4/rom/ui/game.arc, or None without that file. rGUI, as uGUI's builder 0xaeb6b0 reads it: header +0x44 the
    instance count, +0xd8 the offset of its 0x38-byte records, +0x168 the string table; a record's name at +0x18."""
    arc = Path(game) / 'nativePS4' / 'rom' / 'ui' / 'game.arc'
    if not arc.is_file():
        return None
    d = arc.read_bytes()
    magic, _, count = struct.unpack_from('<4sHH', d, 0)
    if magic != b'ARC\0':
        raise SystemExit(f'{arc}: not an ARC file')
    out = {}
    for k in range(count):
        name, kind, csize, _, off = struct.unpack_from('<64sIIII', d, 8 + 80 * k)
        name = name.split(b'\0')[0].decode('latin1')
        stem = name.rsplit('\\', 1)[-1][:-len('_ps4')]
        if kind != GUI_TYPE or stem not in stems or name.lower() != f'ui\\gui\\hud\\{stem}_ps4'.lower():
            continue
        g = zlib.decompress(d[off:off + csize])
        n, = struct.unpack_from('<I', g, 0x44)
        records, strings = struct.unpack_from('<Q', g, 0xd8)[0], struct.unpack_from('<Q', g, 0x168)[0]
        names = []
        for i in range(n):
            at = strings + struct.unpack_from('<Q', g, records + 0x38 * i + 0x18)[0]
            names.append(g[at:g.index(b'\0', at)].decode('latin1'))
        out[stem] = names
    return out


def lite_hud_layer(bp, image, game, against):
    """(patches-litehud.bin's writes, notes): the cave write, then the four draw slots, each checked against v1.02."""
    want = bytes.fromhex(GUI_DRAW_BYTES)
    if image[GUI_DRAW:GUI_DRAW + len(want)] != want:
        raise SystemExit(f'uBasaraGUI draw at {GUI_DRAW:#x}: the v1.02 bytes differ')
    slots = pointer_slots(game)
    # Each vtable: its draw slot holds the expected draw, and a constructor builds it (lea reg, [vtable - 0x10];
    # add reg, 0x10; mov [obj], reg).
    wanted = {vt - 0x10 for vt, _, _, _ in LITE_HUD_UNITS.values()}
    built = set()
    for m in re.finditer(rb'[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]', image):
        target = m.start() + 7 + struct.unpack_from('<i', image, m.start() + 3)[0]
        if target in wanted:
            built.add(target)
    for cls, (vt, draw, _, _) in LITE_HUD_UNITS.items():
        if slots.get(vt + UNIT_DRAW_SLOT) != draw:
            raise SystemExit(f'{cls}: vtable {vt:#x} slot +{UNIT_DRAW_SLOT:#x} holds {slots.get(vt + UNIT_DRAW_SLOT)}, '
                             f'not its draw {draw:#x}')
        if vt - 0x10 not in built:
            raise SystemExit(f'{cls}: no constructor stores vtable {vt:#x}')
    # The instance indexes against the player's own .gui files, when the game folder has them.
    stems = {f: hide for _, _, hide, f in LITE_HUD_UNITS.values() if f}
    names = gui_instance_names(game, set(stems))
    if names is None:
        names_note = 'instance names not checked (no nativePS4/rom/ui/game.arc in the game folder)'
    else:
        for stem, hide in stems.items():
            if stem not in names:
                raise SystemExit(f'ui\\gui\\hud\\{stem}_ps4: not in ui\\game.arc')
            for i, name, _ in hide:
                if i >= len(names[stem]) or names[stem][i] != name:
                    raise SystemExit(f'{stem} [{i}]: {names[stem][i] if i < len(names[stem]) else "none"}, not {name}')
        names_note = 'instance names checked in ui\\game.arc'
    blob, stubs = lite_hud_cave()
    end = LITE_HUD_CAVE + len(blob)
    # The cave: zero in the image, in the read-only executable segment, under no relocation and pointed at by none.
    elf, _, ph, _, _ = prepare.parse_self((Path(game) / 'eboot.bin').read_bytes())
    loads = [p for p in ph if p['type'] == PT_LOAD]
    seg = [p for p in loads if p['vaddr'] <= LITE_HUD_CAVE and end <= p['vaddr'] + p['filesz']]
    if len(seg) != 1 or seg[0]['flags'] & 2 or not seg[0]['flags'] & 1:
        raise SystemExit('lite HUD cave: not in the read-only executable segment')
    if end > LITE_HUD_CAVE_END or any(image[LITE_HUD_CAVE:LITE_HUD_CAVE_END]):
        raise SystemExit(f'lite HUD cave {LITE_HUD_CAVE:#x}..{end:#x}: not inside the zero run up to {LITE_HUD_CAVE_END:#x}')
    if any(LITE_HUD_CAVE - 8 < s < end for s in slots) or any(LITE_HUD_CAVE <= t < end for t in slots.values()):
        raise SystemExit('lite HUD cave: a relocation slot covers or points into it')
    # The flag: after the data segment's end on its last page, inside no segment (as make_cheats.FLAGS).
    data = [p for p in loads if p['flags'] & 2]
    data_end = data[0]['vaddr'] + data[0]['memsz'] if len(data) == 1 else None
    if data_end is None or not data_end <= LITE_HUD_FLAGS < -(-data_end // 0x1000) * 0x1000 \
            or any(p['vaddr'] <= LITE_HUD_FLAGS < p['vaddr'] + p['memsz'] for p in loads):
        raise SystemExit(f'lite HUD flag {LITE_HUD_FLAGS:#x}: not after the data segment\'s end on its last page')
    writes = [(LITE_HUD_CAVE, blob)]
    for cls, (vt, _, _, _) in LITE_HUD_UNITS.items():
        writes.append((vt + UNIT_DRAW_SLOT, struct.pack('<Q', bp.EBOOT_BASE + stubs[cls])))
    # No overlap with the files the launcher lays it over or beside: the bundled ones, the app's "Layar lebar" layer
    # (AppFiles.widePatch, the same offsets for every size) and krixsan's cave region.
    if against is None:
        root = Path(__file__).resolve().parents[2]
        against = sorted(glob.glob(str(root / 'app/src/main/assets/boot/patches-*.bin')))
    spans = [(0x106F600, 0x106F7C8, "krixsan's cave region")]
    for p in against:
        if Path(p).name == 'patches-litehud.bin':
            continue
        d = Path(p).read_bytes()
        base, count = struct.unpack_from('<QQ', d, 8)
        if d[:8] not in (b'G3PATCH2', b'BBPATCH2') or base != bp.EBOOT_BASE:
            raise SystemExit(f'{p}: not a patch file at base {bp.EBOOT_BASE:#x}')
        pos = 24
        for _ in range(count):
            o, n = struct.unpack_from('<QQ', d, pos)
            spans.append((o, o + n, Path(p).name))
            pos += 16 + n
    bp.RESOLUTION_SIZES.setdefault('1060x480', render_size(1060, 480))
    spans += [(o, o + len(b), 'the "Layar lebar" layer') for o, b in wide_layer(bp, image, game, '1060x480')]
    spans += [(o, o + len(b), 'the "Layar lebar" layer of 1.1.1-dev')  # B4S, 2026-12-11: the slot form before it
              for o, b in wide_layer(bp, image, game, '1060x480', False)]
    for o, b in writes:
        for s, e, what in spans:
            if o < e and s < o + len(b):
                raise SystemExit(f'write {o:#x}+{len(b)} overlaps {what} ({s:#x}..{e:#x})')
    note = (f'"HUD minimal" layer: cave {LITE_HUD_CAVE:#x}..{end:#x} ({len(blob)} B), flag {LITE_HUD_FLAGS:#x} '
            f'(bit 1 dialog, 2 notice), stubs ' + ', '.join(f'{c} {s:#x}' for c, s in stubs.items())
            + f'; {names_note}; checked against {len(against)} patch files and the "Layar lebar" layer')
    return writes, note


def eboot_image(game):
    """The eboot's PT_LOAD bytes at their virtual addresses (basara4_patches.eboot_image)."""
    elf, _, ph, _, _ = prepare.parse_self((Path(game) / 'eboot.bin').read_bytes())
    loads = [p for p in ph if p['type'] == PT_LOAD]
    image = bytearray(max(p['vaddr'] + p['filesz'] for p in loads))
    for p in loads:
        image[p['vaddr']:p['vaddr'] + p['filesz']] = elf[p['offset']:p['offset'] + p['filesz']]
    return bytes(image)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game')
    ap.add_argument('out')
    ap.add_argument('--resolution', default='native')
    ap.add_argument('--no-canary', action='store_true')
    ap.add_argument('--no-e2d', action='store_true', help='leave out the 2D effect position fix')
    ap.add_argument('--unlimited-fps', action='store_true')
    ap.add_argument('--scene-views', action='store_true', help='also the scene view sizes (experimental)')
    ap.add_argument('--shadow-size', type=int, choices=[2048, 1024, 512], default=2048,
                    help='shadow map side (experimental; 2048: the game default)')
    ap.add_argument('--no-shadow-cache', action='store_true',
                    help='ShadowMapCacheEnable forced off (spot/point shadow map cache; experimental)')
    ap.add_argument('--shadow-bias-scale', choices=['off', 'depth', 'both'], default='off',
                    help='with --shadow-size 1024|512: caster depth bias (and slope bias) x 2048/size '
                         '(experimental, docs/research/shadow-512-black-ground.md)')
    ap.add_argument('--no-shadows', action='store_true',
                    help='no shadow maps drawn, receivers lit (vtable slots only; '
                         'docs/research/shadows-60fps-720p.md); add --shadow-size 512 to keep the unused maps small')
    ap.add_argument('--menu-res', action='store_true',
                    help='with --resolution: the menus\' 1920x1080 3D scene texture (ui\\scene\\scene_tex) at the '
                         'render size (code in a load-time function, under FEX; docs/research/menu-resolution.md)')
    ap.add_argument('--no-water-reflection', action='store_true',
                    help='water without its dynamic reflection pass (black water on stages without a static map)')
    ap.add_argument('--water-reflection-quarter', action='store_true',
                    help='the water reflection at a quarter of the screen instead of half (the presets below Tinggi)')
    ap.add_argument('--motion-blur', choices=['full', 'simple', 'off'], default='full',
                    help='simple: no reconstruction filter (tile max passes); off: no motion blur (experimental)')
    ap.add_argument('--skip-filters', default='',
                    help=f'comma-separated post filters not drawn: {",".join(FILTER_DRAW_PATS)} (experimental)')
    ap.add_argument('--effect-volume', choices=list(EFFECT_VOLUMES), default='high',
                    help='sEffect EffectVolume, the engine\'s effect quality tier (battle start block, 0x16b010 under '
                         'FEX; docs/research/map-effects-patches.md)')
    ap.add_argument('--effect-cull-max', type=int, default=None,
                    help='cap the effect cull distances at this many units (1 unit = 1 cm; defaults 1000-20000; '
                         'battle start block)')
    ap.add_argument('--effect-lod-scale', type=float, default=None,
                    help='effect LOD distances (detail falling with distance) times this (0.1-1; battle start block)')
    ap.add_argument('--no-stage-fog', action='store_true',
                    help='stage fog (uBasaraFog) not drawn (vtable slots only)')
    ap.add_argument('--no-stage-image-filter', action='store_true',
                    help='stage screen overlay (uBasaraImagePlaneFilter) not drawn (vtable slot only)')
    ap.add_argument('--model-lod-scale', type=float, default=None,
                    help='LOD distances of the uModel draw (stage models, ground, sky...) times this (0.25-1; '
                         'needs a module lifted with the file; docs/research/model-lod-patch.md)')
    ap.add_argument('--actor-lod-scale', type=float, default=None,
                    help='LOD distances of the model classes with their own LOD choice (uBasaraModel: characters, '
                         'horses...; uActorModel, uDemoModel, uSynchroModel, uSwingModel...) times this (0.25-1)')
    ap.add_argument('--gui-uniform', action='store_true',
                    help='with a render size wider than 16:9: HUD elements keep their shape (GUI modes 3/4 uniform) and '
                         'the world-to-HUD projection spans the wide screen (prototype, docs/research/widescreen-2026-12-08.md)')
    ap.add_argument('--hor-plus-motion-camera', action='store_true',
                    help='uMotionCamera\'s horizontal-FOV mode keeps the 16:9 vertical FOV on a wider render size '
                         '(event cameras; prototype, docs/research/widescreen-2026-12-08.md)')
    ap.add_argument('--gui-center', action='store_true',
                    help='with --gui-uniform: the menus\' LeftTop-anchored 16:9 layouts in the middle of a wide screen '
                         '(the anchor points 0xaec2d0; the battle HUD units keep the left edge; needs a module variant; '
                         'docs/research/widescreen-2026-12-08.md section 14)')
    ap.add_argument('--hud-proj-viewport', action='store_true',
                    help='with --gui-uniform: the world-to-HUD projection (enemy gauges and names) in the design space of '
                         'each viewport, right in 2-player split screen too (module variant g_1d8bc0_p91579c9b, modules '
                         'of 2026-12-11; part of --wide-layer; docs/research/splitscreen-gauges-2026-12-11.md)')
    ap.add_argument('--hud-proj-slot', action='store_true',
                    help='with --wide-layer: the 14-write layer of 1.1.1-dev, the HUD projection 1080 * W / H wide through '
                         'the slot 0x1063e4c (full screen only) instead of the block of --hud-proj-viewport')
    ap.add_argument('--wide-layer', action='store_true',
                    help='with --resolution WxH: only the "Layar lebar" layer the app makes (AppFiles.widePatch: the render '
                         'size, --gui-uniform, --hud-proj-viewport, --hor-plus-motion-camera and --gui-center; 13 writes), '
                         'laid over a preset file')
    ap.add_argument('--menu-res-layer', action='store_true',
                    help='only the --menu-res write as a layer (AppFiles.menuResPatch): the app lays it over the 2K preset '
                         'with "Layar lebar", whose file has no --menu-res (docs/research/res-2k-2026-12-10.md section 15)')
    ap.add_argument('--shadow-layer', action='store_true',
                    help='only the "Kualitas bayangan" layer the app makes (AppFiles.shadowPatch): --shadow-size 512|1024|2048 '
                         '[--shadow-bias-scale both], laid over a preset file (docs/research/shadow-quality-2026-12-09.md)')
    ap.add_argument('--lite-hud', action='store_true',
                    help='only the "HUD minimal" layer (patches-litehud.bin): the battle dialog box, battle reports and '
                         'notices hidden while the flag byte says so (docs/research/lite-edition-2026-12-09.md)')
    ap.add_argument('--against', nargs='*', default=None,
                    help='with --lite-hud: patch files its writes must not overlap (default: the bundled ones)')
    ap.add_argument('--list', action='store_true', help='with --lite-hud: print the cave (capstone, when installed)')
    ap.add_argument('--garlic-heap', action='store_true',
                    help='above 1080p: krixsan\'s 3.5 GiB Garlic heap (0x56c0) as well; its function 0x54d0 has no module '
                         'variant and the module calls its lift directly, so natively the game keeps 2 GiB '
                         '(docs/research/res-2k-2026-12-10.md)')
    ap.add_argument('--pc-repo', default='F:/basara_work/Basara-4-Sumeragi-Native-PC')
    a = ap.parse_args()

    sys.path.insert(0, str(Path(a.pc_repo) / 'launcher'))
    import basara4_patches as bp  # noqa: E402
    # B4S (2026-12-01): every preset at whole motion blur tiles, as in Razz's tree (480p: 860x480).
    bp.RESOLUTION_SIZES = {name: render_size(w, h) for name, (w, h) in bp.RESOLUTION_SIZES.items()}
    # B4S, 2026-12-08 (docs/research/mali-lowend-2026-12-08.md section 2): 270p for Bifrost Malis, 500x280 (whole tiles,
    # 16:9 within 0.5 %). Not in krixsan's table; its three sRender setup functions (0xdbc2e0, 0xdbcad0, 0xdbd080, run
    # once at start) then match no module variant and run under FEX, the rest stays native (check_patches.py).
    bp.RESOLUTION_SIZES.setdefault('270p', render_size(500, 270))
    # B4S, 2026-12-10 (agent RES2K, docs/research/res-2k-2026-12-10.md): 1080p, the game's own 1920x1080, for the "1080p"
    # preset: its file carries the fixes every preset has (GUI scale unclamp, HUD projection, 2D effects, --menu-res; no change
    # at 16:9 1080p, but the "Layar lebar" layer needs them under it) and none of the 8 render size writes, which would only
    # write the game's own bytes (resolution_writes).
    bp.RESOLUTION_SIZES.setdefault('1080p', (1920, 1080))
    # B4S, 2026-12-08 (agent WIDESCREEN, docs/research/widescreen-2026-12-08.md): --resolution WxH, any render size at
    # whole tiles (a phone's own aspect: 1060x480 on a 2712x1220 screen). Like 270p, the sRender setup functions then
    # match no module variant and run under FEX once at start; the HUD projection and GUI fixes are the same bytes.
    custom = a.resolution.lower().split('x') if a.resolution not in bp.RESOLUTION_SIZES else []
    if len(custom) == 2 and all(s.isdigit() for s in custom):
        w, h = render_size(int(custom[0]), int(custom[1]))
        if not (320 <= w <= 3840 and 180 <= h <= 2160):
            raise SystemExit(f'--resolution {a.resolution}: 320x180 .. 3840x2160')
        bp.RESOLUTION_SIZES[a.resolution] = (w, h)

    image = eboot_image(a.game)
    if a.lite_hud:
        writes, note = lite_hud_layer(bp, image, a.game, a.against)
        bp.write_patches(a.out, writes)
        print(f'{a.out}: {len(writes)} writes, {sum(len(b) for _, b in writes)} B: {note}')
        if a.list:
            try:
                import capstone
            except ImportError:
                print('  (no capstone: no listing)')
                return
            md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
            md.skipdata = True
            for i in md.disasm(writes[0][1], writes[0][0]):
                print(f'  {i.address:#x}: {i.bytes.hex():<26} {i.mnemonic} {i.op_str}')
        return
    if a.wide_layer:
        if a.resolution not in bp.RESOLUTION_SIZES or a.resolution == 'native':
            raise SystemExit('--wide-layer needs --resolution')
        writes = wide_layer(bp, image, a.game, a.resolution, not a.hud_proj_slot)
        bp.write_patches(a.out, writes)
        print(f'{a.out}: {len(writes)} writes: "Layar lebar" layer {"x".join(map(str, bp.RESOLUTION_SIZES[a.resolution]))}'
              + (' of 1.1.1-dev (the HUD projection slot, --hud-proj-slot)' if a.hud_proj_slot else ''))
        return
    if a.menu_res_layer:
        # B4S, 2026-12-10 (owner, docs/research/res-2k-2026-12-10.md section 15): 2K's file leaves the menus' 3D scene texture
        # at its own 1920x1080 (no --menu-res: 1.78x fewer pixels than 2560x1440 in the menus); with "Layar lebar" the app
        # lays this one write over it, so the texture follows the wide frame and is not stretched. The write is the same
        # code for every size (the scene texture reads the render size at run time).
        writes, note = menu_res_patch(bp, image)
        bp.write_patches(a.out, writes)
        print(f'{a.out}: {len(writes)} write: menu layer ({note})')
        return
    if a.shadow_layer:
        writes = shadow_layer(bp, image, a.shadow_size, a.shadow_bias_scale)
        bp.write_patches(a.out, writes)
        print(f'{a.out}: {len(writes)} writes: "Kualitas bayangan" layer {a.shadow_size}'
              + ('' if a.shadow_bias_scale == 'off' else f', caster bias x{2048 // a.shadow_size}'))
        return
    writes, notes = [], []
    if a.unlimited_fps:
        writes += bp.unlimited_fps(image)
        notes.append('unlimited fps')
    if not a.no_canary:
        writes += bp.font_canary_patches()
        notes.append('font stack canary check')
    if a.resolution != 'native':
        if a.resolution not in bp.RESOLUTION_SIZES:
            raise SystemExit(f'unknown resolution {a.resolution}: {", ".join(bp.RESOLUTION_SIZES)}')
        res, res_notes = resolution_writes(bp, image, a.resolution, a.garlic_heap)
        if not res:
            raise SystemExit('resolution patch sites not found')
        writes += res
        notes.append(f'resolution {a.resolution} {"x".join(map(str, bp.RESOLUTION_SIZES[a.resolution]))} '
                     f'({len(res)} writes{"; " + "; ".join(res_notes) if res_notes else ""})')
        if not a.no_e2d:
            try:
                e2d = e2d_node_pos_patch(bp, image)
            except ValueError as error:
                raise SystemExit(f'2D effect position patch: {error}')
            writes += e2d
            notes.append(f'2D effect positions at {", ".join(hex(o) for o, _ in e2d)}' if e2d
                         else '2D effect position code not found')
        if a.scene_views:
            w, h = bp.RESOLUTION_SIZES[a.resolution]
            sites = bp.find(image, SCENE_VIEW_PAT)
            for off in sites:
                writes.append((off + 6, w.to_bytes(4, 'little')))
                writes.append((off + 16, h.to_bytes(4, 'little')))
            notes.append(f'scene views at {", ".join(hex(o) for o in sites)}')
        if a.menu_res:
            mw, mn = menu_res_patch(bp, image)
            writes += mw
            notes.append(mn)
        if a.gui_uniform:
            gw, gn = gui_uniform_patches(bp, image, a.game, *bp.RESOLUTION_SIZES[a.resolution], a.hud_proj_viewport)
            writes = [wr for wr in writes if wr[0] != gw[0][0]] + gw  # in place of krixsan's unclamp
            if a.hud_proj_viewport:  # B4S, 2026-12-11: the block covers krixsan's two HUD clamp writes
                lo, hi = gw[1][0], gw[1][0] + len(gw[1][1])
                writes = [wr for wr in writes if wr is gw[1] or not lo <= wr[0] < hi]
            notes.append(gn)
        elif a.hud_proj_viewport:
            raise SystemExit('--hud-proj-viewport needs --gui-uniform (it assumes the uniform GUI scale)')
        if a.gui_center:
            if not a.gui_uniform:
                raise SystemExit('--gui-center needs --gui-uniform (it centres the layout at the uniform scale)')
            cw, cn = gui_center_patch(bp, image, a.game)
            writes += cw
            notes.append(cn)
    elif a.gui_uniform or a.gui_center or a.garlic_heap or a.hud_proj_viewport:
        raise SystemExit('--gui-uniform, --gui-center, --hud-proj-viewport and --garlic-heap need --resolution')
    elif a.menu_res:
        raise SystemExit('--menu-res needs --resolution (the scene texture follows the render size it sets)')
    if a.shadow_size != 2048:
        ctor, setter = bp.find(image, SHADOW_CTOR_PAT), bp.find(image, SHADOW_SETTER_PAT)
        if len(ctor) != 1 or len(setter) != 1:
            raise SystemExit(f'shadow patch sites not found (constructor {len(ctor)}, setter {len(setter)})')
        writes.append((ctor[0] + SHADOW_CTOR_IMM, a.shadow_size.to_bytes(4, 'little')))
        writes.append((setter[0] + SHADOW_SETTER_AT, shadow_setter_bytes(a.shadow_size)))
        notes.append(f'shadow maps {a.shadow_size} (constructor {hex(ctor[0])}, setter {hex(setter[0])})')
        if a.shadow_bias_scale != 'off':
            bw, bn = shadow_cast_bias_patch(bp, image, a.shadow_size, a.shadow_bias_scale)
            writes += bw
            notes.append(bn)
    elif a.shadow_bias_scale != 'off':
        raise SystemExit('--shadow-bias-scale needs --shadow-size 1024 or 512')
    if a.no_shadow_cache:
        at = one_site(bp, image, SHADOW_CACHE_SETTER_PAT, 'ShadowMapCacheEnable setter')
        writes.append((at + SHADOW_CACHE_SETTER_AT, SHADOW_CACHE_SETTER_BYTES))
        notes.append(f'no shadow map cache (setter {at:#x})')
    if a.no_shadows:
        sw, sn = no_shadow_patches(bp, image, a.game)
        writes += sw
        notes.append(sn)
    skip =[n.strip() for n in a.skip_filters.split(',') if n.strip()]
    mw, mn = mobile_patches(bp, image, not a.no_water_reflection, a.motion_blur, skip)
    writes += mw
    notes += mn
    if a.water_reflection_quarter:
        if a.no_water_reflection:
            raise SystemExit('--water-reflection-quarter and --no-water-reflection exclude each other')
        qw, qn = water_quarter_patches(bp, image)
        writes += qw
        notes.append(qn)
    ew, en = effect_patches(bp, image, a.effect_volume, a.effect_cull_max, a.effect_lod_scale)
    writes += ew
    notes += en
    if a.no_stage_fog or a.no_stage_image_filter:
        slots = pointer_slots(a.game)
        for on, pattern, what, count in ((a.no_stage_fog, STAGE_FOG_DRAW_PAT, 'stage fog', 2),
                                         (a.no_stage_image_filter, STAGE_IMAGE_FILTER_DRAW_PAT,
                                          'stage image filter', 1)):
            if on:
                sw, sn = unit_draw_skip(bp, image, slots, pattern, what, count)
                writes += sw
                notes.append(sn)
    lw, ln = model_lod_patches(bp, image, a.game, a.model_lod_scale, a.actor_lod_scale)
    writes += lw
    notes += ln
    if a.hor_plus_motion_camera:
        hw, hn = motion_camera_hor_plus(bp, image, a.game)
        writes += hw
        notes.append(hn)
    bp.write_patches(a.out, writes)
    print(f'{a.out}: {len(writes)} writes: {", ".join(notes) or "none"}')


if __name__ == '__main__':
    main()
