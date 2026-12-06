# Performance-first plan (2026-12-06)

Goal: smooth battles on Snapdragon 7s Gen 2 (Poco X6, Adreno 710) and playable on weaker phones. Every change is
judged by phone measurements, not estimates.

## Where we are (dev20, Osaka battle, 540p, other apps closed)

| Measure | Value | Source |
|---|---|---|
| Steady fps | 26.6-27.7 (30 fps cap) | 20261206-q19-base, d20-base |
| GPU time per frame | ~36.5 ms (limit: 33 ms for 30 fps) | gpu-time.md §1 |
| GPU command thread | 14-16 µs/draw × ~1,565 draws; idles 22-23 % waiting for the GPU | battle-stutter.md |
| Memory | RSS ~1.8 GB + Vulkan 779 MiB (was 1,298 before the BDA placeholder) | memory-footprint.md |
| Stutter | background apps and memory reclaim, not the renderer | battle-stutter.md |

The battle is **GPU-bound** on this phone. On weaker phones the CPU (PM4 translation) and memory become limits too.

## Rules for every change

1. Behind an env flag first; A/B against a default run **in the same session**, apps closed, DND on, board ≤ 40 °C
   at the start, 120 s of battle; report fps, lowest fps, samples under 18, the big-core cap and GPU thread µs/draw.
2. A default only after two clean wins and the owner's visual check (grass, shadows, water, the preparation screen).
3. Changes that alter how the game looks are presets, never silent defaults.

## Track A: GPU time (the main lever)

| # | Item | Expected | Effort | Notes |
|---|---|---|---|---|
| A1 | **Graphics presets in the launcher**: Kualitas / Seimbang / Ringan, built on the existing patch files (water reflection off and simple motion blur = `patches-540p-shadow512-mobile.bin`; shadow 512/256; mobile-max post filters) and the render resolution (540p / 480p / 432p) | Seimbang −4 to −5 ms (30 fps on the X6); Ringan −8 ms or more | S-M | the owner approves how each preset looks; **built** in 0.1.3-dev21 (480p, 512² shadows; [graphics-presets.md](graphics-presets.md)), phone checks pending |
| A2 | Dynamic resolution: lower the render scale when GPU time stays over budget, raise it when under | keeps 30 fps in heavy scenes | M | uses the existing upscaler path |
| A3 | FP16 (RelaxedPrecision) in translated post-process and UI shaders | −1 to −3 ms (inferred; Adreno runs FP16 at twice the rate) | M | translator flag; check banding |
| A4 | Pass splits: find why `BB_TBR_HOIST/MERGE/CLEARATT/DEPTHRW` together fell to 16.3 fps (20261206-d20-hoist) and flickered the preparation screen; then each flag alone; then Turnip GMEM/sysmem choice with `BB_TU_TRACE=1` | −0.7 to −1.5 ms | M | do not ship the combination |
| A5 | The scene pass (35 % of GPU time): LRZ status, NaN-safe cost (`B4S_SHADER_NANSAFE`), overdraw | research | M | `BB_GPU_PROFILE=2` + `BB_TU_TRACE=1` arms first |

## Track B: smoothness and memory

| # | Item | Expected | Status |
|---|---|---|---|
| B1 | BDA page table placeholder | −520 MiB Vulkan memory | **done, default** (dev20) |
| B2 | Smaller stream/staging/residency rings | −250 MiB | measured in d20-rings, then default if clean |
| B3 | Texture collector for images idle 20 s (`B4S_GC_IDLE_MB=1`) | 0 to −150 MiB | needs a hitch check |
| B4 | Launcher low-memory warning | fewer reclaim stalls | **done** (dev20) |
| B5 | Smaller resident guest memory (shmem 1.15 GB, partly double-counted) | research | memory-footprint.md |

## Track C: CPU (matters most on phones below the 7s Gen 2)

| # | Item | Expected |
|---|---|---|
| C1 | nDraw native as the default once fps ≥ PM4 and no first-battle hitch (slot cache, ndraw-native-design.md §21) | −10 % GPU-thread CPU on the X6, more on weaker CPUs |
| C2 | Thread budget: helper and worker counts from the number of big cores; helpers on the little cores | fewer threads waiting for a CPU (2.5-4 today) |
| C3 | Audio thread cost (~25 % of a core in battle) | −0.1 to −0.2 cores |

## Track D: heat and pacing

- D1: an optional sustained mode (a steady 25 or 30 fps lock with pacing) for long sessions.
- D2: less GPU work (track A) also delays throttling, which today starts after a few battles (2,054 → 1,901 MHz).

## Track E: device coverage

Adreno 6xx (Snapdragon 6xx / older 7xx), Mali (Helio, Unisoc, Exynos: the stock-driver path is untested), the
Qualcomm stock driver against Turnip on each device, phones with 4-8 GB RAM. A good fit for a second developer.

## Order

1. **Sprint 1:** A1 presets (with the owner's look check) and B2. Release 0.1.3 with Seimbang recommended on the 7s Gen 2.
2. **Sprint 2:** A3 FP16, A4 pass splits, A2 dynamic resolution.
3. **Sprint 3:** C1 native default, C2 thread budget, track E.

Targets: the 7s Gen 2 holds 30 fps on Seimbang with the lowest fps at 25 or above; a Snapdragon 6xx-class phone
reaches 25 fps on Ringan.
