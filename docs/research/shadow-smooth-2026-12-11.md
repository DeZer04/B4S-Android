# Smoother shadows at 512² and 1024² (2026-12-11, agent SHADOWFIX, offline)

**Owner's report.** With "Kualitas bayangan" 512 or 1024 (the 540p and lower presets use 512 by default), shadows look
glitchy, both the normal ones and those seen in reflections. 2048 looks right.

## Short answer

- **What the glitch most likely is: shadow acne from a bias tuned for 2048 texels** (medium confidence, inferred).
  - The game's caster bias is a fixed depth offset. It is never scaled with the map size. At 512² it is a quarter of a
    texel, and at 1024² half of one, so lit surfaces shadow themselves.
  - The main battle shadow is uLightSpaceShadow, a light-space perspective map whose warp follows the camera. The
    acne pattern and the shadow edges therefore move every frame: "glitchy", not just blocky.
  - The water reflection draws the scene again with the same map and the same receiver code (FWaterShadowReceive*),
    which explains why reflections show it too.
  - The 512 black ground of a flooded story stage (shadow-512-black-ground.md) is the same cause at its worst.
  - Blocky edges are a separate, expected effect of bigger texels; this is what players earlier called "pixelate".
- **Fix (a), done: the existing bias fix is now the default at 512² and 1024².**
  - It is `AppFiles.SHADOW_BIAS_DEFAULT = true` and uses the `-biasfix` layer: caster depth and slope bias × 2048/size,
    so ×4 at 512² and ×2 at 1024².
  - Cost: none on the GPU, and three writes in the app's shadow layer.
  - `check_shadow_layer.py` gives 174 of 174 layered files OK against librecomp `16c8326d` (the splitgauge module, also
    staged in main). The patched function runs natively.
  - `B4S_SHADOW_BIAS=off` in env.txt gives the game's bias back.
