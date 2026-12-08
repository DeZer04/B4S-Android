# Model LOD scale: `--model-lod-scale` and `--actor-lod-scale` (2026-12-07, agent LODMOD, offline)

**Goal:** the last large map lever for Ringan and Super Ringan. About 9.3 ms of a battle frame (820 draws) and ~14 ms of
the preparation screen are scene geometry that does not shrink with the resolution (map-effects-cost.md, short answer
and §5). map-effects-patches.md §5.1 proposed scaling the model LOD distances with an 8-byte `vmulss`. This file is
that patch: what it changes, how it was checked, the module it needs, and how to A/B it on the phone. No phone was
used.

"Verified" = read in the v1.02 image (`make_patches.eboot_image`, capstone) or in the game's own files (read in place,
nothing copied). "Inferred" = not proven.

## Short answer

- **Seven functions pick a model's LOD, not two** (verified). §5.1 of map-effects-patches.md found the uModel draw
  (`0xa7c240`) and `0xa7cbd0`. Five more classes carry their own copy of the same code, among them uBasaraModel's draw,
  which 692 vtables use (characters, horses, item boxes, stage models with collision).
- **Two switches.** `--model-lod-scale K` patches the uModel draw and `0xa7cbd0` (stage models, ground, sky, and every
  class that falls back to the base draw). `--actor-lod-scale K` patches the five copies. K is 0.25..1: every LOD
  change and every part cut-off then happens at K times its distance.
- **The code does not depend on K.** The patch reads 1/K from a slot it writes into zero padding. One module variant per
  function therefore serves every K, and the phone A/B can try other values without a new module.
- **A new module is required.** None of the seven functions has a variant in all6c-sr, and four of them are called
  directly from native code. With all6c-sr, `check_patches.py --module` fails these files (as designed), and the
  phone would run the direct calls unpatched and the rest under FEX. Module status: §6.
- **It saves vertices, not draws** (the game's own files, §7). Every model switches at 10 m (mid) and 30 m (low), and
  LOD meshes mostly replace each other one for one. Osaka's split props and the soldiers draw as many meshes at low as at
  high, with 41-64 % of the vertices. The draw count and the GPU command thread's per-draw cost stay the same. Any gain
  is GPU vertex time and is not measured yet.

## 1. How the game picks a model's LOD (verified)

- **The distances.** Each uModel has `mLODLowDist` (+0x178) and `mLODMidDist` (+0x17c), floats in its property list
  (`0xa78aef`, `0xa78bbb`).
  - uModel's model setter `0xa77360` fills them from the rModel: `mLODLowDist = (float)rModel+0x124`,
    `mLODMidDist = (float)rModel+0x120` (`0xa77962`..`0xa7797d`).
  - The rModel loader `0xd4c020` copies those two integers from the MOD header at file offsets 0x90 (mid) and 0x94
    (low): it reads the header into `[rbp-0x100]` and stores `[rbp-0x70]` into `+0x120` (`0xd4c29e`).
  - The uModel constructor (`0xa76c86`) sets 1000.0 and 3000.0, overwritten when the model is set.
- **The level.** `mLODType` (bits 41-44 of +0x120, getter `0xfe85c0`) is -1 by default (constructor `0xa76cb8`):
  choose by distance. A value of 0 or more forces the mask and skips the distance code.
- **The choice** (here the uModel draw; the other six differ only in registers):

```
vsqrtss    xmm1,xmm0,xmm1          ; d = camera distance (view depth in uSwingModel and uSwingJointModel)
vcvttss2si eax,xmm1                ; \  d = (float)(int)d          <- the 8 bytes the patch replaces
vcvtsi2ss  xmm1,xmm0,eax           ; /
vucomiss   xmm1,[r15+0x178]        ; beyond mLODLowDist:
mov        eax,4 ; ja done         ;   mask 4 (low)
mov        eax,2
vucomiss   xmm1,[r15+0x17c]        ; beyond mLODMidDist:
ja         done                    ;   mask 2 (mid)
mov        eax,1                   ; else mask 1 (high)
```

- **The parts.** The draw loop (`0xa7c4e0`..`0xa7c4f3`) skips a part unless its LOD bits share a bit with the mask. The
  bits are the top byte of the part's first qword (0xff = every level). A part made only for the nearer levels
  therefore also disappears beyond those distances: LOD and per-part draw distance in one.

## 2. The seven sites (verified)

Every "compare with +0x178, then with +0x17c" pair in the eboot's code (a capstone sweep of every FDE function of the
eboot; 18 float compares of those offsets, the other four are a character LOD budget at `0x1ae490`/`0x1b60ba` and another
class at `0x891427`/`0x891461`). The class names come from the DTI initialisers next to each vtable's `GetDTI` target
(inferred). The draws all sit at vtable +0xe0.

