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

## Implemented (2026-12-02 evening, agent GPU; not yet run on a phone)

Each change has its own variable and is off by default; off, the recorded commands are the same as
before. The variables are documented in `renderer_vulkan/vk_tbr.h`; each prints a `GPU: BB_TBR_...=1:`
line at start when on.

| Variable | What it does | Where |
|---|---|---|
| `BB_TBR_MERGE=1` | A pass begun with a clear continues for the next draws with the same attachments (#7, and the reopen half of #2). MaybeSplit cuts passes of ≥ 1 Mpx only after 32 × `split_bytes` instead of 4 × (#2b). | `Scheduler::BeginRendering`, `ContinuesPass`, `WillBeginRendering`, `MaybeSplit` |
| `BB_TBR_STORE=1` | `STORE_OP_NONE` for a depth or stencil aspect whose layout is read-only and that is not cleared (#5). | `Scheduler::BeginRendering` |
| `BB_TBR_BARRIER=1` | No image barrier between reads of one image in one layout once an earlier barrier made them visible; a needed read→read barrier is widened to the earlier reads. | `Image::GetBarriers` (whole-image transitions only) |
| `BB_TBR_STATS=1` | Every 5 s: passes per frame, why passes were begun again (R3/R4), load/store ops, barriers. Diagnostics only. | `Scheduler::TbrNoteBegin`, reasons from `Runtime`, the profiler, cuts and submissions |

**Why passes were reopened after a clear (verified in the code).**
- `RenderState` equality is a memcmp that includes `is_clear`/`depth_clear`/`stencil_clear` and the
  clear values.
- The draw that sees the clear (CMASK/HTILE meta clear, or `DB_RENDER_CONTROL.depth_clear_enable`:
  nDraw's type-4 clear draw) gets a state with the clear. `TouchMeta` resets the meta flag, so the next
  draw's state has none.
- `BeginRendering` therefore ended the pass after one draw and began it again with `LOAD`: on a tiler
  that is a store and a load of every attachment. Per frame that happens about 6.5 times (the ndraw
  statistics: 6.5 depth/stencil clears, all first in their pass), once per cleared shadow map among them.
- With `BB_TBR_MERGE` the clear state is replaced by the plain one without a new begin.
- Unchanged:
  - a clear on attachments that are already being drawn to still ends the pass and begins one with
    `CLEAR`;
  - a pass split by anything else still begins with `LOAD`.

**STORE_OP_NONE is safe (verified).**
- The depth layout comes from `desc.view_info.is_storage` (= depth write enable) and stencil enable
  (`BeginRenderingFull`). The layout is part of `RenderState`.
- So a draw that writes depth or stencil has a writable layout, and with it another state and another
  pass.
- In a read-only layout nothing in the pass writes that aspect, and `NONE` keeps the memory as it was.
- Cleared aspects keep `STORE`.
- Inferred, not checked in Mesa: whether Turnip's LRZ treats a not-stored depth differently. The
  `BB_TBR_STORE` arm alone shows it.

**The barrier elision is safe (reasoning).**
- Read after read is no hazard.
- An earlier barrier after the last write made the data available. One whose destination held the
  new read's stages and access types also made it visible to them.
- A read the earlier barrier did not cover gets one barrier, widened to the earlier reads. The state
  keeps the union of the stages, so a later write or layout change waits for all the reads.
- Writes are any write access, except attachment writes in `DEPTH_STENCIL_READ_ONLY`,
  `DEPTH_READ_ONLY` and `SHADER_READ_ONLY`. The rasterizer passes the attachment's full mask with
  read-only depth layouts, but those writes cannot happen.
- Case it targets: a read-only depth attachment that the same draws also sample. Before, each such
  draw had two barriers (sampled ↔ attachment access) and therefore its own pass.
- Partial (subresource) transitions are unchanged.

**The ~100 tiny passes: what is known.**
- vs `3cd93830` with ps `528e73bf`/`9686d143` is a sprite shader. Verified from the PC port's shader
  cache SPIR-V (`user/cache/CUSA01159/0x...3cd93830_0_v9.spv`, disassembled with spirv-dis): the VS has
  3 attributes and 2 outputs; each PS has one sampled image (`fs_img0`), one sampler and 2 inputs.
  Inferred: UI or effect sprites.
- What ends each pass is not known yet. Code reading leaves two likely causes:
  1. **A buffer upload per draw.** With `BB_GUEST_IN_PLACE` off (the phone default), V#s larger than
     128 KiB go through `SynchronizeMemory`. nDraw's V# runs from the draw's offset to the end of the
     dynamic VB. Each upload is a `CopyBuffer` that calls `EndRendering` first, and the draw's read
     then needs a barrier.
  2. **A draw that samples its own target** (feedback loop: `BeginRenderingFull` flushes barriers, two
     barriers per draw).
- `BB_TBR_STATS` settles it. Look for "begun again at 960x540: ... (buffer copy N / image barrier N /
  ...)" and "feedback draws N".
- If it is uploads, the fix is to move the copy and its barrier in front of the pass. That needs a
  "pass prologue" in the recording stream (a command buffer submitted before the pass's segment, or
  holding the pass's chunks). Not done here: it touches the ordered host-copy/signal machinery.

**Corrections to the sections above (verified):**
- `MaybeSplit` cuts nothing on the phone. `RecordingThreadCount()` is 1 unless
  `BB_VK_RECORD_THREADS` is set, and `MaybeSplit` returns while there are fewer than 2 workers.
  - So the A/B arm E (`BB_VK_SEGMENT_KB=1024`) is a no-op.
  - Cuts come from direct segments only (`EnterDirectMode`: `CommandBuffer()` callers inside a pass).
    `BB_TBR_STATS` counts them as "cut".
- `ClearImage` (#7's second half) is rare in battle (no dispatches; fast clear elimination only clears
  targets nothing drew into). It is counted ("image clears") instead of folded.
- No `DONT_CARE` store (#6). At record time nothing can prove that no later pass, sample or copy reads
  the attachment: a reopen with `LOAD` after a `DONT_CARE` store would show garbage shadows. A planned
  pass over the whole nDraw list (agent DRAW, ndraw-native-design.md M3) can prove it.
- Not done: `VK_RENDERING_SUSPENDING_BIT`. Turnip disables LRZ across suspend/resume
  (optimize-roadmap-agy.md).

**Phone A/B (Free Battle Osaka, 540p + 512² shadows, cool start, each arm twice in alternating order):**
```
A  BB_GPU_PROFILE=1 BB_FRAME_STATS=1 BB_TBR_STATS=1
B  A + BB_TBR_MERGE=1 BB_TBR_STORE=1 BB_TBR_BARRIER=1
C  A + BB_TBR_MERGE=1          D  A + BB_TBR_STORE=1          E  A + BB_TBR_BARRIER=1
F  B without BB_GPU_PROFILE and BB_TBR_STATS (fps only: the profiler's timestamps serialize the GPU)
```
Compare, from the last two blocks of each arm:
- `TBR:` lines: passes per frame, "begun again", "merged", "stores skipped", "elided".
- `GPU profile:` total ms/frame and the begins per frame of the 512x512, 960x540 and 480x270 labels.
- `GPU stats` / `Frame stats` fps.

Visual checks:
- shadows on characters and ground (no black or missing ground);
- post effects: bloom, DOF, fog;
- motion blur on fast camera turns;
- water;
- HUD and text;
- the first frames after a scene change.

## GPU idle between submissions (2026-12-02 night, agent GPU; built, not run)

**What the logs show (battle, verified from game.log and stat-samples.txt):**
- No thread is saturated: SDLThread 72 %, GpuComm 51–56 %, VkRecorder 36–44 %.
- GpuComm is blocked on host copies 37–69 % of the time, once a frame (the end-of-frame label wait,
  DRAW's lever 2), and on GPU ticks 0 %.
- So the CPU chain from one frame label to the next (decode, then waiting for the recording thread)
  sets the frame time. The GPU gets each frame in one submission at its end and then has 37 ms of work
  in a ~54 ms period.
- Inferred: the idle is mostly a consequence of that chain. Removing the label wait (DRAW) should turn
  the GPU into the limit, and then early submission and GPU-time cuts start to count.

**Added:**
- **`BB_EARLY_SUBMIT=N`** (`Rasterizer::MaybeEarlySubmit`, top of `DrawRecord`): after N draws since
  the last submission, the recorded work goes out. At most `BB_EARLY_SUBMIT_MAX` (default 3) times a
  frame, only where no pass is open or the guest targets changed.
- **"Submit:" line every 5 s with `BB_FRAME_STATS=1`:** game submissions, copy waits, queue-lock waits,
  `vkQueueSubmit` time (max), the presenter's submissions and present time, the recording thread's
  command/ordered-task/idle ms.
- **Timeline events** `QueueSubmitBegin/End`, `RecorderIdleBegin/End`, `EarlySubmit`.
- **`tools/phone/timeline_report.py`** for `BB_TIMELINE` files. It gives the GPU starved time per frame
  and what the threads did meanwhile.

## Buffer-copy pass splits (2026-12-02 night, agent GPU; built, not run)

**Measured (main, `build/phone-logs/20261202-man1`, Osaka, `BB_TBR_STATS=1`):**
- 281 passes/frame: 101 new attachments, 180 begun again.
- Of the 180 begun again, 173 were split by a buffer copy, all at 960x540.

**Cause (from code reading, inferred; the new stats line confirms it):**
- nDraw's V# for the per-frame vertex buffer runs from the draw's vertices to the end of that buffer
  (VB size − stream offset).
- The game writes those pages every frame, so they become hot pages: always CPU-modified,
  re-uploaded on every sync.
- Each sprite draw therefore synced the whole rest of the buffer through the arena: a staging copy
  plus `vkCmdCopyBuffer`, which ends the pass, then a barrier.

**`BB_TBR_HOIST=1`** (`Rasterizer::ResolveVertexBuffers`, `BufferCache::ObtainReadPart`):
- **Scope:** vertex-rate streams of direct draws whose V# is over 128 KiB.
- **Which bytes:** only those the draw's vertex indices can reach.
  - Indexed: the index list (≤ 64k entries) is scanned on the GPU command thread, plus vertexOffset,
    leaving out restart values.
  - Non-indexed: first vertex plus count.
  - Every vertex fetch here is a single attribute at offset 0, at most 16 bytes (GetVertexInputs).
- **Small, CPU-modified, not GPU-written:** a host copy into the stream ring, through `SmallGuestCopy`
  (DRAW's classification and ordering unchanged; DRAW agreed). No transfer command and no barrier,
  so the pass goes on.
  - The ring offset puts the V# base where it would be, at a non-negative offset with the guest
    alignment.
- **Otherwise:** the arena, synchronized for the part alone. Clean static meshes upload nothing.
- **Ordering:**
  - the destination is fresh ring space;
  - the copy is a deferred host copy, done before the submission and before the command buffer's
    label (DRAW: the game rewrites the slot right after it).
- **Not covered:** indirect draws (GPU counts) and instance-rate streams keep the old path.

**`BB_TBR_DEPTHRW=1`:** a draw without depth writes that does not sample the depth image keeps the
writable depth view and layout. Its writes stay off in the dynamic state, so depth-write toggles stop
beginning new passes.

**`BB_TBR_CLEARATT=1`:** a clear of the open pass's attachments (same views, layouts and size) is
`vkCmdClearAttachments` over the whole area inside the pass. That covers the 2.6/frame "clear in
pass"; the draws after it continue the pass.

**More `TBR:` statistics:**
- buffer uploads inside a pass per frame, by binding (vertex, index, shader buffers, indirect, other);
- vertex parts copied to the ring or synced in the arena, and MB/frame no longer synced;
- new passes on the open pass's images (same images, another view or layout);
- clears inside passes.

**The "other" end at libmain+0xb67088:**
- In the 21:38 build, the call sites of `Scheduler::EndRendering()` around that address belong to
  texture_cache.cpp. The call in `TextureCache::RefreshImage` (upload of a CPU-written texture) sits
  0x3fa0 higher, which matches the code added between the two builds.
- Its rate, once a frame, matches the 0.8 MB/frame image upload.
- So, inferred: RefreshImage. It is now labelled "image upload".

## Present stall, breadcrumbs, HOIST fixes (2026-12-03 night, agent GPU; built, not run)

**`BB_PRESENT_UNLOCKED=1`** (vk_instance.cpp, vk_presenter.cpp):
- **The stall:** `vkQueuePresentKHR` ran under `Scheduler::submit_mutex` (one queue for graphics and
  present). In man2 it took 13 ms per frame in menus and 30–50 ms in battle, while the recording
  thread waited 8–41 ms per frame on that lock.
- **Separate queue:** when the graphics family has two or more queues, presents go to queue 1 under
  a lock of their own. The new line `GPU: graphics queue family N has M queues` reports the count.
  - Qualcomm's driver on the X6 reports 3 (docs/devices/poco-x6-vkjson.json).
  - Turnip probably reports 1 (not verified).
- **Shared queue:** the presenter first waits for `present_done` (the blit after the frame, so the
  frame's GPU work too), outside the lock, and then presents under the lock.
  - Inferred: the driver's present waited for the frame on the CPU. If that holds, the call becomes
    short and the lock is held only for it.
- **What to read in the "Submit:" line:**
  - "waited for the frame" (presenter thread, outside the lock);
  - "present" (inside the lock);
  - "queue lock" on the recording thread, which should drop to about 0.
- **Untouched:** pacing (`PacedPresentTime`) does not sleep; it only sets `desiredPresentTime`.
  Swapchain recreation still takes `submit_mutex` (device idle).

**Breadcrumbs** (vk_breadcrumbs.cpp):
- One switch, `DefaultOn`, still true. `BB_BREADCRUMBS=0/1` overrides it.
- Cost: two `vkCmdWriteBufferMarkerAMD` (bottom of pipe) per draw, dispatch and upscaler pass on the
  recording thread, plus a note per draw on the GPU command thread. About 2 × 1,400–2,400 per frame
  in battle; man2 noted 7.2 M markers. On Turnip each is an event write in the draw stream, replayed
  per bin in GMEM mode.
- The app (CrashReport / GameActivity) now turns them on for the run after one that left a GPU stall
  note.
- Proposal: `DefaultOn = false`, so normal play goes without them and hangs still get them on the
  next run.

**BB_TBR_HOIST fixes** (agy §2.B):
- **Ring wrap:** a reservation below `lo` (just after the stream ring wrapped) advanced the ring past
  `lo` once (at most 16 MB, rare) and reserved again. It no longer falls back to the splitting path.
  - Rebasing vertexOffset instead was not done: it would change `gl_VertexIndex` for shaders that
    read the vertex ID.
- **Instance-rate streams:** now bound from their part too: elements firstInstance … firstInstance +
  (instances − 1)/divisor, or firstInstance alone for divisor 0.
- **Element size:** taken from the attribute's format, at least 16 bytes (a 32-byte format is
  covered).

**Menu route** (tools/phone/menu_check.py, app_bench.sh):
- The menu step classifies each screenshot, then presses one step toward 自由合戦 and looks again.
- It recognises the six entries from their five small columns (ring order), and the ネットバサラ屋
  info page from its light panel.
- Leave-one-out on the 52 saved screenshots: 52 right. 126 perturbed copies (shifts, brightness, a
  light ray): all right.
- References are in build/phone-ref (game imagery, not in git).

## Menu at 16 fps, the present on Turnip, STORE/BARRIER (2026-12-03, agent GPU; built, not run)

**Menu route at a low frame rate** (tools/phone/menu_check.py `drive`, app_bench.sh):
- **Why t5-unlock failed (verified, game.log):** every 0.25 s press was held for 5 frames (Stall lines
  between the pad file's press and its release). In the arms that passed, presses were held for 2–4
  frames. All 12 presses alternated right, left, right … around 自由合戦 (戦国創世・極 ↔ ギャラリー).
- **Mechanism (inferred):** two steps per press. The game steps about 3.8 ticks per frame at 16 fps
  (perf log: "step 3.79, limit 4"), so 5 frames held reach the menu's auto-repeat.
- **The driver:**
  - It acts only after two looks in a row see the same entry.
  - Each press is a single press, checked on the next settled look:
    - two or more steps: the next press is 0.04 s shorter and the wait after it 1 s longer;
    - no move: one more look after a pause, then the next press is 0.04 s longer.
  - Presses start at 0.12 s, between 0.07 and 0.40 s. MENU_TIMEOUT stays 150 s.
- **Offline test:** `menu_check.py simulate` runs a model of the menu (inferred, not measured).
  - The model: pad.txt is read once per frame; repeat delay 12–30 ticks; turns of 0.4–1.5 s
    (longer at low fps); mid-turn looks; misreads; the info page.
  - The driver reached 自由合戦 in 5000/5000, 4999/5000 and 5000/5000 runs.
  - The old loop reached it in 94 %, 98 % and 80 % (the last in a t5-unlock-like case).
- **Replay on the saved t5-unlock screenshots:** the driver sees both overshoots and shortens the press
  to 0.08 s, then 0.07 s.

**The present in the menu (t5-unlock, verified from the "Submit:" lines):**
- With BB_PRESENT_UNLOCKED=1 and one queue (Turnip), the presenter waits for `present_done` (the blit
  after the frame) before vkQueuePresentKHR. That wait takes 1.3–4.7 ms per frame.
- The present itself then takes 53–60 ms per frame. So the GPU has finished the frame before the
  present starts, and the present waits for something outside our GPU work.
- The recording thread waits 50–56 ms per frame for work, and the game waits for its flip. The menu's
  16 fps is set by this call, not by the GPU or the CPU.
- At 30 fps (title) the present takes 10–14 ms; in battle at about 20 fps, about 40 ms. The present
  absorbs whatever is left of the frame.
- **Candidates (inferred, not yet told apart):**
  - BufferQueue's producer throttle in queueBuffer (the Vulkan loader connects as the EGL API, which
    waits for the previous buffer's fence);
  - the compositor holding buffers (desiredPresentTime pacing, FIFO);
  - the driver's release-image submission sitting behind work queued on the one queue.
- **New measurements (BB_FRAME_STATS, a "Present:" line every 5 s):**
  - vkAcquireNextImageKHR time.
  - The share of presents that began with the game's submitted GPU work unfinished, and of those the
    share that returned only after it finished. If that share is near 100 %, the present waits for
    the queue to drain.
  - VK_GOOGLE_display_timing, for paced frames:
    - how long after the desired time, and after the earliest possible time, each frame was shown;
    - presentMargin, i.e. how long after the GPU finished the frame the compositor latched it;
    - the interval between frames shown;
    - whether each frame was shown before or after its own present call returned. If it was shown
      before, the present waits for the display.
- **A/B arms (menu, BB_FRAME_STATS=1):**
  - base (with BB_PRESENT_UNLOCKED=1);
  - B4S_PACE=0 (no desiredPresentTime);
  - B4S_PRESENT_MODE=mailbox;
  - B4S_FRAME_CAP=0.
  - If one arm cuts the present to a few ms and lifts the menu above 16 fps, it names the cause.

**STORE and BARRIER never fired (20261203-m-all):**
- **STORE (code):** DEPTHRW takes all of its cases. STORE only acts on read-only depth layouts.
  - With DEPTHRW on, every depth attachment that is not sampled keeps the writable layout. Battle
    samples no depth that is also attached ("feedback draws" counts colour only).
  - STORE_OP_NONE cannot be used on a writable pass: the store op is fixed when the pass begins, and
    a later draw may write depth.
  - The two are alternatives. Keep DEPTHRW.
- **BARRIER:** "elided 0.0, widened 0.0" means the case it handles (same layout, only reads, whole
  image) does not occur.
  - The 4.6 passes per frame begun again after an image barrier come from other kinds: after a
    write, a layout change, or a partial subresource range (that branch is not elided).
  - New stats line: "TBR: image barriers ending a pass per frame", split into after a write / layout
    change / part of an image / reads in one layout, with the most frequent layout pairs.
  - If they are hazards, the fix is to transition the images before the pass begins. That needs to
    know what the pass will sample (DRAW's planned passes).

## The recording thread's guest copies, and HOIST on the GPU thread (2026-12-03, agent GPU; built, not run)

**What a copy costs (code; cost per copy inferred):**
- SmallGuestCopy puts a closure into the ordered chunk, and NoteHostCopySource takes a mutex and
  hashes the granules on the GPU command thread.
- On the recording thread the closure runs CopySparseMemory: a memcpy into the stream ring or a staging
  block. Both are write-combined memory: VMA picks HOST_ACCESS_SEQUENTIAL_WRITE, so not cached.
- Each copy then publishes `host_copies_done`: a store-release with BB_REC_NOTIFY, seq_cst without it.
- The 2026-11-25 profile put the stall on ordering against the previous copy's write-combined stores.
  That points at the write-combined destination plus a release per copy, not at the memcpy.
- 15–21k copies per frame at about 1–1.4 µs each give the 20–25 ms of "ordered tasks". The label then
  waits for them ("blocked: host copies" 17–41 %).

**Levers, cheapest first:**
1. **The copy threads, no build:** `BB_TOGGLE_FILE=<file>` holding `524288` (re-read every 250 ms, so it
   can be switched during one battle).
   - Small copies go to the copy threads in batches (256 copies or 512 KiB per wakeup) instead of the
     recording thread.
   - Order is kept: the submission's ordered task waits for them (BbCopy::WaitAsync), labels wait in
     WaitHostCopies, and WRITE_DATA/DMA check the noted sources.
   - Expected (inferred): "ordered tasks" falls by the copies' ~20 ms. The waits move to
     "copies waited" and "blocked: copy threads".
2. **Cached ring, no build:** `B4S_STAGING_CACHED=1` puts the stream ring and the staging in cached,
   coherent memory.
   - The copies then write cached lines, with no write-combined stores to drain.
   - The GPU reads that memory through IO coherency (snooped). Small per-frame data; the cost to the GPU is
     unknown.
   - New in 303b1c48:
     - a line `B4S: Stream memory: ...` / `HostUncached memory: ...` says which memory the rings
       got;
     - with no cached coherent type, it falls back to the old memory and says so (it used to
       assert).
3. **`BB_REC_COPYFENCE=1`** (with BB_REC_NOTIFY):
   - Each copy publishes after a load fence (`dmb ishld`), with a plain store instead of a
     store-release.
   - The waiter only needs the copy's reads of guest memory done; the submission, later on the same
     thread, makes the stores visible to the GPU.
   - Formally this ordering is outside the C++ model. In practice it holds on ARMv8 and x86.
4. **Fewer copies (not done; needs the new "guest copies" line first):**
   - Within one guest submission (reset at labels and CP writes), reuse or copy ahead the HOIST
     vertex parts of one V#.
   - For the constants, DRAW's native path.

**HOIST and the GPU thread (code):**
- DrawVertexRange read every indexed draw's index list (up to 64k indices) before checking whether any
  binding needed it, so static meshes in the arena were scanned for nothing.
- Each hoisted stream also adds a host copy (closure, mutex, hash) on that thread.
- Now (303b1c48):
  - the list is read only for a vertex-rate V# the CPU has written; clean V#s bind as before HOIST;
  - the scan is branch-free (vectorized min/max).
- Inferred: it reverses most of the 14.9 → 18.7 µs/draw, unless that was thermal (main's control run
  tells).

**New stats line (BB_TBR_STATS):** "TBR: guest copies per frame", with:
- count and MB;
- the share into the stream ring, and of that BB_TBR_HOIST's vertex parts;
- the share into staging;
- the split by binding (vertex, index, shader buffers, indirect, other).

## The copy pool on the GPU thread; toggles' cost per draw; tiny copies (2026-12-03, agent GPU; built, not run)

**Cycles, not µs (verified from the logs):** GPU-thread µs/draw follows the big cores' cap. In
battle, µs/draw × the cap gives:

| run | cycles per draw |
|---|---|
| m-ctl (light env, 2352 MHz) | 36.2k |
| d7-copies, mask 0 (all toggles, 2054 MHz) | 34.5k |
| d7-copies, mask 524288 (all toggles, 2054 MHz) | 38.3k |

- So the toggles together cost no GPU-thread time. The 16.8 vs 15.4 µs/draw gap is the 2.05 vs
  2.35 GHz cap.
- The pool costs about 11 % more cycles per draw (within one session, so a fair comparison).

**Why the pool adds GPU-thread time (code):**
- WaitAsync runs the waiting thread's own batch (up to 256 copies) on that thread.
- WaitAll helps with queued batches.
- So at each label the GPU command thread does copies itself: CPU time counted per draw, in place of
  blocked time (host copies 17.4 % → 2.1 %).
- The thread is now idle 26 % of the frame (16.8 % before). It waits for the game's next submission.

**What the frame now is (inferred from d7-copies):** decode about 23 ms → one end-of-frame submission →
the GPU about 28 ms (the presenter's "waited for the frame") → present about 19 ms. The GPU starts a frame
only once it is decoded (the profile's 24.9 ms of "GPU idle between submissions").

- The recording thread is free now (idle 24 ms), so BB_EARLY_SUBMIT should pay.
- But the present on Turnip (one queue) returns only after the work queued before it has finished
  (verified: 100 % of presents that began with work queued). It does that under submit_mutex, so an
  early submit that meets a present waits for it (es150: queue lock 2.6 → 7.7 ms).
- The new Present line splits the present's time with and without queued work.

**New (4d8fd8e6):**
- **`BB_COPY_INLINE=<bytes>`:** copies up to that size run when the draw is decoded. No closure, no
  batch, no source note, nothing for a label to wait for: a decode-time snapshot like
  BB_DECODE_COPIES, but only for small copies. Larger copies keep the label's back-pressure. For the
  ~6k shader-buffer copies per frame (about 200 B each) and the index copies, use 1024.
- **`BB_COPY_BATCH=<copies>`** (default 256): smaller batches start the copy threads sooner, so less is
  left for the GPU thread at the label.
- **`BB_SECTIONS=1`** now times the GPU command thread without the draw pipe. A line "Sections (GPU
  command thread, us per draw, inclusive)" covers draw, bind, buffers, textures, begin render, vertex,
  index, ObtainBuffer, vertex parts (HOIST), guest copy, copy wait…, plus what the waiting thread ran
  itself.
- The TBR counters check a plain flag (no guard load-acquire per call).
- Copy-ahead coalescing of tiny copies across draws is not done. It needs reset rules at every CP
  write and label; BB_COPY_INLINE removes the same queue items more simply.

## Depth-bias floor on shadow targets only; image memory reuse (2026-12-03, agent GPU; built, not run)

**B4S_FLOOR_BIAS (vk_rasterizer.cpp, UpdateDepthStencilState):**
- **New default, `shadow`:** the enforced floor (constant 8, slope 4) goes to depth-only passes, and to
  depth-writing passes into a square depth target: the 512² shadow maps, including the character casters
  that keep a colour target bound.
  - Main-view passes (960x540, 1920x1080) keep the guest's own offset. With the floor, they and their
    later EQUAL/LEQUAL passes, which drew without it, flickered (grass, the battle preparation screen;
    LIFT's diagnosis, gone with `depthonly` on dev8).
  - A line "depth bias floor on a WxH depth target with a colour target bound" names each square
    target that took the floor through a colour-bound pass.
- **Opt-outs:**
  - `depthonly`: dev8, confirmed on the phone; the colour-bound casters lose the floor.
  - `all`: the old behaviour.
- **Acne:** shadow maps keep the floor as before, so shadow acne should not come back (inferred; check
  on the phone).

**BB_IMAGE_REUSE_MB=<MB> / BB_IMAGE_REUSE_S=<s> (default off / 20 s; image.cpp UniqueImage):**
- The memory of a freed image that has memory of its own (BB_VMA_DEDICATED_MB, 4 MB and up) is
  parked instead of being freed.
- A new image of the same memory type, and of the same size or up to a quarter smaller, is bound to
  it. The image is made unbound, and its memory is taken without the link to one image, so it can be
  bound to another later.
- An image whose driver requires a dedicated allocation takes the usual path.
- The texture collector frees memory parked longer than BB_IMAGE_REUSE_S. When the pool is full, the
  oldest memory goes first.
- **Proof line every 5 s (BB_FRAME_STATS):** "Image memory reuse":
  - how many images took parked memory (MB, %), and how many got new memory;
  - what is parked now;
  - what was freed after the timeout or for room;
  - all new device memory in the window (VMA blocks too).
- **Why:** on KGSL the kernel allocates, zeroes and maps new memory: 54 of 57 ms of image creation at a
  battle start was kernel time (dev8 frame gap).
- Images under 4 MB come out of 64 MB VMA blocks. A new block costs the same kernel work.
  `BB_VMA_DEDICATED_MB=1` puts those images on the reusable path too.

## The present on Turnip: the swapchain was recreated every frame (2026-12-03, agent PRESENT; built, not run)

**Mechanism.** "Verified" means read in the source or seen in a log; "inferred" means not checked.

1. **Our swapchain uses preTransform IDENTITY** (verified, code). `SetSurfaceProperties` picks identity
   whenever the surface lists it, and Android's loader lists every transform (`kSupportedTransforms`).
2. **The window's transform hint is ROTATE_90** (verified, logcat 20261201-A). The panel is portrait
   (1220x2712) and the game runs in landscape. Our SurfaceView's BLAST layer logged "transformHint is
   updated from 4 to 0" when the run ended.
3. **Android answers VK_SUBOPTIMAL_KHR to every present** (verified, AOSP `android16-release`,
   `vulkan/libvulkan/swapchain.cpp`, `PresentOneSwapchain`).
   - After queueBuffer, the loader compares the swapchain's `pre_transform` with
     `NATIVE_WINDOW_TRANSFORM_HINT`. It returns SUBOPTIMAL whenever they differ, not only when the hint
     changes.
   - It orphans the swapchain only on errors, not on SUBOPTIMAL, so the swapchain stays usable.
4. **We recreated the swapchain after each present** (verified, code).
   - `Swapchain::Present` sets `needs_recreation`, so `Presenter::Present` calls
     `swapchain.Recreate()`.
   - This runs under `Scheduler::submit_mutex`, inside the time the "Submit:"/"Present:" lines count as
     "present".
5. **What one recreation does** (verified, code and loader source):
   - `Destroy`: `vkDeviceWaitIdle`, which waits for everything queued, the game's next frame included.
   - `vkCreateSwapchainKHR` with oldSwapchain. The surface was used before, so the loader disconnects
     and reconnects the BufferQueue, which frees its buffers. It then dequeues all 4 buffers, which
     gralloc allocates again. For each one it calls `vkCreateImage` with `VkNativeBufferANDROID` (Turnip
     imports the dma-buf into KGSL), and then it cancels the buffers.
   - `vkDestroySwapchainKHR` of the old swapchain destroys its 4 images.
   - New image views and semaphores, and `ResetPacing`.
6. **It happened every frame** (verified for the 2026-12-01 build, logcat 20261201-A).
   - Our process logged one `BufferQueueProducer ... disconnect: api 1` per frame: 30 per second at
     30 fps, fewer when fps dropped.
   - Only the loader's `CreateSwapchainKHR` disconnects a used surface. Our code never calls it.
   - The disconnects stopped 7 ms after the hint turned 0.
   - For the 2026-12-03 builds this is inferred: the code is unchanged, and there is no logcat.
7. **What it explains** (inferred from the code; it fits every number):
   - "100 % of presents that began with work unfinished returned after it finished": the device idle.
   - The recording thread's queue lock is about equal to the present: t5-base lock 52–59 ms against a
     present of 55–62 ms; d12 32.8 ms of 47.8 ms. The recreation holds `submit_mutex`.
   - **VK_GOOGLE_display_timing reported 0 frames** (verified, loader source). The loader reports a
     swapchain's timings only after 5 presents on it (`MIN_NUM_FRAMES_AGO`), and no swapchain had more
     than one.
   - **Frame pacing (B4S_PACE) never acted** (verified, code). `Create` resets it, so every present asked
     for "now − half a refresh".
   - With BB_PRESENT_UNLOCKED=1 the GPU wait moved out ("waited for the frame"). The rest of the
     recreation stayed: about 15 ms a frame in battle (d7-copies) and 58 ms in the menu (t5-unlock).
   - Why the menu's recreation is slower is not known. Candidates (inferred): gralloc allocation, or
     dequeues waiting while SurfaceFlinger still holds the old buffers. The new line splits the time.
8. **The stock Qualcomm driver goes through the same loader**, so it recreates every frame too
   (inferred).

**The driver is not the cause** (verified from Mesa source at the bundled commit `6384fd6037`, Vauzi
v4.6). The `.so` is stripped, so any patches Vauzi added on top are not checked.
- **Release image:** the loader calls `vkQueueSignalReleaseImageANDROID`, which is
  `vk_common_QueueSignalReleaseImageANDROID` in `vk_android.c`.
  - It makes one empty `vkQueueSubmit2` that waits on our semaphore and signals a semaphore that can be
    exported as a SYNC_FD. Then it calls `vkGetSemaphoreFdKHR`.
  - There is no `vkQueueWaitIdle` fallback in this version. With no wait semaphore it returns -1.
- **KGSL** (`tu_knl_kgsl.cc`):
  - An empty submission makes no ioctl: it merges its waits with the queue's last timestamp.
  - The export turns that timestamp into a sync file (`IOCTL_KGSL_TIMESTAMP_EVENT`,
    `KGSL_TIMESTAMP_EVENT_FENCE`). Nothing waits on the CPU.
  - The device submit mode is DEFERRED (emulated timelines), so `GetSemaphoreFdKHR` does not wait for
    pending work either. Mesa main (cc47bb0b, 2026-12-03) has the same path.
- **Extensions:**
  - `VK_KHR_external_semaphore_fd` is exposed, and the KGSL sync type imports and exports sync files.
  - present_id and present_wait are exposed only with a Mesa WSI platform (`TU_USE_WSI_PLATFORM`), not
    on Android. The Android loader's swapchain has no present_wait either. So neither can be used.
- **The one CPU wait left in vkQueuePresentKHR is BufferQueue's** (verified, AOSP
  `BufferQueueProducer::queueBuffer`).
  - The loader connects as `NATIVE_WINDOW_API_EGL`. queueBuffer then waits for the previous queued
    buffer's fence ("Throttling EGL Production"), unless the flag `bq_producer_throttles_only_async_mode`
    is on.
  - That fence is the previous present's release fence: the work queued before the previous present.
- **No Turnip patch is needed**, and no build was made.

**Changes (all off by default):**
1. **`BB_PRESENT_SUBOPTIMAL=keep`** (vk_swapchain.cpp, `Swapchain::Present`): VK_SUBOPTIMAL_KHR counts as
   success, so the swapchain is kept.
   - A size change (the window against the swapchain), VK_ERROR_OUT_OF_DATE_KHR and a lost surface still
     recreate it.
   - The compositor rotates our buffer, as before.
   - Each run prints one line: "B4S: vkQueuePresentKHR returned VK_SUBOPTIMAL_KHR: swapchain preTransform
     Identity, window transform Rotate90 …".
   - Side effects: pacing (B4S_PACE) works for the first time, and the display-timing part of the
     "Present:" line fills in.
2. **`BB_PRESENT_UNLOCKED=2`** (vk_presenter.cpp):
   - Under the lock, at each present, it notes the ticks submitted so far by the draw, present and flip
     schedulers. All three submit under `submit_mutex`, so these come just before the release
     submission.
   - Before the next present, it waits for those ticks outside the lock. BufferQueue's throttle inside
     the present then finds that fence signalled.
   - `=1` waits for this frame's blit instead. That is one frame more than the throttle needs, and it
     ends the CPU/GPU overlap.
   - With a present queue of its own (the stock driver), nothing changes.
3. **The "Present:" line** (BB_FRAME_STATS), after acquire:
   - `vkQueuePresentKHR` time per frame, without the recreation (and its max);
   - VK_SUBOPTIMAL_KHR as a % of presents, and whether the swapchain was kept or recreated;
   - recreations per frame and their ms: device idle, `vkCreateSwapchainKHR`, the old swapchain's
     destroy;
   - BB_PRESENT_UNLOCKED=2's wait.
   - The "Submit:" line's "present" still includes the recreation.

**Phone A/B** (menu first, then stage select and battle; `BB_FRAME_STATS=1`):

| arm | env | expected |
|---|---|---|
| A | `BB_PRESENT_UNLOCKED=1` (t5-unlock) | SUBOPTIMAL 100 % (recreated); recreated 1.00/frame; recreation ms ≈ present − vkQueuePresentKHR |
| B | A + `BB_PRESENT_SUBOPTIMAL=keep` | SUBOPTIMAL 100 % (kept); recreated 0.00/frame; vkQueuePresentKHR a few ms; menu at the 30 fps cap; queue lock near 0; frames shown > 0 |
| C | `BB_PRESENT_SUBOPTIMAL=keep` + `BB_PRESENT_UNLOCKED=2` | vkQueuePresentKHR under 1 ms; the wait moves to "waited outside the lock"; battle fps ≥ B |
| D | `BB_PRESENT_SUBOPTIMAL=keep` alone | BufferQueue's throttle under the lock: vkQueuePresentKHR and queue lock show it |
| E | C + `B4S_PACE=0` | whether the pacing that now works costs anything (acquire, frames shown) |

**Follow-ups:**
- Make `keep` the default once B confirms it.
- **Pre-rotation:** preTransform = currentTransform, with the swapchain's width and height swapped.
  - The presenter's blit would have to be drawn rotated, since vkCmdBlitImage cannot rotate, and the
    overlay too.
  - It saves the compositor's rotation. That is done either by the display hardware or by SurfaceFlinger
    on this same GPU, and which one is unknown here. `dumpsys SurfaceFlinger` shows our layer's
    composition type.
