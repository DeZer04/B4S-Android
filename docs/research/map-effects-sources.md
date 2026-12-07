# Map and stage effect switches: what already exists (2026-12-07, agent SOURCES, offline)

**Goal:** fewer map/stage effects in the Ringan and Super Ringan presets. This survey covers the switches the PC
ports, the game itself and the other Android ports already have, so we can reuse them.

Related work by other agents (not edited here): new make_patches options in
[map-effects-patches.md](map-effects-patches.md), GPU cost in [map-effects-cost.md](map-effects-cost.md).

**Labels:** "verified" means read in the code or bytes here; "inferred" means it follows from the code but has not
run; "unverified" means not checked. No phone runs were made.

## 1. Summary

- **No port has a map-effect or particle switch for this game.** krixsan, Razz, lxnis, the macOS port and the
  Masamune PC fork offer only these: resolution, frame rate, anisotropic filtering, FSR 1/RCAS, MSAA (krixsan) and a
  texture budget (lxnis). Our make_patches already goes further (water reflection, motion blur, seven post filters,
  shadow size and shadows off).
- **The `effect_*` keys in krixsan's `basara.ini`** (chromatic aberration, DoF, motion blur, SSAO, game AA, dynamic
  shadows, SSR) and `model_lod` are inherited from the God of War III port (spartanport/gow3). For Basara they are
  read and saved but nothing uses them, in krixsan's tree and in ours alike. lxnis's launcher writes the same keys,
  but its Basara patch list has resolution patches only. "Disable SSAO / Bloom / Soft Particles / Dynamic Shadows"
  exist only for GoW3.
- **`build/phone-logs/*/sconfig.txt` is not the game's config.** It is HyperOS's thermal scene
  (`cat /sys/class/thermal/thermal_message/sconfig`, tools/phone/battle_bench.sh:236, app_bench.sh:162). It reads
  `0` in all 107 runs (one md5).
- **The game has no config file we can write.** Its quality values are engine properties set in constructors and
  by stage data (section 3). Some of them are effect-quality switches built into MT Framework itself:
  - **sEffect `EffectVolume`** (EFC_VOLUME_LOW / MEDIUM / HIGH, default HIGH). It caps every effect's particle,
    filter and life-frame volume.
  - **sEffect effect cull distances** (eight cull groups, 1,000-20,000 units).
  - **sGrass `mVisiblePercent`** (grass density) and its fade and LOD distances.
  - **A GPU particle manager** with auto reduction and a "draw particles" switch.
  - Filter classes that make_patches cannot skip yet: fog (four classes), light scattering, haze, volume noise,
    chromatic aberration, edge AA, and the "Multi" bloom/god-ray/blur variants (section 3.3).
- **One new runtime idea comes from lxnis:** `BSR_SKIP_DRAW_PS`, a list of pixel-shader hashes whose draws are left
  out. It is driven by env.txt, and lxnis uses it to drop motion blur at 540p.

## 2. The PC ports on disk

Copies found under `F:/basara_work`:

- `Basara-4-Sumeragi-Native-PC` (krixsan, commit 9fa72fd, v2.1.2);
- `Basara4_PC_release_v2.1.2` (krixsan's release; its `basara.ini` only);
- `razz-basara4` (Razz, commit 2101b12, still GitHub HEAD on 2026-12-07);
- `ps3/ps4cmp/basara.ini` (a copy of the ini).

There is no other copy of Razz's tree.

### 2.1 Options and how each is implemented

| Option | krixsan (launcher.py / basara.ini) | Razz (launcher/basara4_launcher.py) | How it works | make_patches / our runtime |
|---|---|---|---|---|
| Render resolution 360p-4K | `launcher/basara4_patches.py:71` RESOLUTION_SIZES; launcher.py:3762 lists output sizes 720p-4K; `render_scale` 0.5-2.0 (launcher.py:3892) | `basara4_patches.py:206` RESOLUTION_TARGETS, rounded to 20 px tiles; combo at launcher.py:934 | eboot code patch: MT Framework render constants (`resolution_patches`) | **have**: `--resolution`, plus tile rounding, the rtex mip fix, `--menu-res` |
| Performance mode | `performance_mode` (launcher.py:3264; gpu/shim/bbport_settings.cpp:342-349) | - | runtime: 720p render by default, RCAS off | n/a (the presets) |
| Frame limit / 60+ fps | launcher.py:3797, `fps_limit`, `patch_60fps` | frame limit combo | eboot limiter patch (`bp.unlimited_fps`) | **have**: `--unlimited-fps`, B4S_FPS30 / B4S_FRAME_CAP |
| Anisotropic filtering | launcher.py:3856, `anisotropy` | `ANISO` (launcher.py:943) | runtime sampler override | **have**: off on Android, `BB_ANISO` / `B4S_MAX_ANISO` |
| FSR 1 + RCAS | launcher.py:3955 grid, `fsr_mode`, `rcas*` | `UPSCALERS` (launcher.py:942) | presenter | **have**: GSR / `BB_UPSCALER` (FSR off on Android) |
| Anti-aliasing (FXAA/SMAA/MSAA) | `anti_aliasing`, `aa_mode`, `msaa` | - | runtime; `msaa` → `BB_NO_MSAA` | **have**: MSAA off by default (one sample, `resource.h:14`) |
| `effect_chromatic_aberration`, `effect_dof`, `effect_motion_blur`, `effect_ssao`, `effect_game_aa`, `effect_dynamic_shadows`, `effect_ssr` | basara.ini:46-52; `gpu/shim/bbport_settings.h:42-53` | - | **none for Basara.** Parsed (bbport_settings.cpp:175-178) and saved (:451); the overlay only checks whether a restart is needed (bbport_overlay.cpp:1038). The applier "scripts/patches.py EFFECTS" is GoW3's and is not in the repo. Our copy is the same (`runtime/gpu/shim/bbport_settings.h:42`). | DoF, motion blur and SSAO: **have** (`--skip-filters dof`, `--motion-blur off`, `--skip-filters ssao`); dynamic shadows: **have** (`--no-shadows`); chromatic aberration and game AA: **missing** (section 3.3); SSR: not in the game |
| `patch_no_motion_blur`, `patch_pro_1080p` | bbport_settings.h:61-65 (GoW3's PS-Game-Patch entries) | - | **none for Basara** (only `patch_60fps` is read, by probe.c:815, which Android does not build: runtime/CMakeLists.txt:72) | motion blur: **have** |
| `model_lod` (-2..2) | bbport_settings.h:165, .cpp:158 | - | **none** (parsed only) | missing; engine knobs in section 3.4 |
| Auto-optimize | launcher.py:3845, 5440-5490 (720p, aniso 4, perf mode by RAM and GPU) | - | launcher presets | **have**: "Setelan disarankan" (f49a333) |
| "Fast screen effects" | - | `SPARTAN_PARTIAL_HEIGHT_VIEWS` (texture_cache.cpp:774) | texture cache image reuse (GoW3), not fewer effects | not relevant |

krixsan's docs/CHANGELOG_v2.1_GRAPHICS.md:195-210 lists "shadow quality, post-processing toggles, LOD bias" as
**future** work only.

### 2.2 make_patches.py today (for comparison)

`--resolution`, `--menu-res`, `--shadow-size 2048|1024|512`, `--shadow-bias-scale`, `--no-shadow-cache`,
`--no-shadows`, `--no-water-reflection`, `--motion-blur full|simple|off`, and `--skip-filters` with
FILTER_DRAW_PATS (tools/bbprobe/make_patches.py:156-176): `dof` (uDOFFilter 0xa99ec0), `bokeh` (0xad11f0), `blur`
(uBlurFilter 0xab5430), `bloom` (0xabcc00), `godrays` (0xad75c0), `outline` (0xacd2b0), `ssao` (0xac4d70).

Ringan and Super Ringan use water + motion blur off + `dof,bokeh,bloom,godrays` (graphics-presets.md §1, §10).
Nothing yet touches particles, grass, fog or the effect system.

## 3. The game's own configuration

### 3.1 Config files: none usable

| Place | Finding | Usable? |
|---|---|---|
| `build/phone-logs/*/sconfig.txt` | HyperOS thermal scene id, `0` in all 107 runs | no (not the game) |
| `/sdcard/B4S/basara.ini` (AppFiles.java:40; read by `runtime/gpu/shim/bbport_settings.cpp`, path `BB_CONFIG`) | the PC port's runtime keys (aniso, msaa, fps_limit, upscaler...); `effect_*` and `model_lod` are no-ops | runtime only, nothing for effects |
| eboot strings | no `.ini` loader. `MtRegistry` has a `\config.xml` string (image 0x1115ac9) with **no code reference** (no rip-relative lea, no relocation) | no |
| Engine option registry (global 0x1521958, created at 0xd8cc70; probably sApp's item list, since `sApp` / `sApp::Item` are referenced in the same code region, inferred) | items registered by name: `EffectVolume` (0xd973fd), `TextureDetail` / `TextureMipLimite` (0xdccbdd), `HDR` and `RenderingThread` (0xdbd82a), `JobThread`, `mFps`, `Exit` | only through the property system (developer tools); no file feeds it in v1.02 (inferred) |
| Game data | stage arcs (`rom/st/st001/st001.arc`: models, textures, the `sdl\stage` scheduler and eight `light\basara_00x` schedulers); 3,171 stage arcs in all | data patch through `BB_MODS_DIR` file override; per-stage, heavy |

**Answer:** env.txt or an ini cannot reach any effect setting today. Each knob below needs either an eboot write
(a patches.bin entry) or a runtime change.

### 3.2 sEffect: the engine's effect quality (verified in the eboot, v1.02 image offsets)

| Property | Field | Default (constructor 0xd970d0) | Readers / meaning | Patch shape |
|---|---|---|---|---|
| **EffectVolume** (enum EFC_VOLUME_LOW = 0, MEDIUM = 1, HIGH = 2; strings at 0x110a8e4…0x110a915) | sEffect +0x1a0; singleton pointer 0x1521ad8; getter 0x101ee80, setter 0x101ee90 | **2 (HIGH)** at 0xd97336: `c7 83 a0 01 00 00 02 00 00 00`. Unique pattern with the line before: `c7 83 64 02 00 00 06 00 00 00 c7 83 a0 01 00 00 02 00 00 00` at 0xd9732c | 0xb8af73: each new effect unit's volume = min(global, 2), stored in bits 8-11 of unit +0x130. 0xb8c970: the per-effect volume setter takes min(requested, global); it is called at 0xb90417 (child effects copy the parent), 0xc478e6 and 0xc7c9e1. uEffect's `mParticleVolume`, `mFilterVolume` and `mLifeFrameVolume` (registered 0xb92623…0xb92741; the first two checked to be the same enum type 0x800006) are per-effect volumes under this cap | 1 byte: the imm32 at **0xd9733c**, 2 → 1 (MEDIUM) or 0 (LOW) |
| mCullDist[8] | +0x278, stride 8 (getter 0x101f300), with squared copies alongside | 20000, 15000, 10000, 5000, 4000, 3000, 2000, 1000: `movabs` pairs at 0xd97358-0xd973e0 (e.g. 0x469c4000 = 20000.0 next to 4e8) | effects culled by distance per culling group (uEffect `mCullingGroup`) | up to 8 imm64 in the same constructor |
| mDefaultLODType, mHMLDist…mMHHDist | +0x264 (= 6, at 0xd9732c); the LOD distances registered at 0xd98960-0xd98c2b | 6 | effect LOD tiers by distance | not traced |
| mEffectFps / mEffectFpsEnable | +0x28 / +0x2c | 60.0 / 0 (0xd97257, 0xd9725e) | effect update at a fixed rate: CPU only; little use at the 30 fps cap | 1 byte + float |
| mOcclusionParticleDraw | +0x19c (getter 0x101f370) | not traced | | |

**Not verified:**

- What LOW and MEDIUM actually drop. The consumer of the unit's volume bits (bits 8-11 of +0x130) was not traced.
  Inferred: emitters or elements tagged above the volume are skipped, and the particle counts and life frames are
  scaled down.
- Whether gameplay-relevant effects disappear (attack trails, Basara-attack effects).
- The saving. Basara's battles are heavy in transparent particles (overdraw on a tiler).

All need a phone A/B (screenshot, draws per frame, `BB_GPU_PROFILE=2`).

**Module note:** the constructor 0xd970d0 is called directly from native code (0x1a813, 0x1a949, 0xd97073) and has
no variant in all6c-sr. A write there needs a lift rebuild with the new file (as Super Ringan did); otherwise native
callers run the unpatched lift (graphics-presets.md §3).

**Alternative without a module rebuild:** a runtime poke of `[[0x1521ad8] + 0x1a0]` once sEffect exists (a small
loader change, env-driven).

### 3.3 Filters not yet in FILTER_DRAW_PATS (class names verified in the eboot strings)

| Class | What it is (inferred from the name) | Map effect? |
|---|---|---|
| uBasaraFog, uColorFog / uColorFogFilter, uNoiseFogFilter, uSkyFog | stage fog | yes |
| uLightScatteringFilter, uLightScatteringFog | atmospheric scattering (its properties include `mVolumeInterpolateQuality`, near 0x110634d) | yes |
| uHazeFilter | heat haze | yes |
| uVolumeNoiseFilter | volumetric noise | yes |
| uMultiBloomFilter, uMultiGodRaysFilter, uMultiBlurFilter, uBasaraBlurFilter, uTangentBlurFilter | per-stage variants of the filters we already skip (unverified whether `bloom` / `godrays` cover them) | partly |
| uChromaticAberrationFilter | krixsan's `effect_chromatic_aberration` | no (post) |
| uEdgeAntiAliasingFilter | krixsan's `effect_game_aa` | no (post) |
| uRadialBlurFilter, uFishEyeFilter, uTVNoiseFilter, uCrossFadeFilter, uColorCorrectFilter | event and screen effects; left alone | no |

The existing filter draws are reached through the vtable only: no direct `call` reaches 0xa99ec0, 0xad11f0,
0xab5430, 0xabcc00, 0xad75c0, 0xacd2b0, 0xac4d70 or 0xaaa3f0. A `ret` at a new filter's draw entry should
therefore apply without a module rebuild, under the bridge's FEX routing as `--menu-res` does (inferred; check with
`check_patches.py --module`).

### 3.4 Other engine knobs (located, not traced further)

| Owner | Property (registration site) | Field / default | Use |
|---|---|---|---|
| sGrass (constructor 0xda4ae0, called once at 0xda4a83) | `mVisiblePercent` (0xda593e), `mForcedVisiblePercent` (0xda5a0a) | +0xb8 = 1.0 (0xda4c1f), +0xb4 = 0 (0xda4c18) | grass density override: forced = 1 with percent 0.5 should halve the grass (inferred; reader not traced) |
| sGrass | `mFadeBeginDistance` (0xda557e), `mFadeEndDistance`, `mForcedFade`, `mLODBeginDistance` (0xda5ba2), `mLODEndDistance`, `mLOD`, `mResourceVisiblePercent` (0xda5ed2) | - | grass draw distance and LOD |
| GPU particle manager (property list 0xd9ae70, next to sEffect; the string `BsGpuParticle` sits next to it) | `mReductionDist` (0xd9b829), `mAutoReduction` (0xd9b8f2), `mNearStart`/`mNearEnd`/`mFarStart`/`mFarEnd`, `mAlphaClip`, `mDrawParticle` (0xd9bda4, +0x118) | not traced | built-in distance reduction of GPU particles; `mDrawParticle` = 0 drops them |
| uModel / cModel (0xa788xx-0xa78dxx) | `mVFCullLevel` (0xa78905), `mLODType`, `mLODLowDist`, `mLODMidDist`, `mShaderQuality` (0xa78d68), `mZPrepassDist` | per model (stage data) | the real target of krixsan's unused `model_lod`; a global bias needs a code patch in LOD selection |
| sApp items | `TextureDetail`, `TextureMipLimite` | - | texture quality (memory, not effects) |

## 4. Other Android ports (public)

| Port | Graphics options for low-end phones | Implementation | Source |
|---|---|---|---|
| **lxnis/sengoku-basara-4-android** v0.1.0 (2026-12-06, "based on gow3_android") | resolution patch 1280×720 (recommended), 960×540 (experimental: "motion blur is off"); up to 60 fps; texture budget by RAM | the APK's `assets/God_of_War_III_Remastered_CUSA01159.xml` has only "Resolution Patch - 720p/540p" (MT Framework back-buffer and device screen size, "as in DMC4"). Runtime (`gow3port/run-bionic.sh` in assets/runtime.payload): `GOW3_GC_BUDGET_MB` 1024 / 2560 (RAM > 10 GB); at 540p `BSR_SKIP_DRAW_PS=c13b95af` (draws with that pixel shader left out = motion blur), `BSR_UI_FIT_VS`, `BSR_UI_PROJ`, `DMC4_FIT_SIZE`; `gow3data/bsr.env` overrides | https://github.com/lxnis/sengoku-basara-4-android, release v0.1.0 notes |
| lxnis launcher "mobile profiles" | "Disables SSAO, motion blur, depth of field, bloom, soft particles and dynamic shadows" (launcher text) | ini keys `effect_*` (default ini: chromatic aberration, DoF, motion blur and SSAO = 0); the patches behind them exist **only in the GoW3 XMLs** (CUSA01623/01715/01720/01740: Disable SSAO, Motion Blur, Depth of Field, Bloom, Soft Particles, Dynamic Shadows), not for CUSA01159 | APK strings and assets (checked 2026-12-07) |
| same runtime, DmC (CUSA01022) | shadows off | `GOW3_DMC_NO_SHADOWS`: shadow-depth draws left out on the GPU side, because DmC's own `DynamicShadows=False` crashes | run-bionic.sh:73-85 |
| zFitness/gow3_android (the base) | GoW3: 480p-4K, 120/240 fps, the six "Disable …" patches | GoW3 eboot patches | https://github.com/zFitness/gow3_android |
| Arifgansm/basara4-android | WIP; "Konfigurasi setting (resolution, FPS, dll)" planned; no release | - | https://github.com/Arifgansm/basara4-android |
| krixsan releases (v1.0-v2.1.2) | resolution, render scale, aniso, FSR, Performance Mode, Auto-Optimize; "Shader Quality Presets" planned | as in section 2 | https://github.com/krixsan/Basara-4-Sumeragi-Native-PC/releases |
| Razz releases (v1.0.7-v1.0.9) | 360p ("Ultra Kentang") to 4K, 860x480 tile fix, GUI and HUD fixes | as in section 2 | https://github.com/razzconnect/basara4-native-pc/releases |
| DateMasanaga/basara4-Sumeragi-Port-AppleSilicon v1.0.1; aldoroku76-netizen Masamune nativePC | 360p-4K, fps, FSR 1/RCAS, aniso; no effect options | Razz-style patches | the GitHub READMEs |

## 5. Switches we do not have yet, ranked

Tiers by cost (config key < data patch < code patch):

- **No config-key tier exists**: no ini, env or registry route reaches an effect setting.
- **"Data patch"** means patches.bin eboot writes (make_patches) or game files through `BB_MODS_DIR`.
- **"Code patch"** means a change to our runtime or a module rebuild.

| # | Switch | Tier and cost | Likely saving (inferred) | Notes |
|---|---|---|---|---|
| 1 | **sEffect EffectVolume → MEDIUM / LOW** (0xd9733c, 1 byte) | data patch; also needs an all6c variant (lift rebuild) **or** a runtime poke of `[[0x1521ad8]+0x1a0]` (small code) | **high** for "map effects": it caps every effect's particle, filter and life volume (stage ambient and combat) | engine-native quality setting; first A/B candidate for Ringan (MEDIUM) and Super Ringan (LOW) |
| 2 | **Skip fog / scattering / haze filters** (uBasaraFog, uColorFogFilter, uNoiseFogFilter, uLightScatteringFilter/Fog, uHazeFilter, uVolumeNoiseFilter) | data patch, the FILTER_DRAW_PATS pattern (`ret` at slot-12 draw); vtable-only, so likely no module rebuild | medium: full-screen passes, ~0.3-1 ms each at 480p (see map-effects-cost.md for measured rows) | changes the stage look the most (fog sets the mood); check for stale targets |
| 3 | **Grass density** (sGrass `mForcedVisiblePercent` = 1, `mVisiblePercent` = 0.5, constructor 0xda4c18/0xda4c1f; or the fade and LOD distances) | data patch + lift (constructor called directly at 0xda4a83) or a runtime poke (singleton not located yet) | medium on grassy stages and the prep screen (instanced draws, vertices; also CPU per draw) | reader of the forced flag not traced |
| 4 | **Effect cull distances** (sEffect mCullDist[8], halve them) | data patch, same constructor as #1 | low-medium: distant effects only | pairs with #1 |
| 5 | **GPU particle reduction** (`mAutoReduction`, `mReductionDist`, `mDrawParticle`) | data patch; defaults and sites still to find (property list 0xd9ae70) | unknown | RE needed |
| 6 | **Draw skip by pixel-shader hash** (lxnis's `BSR_SKIP_DRAW_PS` idea) | code patch once (vk_rasterizer: drop draws whose PS hash is listed), then **config key** per preset or env.txt | as large as the skipped passes; good for quick A/B without eboot RE | risk: a skipped draw that another pass reads leaves stale data; hash scheme differs from lxnis's (theirs is not reusable as is) |
| 7 | Chromatic aberration / edge AA filters | data patch (FILTER_DRAW_PATS) | low (single full-screen passes) | krixsan's `effect_chromatic_aberration` / `effect_game_aa` made real |
| 8 | Bloom / god-ray / blur "Multi" variants | data patch | low-medium | check whether today's `bloom` / `godrays` already cover them |
| 9 | Model LOD bias (`mLODLowDist` / `mLODMidDist` scale, `mVFCullLevel`) | code patch (LOD selection) | medium on the CPU side (fewer vertices, maybe draws) | what krixsan's `model_lod` promised |
| 10 | sEffect `mEffectFpsEnable` = 1 at 30 | data patch | CPU only, small at the 30 fps cap | skip unless the CPU limits |

Every saving above is inferred. A battle that is CPU-bound on the PM4 decode (graphics-presets.md, phone results)
gains only from switches that cut draws (#1, #3, #5, #9), not from full-screen passes.

## 6. Method (reproducible)

- **Strings:** a Python regex over `eboot.bin` (scratch file, not kept).
- **Xrefs:** an image built as make_patches' `eboot_image` (PT_LOAD at vaddr) and searched for rip-relative
  displacements with numpy; disassembly with capstone 5.0.7.
- **Relocated pointers:** `make_patches.pointer_slots`.
- **lxnis APK:** downloaded into an isolated scratch folder; only its zip listing, strings, patch XML and
  `run-bionic.sh` were read; nothing was executed.