| Function | Site | Classes (vtables at +0xe0) | Registers | Direct calls in the eboot | Direct B/BL to its lift in all6c-sr |
|---|---|---|---|---|---|
| `0xa7c240` | `0xa7c36b` | uModel / uBaseModel family: uBasaraBaseModel, uBasaraSdlBaseModel, uGroundMdl, uModelSky (5 vtables) | eax, xmm1 | tail jumps from `0x1e19e1`, `0xb12abe`, `0xe585ee`; call `0xb6e08a` | 4 |
| `0xa7cbd0` | `0xa7cc4f` | none (called from `0xa7dbb0`) | eax, xmm0, 12 bytes with a `vxorps` between | `0xa7dd48` | 1 |
| `0x1e18f0` | `0x1e1aa9` | uBasaraModel: 692 vtables (uActor, uEnemy, uHorse, uItembox, uBasaraSdlModel, uCollModel...) | eax, xmm1 | none | 0 |
| `0xb12860` | `0xb12994` | uActorModel, uDemoModel, uModelPlaneClip, nCollision::uPreviewModel (5) | eax (mask r9d), xmm1 | `0xb6fee0` | 1 |
| `0xb2bce0` | `0xb2be07` | uSynchroModel / uModelSymmetry (1) | eax, xmm1 | `0xe585e9` | 1 |
| `0xb6de80` | `0xb6dfb3` | uSwingModel (1), view depth | ecx (mask ebx), xmm1 | none | 0 |
| `0xb6f730` | `0xb6f849` | uSwingJointModel (1), view depth | eax, xmm1 | none | 0 |

**Correction to map-effects-patches.md §5.1.** The "native callers" listed there (`0x1e19e1`, `0xb12abe`, `0xb6e08a`,
`0xe585ee`) are classes with their own copy that fall back to the base draw in some states. uBasaraModel's draw, for
one, jumps to `0xa7c240` when `[this+0x550]` is 0; otherwise it uses its own copy. With only the two sites of §5.1, the
same character would switch LOD at different distances depending on that state.

## 3. The patch

**Code.** `vmulss xmm1,xmm1,[rip+slot]` (`c5 f2 59 0d` rel32, 8 bytes) in place of the truncation pair. At `0xa7cc4f` it
is `vmulss xmm0,xmm0,[rip+slot]` (`c5 fa 59 05` rel32) plus `nop dword [rax+0]` (`0f 1f 40 00`). Then `d / K` is
compared with the model's own distances, so every switch happens at K times its distance.

**The factor 1/K** is a 4-byte float the patch writes into a slot:

