# What a Ringan / Super Ringan battle still draws, and what each part costs (2026-12-07, agent MAPFX, offline)

**Goal:** the owner wants fewer map/stage effects in Ringan and Super Ringan. This file lists every pass that
still runs in their battle, from the GPU profiles we already have, with its GPU time, draws, target and
shaders, and attributes each to an effect as far as the evidence goes. No code changed, no phone used.

"Measured" = phone logs (`build/phone-logs/<run>/game.log`, not in git). "Verified" = read in the v1.02 image
(`build/out/boot-linked.bin`, capstone) or in our code. "Inferred" = not proven.

## Short answer

- **Ringan's battle costs 21.5 ms of GPU a frame, Super Ringan's 18.1 ms** (Kualitas 36.0 ms; 60 fps-limit
  runs, Osaka start gate, player standing). About **9.3 ms of it is scene geometry that does not shrink with the
  resolution**: the main geometry segment takes 5.17 / 5.29 / 4.96 ms at 540p / 480p / 360p with the same 535
  draws. It is paid per draw or per vertex, not per pixel. It is the largest "map" cost left, and only fewer
  draws (draw distance, LOD, fewer objects) can cut it.
- **Shadows** are the largest switchable item left: shadow maps plus a second, "deferred shadow" draw of the
  receivers (PS `76cd6a86`, 88 draws), together **2.6 ms and 206 draws** in Ringan. Bayangan Mati removes them;
  measured at 360p: −2.38 ms of GPU, −221 draws, 38.7 → 43.7 fps with the 60 fps limit. On the **preparation
  screen** they are about 20 ms and ~1,010 draws: 15.7 → 30 fps (§5).
- The **post chain** left in Ringan is ~5.9 ms (~3.4 ms in Super Ringan): ~15 full-screen draws at ~0.4 ms
  each at 480p (~0.25 ms at 360p). It most likely contains SSAO (two R32F linear-depth draws, 0.65 ms, plus
  probably 1-2 more full-screen pairs). `--skip-filters ssao,outline,blur` exist, but which rows they remove is
  not measured (§6, run 5).
- Classic map effects are small at the start gate: probable sky/background segments ~1.0 ms (37 draws), a
  screen-filling quad with depth (fog/haze candidate) 0.53 ms (1 draw), dynamic effect segments
  (particles, torches) ~0.3-0.4 ms (~50 draws). Fights are not profiled yet (§6, run 4).
- **The 480x270 pass with depth (4.6 ms, 355 draws) is the water reflection** (the scene drawn a second time
  with its own vertex shaders). It does not run in Ringan or Super Ringan (§3).

## 1. Sources

| Alias | Run | Preset, render size | Cap, profile | Battle blocks, frames | GPU busy ms/frame | Draws (profile) | fps (bench) |
|---|---|---|---|---|---|---|---|
| K60/1 | `20261207-v1-kq60-base` | Kualitas 960x540 | 60, `=1` | 27, 3,592 | 36.00 | 1,572 | 26.5 |
| K60/2 | `20261207-v2-kq60-gp2` | Kualitas | 60, `=2` | 27, 3,605 | 35.94 | 1,573 | 26.5 |
| K30/2 | `20261206-t23-kq-gp`, `20261207-mr-b-route` | Kualitas | 30, `=2` | 20 + 16 | 35.80, 35.94 | 1,577, 1,583 | - |
| R60 | `20261207-sr60-ringan`, `-sr60-ringan2` | Ringan 860x480 | 60, `=1` | 28 + 28, 9,713 | 21.57, 21.33 | 1,210 | 33.5, 34.8 |
| S60 | `20261207-sr60-super` | Super Ringan 640x360 | 60, `=1` | 27, 5,266 | 18.06 | 1,209 | 38.7 |
| N60 | `20261207-sr60-super-ns` | Super Ringan, Bayangan Mati | 60, `=1` | 28, 6,152 | 15.68 | 988 | 43.7 |
| R30, S30, N30 | `20261207-sr-ringan-gp`, `-gp2`, `-d24-ringan`; `-sr-super-gp`, `-gp2`; `-sr-super-ns-gp` | as above | 30, `=1` | 28 each | 22.8-24.2; 19.4-19.5; 21.4 | 1,209-1,210; 988 | 29.9-30.0 |

