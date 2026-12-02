# Mobile preset: game-side switches for battle (2026-12-01 night, offline)

**Goal:** cut battle cost from the game's side. The benchmark has ~1,600 draws per frame and about
28–30 ms of GPU per frame at 540p. Nothing here has run on the phone.

**Sources:**
- the v1.02 eboot (`F:\PS4\CUSA01159\uroot\eboot.bin`): MT Framework property lists, vtables taken from
  boot.bin's relocations, and capstone disassembly;
- the 2026-11-25 battle GPU profile `build/bench-views.out` (Free Battle Osaka, 540p).

**Patch flags:** the opt-in flags are in `tools/bbprobe/make_patches.py`, default off. Each site is found by a
unique byte pattern, and the patched bytes were checked with capstone. Default output is byte-identical to
`build/out/patches-540p-shadow512.bin`.

## Ranked candidates

| # | Switch (make_patches) | What it removes | Est. saving at 540p | Visual change | Risk |
|---|---|---|---|---|---|
| 1 | `--no-water-reflection` | uWater/uBasaraWater dynamic reflection: the scene drawn again into a half/quarter-screen target, plus its depth, water-depth and blur targets | GPU ~3.5–4 ms (the 480x270 pass with the main VS `1249a401` is 3.16 ms; 480x270 depth `2ed6c486` 2×0.24; 480x270 blur `f842a908` 2×0.24); CPU: all reflection draws | Water shows its static environment map instead of a live reflection | Low |
| 2 | `--motion-blur simple` | uMotionBlurFilter reconstruction: tile max / neighbour max at 20 px tiles and the gather | GPU ~1.3–2 ms (the 48x27 A2B10G10R10 pass is 1.31 ms) | Simpler motion blur | Low |
| 3 | `--motion-blur off` | The whole motion blur filter | #2 plus its full-screen pass (~0.5–1 ms) | No motion blur | Low–medium |
| 4 | `--skip-filters dof,bokeh,bloom,godrays` | Those post filters' draws | Probably 1–4 ms (see "Not identified") | No depth-of-field, glow or light shafts | Low |
| 5 | `--skip-filters ssao` | uAmbientOcclusionFilter (local + global SSAO) | ≥0.54 ms (two 960x540 R32F linear-depth passes `d5df186b/9d863704`) plus the AO passes | Flatter shading | Medium |
| 6 | `--skip-filters outline` / `blur` | uOutlineFilter (screen-space edges) / uBlurFilter | Unknown | Outline changes the art style | Low (technical) |

**Files ready for A/B:**
- `build/out/patches-540p-shadow512-mobile.bin`: 512² shadows, no water reflection, motion blur without
  reconstruction.
- `build/out/patches-540p-shadow512-mobile-max.bin`: also motion blur off and dof, bokeh, bloom and god rays
  skipped.

Both are 540p with 512² shadows and no scene views. Neither is in the launcher yet. For a test,
`app_test.sh start <file>` copies the file over the `patches-540p-views.bin` slot, so pick the launcher's
"540p + scene views (experiment)" entry.

## Evidence

**1. Water reflection.** Class uWater (`">uWater`, property list `0xb73140`) and uBasaraWater (`0x1f3a90`).
- `mDynamicReflection` is an accessor property: getter `0xb78930` (`mov al,[rdi+0x2b5]`), setter `0xb78940`.
  The other field is `mResolution`, at +0x2c4.
- When the setter turns reflection on, it creates `mpReflectionMap` at the screen size from
  `[sRender+0xb8] >> 1` (mode 1) or `>> 2` (mode 0), then `mpDepthStencil`, `mpWaterDepth` and
  `FilterTempMap`. When it turns reflection off, it releases them.
- Default values:
  - the uWater constructor (`0xb7259c`) writes 0 to +0x2b5 and mode 1;
  - uBasaraWater sets mode 0 (`0x1feed7`).
- The draws check +0x2b5 at `0xb7aef7`, `0xb7bfca`, `0xb7d40b`, `0xb7e370`, `0x1f91c9`, `0x1f92aa`, `0x1fa5a3`,
  `0x1fbacd` and `0x1fcd18`.
- The patch makes the setter take false: `movzx eax,sil` becomes `xor esi,esi; xor eax,eax`.
- Not proven to be the 480x270 pass. uMirror (`0xb0b590`, `mRectSize`/`mDrawDist`, its own target) is the
  other planar-reflection class. The A/B shows which: the pass disappears from `BB_GPU_PROFILE` with the
  patch, or it doesn't. If it doesn't, uMirror is next. Its draw is slot 12 at `0xb0ce70`, but skipping it
  would leave its texture stale, so it needs another approach.
- `mDynamicRefraction` was left alone (likely a screen copy, not a second scene draw).

**2–3. Motion blur.** Class uMotionBlurFilter: property list `0xab06c0`, vtable `0x13d2800`.
- Fields: `mStretchBlur` +0x90 (default 1), `mCameraBlur` +0x91, `mMedianBlur` +0x92, `mReconstructBlur` +0x93
  (default 1, constructor `0xaa9cf0`).
- The setter `0xab0690` stores the value and marks the targets for re-creation (+0xa8 = -1).
- Target setup (`0xaa9e90` path): with reconstruction it allocates the tile targets at `(W+19)/20 x (H+19)/20`,
  which is 48x27 at 960x540.