- `0x1063e40` for `--model-lod-scale`, `0x1063e44` for `--actor-lod-scale`.
- 1/0.7 (1.428571) is not among the read-only constants. 2.0, 1.5 and 1.25 are, but each K would then give its sites
  different bytes, and so need a module variant of its own. With the slot, the seven functions' bytes are the same for
  every K, and one variant each serves all of them (the module hashes a function's own bytes, not the slot).
- **Where the slot is** (verified): the 1,039-byte zero run `0x1063e11..0x1064220` in the read-only text segment
  (flags R+X), after the title string.
  - krixsan's font canary trampoline already lives in it (`0x1063e20..0x1063e3e`, every bundled preset).
  - Nothing reads the run's bytes. The only reference is `lea rdx,[rip+0x1063e20]` at `0xdb774`, used for an address
    compare (string identity). No relocation lies in or points into `0x1063c00..0x1064400`, and no other rip-relative
    operand of the eboot's code points into the run (sweep of 3.49 M instructions).
- `make_patches` refuses the slot unless the bytes from the trampoline's end to 24 bytes past the slots are zero, the
  segment is read-only, and no relocation slot covers it.

**Why this is safe at each site** (verified per function by disassembly):

- **The integer register.** The truncation pair's integer register (eax, or ecx in `0xb6de80`) is written again
  before any read after the choice. Mask registers are set on every path (`mov eax/ebx/r9d,4|2|1`). In `0xb6de80`,
  `mov ecx,[rbp-0x170]` follows; in `0xb12860`, `mov eax,0x7fff000`.
- **The xmm register.** It is written again before any read after the choice: `vcvtsi2ss xmm1,xmm0,[..+0x170]` or
  `edx`/`ecx` right after the merge in all six 8-byte sites. In `0xa7cbd0` the next use of xmm0 is
  `vmovss xmm0,[rbx]` at `0xa7d769`.
- **The upper lanes.** They differ only in dead state: in `0xb6de80` and `0xb6f730`, xmm1 came from
  `vxorps xmm1,xmm0,[signmask]`. Both encodings are VEX, so bits 128-255 are zeroed as before.
- **The flags.** `vmulss` leaves them alone, as the pair did.
- **Not the effect block's mistake** (36df391, a pointer dereferenced twice). The operand is the float itself, read
  once. The disassembly of the patched bytes shows every `vmulss` reading its slot (listing in §5).
- **The truncation is gone.** With K = 1 the file still changes the code: d is no longer truncated to whole units
  (1 unit = 1 cm). The difference is below 1 cm.

**What it does not touch:**

- Models whose `mLODType` is forced: the character LOD budget in `0x1ae220`/`0x1b6010` compares a character's
  distance with the raw `mLODMidDist` and may force a level.
- The view-depth cull of uBasaraModel and uSwingJointModel (`[this+0x1184]`).
- Shadow maps that draw through other code.

## 4. Files

Generated from the bundled dev36 commands (Ringan: `--effect-volume medium`, Super Ringan: `low`; both
`--effect-cull-max 6000 --no-stage-fog`). The base files reproduce the bundled ones byte for byte (`6b0456ea…`,
`af73b7e2…`), and so do Kualitas, Seimbang, Tinggi and `patches-noshadow.bin`.

```sh
G=F:/PS4/CUSA01159/uroot; M=tools/bbprobe/make_patches.py; O=build/lodfix
R="--resolution 480p --shadow-size 512 --no-water-reflection --motion-blur off --skip-filters dof,bokeh,bloom,godrays --menu-res --effect-volume medium --effect-cull-max 6000 --no-stage-fog"
S="--resolution 360p --shadow-size 512 --no-water-reflection --motion-blur off --skip-filters dof,bokeh,bloom,godrays --menu-res --effect-volume low --effect-cull-max 6000 --no-stage-fog"
python -I $M $G $O/patches-480p-shadow512-mobile-max-lod70.bin       $R --model-lod-scale 0.7
python -I $M $G $O/patches-480p-shadow512-mobile-max-lod50.bin       $R --model-lod-scale 0.5
python -I $M $G $O/patches-480p-shadow512-mobile-max-lod70-act70.bin $R --model-lod-scale 0.7 --actor-lod-scale 0.7
python -I $M $G $O/patches-360p-shadow512-mobile-max-lod70.bin       $S --model-lod-scale 0.7
python -I $M $G $O/patches-360p-shadow512-mobile-max-lod50.bin       $S --model-lod-scale 0.5
python -I $M $G $O/patches-360p-shadow512-mobile-max-lod70-act70.bin $S --model-lod-scale 0.7 --actor-lod-scale 0.7
```

| File (`build/lodfix/`) | Preset | Writes, bytes | SHA-256 |
|---|---|---|---|
| `patches-480p-shadow512-mobile-max-lod70.bin` | Ringan, model 0.7 | 34, 464 | `e4a14f333ab3f04420c7c3dd6acaca913444ee8e4ad86250918e28ace09678fa` |
| `patches-480p-shadow512-mobile-max-lod50.bin` | Ringan, model 0.5 | 34, 464 | `074a8ce966e261d66c441c8b7ef1b679b717118d290fb79b06009737b16f54c6` |
| `patches-480p-shadow512-mobile-max-lod70-act70.bin` | Ringan, model + actor 0.7 | 40, 508 | `df702ac34dc2395ad9ea2c14b0ab7cacc7bbca444c7d6c7318a5ee6c30ecab74` |
| `patches-360p-shadow512-mobile-max-lod70.bin` | Super Ringan, model 0.7 | 34, 464 | `99a776e4a3e2bb2e3c302ee74b1d5a38054545cca752d3a7dff5b1d8f879a0c9` |
| `patches-360p-shadow512-mobile-max-lod50.bin` | Super Ringan, model 0.5 | 34, 464 | `c17df91934d4dbf0f3c508a45308f78e39a37aee88cb13c8e03241d7f804a59a` |
| `patches-360p-shadow512-mobile-max-lod70-act70.bin` | Super Ringan, model + actor 0.7 | 40, 508 | `bc90324781fc7810da37b9b8027abfbfec406542c21f3a835bfbd02e13a1332f` |

Each file is its preset's 31 writes plus 3 (model: two code sites and one slot) or 9 (model + actor: seven sites and
two slots). Out-of-range values are refused (`--model-lod-scale: 0.25..1`).

