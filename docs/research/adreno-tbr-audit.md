# Adreno 710 / Turnip: render pass audit for a tiled GPU (2026-12-02, offline, read-only)

**Goal:** cut GPU time per frame in battle on the Poco X6 (Adreno 710, Turnip Vauzi v4.6, Mesa 27.0-devel
`6384fd6037`).

**Sources:**
- code: `runtime/gpu/shadps4/video_core/renderer_vulkan` (scheduler, rasterizer, runtime, GPU profiler),
  `app/.../GameActivity.java`, `runtime/b4s/vk_driver.c`;
- the battle profile `build/phone-logs/20261202-gpuprof/game.log` (Free Battle Osaka, `patches-540p.bin`,
  2048² shadows).

Nothing here was changed in `runtime/`. The changes proposed below are for the PM4 agent or the main session.
Line numbers are as of 2026-12-02 morning; other agents are editing these files.

## The measured frame (last steady block: 53.8 ms/frame, 94 frames)

| ms/frame | begins/frame | label | what it is |
|---|---|---|---|
| 16.83 | 2.0 | between submissions: GPU idle | CPU/recording side, not tiling (see the end) |
| 8.91 | 2.5 | pass 2048x2048 [R32Sfloat] D32S8, vs 2ed6c486 ps 879a7495 | shadow casters (uLightSpaceShadow) |
| 2.93 | 1.5 | pass 2048x2048 [R32Sfloat] D32S8, vs 046e0d28 ps a9fa2301 | shadow casters (other VS) |
| 1.15 | 1.2 | pass 2048x2048 [R32Sfloat] D32S8, vs 1e383b16 ps a9fa2301 | shadow casters |
| 2.14 | 3.0 | 960x540 RGBA8, vs f842a908 ps c13b95af | post |
| 1.90 / 1.68 / 1.00 | 1 each | 960x540 RGBA8 + D32S8 | scene passes |
| 1.65 | 4.0 | 960x540 RGBA8, vs d5df186b (full-screen) | post |
| **1.43** | 1.0 | **48x27 A2B10G10R10**, vs f842a908 ps c9cbf225 | motion blur tile max (mobile-preset.md) |
| 0.78 + 0.75 | **52.7 + 48.2** | 960x540 RGBA8, vs 3cd93830 ps 528e73bf / 9686d143 | ~100 tiny passes per frame on one target |

Notes on reading the profile:
- The shadow passes total 13.0 ms over **5.2 render pass begins per frame**, on probably two or three maps.
  The extra begins are passes reopened, not new maps.
- The profiler charges everything between two timestamps to a label (vk_gpu_profiler.h). This includes the
  barrier before the pass: the 1.43 ms of the 48x27 pass contains the drain of the work before it.
- Its timestamps use `eAllCommands`, which serializes the GPU at each pass. The profile itself costs a
  little.

## What our passes do (code facts)

1. **loadOp** (`Scheduler::BeginRendering`, vk_scheduler.cpp:187–268):
   - `CLEAR` only for:
     - a color target whose CMASK is meta-cleared (`IsMetaCleared`, vk_rasterizer.cpp ~3877);
     - a depth target with `DB_RENDER_CONTROL.depth_clear_enable` or an HTILE meta clear (~3942);
     - a stencil clear.
   - Every other case is `LOAD`. That includes every pass **resumed** after a cut (`resume`).
   - Never `DONT_CARE` or `NONE`.
2. **storeOp** is always `STORE` for color, depth and stencil. That holds even when the depth/stencil
   layout is read-only: depth writes off gives `eDepthReadOnlyOptimal` / `eDepthStencilReadOnlyOptimal`,
   because `is_storage` is `depth_write_enable` (image_view.cpp:87; the layout choice at rasterizer
   ~3953). It also holds for stencil planes no draw writes.
3. **Render area** is the whole attachment (min extent of the attachments). The guest's scissor and viewport
   do not shrink it.
4. **What splits a render pass:**
   - **Barriers.** `Runtime::FlushBarriers` (vk_runtime.cpp:878) calls `EndRendering` before every barrier:
     layout transitions of sampled images, buffer barriers after uploads, copies.
   - **Command-stream cuts.** `Scheduler::MaybeSplit` (vk_scheduler.cpp:524) cuts a render pass after
     4 × `BB_VK_SEGMENT_KB` of recorded closures (default 64 KiB → 256 KiB, ~240 draws). It closes the pass
     with a plain `endRendering` (no `VK_RENDERING_SUSPENDING_BIT`), and the next segment reopens it with
     `LOAD`.
   - **Direct segments.** `EnterDirectMode` (679) and `LeaveDirectSegment` (729) cut the same way.
   - **The profiler.** `GpuProfiler::WriteTimestamp` ends rendering too, but it only marks where a pass
     begins anyway.
5. **Clears outside passes.** `Runtime::ClearImage` (vk_runtime.cpp:703) records a `vkCmdClearColorImage`
   outside any pass. It is used by `EliminateFastClear` (rasterizer 746) and by compute clears that are
   recognized as such (`IsComputeImageClear`). The next pass then `LOAD`s what was just cleared. On a tiler
   that means a memory clear plus a GMEM load, where `LOAD_OP_CLEAR` would cost nothing.
