# Map and stage effect switches for Ringan and Super Ringan (2026-12-07, agent MAPFX-PATCH, offline)

**Goal:** fewer map/stage effects in Ringan and Super Ringan, on top of what they already drop (water reflection,
motion blur, DOF, bokeh, bloom, god rays; Super Ringan at 640x360), without changing gameplay or breaking the picture.

**Related:** [map-effects-cost.md](map-effects-cost.md) (what each pass costs, agent MAPFX) and
[map-effects-sources.md](map-effects-sources.md) (what the ports and the engine offer, agent SOURCES). Not edited here.

**Status:** five new opt-in switches in `tools/bbprobe/make_patches.py` and six test files in `build/mapfx/`. Nothing
has run on the phone. Existing commands give byte-identical files.

"Verified" = read in the v1.02 eboot image (capstone) or in the game's data; "inferred" = follows from the code, not
run; "measured" = phone logs (`build/phone-logs/`, not in git).

## 1. Short answer

| Switch (make_patches) | What it does | Expected saving | Visual risk | Module |
|---|---|---|---|---|
| **`--no-stage-fog`** | uBasaraFog (every stage's fog unit) not drawn | 1-2 full-screen passes: −0.3 to −0.9 ms at 480p, −0.25 to −0.5 ms at 360p (inferred) | **look change**: no distance haze | pointer slots only: **native, no rebuild** |
| **`--effect-volume medium\|low`** | sEffect EffectVolume, MT Framework's effect quality tier (HIGH by default) | at the start gate ≤ 0.3-0.5 ms and ≤ 45-65 draws (all effects there); in fights much more (unmeasured) | medium: effects authored for HIGH lose elements | battle start block: **0x16b010 under FEX** (once per battle) |
| **`--effect-cull-max N`** | the effect cull distances (200/150/100 m groups) capped at N units | distant effects only; ~0 at the start gate | low-medium: effects in those groups vanish beyond N | same block |
| `--effect-lod-scale K` | the effect LOD distances (20 m / 50 m) times K, near-detail types only | unmeasured | medium: nearby combat effects lose detail sooner | same block |
| `--no-stage-image-filter` | the stage's screen overlay planes (uBasaraImagePlaneFilter) not drawn | ~1-2 full-screen passes (inferred) | **look change** | pointer slot only: native |

**Test files** (`build/mapfx/`): Ringan and Super Ringan with fog off, with the effect switches
(Ringan `medium`, Super Ringan `low`, cull cap 6000 = 60 m), and with both (section 4).
`--effect-lod-scale` and `--no-stage-image-filter` are left out: their look risk is the larger one, and EffectVolume
is tested first.

**Other findings:**

- **The 480x270 pass with depth (4.6 ms, ~355 draws, Kualitas) is the water reflection**, not an effects pass. It does
  not run in Ringan or Super Ringan (they have `--no-water-reflection`). map-effects-cost.md §3 shows the measured side.
  Osaka's mission scheduler keys `mDynamicReflection = 1` on `BasaraWater_00` (verified, section 3.6).
- **SSAO and outline are never used.** No file of the game places `uAmbientOcclusionFilter` or `uOutlineFilter`
  (all 6,224 archives searched). `--skip-filters ssao,outline` therefore remove nothing. The R32F "linear depth"
  pass (P11 in map-effects-cost.md) is the scene's own depth copy (nDraw::Scene +0x4f0), which motion blur, fog and
  the shadows read. It is not SSAO's.
- **No grass system, no other fog filters.** No archive holds an `rGrass` resource, so sGrass (`mVisiblePercent`) has
  nothing to thin. The trees and foliage of the preparation screen are ordinary models. No data places uColorFogFilter,
  uNoiseFogFilter, uLightScatteringFilter/Fog, uHazeFilter, uVolumeNoiseFilter, uCloud, uSky or uGrassEffect.
- **`build/phone-logs/*/sconfig.txt` is HyperOS's thermal scene**, not the game's config. The game has no quality file.
- **The largest lever left for map geometry is a model LOD scale** (section 5.1). It needs code in a per-frame
  function, so it needs a module rebuild first.

## 2. The switches

### 2.1 `--no-stage-fog` (pointer slots only)

**What:** uBasaraFog is the fog unit of every stage: all 335 stage schedulers that place units have one
(`BasaraFog_def` at Osaka: `mFogId`, `mExponentDensity`, `mHeightDensity`, `mHeightColor`...). Its draw is uColorFog's
`0xae32e0`, a full-screen pass over the scene's depth (verified). uColorFog (`0x13d3990`) shares it; no data places it.

**Patch:** slot +0x60 (the unit draw) of both vtables, `0x12f0d60` (uBasaraFog) and `0x13d3990` (uColorFog), points to
cUnit's empty draw `0xf17d10` (`ret`), as `--no-shadows` does for the shadow units. Two 8-byte relocated pointer
slots; no code changes. The fog's own "move" (slot +0x58, `0xae1b60`) still runs.

**Why it is safe technically:** the draw returns at its start when the fog is muted (`[unit+0x2f4]`) or when the scene
has no depth inputs (`[cDraw+0x310]`, `[+0x4f0]`). "Fog not drawn" is a state the engine already has. The draw is reached only
through the vtable: no direct call reaches `0xae32e0`.

**Saving (inferred from map-effects-cost.md):** one plain full-screen draw costs ~0.43 ms at 480p and ~0.25 ms at 360p.
The likely fog row is S6, a screen-filling quad with depth (`47232636` / `093b44cd`, 0.53 ms in Ringan, 0.29 ms in
Super Ringan). If one of the unattributed P rows is fog's too, the saving is up to ~0.9 ms / ~0.5 ms. It removes 1-2
draws only, so a CPU-bound phone gains little.

**Risk:** a look change. Distant hills and the castle lose their haze; stages with thick fog look the most different.
The owner decides from screenshots (section 4).

### 2.2 `--effect-volume medium|low` (battle start block)

**What:** sEffect (MT Framework's effect manager; singleton pointer `0x1521ad8`, property list `0xd97ae0`) has
`EffectVolume` at +0x1a0. It is an enum: EFC_VOLUME_LOW 0, MEDIUM 1, HIGH 2. The constructor `0xd970d0` sets HIGH
(`0xd97336`), and nothing else writes it except its property setter. It is the engine's built-in effect quality tier.

**How it acts** (verified):

- Every new effect unit gets `min(EffectVolume, 2)` as its `mParticleVolume`: uEffect +0x130, bits 8-11, set at
  `0xb8af73`.
- The setter `0xb8c970` clamps every later request to EffectVolume. Child effects copy their parent's volume through
  it (`0xb90417`, `0xc478e6`, `0xc7c9e1`).
- A requested volume of 3 bypasses the clamp. Inferred: an "always full" value for effects that must not shrink.
- `mFilterVolume` (bits 12-15) and `mLifeFrameVolume` (bits 16-19) are not clamped by it.
- The volume reaches the particle generators at `0xcfd1a2` (copied into their +0x78 bits 28-31).
- Not traced to the end: what each generator does with a lower volume. Inferred: the elements an effect list authors
  for a higher volume are left out, and counts are reduced. A related count halving/quartering by volume is at
  `0xc89515` (bits 12-15).

**Where the patch writes:** the constructor is called directly from native code (`0x1a813`, `0x1a949`, `0xd97073`).
`check_patches.py --module` on a constructor write reports `0xd970d0: 3 direct B/BL to its lift`. Without a module
variant, those native callers run the unpatched lift, and the switch would silently do nothing.

The game sets sEffect values once more itself, in **aMission's battle start** `0x16b010` (vtable `0x12ef138`, no
direct callers). There, the stages 14 and 49 (inferred: `[game+0x40db8]` is the stage number) get every cull distance
at 20000 (block `0x16b3b0..0x16b472`, 194 bytes).

make_patches rewrites that block. It now also sets the requested values, on every stage, at the same moment the game
picked for its own override: before the stage's effects are set up. The game's own override for stages 14/49 is kept.
The block (verified by disassembling the written file):

```
0x16b3b0  mov rax,[r12]; mov eax,[rax+0x40db8]      ; kept as they are (the write starts at 0x16b3ba)
0x16b3ba  mov rcx,[rip+0x1521ad8]; mov rcx,[rcx]     ; sEffect
0x16b3c4  mov dword [rcx+0x1a0], 1 | 0               ; --effect-volume
          [movabs rdx,(near,far)*K; mov [rcx+0x234+8t],rdx] x3   ; --effect-lod-scale
          movabs rdx,(cull, cull^2)                  ; min(20000, N), or 20000 without --effect-cull-max
          cmp eax,14; je all; cmp eax,49; jne capped
  all:    mov [rcx+0x278+8g],rdx  for the groups the cap leaves alone (all eight without a cap)
  capped: mov [rcx+0x278+8g],rdx  for the groups longer than N
          nop ... 0x16b472
```

`rcx` and `rdx` are free: after the block, `ecx` is written before it is read, and the function returns without them.

**Module:** `0x16b010` has no variant in all6c-sr and no direct B/BL to its lift. The bridge therefore runs it, with the patch,
under FEX, as `--menu-res` ran `0xd522b0` before its variant existed. That happens once per battle start.
`check_patches.py --module` exits 1 with
`FAIL module functions without a variant: 0x16b010 (0 direct B/BL to its lift in the module, so every call runs the
patch under FEX)`. That is right for the test files; a preset should get a variant (section 6).

**Saving:**

- **At the start gate** (map-effects-cost.md S7, inferred): all dynamic effects (torches, sprites) are ~0.3-0.5 ms and
  ~45-65 draws, so this switch can save at most that there.
- **In fights:** unmeasured, but there effects make most of the draw growth (pr-seimbang's fight: 600-2,400 draws a
  frame against ~1,550 standing). This is where it should pay, on the GPU and on the GPU command thread (15 µs/draw
  on the X6, 33-50 µs on a Helio G99).

**Risk:**

- Combat effects (slashes, hit sparks, Basara arts) lose the elements authored for HIGH.
- An effect authored only for HIGH would vanish at LOW, unless it requests volume 3. Hence MEDIUM for Ringan and LOW
  only for Super Ringan.
- Effects created before the battle start (none expected in battle; the menus) keep HIGH.

### 2.3 `--effect-cull-max N` (same block)

**What:** sEffect's eight effect cull distances, at +0x278 + 8 × group, each followed by its square. The constructor
sets them to 20000, 15000, 10000, 5000, 4000, 3000, 2000 and 1000 units; 1 unit = 1 cm in MT Framework (inferred).
An effect's `mCullingGroup` (uEffect +0x130 bits 4-7; 8 = never culled) picks one.

When a particle generator is set up, it takes the group's square (`0xc8f7cf`; also `0xc8fb40`, `0xc915b5`, `0xc9a5e5`,
`0xcaf955`). It is then not drawn beyond that distance from the camera (verified up to the store into the
generator).