## 5. Checks

- **The patched code** (`patches-480p-…-lod70-act70.bin` applied to the image, capstone):

```
0x1e1aa9: c5 f2 59 0d 93 23 e8 00     vmulss xmm1,xmm1,[rip+0xe82393] -> [0x1063e44] = 1.4285715
0xa7c36b: c5 f2 59 0d cd 7a 5e 00     vmulss xmm1,xmm1,[rip+0x5e7acd] -> [0x1063e40] = 1.4285715
0xa7cc4f: c5 fa 59 05 e9 71 5e 00     vmulss xmm0,xmm0,[rip+0x5e71e9] -> [0x1063e40] = 1.4285715
0xa7cc57: 0f 1f 40 00                 nop dword [rax]                    (then vucomiss xmm0,[r13+0x178])
0xb12994: c5 f2 59 0d a8 14 55 00     vmulss xmm1,xmm1,[rip+0x5514a8] -> [0x1063e44]
0xb2be07: c5 f2 59 0d 35 80 53 00     vmulss xmm1,xmm1,[rip+0x538035] -> [0x1063e44]
0xb6dfb3: c5 f2 59 0d 89 5e 4f 00     vmulss xmm1,xmm1,[rip+0x4f5e89] -> [0x1063e44]
0xb6f849: c5 f2 59 0d f3 45 4f 00     vmulss xmm1,xmm1,[rip+0x4f45f3] -> [0x1063e44]
slots 0x1063e40, 0x1063e44: 6e db b6 3f (1.4285715; originally 00 00 00 00)
```

  Each `vmulss` is followed by the site's own `vucomiss` of the same register with `[reg+0x178]`.