6. **Pass-break tracing.** `BB_PASS_BREAK_TRACE=1` (vk_scheduler.cpp TracePassBreak) counts "the same pass
   begun again" by caller. Cuts from MaybeSplit and direct segments call `endRendering` without going
   through `EndRendering()`, so they keep the *previous* caller and are misattributed. Count resumes
   separately (R4 below).

**Cost model.**
- One full load or store of a 2048² R32F + D32S8 pass moves 2048² × (4 + 4 + 1) B = **37.7 MB**. That is
  ~2.2 ms at the 7s Gen 2's ~17 GB/s LPDDR4X peak, and more in practice.
- UBWC on cleared regions reduces it. Turnip in sysmem mode does no loads or stores at all.
- A reopened 2048² pass in GMEM mode can therefore cost up to ~4–6 ms (store + load). In sysmem mode it costs
  only a drain.
- The 13 ms total for 5.2 begins suggests Turnip's autotuner already runs some of these in sysmem. The
  TU_DEBUG A/B below settles which mode each pass uses.

**GMEM size.**
- Turnip on KGSL takes it from the kernel (`KGSL_PROP_DEVICE_INFO.gmem_sizebytes`): tu_knl_kgsl.cc of the
  Vauzi base, `device->gmem_size = debug_get_num_option("TU_GMEM", info.gmem_sizebytes)`. `TU_GMEM`
  overrides it.