**Patch:** groups longer than N get N. With N = 6000 (the test files), groups 0-2 (200 / 150 / 100 m) end at 60 m,
and groups 3-7 (50 m and less) are untouched. Stages 14/49 get N for every group, instead of 20000. A cap at
or below the near groups would hide effects close to the player; make_patches accepts 100-20000, but use ≥ 5000.

**Saving:** distant effects only (bonfires, smoke columns, far fights): ~0 at Osaka's start gate. A CPU and draw
saving on big open stages (inferred). **Risk:** a distant effect that matters (a signal, an objective marker made
with effects) would vanish beyond 60 m. None is known; check on screenshots.

### 2.4 `--effect-lod-scale K` (same block; not in the test files)

**What:** sEffect's LOD distances, (near, far) at +0x234 + 8 × type: 2000 and 5000 for all six types.
`sEffect::GetLODLevel` (`0xd99e80`, table `0x1097c60`) gives an element's LOD level from its distance:

- HML, HMM, HHM: the detail falls with distance;
- LMH, MMH, MHH: reversed, more detail far away (verified table: (0,1,3), (0,1,1), (0,0,1), (3,1,0), (1,1,0),
  (1,0,0)).

The patch scales only the first three, so no effect gains detail. With K = 0.5, "High" ends at 10 m and "Mid" at 25 m.