**Method** (script in the session scratchpad, not in the repo):

- A **battle block** is one 5 s `GPU profile:` block. The battle blocks are the last consecutive blocks
  whose draws are within 3 % of the last block's. Blocks with an overflowed idle row were skipped.
- Every number is the mean over those blocks, in ms per frame.
- A **label** is a pass segment named by its first draw's `vs`/`ps` (vk_rasterizer.cpp `MarkPass`). Its time
  and draws include every draw until the next segment. With `=1` the per-label list shows only the top 30 of
  ~63 labels (vk_gpu_profiler.cpp). The rest are the **tail** (Ringan scene pass: 0.51 ms, 60 draws). The
  **target-set rows are complete** in Ringan and Super Ringan: every set is listed, down to 0.002 ms.
- **All tables use the 60 fps-limit runs.** In the 30-limit runs the GPU idles more, and the clock is lower and
  varies (not logged). Example: the Super Ringan no-shadow scene pass took 15.3 ms in N30 against 10.25 ms in
  N60. Labels that do not depend on the preset agree across K60, R60 and S60 (main geometry 5.17 / 5.29 /
  4.96 ms), so those three are comparable.
- GPU command thread (`Frame stats`, last 20 battle lines): K60 16.7-17.1 µs/draw, R60 15.9-16.3, S60 15.1, N60 15.9.
  CPU columns below use 15 µs/draw (Poco X6) and 33-50 µs/draw (Helio G99, the brief's figure).

## 2. Every pass left in a Ringan / Super Ringan battle

Target "F" = the render size (860x480 Ringan, 640x360 Super Ringan, 960x540 Kualitas), "H" = half of it, "Q" =
a quarter of it. ms = GPU ms per frame; d = draws per frame; b = pass begins per frame. Kind: **Map** = environment,
**Char** = characters, **GUI**, **Post** = whole-image filter.

### 2.1 Scene pass (F, RGBA8 + D32S8)

Totals: R60 12.10 ms, 966 d, 45 b; S60 11.29 ms, 965 d; N60 10.25 ms, 862 d; K60/1 12.62 ms, 975 d.

| # | Label (vs / ps) | R60 ms, d (b) | S60 ms | N60 ms | K60/1 ms | What (confidence) | Kind |
|---|---|---|---|---|---|---|---|
| S1 | `1249a401` / `9e305135` | 5.29, 536 (1) | 4.96 | 5.04 | 5.17 | Main opaque geometry, one unbroken segment. The same VS drew 346 draws into the water reflection (§3), so this is static scenery, possibly with characters (inferred). Same time at every resolution, so it is not pixel-bound (measured). | Map (+Char) |
| S2 | `be509c74` / `e155d349` | 2.15, 185 (1) | 2.33 | VS `6634d438`: 2.30, 185 | 2.30 | Second geometry segment. Its VS changes when shadows are off (N60), so it is the shadow-receiving variant (measured). Map or characters: unknown. Not pixel-bound. | Map / Char |
| S3 | `50853250` / `76cd6a86` + `18311bdd` / `76cd6a86` | 1.11 + 0.19 = 1.30, 88 (2) | 0.86 + 0.21 = 1.07 | gone | 1.33 + tail | **Deferred shadow:** the receivers drawn again to apply the shadow map. Gone with the no-shadow patch, which removes the shadow units' draw ("casters, cache copies and the deferred shadow", make_patches.py) (measured, the name inferred). | Map + Char |
| S4 | `2ed6c486` / `093b44cd` | 0.91, 2 (2) | 0.60 | 0.69 | 1.14 | Two full-screen draws with depth. They scale with the pixels. The pair is generic: a position-only VS (also the shadow casters' VS) and a texture copy PS. Also on the title screen. Probably a copy or resolve (inferred). | - |
| S5 | `83b62ec4` / `9e305135` + `83b62ec4` / `ce0a7228` | 0.70 + 0.25 = 0.95, 37 (4) | 1.02 | 0.98 | 0.71 + ~0.25 | Scenery that the water reflection also drew (`83b62ec4` / `d06627d3` in its pass: gpuprof, m-all). Candidate: sky and background models, which carry `mEnableReflection` in stage data (gpu-thread-cost.md §5) (inferred). | Map |
| S6 | `47232636` / `093b44cd` | 0.53, 1 (1) | 0.29 | 0.29 | 0.51 | One screen-filling quad with depth, through the VS that also draws effect sprites (`d281c2ff`). Candidate: a fog, haze or light card (inferred). | Map (?) |
| S7 | `68ad198d` / `848d9306`; `809bf644` / `72e4d658`; `47232636` / `d281c2ff`; `402bedd2` / `3b71e52f` | 0.19 + 0.08 + 0.01 ≈ 0.3, ~42 (≈12 b) | ~0.3 | 0.22 + 0.12 + 0.12 + 0.06 = 0.52, 66 | in tail | Segments with nearly one pass begin per draw. Their vertices are uploaded each frame, so these are dynamic geometry: particles, sprites, trails. Torches burn at the gate in battle.png (inferred). The R60 and S60 values are low: these labels drop in and out of the top 30. | Map (torches) / Char (in fights) |
| S8 | `f824d0d0` / `3b53eb9b` | 0.14, 13.5 (1) | 0.16 | 0.16 | tail | Unknown. | ? |
| - | tail (~33 labels) | 0.51, 60 | 0.54, 58 | 0.23, 19 | 1.45, 157 | Small segments, unattributed. | mixed |
| - | Z prepass (`[-] depth D32S8`) | 0.08, 7 (6) | 0.08 | 0.08 | - | The depth-only prepass (menu-resolution.md §1). | Map |

### 2.2 Shadow maps (512x512 R32F + D32S8; Bayangan Mati removes them)

| Label | R60 ms, d | S60 ms | K60/1 ms | K60/2, K30/2 group ms |
|---|---|---|---|---|
| `75942d31` / `a9fa2301` (casters) | 0.42, 72 | 0.46, 74 | 1.57, 74 | - |
| `70c2e0bf` / `a9fa2301` (casters) | 0.25, 44 | 0.30, 42 | 0.30, 41 | - |
| `2ed6c486` / `879a7495` (clear/copy) | 0.62, 2 | 0.71, 2 | 0.74, 2 | - |
| **Group** | **1.30, 118 d, 6 b** | **1.48** | **2.62** | 2.64 (K60/2), 1.76-1.82 (K30/2) |

The Kualitas group varies from 1.8 to 2.6 ms with the same 118 draws: in K60/1 the `75942d31` segment takes
1.57 ms for 74 draws. Use 1.3-1.5 ms as its cost (measured).

### 2.3 Post chain and GUI (F, RGBA8, no depth, unless noted)

Totals: R60 5.80 ms, 114 d, 78 b; S60 3.92 ms; N60 4.03 ms; K60/1 10.28 ms, 112 d.

| # | Label | R60 ms, d (b) | S60 ms | K60/1 ms | What (confidence) | Kind |
|---|---|---|---|---|---|---|
| P1 | `3cd93830` / `9686d143` + `528e73bf` | 0.96, 66 (47) | 0.99 | 0.54+ | Sprites. The VS has 3 attributes, the PSs sample one texture (SPIR-V, adreno-tbr-audit.md). HUD: portraits, bars, minimap, names (inferred). | GUI |
| P2 | `d754985c` / `9fe94f2d` (+ `510455fc`) | 0.20, 12.6 (12) | 0.21 | 0.16 (K60/2) | One draw per begin, like P1 (inferred: GUI or 2D effects). | GUI |
| P3 | tail | 0.13, 23 | 0.14, 23 | 0.64, 52 | Includes `47232636` / `d281c2ff` effect sprites (17.7 d visible in N60). | GUI / effects |
| P4 | `2ed6c486` / `093b44cd` ×4 | 1.08, 4 | 0.65 | 1.01 | Copies (generic pair, as S4). | Post |
| P5 | `d5df186b` / `e9fa0a39` ×2 | 0.87, 2 | 0.49 | 1.93 (×4) | Copies; the same pair writes the final sRGB image. | Post |
| P6 | `d5df186b` / `3a063f9c` ×2 | 0.86, 2 | 0.48 | 0.95 | A filter. It comes in a pair like the linear depth: SSAO candidate (inferred). | Post |
| P7 | `19c9b9b5` / `eef1fbf5` | 0.52, 1 | 0.28 | 0.08 (in tail) | A filter, also in the menus' 1080p chain (menu-resolution.md). Outline candidate (inferred, weak). | Post |
| P8 | `f842a908` / `b97856c4` | 0.43, 1 | 0.25 | 0.47 | A filter. | Post |
| P9 | `d5df186b` / `49b5e3db` | 0.43, 1 | 0.24 | 0.48 | A filter. | Post |
| P10 | `2ed6c486` / `57563c44` | 0.33, 1 | 0.19 | 0.36 | A filter. | Post |
| P11 | `d5df186b` / `9d863704` → **R32F** ×2 | 0.65, 2 | 0.40 | 0.69 | Linear depth. SSAO creates "LinearDepthMap" targets (mobile-preset.md); the menus run it too (verified names, inferred link). | Post (SSAO) |
| P12 | `d5df186b` / `e9fa0a39` → **sRGB** | 0.42, 1 | 0.23 | 0.40 | The final image. | Post |
| P13 | `9458a404` / `53bd1f5b` (H) + `5c913a50` (Q) | 0.24 + 0.07, 2 | 0.14 + 0.04 | 0.27 (K60/2) + 0.24-0.29 for 5 Q draws (K30/2) | Downsample chain. It runs on every screen, the title included (t23-kq-gp L417): luminance or exposure (inferred). | Post |
| - | presenter: post process | 0.62 | 0.33 | 0.57 | Ours (vk_presenter), not the game's. | - |
| - | image upload R32G32B32A32Sfloat 768x64 | 0.16 | 0.16 | 0.42 | Data texture the game writes each frame (game.log's image write sites). Not an effect. | - |

**Check:** R60's rows add up to 12.10 + 1.30 + 5.80 + 0.65 + 0.42 + 0.31 + 0.62 + 0.16 + 0.08 = 21.44 ms, against
21.45 ms measured.

**Full-screen cost:** one plain full-screen draw costs ~0.43 ms at 480p, ~0.25 ms at 360p and ~0.48 ms at 540p
(P5, P8, P9 in R60, S60, K60/1). A filter removed saves that per draw it owns.

## 3. The 480x270 pass with depth = the water reflection (task 2)

**What it is** (measured):

| | Value | Source |
|---|---|---|
| The group `pass 480x270 [R8G8B8A8Unorm] depth D32SfloatS8Uint` | 4.56-4.64 ms, 4.0 b, 355 d | K60/1, K60/2, K30/2 |
| Inside it (`=1`) | `1249a401` / `8bfb27d7`: 346 d, 4.08 ms; `2ed6c486` / `093b44cd`: 2 d, 0.37 ms; tail 7 d | K60/1 |
| Older runs, the same pass | also `83b62ec4` / `d06627d3` | `20261202-gpuprof`, `20261203-m-all` |
| Colour children at 480x270 | 6 d, 1.07 ms: `f842a908` / `7e500432` ×2, `7cf603f3` ×2, `9458a404` / `53bd1f5b`, `76ed568c` / `65f685e8` | K60/1, K60/2 |
| Colour children at 240x135 | 5 d, 0.24-0.29 ms: `7e5cdabf` / `0ccb7076` ×3, `9458a404` / `5c913a50` | K30/2 |
| Any 120x67 pass | none in any battle profile | - |

**Identification:**

- It is not a particle or effects pass. These are the **scene's own vertex shaders** (`1249a401`, `83b62ec4`, the
  first draws of the main pass) with other pixel shaders, 346 draws: **the scene drawn a second time**.
- **It does not run in Ringan or Super Ringan.** None of the ten Ringan and Super Ringan battle profiles (R60 ×2,
  R30 ×3, S60, S30 ×2, N60, N30) has a pass with depth smaller than the render size, and their target-set lists
  are complete.
  - The draws fall from 1,572 to 1,210 (−362 = 355 + the colour children).
  - No 430x240 or 320x180 pass with depth appears either, so the pass was cut, not resized.
- **Which switch cut it:** of Ringan's switches, only the water reflection draws the scene again. Seimbang has
  only the water reflection and simple motion blur. The first battle seconds of the dev21 Seimbang run, at the
  start, show 1,180-1,280 draws a frame (GPU stats, `20261206-pr-seimbang`), against 1,564-1,580 in
  `20261206-pr-kualitas` and 1,208-1,224 in Ringan. So the 355 draws go with Seimbang's switches. Simple
  motion blur only removes the 2 tile draws. **Conclusion:** the water reflection (inferred, strong).
  - Caveat: in pr-seimbang, input reached the game later in the run. These first ~20 s look like the
    start, but are not proven to be.
- **Size:**
  - The setter `0xb78940` makes the reflection map `[sRender+0xb8] >> 1` in mode 1 and `>> 2` in mode 0
    (verified, disassembly).
  - The 540p patch writes 960x540 there (`0xdbc322`, `0xdbc362`, `0xdbd28a`, verified).
  - uBasaraWater's constructor sets mode 0 (`0x1feed7`), which gives 240x135. uWater's sets mode 1 (`0xb725ad`),
    which gives 480x270.
  - The pass is 480x270, so either uWater, or an `mResolution` set from data, is in play.
  - gpu-thread-cost.md §5's "probably not the water reflection" rested on this size alone. The draw evidence
    above outweighs it, but the mode question stays open. Run 1 of §7 settles both.
- **Cost:** 4.6 ms of GPU (12.8 % of Kualitas) + 355 draws (~5.9 ms of the GPU command thread at 16.7 µs). It is
  the largest single item that Seimbang and both lighter presets remove.

## 4. Ranking of what is left

### 4.1 By GPU time

R60 = Ringan, S60 = Super Ringan. CPU = the GPU command thread's cost of the draws.

| Rank | Item | R60 GPU ms | S60 GPU ms | Draws | CPU Poco (15 µs) | CPU G99 (33-50 µs) | Kind | Switch today |
|---|---|---|---|---|---|---|---|---|
| 1 | Main geometry S1 | 5.29 | 4.96 | 536 | 8.0 ms | 17.7-26.8 ms | Map (+Char) | none |
| 2 | Post filters P4-P13 (SSAO likely; copies; final; downsample) | 5.90 | 3.39 | ~25 | 0.4 | 0.8-1.3 | Post (lights the whole map) | `--skip-filters ssao,outline,blur` (§6) |
| 3 | Shadows: maps + deferred shadow (S3) | 2.60 | 2.55 (measured −2.38) | 206 (−221 measured) | 3.1 | 6.8-11 | Map + Char | **Bayangan Mati** |
| 4 | Second geometry S2 | 2.15 | 2.33 | 185 | 2.8 | 6.1-9.3 | Map / Char | none |
| 5 | Full-screen draws with depth S4 + S6 | 1.44 | 0.89 | 3 | - | - | S6 Map (?) | none |
| 6 | GUI / HUD P1-P3 | ~1.3 | ~1.3 | ~100 | 1.5 | 3.3-5 | GUI | - |
| 7 | Sky / background candidates S5 | 0.95 | 1.02 | 37 | 0.6 | 1.2-1.9 | Map | none |
| 8 | Presenter post process | 0.62 | 0.33 | 0 | - | - | ours | (vk_presenter) |
| 9 | Scene tail | 0.51 | 0.54 | ~60 | 0.9 | 2-3 | mixed | - |
| 10 | Dynamic effects S7 (start gate) | ~0.3-0.5 | ~0.3-0.5 | ~45-65 | ~0.8 | 1.5-3 | Map at the gate, Char in fights | none |
| 11 | S8, image upload, Z prepass | 0.14 + 0.16 + 0.08 | 0.16 + 0.16 + 0.08 | 21 | 0.3 | 0.7-1 | - | - |

### 4.2 By draws (the CPU's cost)

| Item | Draws |
|---|---|
| S1 | 536 |
| Shadows | 206-221 |
| S2 | 185 |
| GUI | ~100 |
| Scene tail | 60 |
| Effects | ~50 |
| S5 | 37 |
| Post | ~25 |
| S8 | 14 |
| Z prepass | 7 |

On a Helio G99, Ringan's 1,210 draws are 40-60 ms of command-thread time alone. There only draw cuts help:
shadows (−221) are the one ready switch.

**Map vs the rest** (Ringan, GPU):

- Environment (S1 at this view, the S3 receivers, S5, S6, Z prepass): ~8.2 ms. S1 may hold characters too.
- Mixed or unknown (S2, S4, S7, S8, tail, shadow casters): ~5.3 ms.
- Whole-image post: ~5.9 ms.
- GUI: ~1.3 ms.
- Ours: 0.8 ms.

## 5. The preparation screen: the heaviest map view (measured)

Not the battle, but the scene where map effects cost the most. The same `prep` blocks are in every bench run.
Draws were 1,550-1,800, before the 出陣 screen; with shadows off, 600-720.

| Preparation screen | K60/1 (L2878-4758) | R60 `sr60-ringan` (L2990-5551) | S60 (L3056-4987) | N60 (L2142-2523) |
|---|---|---|---|---|
| Draws | 1,683 | 1,667 | 1,669 | **659** |
| GPU busy ms | 42.9 | 37.1 | 40.6 | **19.9** |
| fps (frames / block time) | 15.3 | 17.3 | 15.7 | **30.0** |
| Scenery `52aed57b` / `e1e048d4`, 451 d | 14.25 | 13.76 | 15.03 | 9.51 |
| Deferred shadow `bb1e22cb` / `76cd6a86`, 321 d | 4.73 | 4.69 | 5.31 | gone |
| Shadow maps, 666 d | 4.73 | 5.20 | 7.71 | gone |

- **The presets do not change this screen:** 15-17 fps in all of them, and the 451-draw scenery segment takes
  ~14 ms at every resolution.
- prep.png shows trees and foliage against the sky. The segment is probably foliage (inferred).
- **Bayangan Mati doubles its fps** (S60 → N60 above).

## 6. What could be cut, and the state of each switch

- **Shadows (Bayangan Mati, exists):**
  - Battle: −2.4 to −2.6 ms of GPU and −206 to −221 draws.
  - Preparation screen: ~−20 ms of GPU and ~−1,010 draws.
  - It is the only ready switch that also helps a CPU-bound phone.
- **SSAO (`--skip-filters ssao`):** at least −0.65 / −0.40 ms (P11), up to ~−2.4 / −1.4 ms if P6 and P5 are its
  own. Risk: a stale AO input darkens the shading (mobile-preset.md).
  - `check_patches.py --module build/recomp/all6c-sr/recomp.so` on a Super Ringan file with ssao added:
    `FAIL module functions without a variant: 0xac4d70 (0 direct B/BL to its lift in the module, so every call
    runs the patch under FEX)`.
  - The patch still takes effect: it runs under FEX, once a frame, and returns at entry. That is fine for an A/B,
    but a preset needs a module lifted with the file (graphics-presets.md §10 procedure).
- **Outline (`0xacd2b0`), blur (`0xab5430`):** same check result. Cost unknown (≤ one full-screen draw each
  if P7 / P8 are theirs, ~0.4-0.5 ms at 480p). Outline changes the art style.
- **Scene geometry (S1, S2, S5, tail: ~9 ms and ~820 draws):** the biggest block, independent of resolution.
  No switch exists. The candidates in mobile-preset.md ("Model LOD", "Shadow distance": a scale at the reads,
  via a code cave) need RE first.
- **Sky / background (S5, ~1 ms), fog/haze candidate (S6, 0.3-0.5 ms), effects (S7):** small at the start, no
  switch, attribution first (§7 run 3).
- **Already cut, verified absent in Ringan/Super Ringan:**
  - water reflection (§3);
  - motion blur: 48x27 tile max 1.65 ms, A2B10G10R10 + depth `f842a908` / `a9961175` 0.61 ms (K60/1);
  - DOF, bokeh, bloom and god rays: `f842a908` / `c13b95af` ×3 2.73 ms, `76ed568c` / `9f82a88d` 0.59 ms
    (1.32 ms in K60/2), `d5df186b` / `3c869134` 0.51 ms, two of the four `e9fa0a39` copies (−1.06 ms), and
    5 of the 6 half-size colour draws (−0.82 ms).
  - Which of the four filters owns which row is open (§7 run 1).
  - In all, K60/1 36.00 ms → R60 21.45 ms.

## 7. Missing data, and the runs that fill it

`b() { SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh "$@"; }`. Apps closed, Do Not Disturb,
the player not touching the phone. battle.png must show the player standing at the gate.

| # | Missing | Run |
|---|---|---|
| 1 | A Seimbang battle profile. `20261207-v2-sb60-gp2` stopped before the battle (no game.log). It proves §3 and separates DOF/bloom/bokeh/god rays from motion blur in §6 | `b me-sb60-gp2 120 B4S_PRESET=seimbang B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2`. Read: no `480x270 ... depth D32SfloatS8Uint` group, ~1,220 draws, and which `f842a908` / `76ed568c` rows remain |
| 2 | Ringan and Super Ringan at pass level with fewer timestamps (`=1` writes ~130 a frame) | `b me-r60-gp2 120 B4S_PRESET=ringan B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2`; `b me-s60-gp2 120 B4S_PRESET=superringan B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2`; `b me-s60ns-gp2 120 B4S_PRESET=superringan B4S_SHADOWS=0 B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2` |
| 3 | **Attribution:** what S4, S6, P4-P10 sample, the pass order, which segments blend without depth writes (effects). Nothing in the logs gives this | One frame capture (vk_frame_capture.cpp: per pass the vs/ps pairs, draws, indices, targets, sampled textures, and blend/depth state of blended draws; not yet used on the phone): `KEEP=1 b me-r-cap 30 B4S_PRESET=ringan BB_CAPTURE_TRIGGER=/sdcard/B4S/cap.now BB_CAPTURE_DIR=/sdcard/B4S/logs`, then `adb -s <serial> shell touch /sdcard/B4S/cap.now`, wait 2 s, `adb -s <serial> pull /sdcard/B4S/logs/ build/phone-logs/me-r-cap/cap/` (frame_*.txt) |
| 4 | **Fights:** every profile is the still start. Hit sparks, fire and smoke never show. pr-seimbang's fight ran 600-2,400 draws a frame | `KEEP=1 b me-s60-fight 20 B4S_PRESET=superringan B4S_FPS_LIMIT=60 BB_GPU_PROFILE=2`, then 60 s of input: `for i in $(seq 40); do adb -s <serial> shell "echo 'ly=0 square' > /sdcard/B4S/pad.txt; sleep 1.2; : > /sdcard/B4S/pad.txt"; done`, then pull `/sdcard/B4S/logs/game.log`. Compare S7's labels and the draws with S60 |
| 5 | Which rows SSAO / outline own, and their look | `python -I tools/bbprobe/make_patches.py $G build/out/patches-360p-shadow512-mobile-max-ssao.bin --resolution 360p --shadow-size 512 --no-water-reflection --motion-blur off --skip-filters dof,bokeh,bloom,godrays,ssao --menu-res` (and `...-outline.bin` with `outline`). The launcher must be on Kustom "540p + scene views (eksperimen)" once. Then `PATCH=build/out/patches-360p-shadow512-mobile-max-ssao.bin b me-s60-ssao 120 B4S_PRESET=kustom B4S_FPS_LIMIT=60 BB_GPU_PROFILE=1`. Compare with S60: the rows that vanish; prep.png / battle.png for dark shading. The slot's name makes the launcher size the menu movie target for 540p, which only affects menus (inferred). The function runs under FEX (§6) |
| 6 | GPU clock: not logged, so ms from runs at different loads (30 vs 60 limit) are not comparable | Read `/sys/class/kgsl/kgsl-3d0/gpuclk` in sysstat (a tool change; readability on HyperOS unverified) |
| 7 | A weak-GPU profile (Adreno 6xx, Mali-G57 MC2). Such a GPU may be fill-bound where the Adreno 710 is geometry-bound | A tester's env.txt with `B4S_PRESET=superringan BB_GPU_PROFILE=2 B4S_FPS_LIMIT=60 B4S_GPU_STATS=1 BB_FRAME_STATS=1` |
| 8 | Ringan's preparation screen without shadows (§5 has only Super Ringan) | `b me-r60-ns 120 B4S_PRESET=ringan B4S_SHADOWS=0 B4S_FPS_LIMIT=60 BB_GPU_PROFILE=1` |