- Upstream Mesa has no a710 entry, so its device table gives no value
  ([#11054](https://gitlab.freedesktop.org/mesa/mesa/-/issues/11054),
  [#10453](https://gitlab.freedesktop.org/mesa/mesa/-/issues/10453)).
- **The 512 KiB figure is not verified.** To read it, add a KGSL `IOCTL_KGSL_DEVICE_GETPROPERTY`
  (`KGSL_PROP_DEVICE_INFO`) dump to `tools/vkprobe` (~20 lines).
- At 512 KiB, a 9 B/px 2048² pass would be ~85 bins, each replaying the visible caster draws. That is another
  reason to expect sysmem to win for the shadow passes.

## Proposed changes, ranked by expected saving (then risk)

| # | Change | Where | Expected saving | Risk |
|---|---|---|---|---|
| 1 | **Smaller shadow maps** (1024²; game patch exists) once the black-ground bug is settled (shadow-512-black-ground.md, `-biasfix` files) | make_patches `--shadow-size 1024 [--shadow-bias-scale both]` | ~13 → ~3.5–4.5 ms: **−8 to −10 ms** (area /4; the caster vertex work stays) | low (visual: softer shadows) |
| 2 | **No reopening of big passes.** (a) A/B `BB_VK_SEGMENT_KB=512` or `1024` (no code). (b) In `MaybeSplit` (and `EnterDirectMode`), do not cut inside a pass whose render area is ≥ 1 Mpx. Cut after it ends instead, or raise the 4× factor to ~32× for such passes. (c) Better: begin such passes with `VK_RENDERING_SUSPENDING_BIT` and resume with `RESUMING_BIT`. Turnip stitches suspended/resumed passes within one `vkQueueSubmit` into one GMEM pass. This only works if the segments are submitted in one batch, and the flag must be known when the pass begins, so (b) is the practical form. | vk_scheduler.cpp 524–557, 679–748 | 2048² shadows: **−2 to −6 ms** if they run in GMEM mode (≈3 extra begins/frame); ~0 in sysmem mode. At 1024² a quarter of that | low (b) / medium (c) |
| 3 | **Motion blur tile max** (48x27, 1.43 ms; per pixel 20×20 velocity taps on only ~1.3k fragments, latency-bound). Game patch `--motion-blur simple` exists. Emulator alternative: replace the shader with a two-stage compute reduction (vk_shader_hle.cpp exists) | make_patches | **−1.4 to −2 ms** (with neighbour max) | low (patch) |
| 4 | **~100 tiny passes/frame** on one 960x540 RGBA8 target (vs 3cd93830). Find what ends each pass: `BB_PASS_BREAK_TRACE=1`, plus R4 for cuts. Likely a barrier per draw (a sampled image or buffer upload between draws). Then batch the barrier ahead of the pass or skip redundant ones | vk_runtime.cpp FlushBarriers callers | **−0.5 to −1.5 ms** (per-pass overhead + drains; they already run in sysmem, or they would cost far more) | medium |
| 5 | **`STORE_OP_NONE` for attachments the pass cannot write.** Depth when its layout is read-only (`eDepthReadOnlyOptimal`, `eDepthStencilReadOnlyOptimal`, depth part of `eDepthReadOnlyStencilAttachmentOptimal`). Stencil when its layout is read-only. Vulkan 1.3 core, which the renderer already requires. Keep `STORE` whenever the layout is writable (stencil writes can start mid-pass without a new render state) | vk_scheduler.cpp 215–233 (pick from `db.image_layout`) | **−0.3 to −1 ms** (2.6 MB per 960x540 D32S8 pass in GMEM mode) | low |
| 6 | **Shadow D/S `DONT_CARE` store.** The R32F color is what receivers sample. The D32S8 of the shadow maps is only for the depth test (the `Undefined` 1 B/px fallback in the logs is the only "read" of its stencil). Mark images never sampled, copied or read back and always begun with a clear. Store their depth/stencil `DONT_CARE` once that has held for N frames (only after #2, so no resume needs the data) | texture_cache image flags + BeginRendering | **−0.5 to −2 ms** at 2048² in GMEM mode (20 MB/pass) | medium (a later sample would see garbage for a frame) |
| 7 | **Clears as `LOAD_OP_CLEAR`.** Log once per image ≥ 1 Mpx: loadOp chosen, resumed or not, and what cut it (R3). If the shadow maps start with `LOAD` because the guest clears them through `ClearImage` or a full-screen draw, fold the pending clear into the next `BeginRendering` (keep the clear value on the image, drop the `vkCmdClearColorImage`) | vk_runtime.cpp 703, rasterizer EliminateFastClear | 0 to −1 ms (GMEM mode) | low–medium |
| — | **GPU idle between submissions: 16.8 ms/frame.** The largest single item, but it is the recording and submission side (2 submissions/frame, the GPU waits on the recorder), not tiling | SPIN/PM4 | — | — |

**Diagnostics to add (no behavior change):**
- **R3**: `BB_PASS_OPS_TRACE=1` prints, once per image ≥ 1 Mpx and every 5 s, the load and store ops chosen,
  `resume` yes/no, and the cut reason (MaybeSplit, FlushBarriers, direct segment).
- **R4**: a counter of `BeginRendering(resume=true)`, printed with the GPU profile block.

## How env.txt reaches Turnip (checked)

- `GameActivity.onCreate` calls `prepareEnvironment()` (GameActivity.java:191) **before**
  `super.onCreate` (192). SDL loads `libmain.so` in `super.onCreate`.
- `prepareEnvironment` sets every `env.txt` line last, so env.txt wins. It uses `Os.setenv`, the process
  environment of the `:game` process, which is fresh on every start.
- The driver is opened later: `vk_driver.c:75`, `adrenotools_open_libvulkan` when the renderer starts.
  Turnip parses `TU_DEBUG` (and `TU_AUTOTUNE_*`, `TU_GMEM`) when the instance is created, through
  `os_get_option`. On Android that reads `getenv` first and falls back to the `debug.mesa.*` properties.
- So `TU_DEBUG=...` in `/sdcard/B4S/env.txt` is in place before the driver loads. Confirm it took effect by
  the profile change (sysmem vs gmem moves the 2048² labels), or with `TU_DEBUG=perf` lines in
  `adb logcat -s MESA`.

## Phone A/B plan (Free Battle Osaka, the automated route)

Each arm runs twice, in alternating order, from a cool start. The variable for each arm:

```
# A default | B TU_DEBUG=sysmem | C TU_DEBUG=gmem | D TU_DEBUG=nolrz | E BB_VK_SEGMENT_KB=1024
tools/phone/app_test.sh env BB_GPU_PROFILE=1 BB_FRAME_STATS=1 [variable]
PATCH=build/out/patches-540p.bin COOL=40 tools/phone/app_bench.sh tbr-A-1 60   # labels tbr-B-1 ... tbr-E-2
```

`PATCH` is pushed over the `patches-540p-views.bin` slot, so the launcher must be on "540p + scene views
(experiment)".

Order: A B C D E, then E D C B A. Then, as diagnostics only:
- once with `BB_PASS_BREAK_TRACE=1` (read the "Render pass break caller" lines);
- `PATCH=build/out/patches-540p-shadow1024-biasfix.bin`, once with arm A and once with the winning arm.

Read from each `build/phone-logs/tbr-*/game.log`:
- the last two `GPU profile` blocks: total, idle, the three `2048x2048` labels (ms and begins/frame), the 48x27
  pass, and the vs 3cd93830 passes;
- `GPU stats` fps and the `BB_FRAME_STATS` spread.

Decisions:
- **B (sysmem) beats A on the 2048² labels:**
  - The GMEM loads and stores of the shadow passes dominate. Do #2 and #6 first.
  - Meanwhile, consider `TU_AUTOTUNE_ALGO=prefer_sysmem` (or `TU_DEBUG=sysmem`) as an env.txt default if the
    whole frame also wins.
- **C (gmem) beats A:**
  - The autotuner sends passes to sysmem that do better binned. `TU_AUTOTUNE_ALGO=profiled` is the next arm.
  - #5 and #7 matter more then.
- **D (nolrz) beats A:** LRZ is being invalidated or rebuilt in the shadow or scene passes (depth func or
  write flips). Keep `nolrz` as an env.txt default if it holds in both runs.
- **E beats A and the 2048² begins/frame drop toward ~2:** the reopen cost is confirmed, and #2(b) becomes
  code. Check that the CPU side did not lose more (`GPU thread` ms in the Stall lines).