- **`check_patches.py build/out/boot-linked.bin build/lodfix/*.bin --module build/recomp/all6c-sr/recomp.so`:**
  - The loader checks pass: every write is inside a segment, and none overlaps a relocation.
  - The module check fails, as expected:
    - 18 functions native, `0xc328e0` under FEX (the canary cave, as in every file). No new code-cave report: the
      slots and the rel32 bytes trigger neither the bridge's nor check_patches' jump scan.
    - `FAIL module functions without a variant`: `0x16b010` (the effect block, as in today's Ringan and Super Ringan
      files), `0xa7c240` (4 direct B/BL), `0xa7cbd0` (1). With the actor switch also `0x1e18f0`, `0xb12860` (1),
      `0xb2bce0` (1), `0xb6de80` and `0xb6f730`.
- **Layered with `patches-noshadow.bin`** (writes concatenated as the launcher layers them): 48 / 54 writes, no
  loader problem, the same module result.
- **`check_bundled.py F:/PS4/CUSA01159/uroot build/lodfix`:** exit 0. 69-80 B coincide with the original, longest
  run 4.

## 6. The module

**What it needs.**

- Variants of the seven functions: the patched bytes are lifted again, and the bridge picks them by hash.
  - The original lifts stay for the presets without the switches.
  - The 5 direct calls to `0xa7c240`/`0xa7cbd0`, and the ones to `0xb12860`/`0xb2bce0`, then go through
    `b4s_recomp_call` (the lifter does that for every offset with variants).
- **One variant per function covers every K**, because K lives in the slot.

**The lift list**, all6c-sr's own (`~/ag/superringan/lift.time` on rn4qsla) plus eight files:

- all6c's 16 files of 12-02, the four `-menu` files and the old 712-B 360p file;
- the bundled dev36 Ringan and Super Ringan files (they add two variants of `0x16b010`, the effect block, so today's
  presets pass `check_patches --module` too);
- the six files of §4.