**Risk:** the effects of enemies 10-20 m from the camera (most of a fight) get their Mid level. Left out of the test
files until EffectVolume's look is known.

### 2.5 `--no-stage-image-filter` (pointer slot only; not in the test files)

**What:** uBasaraImagePlaneFilter. 131 mission schedulers place it (Osaka: `BasaraImagePlaneFilter_def` and `_1`,
with the texture `st\textures\imflter00`). It draws screen planes from a texture, a light position (`mLightPos`) and
front/back/left/right colours: the stage's screen overlay.

**Patch:** its vtable `0x12f1210`, slot +0x60, points to `0xf17d10`. Its draw `0x1db450` itself returns at its start
when it has no texture. uImagePlaneFilter (the menus' scene texture, menu-resolution.md) is another class and stays.

**Saving:** 1-2 full-screen draws (inferred from its few draw calls). **Risk:** a look change, so the owner decides.

## 3. Evidence (all verified unless marked)

### 3.1 The tools

- **Scratch scripts** (session scratchpad, not in the repo):
  - the image as `make_patches.eboot_image`;
  - relocation slots from `make_patches.pointer_slots`;
  - a linear capstone sweep that indexes rip-relative targets and displacements (4.67 M instructions);
  - MT Framework property-list parsing: name, type, field offset or accessor pair, from the `[rax]`, `[rax+8]`,
    `[rax+0x18]`, `[rax+0x38]` stores;
  - class names from the getDTI slot (the vtable slot after the property list) and the DTI's static constructor.
- **Game data:** ARC v7 through `tools/shader/spk_pack.arc_entries`, with zlib.
  - Class hashes are `~crc32(name) & 0x7fffffff`, checked on rTexture, rScheduler and rModel.
  - Scheduler (SDL v0x16) tracks are parsed as 0x30-byte records, with names from the string table at header +0x18.

### 3.2 sEffect

| Property | Field | Constructor `0xd970d0` | Written elsewhere |
|---|---|---|---|
| EffectVolume (registry item, `0xd973fd`) | +0x1a0 | 2 (`0xd97336`) | its setter only |
| mHMLDist … mMHHDist (accessor pairs: start, start + length) | +0x234 … +0x260 | 2000 / 5000 each (`0xd972b4`…) | no |
| mDefaultLODType | +0x264 | 6 | no |
| mCullDist[8] + squares | +0x278 … +0x2b4 | 20000 … 1000 (`0xd97358`…) | `0x16b3d2` (stages 14/49: all 20000) |
| mEffectFps / mEffectFpsEnable | +0x28 / +0x2c | 60 / 0 | CPU only, nothing at the 30 fps cap |
| mMBF/MCCF/MGRF Num/DrawMax | accessors | - | effect-spawned Multi bloom / colour correct / god-ray filters: no data places those classes |

**What the stages set:** the stage schedulers' sEffect track (`Effect`, class sBasaraEffect) keys only `EnvColorScale`
(Osaka `st004_004`, verified). No stage data sets the values above.

### 3.3 sPrimitive and sGpuParticle (not changed)

| Singleton | Pointer | Property | Field | Default |
|---|---|---|---|---|
| sPrimitive (property list `0xdb6970`) | `0x1521cd0` | mDrawPrimitive | +0x1f2 | 1 |
| | | mAutoReduction | +0x1f0 | 0 |
| | | mReductionDist | +0x1a0 | 100 |
| | | mParallaxEnable | +0x1ee | 1 |
| | | mVolumeEnable | +0x1ef | 1 |
| sGpuParticle (property list `0xd9ae70`) | `0x1521b18` | mDrawParticle | +0x118 | 1 |
| | | mAutoReduction | +0x2c | 0 |
| | | mReductionDist | +0x28 | 100 |

The two constructors are `0xdb51a0` and `0xd9a730`.

- **Auto reduction:** with it on, primitives beyond a depth key go to the reduction layer (`0x10203c0`: layer 0x13).
  That is a half-size target, which nDraw::Scene creates as "Reduction" + "Depth" at `0xd12f47`. Turning it on adds a
  pass and a composite. Whether that target exists in battle was not checked. Not done.
- **mParallaxEnable:** picks technique 5 for particles with material flag 0x800 (`0x102059a`), with 4-64 parallax
  steps per pixel. Which effects use it is unknown, and it would need a variant of the sPrimitive constructor. Not done.
- **mDrawParticle = 0:** drops every GPU particle, combat ones included. Not done.

### 3.4 Fog and image plane classes

- **uBasaraFog**:
  - property list `0x1d6230` (`mFogId` +0x2f8, `mIsMute` +0x308);
  - vtable `0x12f0d60`, draw slot `0x12f0dc0` → `0xae32e0`;
  - uColorFog's vtable `0x13d3990` holds the same draw (`0x13d39f0`).
- **uBasaraImagePlaneFilter**: property list `0x1da1e0`, vtable `0x12f1210`, draw slot `0x12f1270` → `0x1db450`.
- **uBasaraProjectionTexture** (111 schedulers): its draw slot is already cUnit's empty draw. It is applied in the
  models' shaders, so there is no pass to cut.

### 3.5 What the game's data places (all `rom/**/*.arc`; entries other than textures, models, collision, sound, motion, shaders, messages)

**Stage schedulers** (827 rScheduler entries in `rom/st`; number of files):

| Kind | Classes (files) |
|---|---|
| Lights | uBasaraInfiniteLight, uBasaraHemiSphereLight, uBasaraAmbientLight (335 each) |
| Fog, water | uBasaraFog 335, uBasaraWater 248 |
| Projection | uProjTexParam 204, uBasaraProjectionTexture 111 |
| Filters | uBasaraImagePlaneFilter 131, uBloomFilter 131, uColorCorrectFilter 131, uMotionBlurFilter 93, uDOFFilter 93, uBokehFilter 37, uGodRaysFilter 28 |
| Stage effects | uBasaraEffect 66 files, 262 units (Osaka: two bonfires `kagaribi00/01`, four waterfalls, with `effect\efl\st\ms004\ms004_00/01`) |

**Whole game** (6,224 archives):

- **No entry at all:** uAmbientOcclusionFilter, uOutlineFilter, uGrassEffect, uColorFogFilter, uLightScatteringFilter,
  uHazeFilter, uNoiseFogFilter, uVolumeNoiseFilter, uFog, uColorFog, uLightScatteringFog, uCloud, uCloudControl,
  uMulti{Bloom,GodRays,Blur,ColorCorrect}Filter, uTangentBlurFilter, uChromaticAberrationFilter, uFishEyeFilter,
  uRadialBlurFilter, uBlurFilter, uBasaraBlurFilter, uMirror, uWater, uModelSky, uSky, the wind classes.
- **Demos only:** uTVNoiseFilter, uCrossFadeFilter, uImagePlaneFilter.
- **No resource of type rGrass.** 7,689 rEffectList and 509 rEffectAnim.

**Caveat:** the search looks for the class hash in the entry's bytes. A class created by name from code would not
show. No game code references the DTI of SSAO, outline or the fog filters, except their own class code and the DTI
registration at `0xade0f0`.

### 3.6 The 480x270 pass

- **The pass:** map-effects-cost.md §3 measured it: 346 draws through the main scene vertex shader, and it is gone
  with Ringan's switches.
- **Water, Osaka:** `st004_004`'s `mission_ps4` places `BasaraWater`, `BasaraWater_00` and `BasaraWater_01`. Only
  `_00` keys `mDynamicReflection` (value 1); no `mResolution` key reaches the water units. The `mResolution = 3` there
  belongs to the motion blur filter.
- **Size:** uBasaraWater's constructor sets mode 0 (a quarter, 240x135 at 540p). Why the pass is 480x270 stays open.
  The Seimbang profile (map-effects-cost.md §7 run 1) settles it.

## 4. Files and checks

### 4.1 Commands

```sh
G=F:/PS4/CUSA01159/uroot
R="--resolution 480p --shadow-size 512 --no-water-reflection --motion-blur off --skip-filters dof,bokeh,bloom,godrays --menu-res"   # Ringan
S="--resolution 360p --shadow-size 512 --no-water-reflection --motion-blur off --skip-filters dof,bokeh,bloom,godrays --menu-res"   # Super Ringan
M=tools/bbprobe/make_patches.py
python -I $M $G build/mapfx/patches-480p-shadow512-mobile-max-fog.bin   $R --no-stage-fog
python -I $M $G build/mapfx/patches-480p-shadow512-mobile-max-fx.bin    $R --effect-volume medium --effect-cull-max 6000
python -I $M $G build/mapfx/patches-480p-shadow512-mobile-max-mapfx.bin $R --effect-volume medium --effect-cull-max 6000 --no-stage-fog
python -I $M $G build/mapfx/patches-360p-shadow512-mobile-max-fog.bin   $S --no-stage-fog
python -I $M $G build/mapfx/patches-360p-shadow512-mobile-max-fx.bin    $S --effect-volume low --effect-cull-max 6000
python -I $M $G build/mapfx/patches-360p-shadow512-mobile-max-mapfx.bin $S --effect-volume low --effect-cull-max 6000 --no-stage-fog
```

### 4.2 The files

| File | Preset it replaces | Writes, data bytes (`Patches:` line) | SHA-256 |
|---|---|---|---|
| `patches-480p-shadow512-mobile-max-fog.bin` | Ringan | 30, 256 | `f43a716516627fca8ba3c856536ad5be5ffa2ced23f3dc69e53973104ff32cc8` |
| `patches-480p-shadow512-mobile-max-fx.bin` | Ringan | 29, 424 | `20e7e86ca5e8f3c55f3228aeff681503d9b9bfbf9d16985021724563f0bed662` |
| `patches-480p-shadow512-mobile-max-mapfx.bin` | Ringan | 31, 440 | `e22dccbf18ed2328cd055109fe1b45cc870765c02f27bed51da49bf76658c433` |
| `patches-360p-shadow512-mobile-max-fog.bin` | Super Ringan | 30, 256 | `d19c5a141ff3544ed8f5998192ca8722e33ee5e4ba4ebd63b17e0d0f0145b615` |
| `patches-360p-shadow512-mobile-max-fx.bin` | Super Ringan | 29, 424 | `a8c7adba2dc4260d643bac58058f14690e65268c14c25994d2d8d5845e106510` |
| `patches-360p-shadow512-mobile-max-mapfx.bin` | Super Ringan | 31, 440 | `7a516165e24c9f4f385dcb3141481ab5d95291cc951bb9d68bf54630c2b569ca` |

The bundled presets for reference: Ringan 28 writes, 240 bytes, `5c5d54b6…`; Super Ringan 28 writes, `c4288ac7…`.

### 4.3 Checks

- **Unchanged output.** Without the new switches, make_patches reproduces Kualitas, Seimbang, Ringan, Super Ringan,
  Tinggi and `patches-noshadow.bin` byte for byte. `no_shadow_patches` now takes cUnit's defaults from the new
  `unit_defaults()`, with the same result.
- **`check_patches.py build/out/boot-linked.bin build/mapfx/*.bin --module build/recomp/all6c-sr/recomp.so`:**
  - `-fog` files: OK, 18 functions native, only `0xc328e0` (the canary cave) under FEX, as in the presets.
  - `-fx` and `-mapfx` files: the loader checks pass; 18 native; plus
    `FAIL module functions without a variant: 0x16b010 (0 direct B/BL to its lift in the module, so every call runs
    the patch under FEX)`. Expected (section 2.2).
- **Layered with `patches-noshadow.bin`** (Bayangan Mati; Python mirror of the concatenation): 45 writes, no loader
  problem, the same single FEX note.
- **`check_bundled.py F:/PS4/CUSA01159/uroot build/mapfx`:** exit 0. Per file, 55-73 B coincide with the original,
  longest run 4. The block keeps the game's first two instructions out of the write.
- **The written code** was disassembled from the patched image (section 2.2's listing). Also checked: the LOD form
  (`--effect-lod-scale 0.5 --effect-volume medium`: (1000, 2500) for the three types) and `--no-stage-image-filter`
  (1 slot, OK).

## 5. Candidates not implemented

### 5.1 Model LOD scale (the largest map lever left; needs a module rebuild)

**Update (2026-12-07, agent LODMOD):** implemented as `--model-lod-scale` / `--actor-lod-scale`, in
[model-lod-patch.md](model-lod-patch.md):

- There are seven LOD choice sites, not two.
- 1/K lives in a data slot, so one module variant serves every K.
- The game's LOD meshes mostly replace each other one for one, so the patch saves vertices, not draws.
- The module with the variants is still to be built.

**The cost:** the main geometry segment is 5.0-5.3 ms over 536 draws at every resolution, and the preparation
screen's 451-draw foliage segment ~14 ms (map-effects-cost.md §2, §5).

**How the game picks a model's LOD** (verified): each uModel has `mLODLowDist` (+0x178) and `mLODMidDist` (+0x17c),
per model from data. Two functions pick the LOD mask (4 low, 2 mid, 1 high) from the camera distance: `0xa7c240` at
`0xa7c373`/`0xa7c388`, and `0xa7cbd0` at `0xa7cc5b`/`0xa7cc70`.

**A global LOD scale:** in both, the distance is truncated to an integer just before the compare:

- `0xa7c36b`: `vcvttss2si eax,xmm1; vcvtsi2ss xmm1,xmm0,eax`, 8 bytes;
- `0xa7cc4f`: the same with `xmm0` and a `vxorps` between, 12 bytes.

Replacing them with `vmulss xmm1,xmm1,[rip+K]` (8 bytes; a 4-byte nop at the second site) multiplies every model's
distance by K, a float that already exists in the read-only data (e.g. 2.0). Models then switch to the lower LOD at
1/K of the distance.

- **Saving:** fewer vertices. Fewer draws only where a lower LOD has fewer parts (unverified).
- **Why not done:**
  - Both functions run every frame for every model, and are called directly from native code (`0x1e19e1`, `0xb12abe`,
    `0xb6e08a`, `0xe585ee`; `0xa7dd48`).
  - Without variants, the native callers keep the unpatched lift, and under FEX the cost would be prohibitive.
  - So it needs a module lifted with the file before any test.
  - Visual risk: medium (LOD popping nearer the camera).

### 5.2 The rest

- **Effect cull/LOD in the constructor** (`0xd97336`, `0xd97358`…, `0xd972b4`…): a cleaner home for section 2.2's
  values, active from boot. The constructor has 3 direct native callers, so this needs a variant of `0xd970d0`.
- **GPU particle and primitive reduction, `mDrawParticle`, `mParallaxEnable`, `mVolumeEnable`:** section 3.3.
- **sGrass `mVisiblePercent`:** no grass resources in the game (section 3.5).
- **SSAO and outline:** no instances (section 1). The skips are harmless no-ops. Their draw functions would run under
  FEX if they ever ran.
- **Other fog / scattering / haze / volume noise / chromatic aberration / edge AA filters:** no instances.
- **Stage effects only** (the SDL's uBasaraEffect bonfires and waterfalls): the class is also used by character code
  (`0x5eaf30`, `0x687ee0`, `0x69efe0`...), so a class-wide skip would remove combat effects. The cull cap and
  EffectVolume reach them instead.
- **`mDeferredLightingLodThreshold`, `mMipLODBias`** (sRender): small lights and texture sharpness, not effects.
  Scene data overrides the bias (mobile-preset.md). Not done.
- **Crowd and NPC counts:** not touched (gameplay).

## 6. Phone test plan (for the main session; no taps except the optional fight arm)

### 6.1 How the test file is loaded

`battle_bench.sh` cannot take a patch file. As in the menu test (menu-resolution.md §7), each B arm pushes the test
file over the preset's own file in `/sdcard/B4S/boot` and restores it afterwards. **Always restore it:** the app
reinstalls bundled files only after an APK update.

```sh
export MSYS_NO_PATHCONV=1
SERIAL=<ip:port>
ADB="F:/android-sdk/platform-tools/adb.exe -s $SERIAL"
RF=/sdcard/B4S/boot/patches-480p-shadow512-mobile-max.bin     # Ringan's file
SF=/sdcard/B4S/boot/patches-360p-shadow512-mobile-max.bin     # Super Ringan's file
b() { SERIAL=$SERIAL COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh "$@"; }
```

### 6.2 Arms

Setup: the current APK (all6c-sr), apps closed, Do Not Disturb, the player not touching the phone, 120 s each.

```sh
# Ringan: base, fog, effects, both
b mfx-r-base 120 B4S_PRESET=ringan B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2
$ADB push build/mapfx/patches-480p-shadow512-mobile-max-fog.bin $RF
b mfx-r-fog 120 B4S_PRESET=ringan B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2
$ADB push build/mapfx/patches-480p-shadow512-mobile-max-fx.bin $RF
b mfx-r-fx 120 B4S_PRESET=ringan B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2
$ADB push build/mapfx/patches-480p-shadow512-mobile-max-mapfx.bin $RF
b mfx-r-mapfx 120 B4S_PRESET=ringan B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2
$ADB push app/src/main/assets/boot/patches-480p-shadow512-mobile-max.bin $RF     # restore (always)
$ADB shell sha256sum $RF      # 5c5d54b638659b5c19c711a2297e3a57850ce16a6f6d44919aa81a1459b35175

# Super Ringan: the same with $SF, B4S_PRESET=superringan and the 360p files (labels mfx-s-*)
# restore: app/src/main/assets/boot/patches-360p-shadow512-mobile-max.bin, sha256 c4288ac7e0c07fb678f6bb7cd602bae30438cb046f7d4cfa1b13fe5214f84352
```

**Fight arms** (the only way to see EffectVolume work; map-effects-cost.md §7 run 4's input loop). Run each with the
base file and with `-fx`. Keep the same push/restore around the `-fx` run.

```sh
KEEP=1 b mfx-s-fight-base 20 B4S_PRESET=superringan B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2
for i in $(seq 40); do
  $ADB shell "echo 'ly=0 square' > /sdcard/B4S/pad.txt; sleep 1.2; : > /sdcard/B4S/pad.txt"
  case $i in 10|20|30|40) $ADB exec-out screencap -p > build/phone-logs/mfx-s-fight-base/fight-$i.png;; esac
done
$ADB pull /sdcard/B4S/logs/game.log build/phone-logs/mfx-s-fight-base/game-fight.log
$ADB shell am force-stop io.github.dezer04.b4s
# then the same with the -fx file pushed over $SF: label mfx-s-fight-fx
```

### 6.3 What to read

**game.log:**

- `Patches: 30 writes, 256 bytes` (fog), `29 writes, 424 bytes` (fx) or `31 writes, 440 bytes` (mapfx), from the
  preset's path.
- fx/mapfx: `recomp: 3 functions differ from the loaded image …: 0x16b010 0xdbe380 0xdbe990`. The base run lists
  only the two label waits; `0x16b010` is the battle start, run under FEX.
- The `recomp: … patched variants …: N use a variant, M the original, 0 match none (FEX)` line is the same as in the
  base run, for every arm (fog changes only vtable slots).

**GPU profile** (`=2`; compare with the base run of the same session):

- **fog:** one or two full-screen rows gone. Expected: S6 `47232636` / `093b44cd` with depth (0.53 ms Ringan /
  0.29 ms Super Ringan), maybe a P row. Draws −1 to −2. Write down which rows go: that attributes fog in
  map-effects-cost.md. Note whether P11 (the R32F linear depth) stays; it should.
- **fx, standing:** small or no change (S7 is ≤ 0.5 ms).
- **fx, fight:** draws per frame and the effect labels (`47232636` / `d281c2ff`, `68ad198d` / `848d9306`,
  `809bf644` / `72e4d658`, `402bedd2` / `3b71e52f` and other many-begin segments) against the base fight. Expect fewer
  draws and less GPU time per frame, at the same combo.

**Bench lines:** fps, lowest, draws/frame, the GPU command thread's µs/draw.

### 6.4 Screenshots for the owner

- **`prep.png` (preparation screen) and `battle.png`, fog arms:**
  - the sky and the distant hills and castle without haze;
  - the contrast at distance;
  - no black or frozen frame;
  - the moat's water looks as in the base run (its fog colours are its own properties, not the fog unit's draw;
    inferred).
- **`battle.png`, fx arms:**
  - the Osaka gate's torches and bonfires still burn (they are near);
  - the distant waterfalls and bonfires beyond 60 m may be gone.
- **`fight-*.png`, fx against base:**
  - slash trails, hit sparks, the Basara-art effects and fire still read clearly;
  - nothing important missing: lock-on marker, enemy attack flashes, the HUD.
  - Super Ringan is at LOW. If anything vanishes there, retry at MEDIUM:
    `--effect-volume medium` in the Super Ringan command.

### 6.5 Decisions

- **Fog off** goes into Super Ringan (and Ringan if wanted) if it saves ≥ 0.25 ms and the owner accepts the look.
  It needs no module change.
- **EffectVolume** goes into the presets if the fight arm shows fewer draws and less GPU time, and the effects still
  read.
  - For a preset, give `0x16b010` a variant: lift with the new preset files in `--patches`, as Super Ringan's
    all6c-sr was built (graphics-presets.md §10).
  - Alternatively, move the values into the constructor (section 5.2) and lift that variant instead.
  - Until then it runs under FEX at the battle start, which is correct.
- **The cull cap** stays only if no meaningful distant effect is missing. Its effect on fps will be within noise at
  Osaka.

## 7. Not verified

- Every saving above (no phone run), and which profile rows the fog owns.
- What a lower EffectVolume removes from each effect, and whether any effect is HIGH-only.
- That 0x16b010 runs before the stage's effects are created in every mode (story, free battle). The game's own
  override at the same place suggests it.
- That `[game+0x40db8]` is the stage number (stage 14 exists as `st014`; there is no `st049`).
- The size of 1 unit (1 cm, the MT Framework convention).
- Why the water reflection is 480x270 (section 3.6).

## 8. Changed files

- `tools/bbprobe/make_patches.py`:
  - `--effect-volume`, `--effect-cull-max`, `--effect-lod-scale`, `--no-stage-fog`, `--no-stage-image-filter`;
  - `effect_patches()`, `unit_draw_skip()`, `unit_defaults()` (taken out of `no_shadow_patches`, same result);
  - the docstring.
- `docs/research/map-effects-patches.md` (this file).
- `build/mapfx/*.bin`: six test files (build output, not in git).