- **Fix (b) as asked (LINEAR on the compare samplers) was already in place, and the game's shadows do not use it**
  (verified).
  - The runtime has forced LINEAR on every comparison sampler since the krixsan base (`sampler.cpp`).
  - Basara's shadow receivers never sample with a comparison sampler. Their PCF fragments take point taps
    (`SSShadowDepth`: point, clamp) of the R32F map and compare in the shader.
  - The game's only comparison sampler state, `SSShadowDepthComp` (linear + compare), belongs to the "Comp" PCF
    variants. The PS4 build never selects those: uShadow `+0xb2` is written once, to 0, by the constructor.
  - Forcing LINEAR on the point sampler would blend depths before the shader's compare. That is not PCF, and it is
    wrong at silhouettes, so it was not done.
  - The runtime change made here only makes the forced LINEAR legal:
    - NEAREST on drivers without linear filtering of D16/D32/D32S8 (the X6's stock Adreno driver has none);
    - log lines;
    - `B4S_SHADOW_PCF=0` (the game's filter).

    It needs a libmain rebuild and is expected to change no frame in Basara.
- **(c) Texel snapping: not applicable.**
  - uLightSpaceShadow is a perspective-warped map, so snapping its projection does not stop the crawl.
  - The game's uStableShadow already snaps (`size*0.5/extent`, 0xb5562d).
  - Two game-side switches could smooth the edges further, but they are not low-risk (section 5):
    - the 4x4 PCF kernel;
    - the "Comp" (hardware bilinear) PCF variants.

"Verified" means read here: the v1.02 eboot (capstone, image offsets as in make_patches.py), the game's shader package
`nativePS4/BasaraShader/BasaraShaderPackage.mfx` (names and sampler-state words, read in memory only), our runtime
source and the device dumps. "Inferred" means not checked to the end. Nothing here has run on a phone.

## 1. How the game draws and samples its shadows

### 1.1 Maps (verified, earlier docs)

- Casters write an **R32F colour map** plus a D32S8 depth. The battle profile shows `pass 2048x2048 [R32Sfloat] D32S8`
  (adreno-tbr-audit.md), 512x512 with the 512 layer.
- The receivers read the R32F map (`mpDepthMap`, +0x40).
- The receiver constant block gets `(w, h, 1/w, 1/h)` from the map's own size (0xb4ccd3; by the package's member list
  this is `fShadowMapSize`, inferred). The PCF taps follow the map size, so no 2048 is hard-coded
  (shadow-512-black-ground.md §2).

### 1.2 Which receiver filter runs (verified)

Technique selection reads three uShadow fields:

| Field | Offset | Default (constructor 0xb487f0) | Writers |
|---|---|---|---|
| mShadowMapType | +0x98 | 0 (0xb488b5) | property setter 0xb4a070 (data) |
| mPCFType | +0x104 | **1** (0xb488c1) | property setter 0xb4af00 (data); its getter 0xb4aee0 answers 0 unless type 0 |
| "Comp" byte | +0xb2 | 0 (0xb48a3a) | **none other** (byte writes to +0xb2 searched in 0xb40000-0xb70000, SIB forms included) |

- The selectors write the filter fragment's id (CRC-32 of the name in the high 20 bits, an index in the low 12):
  - uLightSpaceShadow: the function at 0xb50990;
  - uStableShadow: reads at 0xb5376d-0xb537d5;
  - uUniformShadow: reads at 0xb58004-0xb58024;
  - uSpotShadow: reads at 0xb59ca0-0xb59d47.
  All four use the same table.
- Mapping, by `jamcrc(name) & 0xfffff == id >> 12` against the package's names:

| mShadowMapType | +0xb2 | mPCFType 0 | 1 (default) | 2 |
|---|---|---|---|---|
| 0 | 0 (always on PS4) | FShadowFilterPCF2x2 `0x858ec6b7` | **FShadowFilterPCF3x3** `0xd024d6ba` | FShadowFilterPCF4x4 `0x6816b6bd` |
| 0 | ≠ 0 (never) | FShadowFilterPCF2x2Comp `0x01f8a6b8` | FShadowFilterPCF3x3Comp `0x73d8e6bb` | FShadowFilterPCF4x4Comp `0x0df106be` |
| 1 | — | FShadowFilterVLSM `0x278206c1` (variance) | | |

- Other mPCFType values give `FShadowFilter` (`0x510566b5`).
- The receive fragments next to them are:
  - `FShadowReceiveLSM`/`LSMRT`;
  - `FShadowReceiveCascadeLSM(RT)`;
  - `FShadowReceiveSmoothCascadeLSM(RT)`;
  - `FShadowReceiveCascadeVLSM(RT)`.

### 1.3 Sampler states in the shader package (verified words, inferred bit meaning)

The package's sampler-state descriptors (word at +0x28) decode consistently with their names. The low byte is the
filter: 0x00 point, 0x07 linear, 0x08 anisotropic, +0x08 compare. The next byte is the address mode: 0x92 clamp, 0x00
wrap, 0xdb border. The top byte is the compare function.

| State | Word | Meaning |
|---|---|---|
| SSPoint, SSClampPoint | 0x00209200 | point, clamp |
| SSLinear, SSClampLinear | 0x00209207 | linear, clamp |
| **SSShadowDepth** | 0x00209200 | **point, clamp, no compare** |
| **SSShadowDepthComp** | 0x0120920f | linear + compare, clamp, compare func 1; the only compare state in the package |
| SSShadowVariance(0-3) | 0x00209207 | linear, clamp (VLSM) |

- So the default PCF3x3 path takes point samples and compares in the shader (inferred: the non-Comp fragments use
  SSShadowDepth).
- The GCN code of the receivers was not found: it is in neither the MFX nor the eboot (no `s_endpgm` words), so the
  taps' weights are not known.

### 1.4 The caster bias (verified)

- The ShadowCast setup 0xb4b0d0 writes `[mShadowDepthBias, mShadowSlopeScaledDepthBias, mAlphaThreshold]` into the
  caster's constant block (`CBShadowCast`) at 0xb4b21a. It then picks the fragment at 0xb4b256:
  - **FShadowDepthBias** when the depth bias is > 0;
  - **FShadowBiasDisable** otherwise.
- So the bias is applied in the caster **shader**, on the R32F value. Our rasterizer's depth-bias floor
  (`B4S_FLOOR_BIAS`, vk_rasterizer.cpp) acts on the D32 depth.
- A bias of 0 turns the whole bias fragment off, slope term included.
- Values:
  - the constructor gives 0/0;
  - battle mode 1 (0x14f4b0) gives shadow group 1 depth 1.0, slope 2.0;
  - story-event key lights give 0.5/0.5 per cut (0x21001e);
  - stage data gives the rest.
- The receiver side adds `mShadowDistanceScaledDepthBias / depth range` (0xb50ca0, CB +0x158). Nothing there depends on
  the map size either.
- The package also has a `CBShadowCastOption.fShadowDepthBiasTextureScale`. Its writer was not found, so it is not known
  whether the engine already scales anything with the texture.

## 2. The glitch: candidates and what addresses each

| Candidate | Fits "fine at 2048, glitchy at 512/1024, also in reflections"? | Addressed by |
|---|---|---|
| **Acne from the unscaled caster bias** (lit surfaces shadow themselves; dark patches that move with the warp) | yes: 4x/2x worse relative to the texel; same map and receivers in the reflection; same cause as the 512 black ground | **(a)** where data sets a bias > 0 |
| Acne from the unscaled receiver bias (+0x158) | yes, same reasoning | nothing yet (section 5) |
| Edge crawl of the perspective (LiSPSM) map | partly: present at 2048 too, 4x larger at 512 | only a bigger map (Sedang 1024) or a wider kernel (section 5) |
| Blocky edges (stair-steps) | "pixelated", not "glitchy"; expected at 512 | a wider kernel or Comp PCF (section 5), or 1024 |
| Black ground of the story event | the extreme case of the first row | (a) |
| Wrong compare filter in our renderer | no: the receivers use no compare sampler (§1.2-1.3) | n/a |

Confidence: medium. The owner has not sent a screenshot or video, so acne and crawl cannot be told apart offline.

## 3. Fix (a): the bias layer on by default at 512² and 1024²

- **Change.**
  - `AppFiles.SHADOW_BIAS_DEFAULT = true`. Nothing else is needed: the layer, its env switch, the device line and the
    checker exist since 2026-12-09 (shadow-quality-2026-12-09.md §3, §6).
  - With shadows on and a map below 2048, `AppFiles.shadowLayer` now always adds the layer:
    - Otomatis on a 512 preset gets `patches-shadow512-bias.bin`;
    - Sedang gets `patches-shadow1024-bias.bin`.
  - Tinggi, 2048 presets and Bayangan Mati are unchanged.
- **Bytes.**
  - The 41-byte block at 0xb4b21a loads both biases as a pair and multiplies them by a read-only constant:
    - (4, 4, 0, 0) at 0x109702c for 512²;
    - (2, 2, 0, 0) at 0x1066130 for 1024² (both checked in the image).
  - The values stored in the objects stay as set, so nothing compounds.
- **Checks** (`python -I tools/app/check_shadow_layer.py F:/PS4/CUSA01159/uroot --boot <main>/build/out/boot-linked.bin
  --module F:/basara_work/wt-splitgauge/build/out-splitgauge/arm64/librecomp.so --layered <dir> --regen`, run 2026-12-11):
  - `AppFiles.shadowPatch` = `make_patches --shadow-layer` for 512/1024/2048 × bias off/on: 6 of 6 identical.
  - Overlaps with "Layar lebar" (13 writes, the split-screen gauge write included), cheats (8), HUD minimal (5) and the
    2K menu layer (1): none.
  - 174 layered files (every preset and Kustom file × Otomatis/512/1024/2048 × bias × Layar lebar, plus Bayangan Mati):
    size, setter and bias block as chosen in every final image.
  - `check_patches.py --module` (librecomp `16c8326d`): 174 of 174 OK. The constructor, the size setter and the
    ShadowCast setup are native wherever written, and no function goes to FEX.
  - `--regen`: every bundled preset file comes out of its command (byte for byte, or the same writes in another order
    for the three files with the in-place water swap, as before).
  - No bundled file changed. The layer is made by the app.
- **Risks (inferred).**
  - **Over-bias on slopes.** "both" also multiplies the slope term. If the caster shader takes the slope from depth
    derivatives, that term already grows with the texel, and sloped surfaces get up to 4x the bias they need at 512².
    This shows as shadows detached at contact points, or light leaking under arms and roofs.
    - "depth" (constant term only) would avoid it.
    - It has no module variant: 0xb4b0d0 would then run under FEX, once per caster pass, and needs a librecomp lift
      with the (k, 1) bytes.
  - **Point shadows.** Their own constructor keeps their maps at 512 on PS4 too, but they get the ×4 as well, which may
    give slight peter-panning on torch shadows.
  - **Only where the bias is > 0.** A shadow whose data leaves the bias at 0 keeps FShadowBiasDisable. If the A/B shows
    no change in battle, the battle's glitch is not the caster bias: see section 5.

## 4. Fix (b): the compare-sampler filter (runtime; libmain rebuild)

- **Before.** `sampler.cpp` gave every comparison sampler (`depth_compare_func != Never`) LINEAR min/mag, plus
  clamp-to-border with a white border. That is hardware 2x2 PCF. It did not check the device.
- **Now.**
  - LINEAR only if `IsFormatSupported(D16Unorm, D32Sfloat, D32SfloatS8Uint, SAMPLED_IMAGE_FILTER_LINEAR)`, else
    NEAREST. Before, the result was undefined there.
  - The Poco X6's **stock** Qualcomm driver advertises linear filtering on none of the three, nor on R32_SFLOAT
    (`docs/devices/poco-x6-vkjson.json`: optimal features 0x1e601 / 0x1c601, no 0x1000 bit). Turnip filters them
    (inferred from Mesa's format table; our Turnip dumps have no format list).
  - `B4S_SHADOW_PCF=0` (also `off`, `mati`) keeps the game's own filter.
- **Log** (game.log):
  - once, at the first comparison sampler: `Shadows: compare samplers LINEAR (PCF 2x2 in the sampler; …)`, or
    `… NEAREST: the driver has no linear filtering on …`, or `… keep the game's filter (B4S_SHADOW_PCF=0)`;
  - then `Shadows: first compare sampler (compare op …, guest filter …): …`.
  - **If Basara never makes one, neither line appears.** That is the expected result in battle (§1.2), and the phone
    run confirms the analysis.
- **Cost.** One cached check per process. Nothing per draw beyond what was there.
- **Checked.** NDK r28c clang++ `-fsyntax-only -Wall` with the build's flags: clean.
- **Not done: LINEAR on the point sampler of the receivers.** It would blend neighbouring depths before the shader's
  compare. Edges would move by up to half a texel, and blended depths at silhouettes would cast false shadow. That is
  not hardware PCF.
- **Why the "Comp" variants were not switched on either.** That needs one byte at 0xb48a3a. But the Comp variants
  sample the R32F colour map with a compare sampler:
  - shadPS4 treats such a read as a depth texture (`is_depth`, `PromoteFormatToDepth`);
  - `TextureCache::ResolveDepthOverlap` then recreates the image as D32 for the receivers;
  - it recreates it as R32F again for the casters, every frame.

  That is a copy and a recreate per map per frame, untested. It would also give the constructor a fourth variant that
  the module lacks.

## 5. Other options, not done

| Option | What | Cost | Risk |
|---|---|---|---|
| Sedang (1024²) by default on stronger phones | half the texel, so half the crawl and blockiness; bias ×2 with (a) | +1.5-2 ms GPU (inferred, shadow-quality-2026-12-09.md §5) | a preset decision (owner) |
| PCF 4x4 (`mPCFType` 2) | constructor imm at 0xb488c1 (1 → 2): 16 taps instead of 9, a wider and softer edge | ~7 more point fetches per receiver pixel (~0.3-0.6 ms at 540p, inferred) | the 4x4 permutations may be missing from the package for some receivers; the constructor has no module variant with this byte (runs under FEX, rarely called) |
| Comp PCF variants (`+0xb2` = 1) | hardware bilinear PCF per tap: smooth edges | ~0 GPU | the image recreate in §4 |
| Receiver bias (+0x158) × 2048/size | 0xb50ca0 `vdivss` result scaled | 0 | a per-frame function without a module variant (FEX); its unit is unknown |
| Texel snapping | — | — | not applicable to the perspective map |

## 6. Phone A/B (owner; Poco X6, Adreno 710)

**The bias A/B needs no new build.** `B4S_SHADOW_BIAS` exists in env.txt since 1.1.1-dev6, so the installed APK runs
both arms. Use Seimbang (512² by default), 30 fps cap, apps closed. Each bench run saves `prep.png` (the battle
preparation screen: a fixed camera, ground and grass shadows, the best same-scene shot) and `battle.png` in
`build/phone-logs/<label>/`.

```sh
SERIAL=<serial> COOL=40 bash tools/phone/battle_bench.sh sm-512-game  60 B4S_PRESET=seimbang B4S_SHADOW_SIZE=512  B4S_SHADOW_BIAS=off
SERIAL=<serial> COOL=40 bash tools/phone/battle_bench.sh sm-512-fix   60 B4S_PRESET=seimbang B4S_SHADOW_SIZE=512  B4S_SHADOW_BIAS=on
SERIAL=<serial> COOL=40 bash tools/phone/battle_bench.sh sm-1024-game 60 B4S_PRESET=seimbang B4S_SHADOW_SIZE=1024 B4S_SHADOW_BIAS=off
SERIAL=<serial> COOL=40 bash tools/phone/battle_bench.sh sm-1024-fix  60 B4S_PRESET=seimbang B4S_SHADOW_SIZE=1024 B4S_SHADOW_BIAS=on
SERIAL=<serial> COOL=40 bash tools/phone/battle_bench.sh sm-2048      60 B4S_PRESET=seimbang B4S_SHADOW_SIZE=2048
# motion (crawl / flicker do not show in a still): KEEP=1 on the two 512 arms, then while moving the camera
F:/android-sdk/platform-tools/adb.exe -s <serial> shell screenrecord --time-limit 10 /sdcard/B4S/sm-512-<arm>.mp4
```

**With the rebuilt libmain** (sampler change), once:

```sh
SERIAL=<serial> COOL=40 bash tools/phone/battle_bench.sh sm-pcf-on  60 B4S_PRESET=seimbang
SERIAL=<serial> COOL=40 bash tools/phone/battle_bench.sh sm-pcf-off 60 B4S_PRESET=seimbang B4S_SHADOW_PCF=0
```

**What to read:**

- **game.log device line.** `shadow maps 512x512 (Kualitas bayangan 512 from env.txt B4S_SHADOW_SIZE, + patches-shadow512-bias.bin; caster bias x4 from env.txt B4S_SHADOW_BIAS)`.
  - The off arm says "the preset's own; caster bias as the game's".
  - With the new APK and no env line, Otomatis on Seimbang must show the `-bias` layer.
- **`Patches:` line:** `…+shadow512-bias+…` in the fix arms.
- **`recomp:` line:** no more "match none (FEX)" than in the game arm.
- **Pictures.** Compare `prep.png` and `battle.png` across 512-game / 512-fix / 2048:
  - Expected: the ground and the walls under the sun clean in the fix arm, like 2048, instead of dark or speckled patches.
  - **Look at the characters' feet:** a gap between the feet and their shadow means too much bias.
  - Do the same for the 1024 pair.
- **Videos.** Does the ground pattern still crawl in the fix arm? If only the edges crawl, that is the perspective map
  (section 2, row 3).
- **By hand:**
  - a stage with water (Seimbang keeps the reflection at a quarter size): the reflected shadows in the game arm and
    the fix arm;
  - the flooded story stage with Hanbei's dialogue (残り水位わずか), the 512 black ground: during and after the
    dialogue.
- **PCF lines.** Look for `Shadows: compare samplers …` and `Shadows: first compare sampler …`. Expected: absent in the
  whole session, and pcf-on equal to pcf-off.

**Decision rule.**

- Fix arm clean with no visible gap at the feet: keep the default.
- Gap at the feet: set `SHADOW_BIAS_DEFAULT = false` again, or lift a "depth"-only variant of 0xb4b0d0 into the module.
- No visible difference between the arms: the battle's glitch is not the caster bias. Send a 10 s video; the next
  steps are section 5 (receiver bias, PCF 4x4, Sedang).

## 7. Files

- `app/src/main/java/io/github/dezer04/b4s/AppFiles.java`: `SHADOW_BIAS_DEFAULT = true` and its comment. Java only; both
  editions compile (Gradle 9.1, `:app:compileNormalReleaseJavaWithJavac :app:compileLiteReleaseJavaWithJavac`), and
  `check_strings.py --aapt2 none` gives OK (no string changed).
- `runtime/gpu/shadps4/video_core/texture_cache/sampler.cpp`: `CompareSamplerFilter`, the filter choice, two log lines.
  **Needs a libmain rebuild.**
- `app/src/main/assets/teks/yang-baru.txt`, `teks-en/yang-baru.txt`, `CHANGELOG.md`: 1.1.1 › Diperbaiki / Fixed.
- No librecomp, bundled patch file or make_patches.py change.

## Not verified

- That the glitch is acne: no screenshot or video from the owner.
- The receivers' GCN code (tap weights, the slope term of the caster bias): not found in the package or the eboot.
- Which bias values stage data gives shadow group 0 in battle. If 0, (a) does not touch it.
- How (a) looks: detached shadows, light leaks.
- Linear-filter support on the testers' other drivers (Mali stock, PanVK, Adreno 8xx stock); only the X6 stock dump has
  format features.