**Expected result** (from the lifter's rules; not built):

- **Chunks:** 177. Those holding the direct callers differ from all6c and are compiled again: `0x1e18f0`, `0xb12860`,
  `0xb6de80`, `0xe585e0`, `0xa7dbb0` and `0xb6f730`, in 6 or fewer chunks. The rest are byte-identical and reuse
  all6c's objects.
- **Variants:** 71 (all6c-sr) + 7 (one per LOD function) + 2 (`0x16b010`, Ringan's medium and Super Ringan's low tier)
  = 80, for 35 offsets.

**Status: not built.** rn4qsla dropped off the network at 11:30 (Tailscale: offline; the LAN address timed out too)
before the upload. It was still offline when this was written, ~20 minutes later. Everything is prepared:

- `build/lodfix/lodmod_build.sh` (LF):
  - follows `sr_build.sh` (the script all6c-sr came from) and writes only under `~/ag/lodmod`;
  - copies the module to `C:\Users\user\lodmod_out`;
  - takes the shared build lock with `flock -x`, and the measure lock `~/b4s/measure.lock` as all6c-sr did if it
    exists (each with a one-hour wait);
  - expected time: ~1 min for the lift, then a few minutes of compiling at `JOBS=6`.

```sh
# from this PC, Git Bash, in the repository
ssh rn4qsla "if not exist C:\Users\user\lodmod_upload mkdir C:\Users\user\lodmod_upload"
scp -q build/lodfix/*.bin app/src/main/assets/boot/patches-480p-shadow512-mobile-max.bin \
    app/src/main/assets/boot/patches-360p-shadow512-mobile-max.bin rn4qsla:lodmod_upload/
scp -q build/lodfix/lodmod_build.sh rn4qsla:lodmod_build.sh
ssh rn4qsla "wsl.exe -d Ubuntu -- bash /mnt/c/Users/user/lodmod_build.sh"     # stays attached (WSL needs a client)
mkdir -p build/recomp/all6c-lod && scp -q rn4qsla:lodmod_out/recomp.so build/recomp/all6c-lod/recomp.so

# then the checks: every file must pass, with the 7 LOD functions (and 0x16b010) native
python -I tools/bbprobe/check_patches.py build/out/boot-linked.bin build/lodfix/*.bin app/src/main/assets/boot/patches-*.bin \
    --module build/recomp/all6c-lod/recomp.so
```

**What the script prints, and what to check:**

- "chunks identical to all6c: N, differing: M" (M ≤ 6);
- "variant files: 80";
- "flags.txt kept (objects reused)";
- the md5 / SHA-256 / size of `recomp.so`;
- the variant names of the seven LOD functions and of `0x16b010` (one `g_<off>_p<hash>` each, two for `0x16b010`).

`boot-linked.bin` on rn4qsla must have md5 `38e22fafd10b361c8b65fe2c5fd13259`, the same as `build/out/boot-linked.bin`
here. The script prints it.

## 7. What it changes on screen, and what it can save

**The game's own LOD data** (verified: every rModel in `rom/st`, `rom/em`, `rom/pl`, `rom/ho`, read in place, numbers
only; the MOD header's two integers at 0x90 (mid) and 0x94 (low); per mesh the LOD byte at +7 and the vertex count at +2,
which sum to the header's vertex count):

| Folder | Models | Distances (mid, low) | LOD-split models | Meshes drawn at high / mid / low | Vertices at mid, low (of high) |
|---|---|---|---|---|---|
| `st` (stages) | 2,372 | 10 m, 30 m (all but one: 50 m, 100 m) | 485 | 2,975 / 2,874 / 2,575 | 50 %, 30 % (3.34 M → 1.68 M → 1.00 M) |
| `st/st004` (Osaka) | 134 | 10 m, 30 m | 35 | 164 / 169 / 169 | 76 %, 41 % (223k → 171k → 91k) |
| `em` (soldiers, armour sets `ar*`) | 240 | 10 m, 30 m | 94 | 8,871 / 8,895 / 8,863 | 78 %, 64 % |
| `pl` (playable characters) | 1,147 | 10 m, 30 m | 3 | 10 / 10 / 10 | 75 %, 60 % |
| `ho` (horses) | 2 | 10 m, 30 m | 0 | - | - |

- **Every model uses 10 m / 30 m.** K = 0.7 moves the switches to 7 m / 21 m, K = 0.5 to 5 m / 15 m.
- **The LOD meshes mostly replace each other one for one.** Most split models draw the same number of meshes at every
  level (bytes 1 / 2 / 4 or 12 per variant, 0xff for shared meshes). In total, Osaka's 35 split models draw 164 / 169 /
  169 meshes at high / mid / low and the soldiers 8,871 / 8,895 / 8,863. So in the bench's battle the patch saves
  **vertices, not draws**, and the PM4 decode cost on the GPU command thread (16-19 µs/draw on the Poco X6) stays the
  same.
- **Some stage models do lose meshes.** Of the 485 split stage models, 152 draw fewer meshes at mid or low (`gim060`
  20 / 6 / 4; `st011`'s catapult and gates 13 / 13 / 1) and 32 have a level with none (`st011`'s bridge pieces are
  drawn within 10 m only). Those cuts, and the draws they save, come K times nearer: 7 m instead of 10 m at 0.7.
- **Most of the stage is not split.** The stage's main model (`st004`'s own, `st001`: 467 meshes) is 0xff throughout,
  and so are 20,478 of the 26,462 stage meshes. The patch reaches the props: trees `kyt*`, stands, bridges, the common
  `cmn*` / `gim*` sets.