- The draw (`0xaaa3f0`) picks `0xaaa410` (reconstruction) or `0xaad020` (simple). Both return early at the
  same kind of missing-input check.

**4–6. Post filters.** The draw is vtable slot 12, `(this, cDraw*) -> void`.

| Filter | Vtable | Draw |
|---|---|---|
| uDOFFilter | `0x13d2330` | `0xa99ec0` |
| uBokehFilter | `0x13d3010` | `0xad11f0` |
| uBlurFilter | `0x13d2ac0` | `0xab5430` |
| uBloomFilter | `0x13d2d10` | `0xabcc00` |
| uGodRaysFilter | `0x13d3170` | `0xad75c0` |
| uOutlineFilter | `0x13d2f60` | `0xacd2b0` |
| uAmbientOcclusionFilter | `0x13d2e70` | `0xac4d70` |

- Each returns early when the scene inputs (`[cDraw+0x310]`, ...) are missing.
- **The engine already has a switch for this.** DOF, bokeh, blur, bloom, god rays and outline all skip
  themselves when the render singleton's byte at +0x1067979 is set (`cmp byte [x+0x1067979],0; jne skip` at
  `0xa99f12`, `0xa9b162`, `0xab5472`, `0xabcc7c`, `0xacd2f0`, `0xad122f`, `0xad7647`).
  - The flag is cleared in the constructor (`0xdbd336`, `c6 83 79 79 06 01 00`).
  - Its setter `0xdc30b0` is never called.
  - So returning at those draws' entries is a state the engine supports. A single alternative is to write 01
    in that constructor: all six at once, including outline.
- SSAO and motion blur don't check the flag. SSAO's targets are "SSAO Local/Global" `LinearDepthMap`,
  `NormalMap` and `TempMap` (`0xac3290`). Whether anything reads its result outside its own draw is
  unverified, so skipping it may leave a stale AO input. Watch for dark or black shading.
- uRadialBlurFilter (`0xaa5f00`, special attacks) has the same thunk as bloom and is not patched.

## Not identified / left for later

**Which full-screen passes belong to which filter.** The 960x540 post passes in the profile:

| VS / PS | Per frame | Time |
|---|---|---|
| `f842a908/c13b95af` | 3× | 1.98 ms |
| `d5df186b/e9fa0a39` | 4× | 1.50 ms (one is the final sRGB) |
| `d5df186b/3a063f9c` | 2× | 0.75 ms |
| `76ed568c/9f82a88d` | — | 0.51 ms |

The profile has shader hashes only, so the A/B with `BB_GPU_PROFILE=1` (default vs each switch) is how to
assign them.

**Other candidates:**
- **Draws for depth/normal:** `2ed6c486` (the shadow VS) also draws 960x540 depth passes, 4×0.89 + 2×0.93 ms.
  These may be SSAO's normal/depth prepasses (re-drawn geometry), or a Z prepass (`uModel mZPrepassDist`). If
  `--skip-filters ssao` removes them, it also saves CPU draws.
- **Shadow distance:** shadow class `mShadowViewDistance` (+0x70 f32, plain field; property list `0xb48ee0`;
  read at `0xb413ad`, `0xb415df`, `0xb4161e`, `0xb424d3`, `0xb489a8`). A shorter distance means fewer casters
  per cascade (CPU draws and GPU). It needs a scale at the reads (code cave), so it was not done.
- **Model LOD:** uModel `mVFCullLevel`, `mLODType`, `mLODLowDist`, `mLODMidDist`, `mZPrepassDist`,
  `mShaderQuality` (property list `0xa77f60`) are per-model data. A global LOD-distance scale needs the LOD
  selection code and a cave. Not done.
- **Global mip LOD bias:** sRender `mMipLODBias` (+0x10c, constructor 0.0 at `0xdbd355`) is overwritten per
  scene (`0xd94b63` from a config, `0xd960fe`..`0xd961a6` from a quality table). A bias is simpler to apply in
  our renderer's sampler code than in the eboot.
- **Small-light culling:** sRender `mDeferredLightingLodThreshold` (+0x130, default ~0.057 at `0xdbd3b0`) culls
  small lights; raising it is an option. Scene data may override it.
- **Soldier counts:** grunts draw through `uPerformMdlInstancing` (instanced), so their number moves draw counts
  little. Formation limits (`rEm017FormationData` `mEmNumMax`/`mEmNumMin`) and stage placement
  (`sStageCtrl` `mHaitiMaxNum`, `mDispRange`, `mTerritoryDispNum`) are data in arc files, not code constants. No
  patch.

## Phone A/B

Same battle route, cool start, with `BB_GPU_PROFILE=1 B4S_GPU_STATS=1`:
1. Default (`patches-540p-shadow512.bin`) vs `-mobile.bin`.
   - The 480x270 `1249a401` and 48x27 passes should disappear.
   - Compare fps and draws per frame (GPU stats).
   - Look at water near the camera.
2. `-mobile-max.bin`: which 960x540 post passes disappear (this assigns the filter rows above), and fps.
3. `--skip-filters ssao` alone, from a custom build. Check the shading isn't black and whether the `2ed6c486`
   960x540 depth passes go away.
4. If the 480x270 pass stays with `--no-water-reflection`, the next target is uMirror.