- **Soldiers carry most of the split character geometry.** Their class is probably uBasaraModel or uActorModel
  (inferred), so mostly the **actor** switch reaches them (and the base draw's fallback). Playable characters and horses
  have no LOD meshes: they look the same at any K.

**Expected saving (inferred, not measured).**

- **Where it can show:** the vertex share of the ~9.3 ms of resolution-independent scene geometry, and of the
  preparation screen's 451-draw scenery segment (~14 ms, trees and foliage) if its trees are LOD-split.
- **How much:**
  - Soldiers at 7-10 m (0.7) or 5-10 m (0.5) take their mid meshes (78 % of the vertices), and those at 21-30 m or
    15-30 m their low ones (64 %).
  - Split stage props drop to 50 % and 30 %.
  - On a tiled GPU the vertex work is also paid in the binning pass.
- **What it cannot do:** reduce draws. In the battle's fast phases the Poco X6 is limited by the GPU command thread
  (per draw), not the GPU (memory notes 2026-12-06), so the fps gain at the 30 fps cap may be nothing. It should show as
  GPU busy time with the 60 fps limit, on GPU-bound phones (Adreno 618, Mali-G57) and on the preparation screen.

**On screen:**

- Props and soldiers switch to their simpler meshes nearer the camera: K = 0.7 at 7 m and 21 m.
- Only parts the game already drops at 10 m or 30 m drop, now at K times that distance:
  - the 184 stage models above (in Osaka five small props: `cmn052` 4 / 4 / 2, `gim002` 9 / 8 / 8, `cmn025`/`cmn027`
    2 / 1 / 1);
  - a few soldier meshes (`ar001_00_00`: 252 / 253 / 251).
  Playable characters and horses do not change.
- K = 0.5 is the worst case: 5 m / 15 m puts most soldiers around the player on their mid meshes.

## 8. Phone A/B (for the main session)

**Prerequisite: an APK with the new module.** With all6c-sr the direct calls run the unpatched lift, and the vtable calls
run `0xa7c240` under FEX for every model every frame. That arm would show nothing useful.

- Stage the module with
  `powershell -NoProfile -ExecutionPolicy Bypass -File tools/app/build_apk.ps1 -Mode stage -Recomp build\recomp\all6c-lod\recomp.so`
  (release/CHECKLIST.md).
- Check the APK: `unzip -p <apk> lib/arm64-v8a/librecomp.so | md5sum` must give the module's md5 (§6).
- The bundled presets do not change.

**How the test file is loaded.** As in map-effects-patches.md §6.1: `battle_bench.sh`'s `PATCH=` writes the
"scene views" slot of Kustom, not a preset's file. So each B arm pushes the test file over the preset's own file in
`/sdcard/B4S/boot` and restores it afterwards. **Always restore it:** the app reinstalls bundled files only after an
APK update.

```sh
export MSYS_NO_PATHCONV=1
SERIAL=<ip:port>
ADB="F:/android-sdk/platform-tools/adb.exe -s $SERIAL"
RF=/sdcard/B4S/boot/patches-480p-shadow512-mobile-max.bin     # Ringan's file
SF=/sdcard/B4S/boot/patches-360p-shadow512-mobile-max.bin     # Super Ringan's file
b() { SERIAL=$SERIAL COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh "$@"; }

# Super Ringan (the weak-phone preset first); 60 fps limit so a GPU saving shows as fps
b lod-s-base 120 B4S_PRESET=superringan B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2
$ADB push build/lodfix/patches-360p-shadow512-mobile-max-lod70.bin $SF
b lod-s-70 120 B4S_PRESET=superringan B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2
$ADB push build/lodfix/patches-360p-shadow512-mobile-max-lod50.bin $SF
b lod-s-50 120 B4S_PRESET=superringan B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2
$ADB push build/lodfix/patches-360p-shadow512-mobile-max-lod70-act70.bin $SF
b lod-s-70a 120 B4S_PRESET=superringan B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2
$ADB push app/src/main/assets/boot/patches-360p-shadow512-mobile-max.bin $SF     # restore (always)
$ADB shell sha256sum $SF      # af73b7e247b8b8fc413cf3f03c193ebc2366a86fdc8424aa4049284fcb89f272

# Ringan: the same with $RF, B4S_PRESET=ringan, the 480p files and labels lod-r-*; restore and check
$ADB push app/src/main/assets/boot/patches-480p-shadow512-mobile-max.bin $RF
$ADB shell sha256sum $RF      # 6b0456ea2bd215f2cdaa61d46749224bbafb335bb7f14d86c4e90271941d445d
```

**What to read** (`build/phone-logs/<label>/`):

- **game.log, `Patches:` line:** 34 writes, 464 bytes (model) or 40 writes, 508 bytes (model + actor). The base preset
  has 31 writes, 440 bytes.
- **game.log, `recomp:` line:** `… use a variant: … 0xa7c240 (… lod70 …) … 0xa7cbd0 …`, with 0 matching none (FEX).
  With the actor files also `0x1e18f0`, `0xb12860`, `0xb2bce0`, `0xb6de80`, `0xb6f730`. With the new module `0x16b010`
  (the effect block) uses a variant in every Ringan/Super Ringan arm, the base included (§6).
- **Draws per frame (GPU stats)** at the start gate and on the preparation screen (`prep` blocks). Base: ~1,209 in
  battle, ~1,669 on the preparation screen.
- **The `BB_GPU_PROFILE=2` segments:** the main geometry segment (~5 ms, 535 draws), the preparation screen's
  scenery segment `52aed57b`/`e1e048d4` (451 draws, ~14-15 ms) and the shadow maps (666 draws there).
- **fps and the lowest samples** (battle_bench summary). Compare in cycles per draw if the big-core cap differs.
- **Screenshots** `prep.png` and `battle.png` against the base arm: objects that are gone or simpler at mid distance.
  The 0.5 arm shows the worst case.

**Optional visual pass by hand** (the owner, not the bench): a few minutes of Osaka and one story stage with the
lod70-act70 file. Look at enemy crowds at 7-21 m (where 0.7 moves the 10 m / 30 m switches) and at trees and props.

## 9. Risks

- **Visual (medium).** Everything LOD-split switches K times nearer: at 0.7 the common 10 m / 30 m become 7 m / 21 m,
  at 0.5 5 m / 15 m. Parts made only for the nearer levels vanish at that distance (§7: 184 stage models, a few in
  Osaka). The actor switch reaches the soldiers' LOD meshes (playable characters and horses have none); leave it out if
  crowds look worse.
- **The gain may be small.** It is vertex work only: in Osaka and for soldiers the draw count stays the same (§7), and
  the stage's main models are not split at all. On the Poco X6 the battle is often bound by the GPU command thread's
  per-draw cost, which this does not touch.
- **Two switches, shared paths.** `0xa7cbd0` (model switch) computes the mask the per-unit pass `0xa7dff0` gets for every
  class, and uBasaraModel uses the base draw while `[this+0x550]` is 0. With only `--model-lod-scale`, some characters
  therefore follow K and others do not. Same K on both switches = one consistent rule. Unequal values are allowed but
  untested.
- **Module.**
  - The seven functions become variants, and their 5 direct call sites (`0x1e19e1`, `0xb12abe`, `0xb6e08a`, `0xe585ee`,
    `0xa7dd48`) and `0xb6fee0`/`0xe585e9` go through `b4s_recomp_call` (a hash lookup per call, per model per frame).
  - The variants differ from the lifted originals in one instruction each (a rip-relative float load and multiply).
  - The module also gets variants of `0x16b010` from the bundled Ringan/Super Ringan files: the battle-start effect
    block runs natively instead of under FEX (once per battle).
- **The slot.** It relies on the zero run after the canary trampoline staying unused (checked for v1.02, §3). Another
  patch that writes `0x1063e40..0x1063e47` would conflict. make_patches only checks the original image.
- **Not measured:** no phone run, no GPU profile, no screenshot. The class names come from the DTI initialisers
  (inferred), and the meaning of `[this+0x550]` is not known.

