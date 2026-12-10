# A native B4S renderer: the shadPS4 path audited, the target, the milestones, and milestone 1 (2026-12-10, agent NATIVE)

**Question (owner).** The game should run natively, without shadPS4. Today every frame goes through shadPS4's video
core, inherited through krixsan's PC port (`runtime/gpu/`, summary in `docs/renderer-vs-shadps4.md`). What of it still
runs per frame, with nDraw's `=mesh` on and off, and what does it cost? What should replace each part, in which
order, behind which switches, and how is each step proven on a phone? And what is the first step, built now?

**Status.** This document (deliverable 1) and milestone 1, `B4S_SELECT_MEMO` (deliverable 2): built on rn4qsla, 0 new
warnings, offline tests passed, **not run on a phone**. Everything new is behind the switch, default off.

Marks: **measured** = a phone log (`build/phone-logs/*` on the main PC, tester logs in `F:\log sumeragi\tester`, both
outside git); **verified** = read in our code or checked by a test; **inferred** = estimated, not checked to the end.

## 0. In short

- **Where the CPU goes (measured).** Per draw, the renderer's threads together cost 38-52 µs of CPU on the phones we
  have logs for (the `CPU per frame` line's "renderer threads"): the GPU command thread (`shadPS4:GpuComm`) 15-25 µs,
  the Vulkan recording thread (`bb:VkRecorder`) 8-21 µs, the copy threads 2-6 µs, and on presets with draw-preparation
  workers another 8-12 µs on those. A battle frame has 900-1,600 draws. On a phone with two fast cores (Helio G99) the
  GPU command thread spent 22-25 ms of CPU per frame and **waited 20-49 ms per frame for a core** (§1.3).
- **What `=mesh` changed (measured, verified).** The game's executor and Gnmx are replaced for ~95 % of draws, but
  every layer below them is still shadPS4: register replay, pipeline selection from registers, sharps read from
  guest memory, the buffer and texture caches, the descriptor pushes, the closure recorder. On the weak phones the
  `=mesh` fast path does not even run: on 2-fast-core phones and on the Ringan presets the app turns the
  draw-preparation workers off (`BB_PREP_WORKERS=0`), and without them every native draw takes the slowest path
  (G99 tester log, 2026-12-10: "identity 0.0, prepared 0.0, not prepared 100 %", §1.3).
- **Target (§3).** nDraw objects → native draw records built on the render threads → a native recorder whose every
  per-draw lookup is keyed by object identity → Vulkan. shadPS4's GCN→SPIR-V translator, its tiling/format code and
  the B4S-specific presenter, swapchain and scheduler stay, as libraries or as they are; the command processor stays
  only for the frame's skeleton (labels, flips, waits).
- **Milestone 1, built (§6): `B4S_SELECT_MEMO`**, the graphics pipeline chosen by the identity of everything the
  selection reads, for every draw the workers did not prepare. It is the worker-free fast path the weak phones lack:
  it removes the register-driven key derivation (runtime info, specialization, permutation search, 300-byte key hash)
  from the per-draw path for PM4 draws and `=mesh` draws alike, and it makes the draw-preparation machinery optional.
  Expected −2.5 to −4 µs per unprepared draw: −3 to −4 ms of GPU-command-thread CPU per frame on the Poco X6's light
  presets, −4 to −7 ms on 2-fast-core phones (inferred). Exactness is shown offline against the real
  `StageSpecialization`; `B4S_SELECT_MEMO=check` proves it on the phone before any arm draws with it.

## 1. Where a battle frame's CPU goes today (measured)

### 1.1 Sources

| Phone | Log | Setup |
|---|---|---|
| Poco X6 (4× A78 2.4 GHz + 4× A55, Adreno 710, Turnip) | `20261210-dev7-fpsauto0` (Seimbang, 60 limit), `20261207-pb-sr-*` (Super Ringan, 60 limit, workers on/off), `20261206-t23-sec` (`BB_SECTIONS=1`), `20261206-d20-mesh2` (`=mesh`) | battle_bench, Osaka |
| realme RMX3867 (MT6877V: 2× A78 2.6 GHz + 6× A55, Mali-G68 MC4, PanVK faux123 v1.1.9) | tester, `F:\log sumeragi\tester\Mali-G68 MC4 - realme RMX3867 (MT6877V)\b4s-log-1.1.0-20261210-062505.zip` | 1.1.0, Super Ringan, wide 800x360, stats off: only the ADPF "busy per frame" lines |
| Infinix X6853 (Helio G99: 2× A76 2.2 GHz + 6× A55, Mali-G57 MC2, PanVK faux123 v1.1.9) | tester, `up-082536/game.log` (from the coordinator), 2026-12-10 | 1.1.0, Super Ringan, no shadows, 60 cap, `B4S_NDRAW_NATIVE=mesh`, `BB_FRAME_STATS=1`, 14 min |

### 1.2 Poco X6 (measured)

`CPU per frame` lines (ms on a CPU + ms waiting for one, per presented frame):

| Run | fps | draws | GPU command thread | recorder | copies | draw prep (5 threads) | renderer threads |
|---|---|---|---|---|---|---|---|
| Seimbang, 60 limit, workers on (`dev7-fpsauto0`) | 24-33 | 940-1,400 | 17-22 + 3-8 (15.6-18.1 µs/draw) | 12.5-14.6 + 6-11 (10.4-13.3 µs/draw) | 5-6 (4.3-5.3 µs/draw) | 11-12 + 28-44 (8.1-12.5 µs/draw) | 38-49 µs/draw |
| Super Ringan, 60 limit, workers on (`pb-sr-base`) | 41-44 | 1,195 | 15.0-15.4 (12.5-12.8 µs/draw) | 9.6-10.4 (8.1-8.7) | 2.8-3.0 (2.4-2.5) | 9-11 (7.6-9.1) | 31-32 µs/draw |
| Super Ringan, 60 limit, `BB_PREP_WORKERS=0` (`pb-sr-prep0`) | 42-46 | 1,195 | 17.6-18.0 (14.7-15.0 µs/draw) | 9.7-10.0 (8.1-8.4) | 2.6-2.8 (2.2-2.3) | - | 25.0-25.7 µs/draw |

- Without workers the GPU command thread pays **+2.2 µs per draw over all draws**, i.e. about +2.9 µs on each draw the
  workers would have prepared (they served ~75 %): the selection the worker did off the thread.
- With workers, ~22-26 % of PM4 draws are still unprepared ("worker not there yet", `PM4 draws:` line).

The GPU command thread's draw, by part (`BB_SECTIONS=1`, `t23-sec`, 2,054 MHz, before stream reuse was the default;
inclusive wall µs/draw): draw 11.37 = render state 0.34, **bind 5.61** (buffers 3.61, of it stream copy 2.52; textures
1.52), begin render 0.53, **vertex 1.66**, index 0.28, emit vertex 0.33, dynamic 0.58, descriptors 0.67, kick 0.66;
**select 1.88**; decode outside the draws ~1. Stream reuse (now the default) took most of "stream copy": 14.9 → 12.2
µs/draw (cpu-per-draw-plan.md §1.1).

`select` is an average over prepared and unprepared draws. With ~75 % prepared at ~1.0-1.3 µs (TryPreparedPipeline:
the SRT walk, the compare of the flattened user data, the key lookup with the worker's hash), an unprepared selection
costs **~3.3-4.2 µs** (inferred), which matches the +2.9 µs per draw above.

### 1.3 realme RMX3867 and Infinix G99: two fast cores (measured)

**realme (ADPF "busy per frame", CPU time, 10-14 fps in battle):** GpuComm 18-44 ms (mostly 22-30), bb:VkRecorder 24-47 ms, main
15-21 ms, rendering 1-2 ms. The three threads need 60-110 ms of CPU per frame on two fast cores. The draw count is not
in the log (stats off).

**Infinix G99 with `=mesh`:**

| | per frame |
|---|---|
| fps | 10-14 (worst frames 130-190 ms) |
| draws | 900-1,000 (570-950 native, 45-56 left to the executor in 13-14 runs) |
| GPU command thread | **21.6-25.2 ms on a CPU + 20-49 ms waiting for one** (22-25 µs/draw CPU) |
| recorder | 14.5-20.9 ms on a CPU + 21-48 ms waiting; its wall time is mostly `vkQueueSubmit`: **70-80 ms per frame** inside PanVK ("ordered tasks: submissions 70-80 ms") |
| copies | 5-6 ms (5.3-6.1 µs/draw) |
| game main / jobs / sound | 14.5-19.7 / 27-35 / 41-62 ms on a CPU, each waiting as long again |
| all threads | 149-195 ms on a CPU, 135-331 ms waiting: ~2.0 cores busy, 1.7-3.4 waiting |
| Frame stats | GPU thread 21.5-25 µs/draw, idle 2-8 %, blocked on GPU ticks 23-67 % |
| Native draw paths | **identity 0, prepared 0, not prepared 100 %** ("no prepared draw"), 33-62 µs/draw wall |
| thread placement | "few fast cores (2 ...): ... pools as on 8 unpinned CPUs: BB_COPY_THREADS=2, **BB_PREP_WORKERS=0** (set)" |

What this says:
- The phone is short of fast cores before it is short of anything else: every frame thread waits about as long for a
  core as it runs. CPU taken off the GPU command thread shortens everybody's wait.
- The GPU is also full (`vkQueueSubmit` blocks 70-80 ms a frame, GPU ticks 23-67 %): fewer CPU µs will not
  translate one to one into fps there. They do translate into less heat and less waiting for the game's main thread.
- `=mesh` ran clean (14 min, 0 bad markers, rings never grew, every run built), but without workers its draws are all
  "not prepared": the slowest of its paths. A G99 PM4 run of the same session does not exist; cpu-per-draw-plan.md
  quotes 33-50 µs/draw for a G99 on PM4 (not a same-session A/B).

**The options for these phones (weighed, inferred):**
- *Draw-preparation workers on the little cores for nDraw.* Draw preparation costs the X6 8-12 µs of CPU per draw
  (scanner and workers, A78/A55 mix); on six A55s that already run the game's job threads (27-35 ms of CPU a frame, waiting as long again) and its
  sound (41-62 ms), another 15-30 ms of CPU a frame would queue behind them, and late workers stop paying (the X6's
  A55 lanes were not ready for 8.7-9.6 % of draws). Unlikely to pay here.
- *A worker-free fast path:* milestone 1 (§6). It does the worker's job, selecting the pipeline, by identity on the GPU
  command thread at about a prepared draw's cost, for PM4 and native draws.
- *The recorder.* The largest thread on both Mali phones, but on the G99 its wall time is `vkQueueSubmit` blocking on a
  full GPU (70-80 ms a frame); its CPU part (14-21 ms, 15-21 µs/draw) is mostly driver work per draw (push descriptors,
  push constants, dynamic state). It shrinks with N3's descriptor model (no push descriptors, CBs by dynamic offset)
  and N8's parallel recording, not with a quick change now.

## 2. Inventory: shadPS4 code on the per-frame path

"Off" = the default PM4 path; "mesh" = `B4S_NDRAW_NATIVE=mesh`. Costs per draw are the Poco X6's unless marked.

| # | Component (files) | Thread | Per frame, off | Per frame, mesh | Cost (mark) |
|---|---|---|---|---|---|
| 0 | *Not shadPS4, for context:* the game's executor 0xdbf170 and the Gnmx LCUE writing PM4 (recompiled game code) | `rendering`, `renderingSub` ×2 | every draw | 45-56 draws/frame in 13-16 runs; the rest built by the walk (`bbport_ndraw_walk.h`) | executor ~2.4 µs/draw (feasibility §4, inferred); walk 3.2 µs/draw X6 (4.9 ms/frame), 5.8-7.6 µs/draw G99 (5.5-7.2 ms/frame) (measured) |
| 1 | **PM4 command processor** (`amdgpu/liverpool.cpp`: ProcessGraphics, ApplyGraphicsRegisterPacket, the register checksum chain, labels, flips, WAIT_REG_MEM) | GpuComm | ~48 packets / 197 dwords per draw | native runs: 28-31 packets / 117-145 dwords per draw, still applied packet by packet; the executor's runs as before | ~1-1.2 µs/draw outside the draws (sections, measured) |
| 2 | **Executor-only draws** (type-4 clears, type-5 references, border-colour samplers, GS) | GpuComm via #1 | all | clears ~10, references and other ~40-45 per frame; border colour 0 at Osaka and in the G99 log; GS none in battle | same per-draw cost as any draw; they also split native runs (13-16 runs/frame) (measured) |
| 3 | **Draw preparation** (`vk_draw_prep.cpp`: DrawScan replays registers per buffer; DrawPrep workers select pipelines ahead) | bb:DrawScan, bb:DrawPrep0-3 | prepares ~75 % of draws; **off on Ringan/Super/Ultra Ringan and on 2-fast-core phones** | lanes, little cores (§21.2); not ready 8.7-9.6 %; off where `BB_PREP_WORKERS=0` | 8-12 µs/draw of CPU when on (9-12 ms/frame, plus 20-44 ms waiting) (measured) |
| 4 | **Pipeline selection** (`vk_pipeline_cache.cpp`: TryPreparedPipeline; RefreshGraphicsKey → BuildRuntimeInfo, RefreshFlatBuf (SRT walk), StageSpecialization (every sharp, the fetch-shader parse), permutation search, the 300-byte key's hash and lookup) | GpuComm | every draw | every native draw (slot layout: `SelectSlotPipeline`) | prepared ~1.0-1.3 µs, unprepared ~3.3-4.2 µs (inferred from select 1.88 avg); 25 % of draws unprepared with workers, 100 % without (measured) |
| 5 | **Shader recompiler and program cache** (`shader_recompiler/`, GetProgram, CompileModule; async pipelines `BB_ASYNC_PIPELINES`, on) | GpuComm on a miss, compile workers | only new programs/permutations/pipelines | + slot-layout permutations (stored since §21.1) | battle: 0.1-4.6 compile hitches/min; a fresh cache 5.5-8.3/min on the X6 (optimize-plan §2.5, measured); warm-up 1.0-2.4 s median |
| 6 | **Buffer cache** (`buffer_cache.cpp`): BindBuffers (~10 CBs/draw: ClampRangeSize, ObtainBuffer's stream path with the reuse memo), ResolveVertexBuffers (arena EnsureResident + SynchronizeMemory), ResolveIndexBuffer; page protection of CPU-written guest memory (fault manager); Preupload; the copy threads | GpuComm; bb:Copy0/1 | X6: 8-12 k bindings/frame reused, 2.8-4.0 k copies made, 7-20 write faults/s, ~100 hot pages | the same, reuse inside native runs (14.7 k reused / 5.8 k made X6; 10.5 k / 3.7 k G99) | buffers ~1.1 µs (after reuse), vertex 1.66, index 0.28 on GpuComm; copies 2.2-6.1 µs/draw on bb:Copy (measured) |
| 7 | **Texture cache** (`texture_cache.cpp`, `tile_manager.cpp`, BC transcode): BindTextures (memo 98.8 % hits; per image GetImage, IsUpToDate, redirects, Transit), render targets (FindTargetMemoized), uploads and detiling, GC | GpuComm; compute passes on the GPU | every draw; uploads in streaming phases (0.8 MB images + 3-6 MB buffers in a stall frame) | slot-layout texture sets from the memo (98 %) | textures 1.52 µs, render state 0.34 µs (measured) |
| 8 | **Descriptors and pipeline binding** (`vk_pipeline_common.cpp` BindResources/PushWrites; `bbport_desc_cache` set 0 in the slot layout) | GpuComm records; VkRecorder executes | a push-descriptor set (all buffers, images, samplers) + push constants per draw | set 0 cached by view serials, set 1 (buffers) pushed | 0.67 µs on GpuComm; the driver side is in #10 (measured) |
| 9 | **Render state, barriers, dynamic state** (PrepareRenderState, BeginRendering, the barrier tracker, UpdateDynamicState) | GpuComm | every draw | the same | begin 0.53, dynamic 0.58, kick 0.66 µs (measured) |
| 10 | **Scheduler and recorder** (`vk_scheduler.cpp`, `vk_rec.h`: closures in 64 KiB segments, ordered tasks, submits, breadcrumbs every 16 draws) | VkRecorder | X6: 8-13 µs/draw CPU, commands 16.8-17.4 ms/frame; realme 24-47 ms/frame; G99 14.5-21 ms CPU + vkQueueSubmit 70-80 ms/frame | `=mesh` (slot layout) 19.1-19.7 ms/frame commands vs 21.8-22 PM4 (d20, before the lean defaults) | the largest thread on the two Mali phones (measured) |
| 11 | **Presenter** (`vk_presenter.cpp`, `vk_swapchain.cpp`, pacing, GSR, frame generation) | GpuComm (flip), present on the recorder | 1 present/frame: acquire 0.07 ms, vkQueuePresentKHR 1.0-1.6 ms | the same | no per-draw cost (measured) |
| 12 | Host passes keyed on registers (upscaler, motion vectors, scene targets, FilterDraw, fast-clear elimination, depth copies, A2M, framegen's HUD-less copy) | GpuComm | checks per draw; the upscaler and motion vectors off on phones (`BB_UPSCALER=none`) | the same | small; they are why a native recorder must keep the register-level hooks or replace them (verified) |

Not on the per-frame path: the HLE runtime (`runtime/pcport`, krixsan's, out of scope), AvPlayer (MediaCodec frames are
textures uploaded through #7), the FEX/recomp bridge.

## 3. Target architecture

### 3.1 The pipeline of a frame

```
render threads (rendering, renderingSub ×2)          GPU command thread                       Vulkan
  nDraw capture (=mesh's walk, exists)                 frame skeleton in PM4 (labels, EOP,
  → native draw records per run:                         flips, WAIT_REG_MEM): liverpool,
      pipeline identity, texture/sampler tuple,          as today, no draws
      CB ranges, VB/IB, draw params, pass changes      native records → native recorder:
  (no PM4 for draws)                                     pipeline by identity, set 0 by tuple,
                                                         CBs into a ring (dynamic offsets),   → command buffers
                                                         VB/IB by object, planned passes        (one per context
                                                                                                 later, in parallel)
```

### 3.2 Per component: what replaces it, what stays

| Component today | Replaced by | Stays, and why |
|---|---|---|
| #0 executor + LCUE | the walk (exists) for draws; records instead of game-form PM4 (N4) | begin/end frame and the flip stay PM4 (the game's labels and the frame protocol, feasibility §12) |
| #1 PM4 command processor | nothing for native draws (N4); the decoder only walks the frame skeleton | liverpool for the skeleton and as the fallback path: it is correct and cheap there |
| #2 executor-only draws | clears and references natively (N2); border colour only if a stage shows it (0 at Osaka and in the G99 log) | GS draws stay PM4 (none in battle) |
| #3 draw preparation | **not needed**: selection by identity (N1, this round) costs about what a prepared draw costs | the code stays for the PM4 fallback; off by default where it hurts (it already is on 2-fast-core phones) |
| #4 pipeline selection | identity memo (N1); object-keyed pipeline table filled at prepare time (N4, N7) | `GraphicsPipeline` (pipeline creation from a key) stays until N7: it is Vulkan pipeline creation, not per draw |
| #5 shader recompiler | translation at prepare time only (N7: recipes from the player's own cache and pass dumps, slot layout by pass/IRO) | **the GCN→SPIR-V translator stays as a library**: it is the hard, verified part (LIFT's round-trips), rewriting it has no value, and it is what any native renderer of this game needs |
| #6 buffer cache | CBs: a per-frame ring with dynamic offsets bound from the binding object's CB list (N3); VB/IB by object identity with a write epoch (N6) | the arena/sparse residency and page protection for CPU-written dynamic buffers (the game writes VBs in place) |
| #7 texture cache | views by nDraw::Texture / RTV / DSV identity, invalidated by the cache's epoch (N3, N6) | detiling (tile_manager), format mapping, BC→EAC/ETC2 transcoding, uploads, GC: format work, not per draw |
| #8 descriptors | slot layout everywhere; set 0 by texture/sampler tuple; set 1 replaced by dynamic offsets into the CB ring (N3): no push descriptors on PanVK | the descriptor-set cache (exists) |
| #9 render state, barriers | planned passes per chunk with load/store ops (N5, = M3); barriers per pass, not per draw | dynamic state for viewport/scissor/stencil ref |
| #10 scheduler, recorder | direct recording of native records (N4), then per-context command buffers recorded on the render threads (N8) | submission, fences, labels, the ordered queue for guest copies |
| #11 presenter | nothing | B4S-specific already (pacing, GSR, frame generation, Mali surface rules); no per-draw cost |
| #12 register-keyed host passes | identity-keyed equivalents where still used on phones (scene targets, FilterDraw by pass) | upscaler/motion stay PM4-only (off on phones) |

## 4. Milestones

Each milestone is a switch, default off, the PM4 path the fallback at every step. Gates are measured with
`battle_bench.sh` arms against a same-session baseline, compared in cycles per draw (µs/draw × the big-core cap) and
fps p10; correctness by `COMPARE`/`check` counters and screenshots.

| # | Milestone | Switch | Phone gate | Fallback | Risks | Size |
|---|---|---|---|---|---|---|
| **N1** | **Selection by identity** (this round, §6) | `B4S_SELECT_MEMO=1\|check` | `check`: 0 differences over a battle and a story stage; `=1`: GPU thread µs/draw −15 % on Super Ringan with `BB_PREP_WORKERS=0`; Kualitas `BB_PREP_WORKERS=0 B4S_SELECT_MEMO=1` within ±3 % of Kualitas with workers, at less total CPU | the regular selection (miss, unkeyed draw, switch off) | a key that misses an input → a wrong permutation (mitigated: exact key, spec test, check arm) | done: 775 lines of runtime, 544 of tests |
| N2 | `=mesh` worker-free and complete: memo for native draws, clears and type-5 references native (executor runs/frame → ~0), §21.5 items (hitch, soak, COMPARE) | `B4S_NDRAW_NATIVE=mesh` + memo; `B4S_NDRAW_CLEARS=1` (new) | COMPARE=1 100 %; executor runs ≤ 1/frame in battle; GPU thread µs/draw ≤ PM4+memo, same session; 3 sessions without a hitch or crash | per run to the executor (exists) | clears change DB_RENDER_CONTROL around a draw; a reference pair must not straddle runs | 1-2 weeks |
| N3 | Native binding: descriptors from the binding objects by API slot (no SRT walk, no flat user data for native draws), set 0 keyed by the texture/sampler object tuple + T#/S# words, CBs into a ring bound with dynamic offsets | `B4S_NDRAW_BIND=1` | Native draw paths µs/draw −30 %; recorder ms/frame −20 % on a PanVK phone; screenshots equal | the slot-layout binding of today | CB reads past their range (robustness vs fixed dynamic ranges, shader-offline.md §M2) | 3-4 weeks |
| N4 | Native draw records: the render threads emit records, not PM4; the GPU thread records Vulkan from them without the register file | `B4S_NDRAW_RECORDS=1` | GPU thread ≤ 6 µs/draw on the X6 at 2.05 GHz; frame skeleton intact (labels, flips) | records not built → game-form PM4 (today's `=mesh`) | the register-keyed hooks (#12) need identity equivalents; render-target size hints | 4-6 weeks |
| N5 | Planned passes (M3): one pass per target set in a chunk, clears as loadOp, DONT_CARE/NONE stores | `B4S_NDRAW_PASSES=plan` (name free) | GPU ms/frame (BB_GPU_PROFILE=2) −10 % on Adreno; no visual change | scheduler's own passes | a later read of a discarded attachment | 2-3 weeks |
| N6 | Native resources: textures registered from the game's resource objects (create/destroy hooks), VB/IB by object | `B4S_NDRAW_RESOURCES=1` | bind + vertex parts −50 % (PHASES line); no texture corruption across scene changes | texture cache lookups by T# | lifetimes (deferred release), CPU writes into live textures, aliasing | 4-6 weeks |
| N7 | Shaders off the run-time path: prepare-time translation from the player's cache and pass dumps; slot-layout pipelines prebuilt | `B4S_SHADER_PREPARE=1` (exists) + `B4S_NDRAW_PREBUILD=1` | 0 translations and ≤ 1 pipeline creation per battle minute on a warm install | run-time translation (today) | recipes going stale after a driver change (handled by profile keys) | 2-3 weeks |
| N8 | Parallel recording per context (secondary or segmented command buffers on the render threads) | `B4S_NDRAW_PARALLEL=1` | recorder thread −50 %; fps p10 + on 2-fast-core phones | single recorder | barriers across contexts, PanVK's threading | 4-6 weeks |
| N9 | PM4 draw path retired for game frames | default flip after N1-N8 pass | soak on 6 GPU classes | the switch back | — | — |

Order: N1 → N2 → N3 → N4 → N7 → N5 → N6 → N8. N7 can run in parallel with N3/N4 (other files). N5 needs N4's records
to see whole chunks.

## 5. Choosing milestone 1

The candidates, by expected CPU per frame on the weak phones against their risk (all inferred unless marked):

| Candidate | What it saves on a 2-fast-core phone | Risk | Fits one round |
|---|---|---|---|
| (a) remaining executor draws native (clears, references, border colour) | the executor calls of ~50 draws and the re-emitted state at ~14 run boundaries: < 0.5 ms/frame. The draws themselves cost the same either way (same `Rasterizer::Draw`). Structurally needed for N4 | low (offline-verifiable against the game's executor) | yes |
| (b) native resource path (textures/buffers by object) | bind + vertex parts: 2-3 µs/draw → 2-3 ms X6, 4-6 ms G99 | high (lifetimes, CPU writes, invalidation), no offline proof possible | no (weeks) |
| (c) shaders off the run-time path | 0 in steady state (hitches only; already async, recipes exist) | low-medium | partly done (`B4S_SHADER_PREPARE`) |
| **(d) selection by identity, worker-free** | **2.5-4 µs on every unprepared draw: 100 % of draws on Ringan presets and 2-fast-core phones (prep off), 22-26 % on Kualitas. −3 to −4 ms/frame of GpuComm CPU on the X6's light presets, −4 to −7 ms on the G99/realme class; makes the workers (9-12 ms/frame of CPU) optional everywhere** | medium: a key that misses an input gives a wrong permutation. Exact by construction, checked offline against the real specialization, and a check mode on the phone | yes |
| (e) recorder cost (push descriptors on PanVK, Vulkan calls per draw) | the largest thread on both Mali phones, but its G99 wall time is `vkQueueSubmit` blocking on a full GPU; its CPU part (8-21 µs/draw) needs N3's descriptor model to shrink | medium; not measurable offline | no (follows N3) |

(d) is chosen: the largest CPU saving available without new phone data, on exactly the phones that lack the
existing fast path, at a risk that can be closed offline and with one phone arm. It is also the first component of
the native renderer proper: selection keyed by identity is what N4 needs, with the key computed from objects instead
of registers.

## 6. Milestone 1: `B4S_SELECT_MEMO` (built)

### 6.1 What it does

`PipelineCache::GetGraphicsPipeline` (`runtime/gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_cache.cpp`):
1. A prepared draw that validates (TryPreparedPipeline) is used as before (counted as "from a prepared draw").
2. Otherwise, for a direct draw, `MemoKey` computes a 128-bit key (below) and looks it up. A hit returns the pipeline
   stored for that key: no runtime info, no specialization, no permutation search, no 300-byte key.
3. Otherwise the regular selection runs (`SelectGraphicsPipeline`, the former body, unchanged), and a pipeline it
   returns with a Handle is stored under the key.
4. `B4S_SELECT_MEMO=check`: on a hit the regular selection runs as well, its pipeline is the one drawn with, and a
   different answer is counted and logged (8 lines at most, both pipelines' programs and key hashes).

Unset or 0: `select_memo` is null; the only code added on the default path is a few null tests and a flag store
(verified by reading: same calls, same order, same results; the stats lines print exactly as before).

### 6.2 The key (exact by construction, verified by reading and by the spec test)

Everything the selection reads, and nothing that changes per draw without changing the selection:

| Input | How it is keyed | Why it is enough |
|---|---|---|
| registers | a hash of every context register (0xA000-0xA3FF), the PS and VS program register blocks, and the uconfig block of the primitive type, **without** the draw parameters (index offset, index base/size/type, draw initiator, max index size, index and instance counts) and the user-data registers | RefreshGraphicsKey and BuildRuntimeInfo read only registers in these blocks (for the VS+PS configuration). The hash is kept by comparing each 32-word block with its last copy (`StateHash`): exact whatever wrote the registers (the compute queue's SH writes bypass dirty marks), ~35 blocks a key |
| programs | per stage the shader hash from the code's footer (`GetParams`), as program_cache keys them; the program's slot-layout state (`slot_iro_hash`, `slot_layout_failed`) | a program is its code; the slot state is what `GetSlotState` reads |
| sharps | per stage every resource the StageSpecialization reads, read with the same `GetSharp` on the same flattened user data (`HashStageSharps`); buffers with the base address cleared and the size reduced to "bound or not" | StageSpecialization reads a buffer's stride, formats, swizzle and `num_records != 0` only; images and samplers are hashed whole (their objects persist, so this costs entries, not hits) |
| fetch shader | its parse (by code address, compared word for word with the code it was parsed from) and each attribute's V# read through the user-data pointer, base address cleared | the vs_attribs of the specialization; the fetch shader's attributes |
| slot request | `Shader::slot_request`'s iro_hash per slot stage (`=mesh` in the slot layout) | RuntimeInfo equality compares slot layouts by iro_hash |
| not keyed (regular path) | other stage configurations (ES/GS, tessellation), indirect draws, the motion-vector path (`positions_address != 0`), a program not translated yet | — |

Storing is skipped when the regular selection changed what the key read (a program's slot state changed by a new
slot permutation). A hit checks that the stored pipeline's stage Infos are the keyed programs' Infos.

### 6.3 What it costs

- **Hit (inferred):** ~35 block compares of 128 bytes (~0.15-0.3 µs), per stage the SRT walk the binding needs anyway
  (the prepared path does it too), the sharp hashes (~0.1 µs), a program lookup per stage and the table lookup: ~0.6-1.0
  µs, against ~3.3-4.2 µs for the regular selection. **−2.5 to −3.5 µs per unprepared draw on the X6**; the A76/A78
  phones with fewer cores proportionally more.
- **Miss:** the key plus the regular path (+~0.5 µs), only for new states: expected < 2 % of draws after the first
  seconds of a battle (99 % of pipeline keys and textures persist from frame to frame, design doc §1).
- **Memory:** up to 32,768 entries × ~80 B (2.6 MB) before the table empties itself; 35 block copies; fetch parses.

### 6.4 Tests (offline, run)

- `tools/ndraw/test/test_select_memo.cpp` (in `run.sh`): 106,926 checks, 0 failures (rn4qsla, clang 18).
  - The state hash after 20,000 random write steps (tracked, excluded and untracked words, values written back) equals
    a hash computed from scratch at every step; 7,815 real changes all changed it; excluded/untracked writes never did.
  - The table against a `std::map` model over 60,000 operations; the clear at its limit.
  - The memo contract on a model selection (50,000 draws, 49,928 hits): 0 differences when the selection reads only
    keyed inputs; 49,928 when it also reads an excluded word (what `check` exists to catch).
  - The stats line's format.
- `tools/shader/shaderc/test_select_memo_spec.cpp` (target `test-select-memo-spec`, links the runtime's shader
  recompiler; host build on rn4qsla): random stages with buffer, image, sampler and FMask resources against the real
  `Shader::StageSpecialization`. Seeds 1-3, 3,000 stages × 40 pairs each (360,000 pairs, 82,765 of them with another
  specialization): **191,598 pairs with equal keys, all with equal specializations (soundness); 144,496 address- or
  size-only buffer changes all kept the key (the memo hits across frames); 0 failures.** The key is finer than the
  specialization in ~28 k pairs a seed (images and samplers hashed whole).
  The fetch-shader part is not covered by this test (it needs GCN fetch code); it mirrors `StageSpecialization`'s reads
  and is covered by the phone's `check` arm.
- The whole `tools/ndraw/test/run.sh` with `GAME_CODE` (the game's executor, LCUE and viewport code run natively):
  passed, unchanged.

### 6.5 Build

- rn4qsla `~/ag/native` (workspace of its own; FEX, deps, SDL, libadrenotools linked from the shared tree), NDK r28c,
  `flock -x /home/worklabs/ag/b4s-ps4.buildlock`, `WS=~/ag/native B4S=~/ag/native/src/B4S-Android EXT=~/ag/native/ext
  NDK=~/android-ndk-r28c JOBS=8 bash tools/app/build_native_linux.sh`.
- Base (ec36d2a) full build: 280 warnings, all in files this change does not touch (`warnings-base.txt` in the
  workspace). The change's objects (the 14 that include `vk_pipeline_cache.h`, `bbport_ndraw.h` or
  `vk_pipeline_serialization.cpp`): **0 warnings**.
- **libmain:** rn4qsla `~/ag/native/out/jniLibs/arm64-v8a/libmain.so` (kept as `~/ag/native/out/libmain-native-cdd2747.so`),
  built from commit `cdd2747` (sources checked file by file against git before the build), 21,215,488 bytes,
  **sha256 `faa34b76661f6e4b7cbe32f0cad3de31fbefdd9f0659c53759af1bc2ffd84aad`**, md5 `4bdd0c65af1a332e53742d9cc3d0fcf6`.
  The base build of ec36d2a in the same workspace: sha256 `953611c6…a70240`.
- **Destroyed pipelines:** the memo is emptied wherever pipelines or programs are destroyed (the recipe prebuild and a
  damaged cache clear them; a replaced shader erases its pipelines: `ForgetMemo`), so no entry outlives its target.

### 6.6 Stats lines (BB_FRAME_STATS=1, every 5 s)

```
Selection memo (B4S_SELECT_MEMO=1): per frame S pipeline selections; P from a prepared draw; A asked the memo: H hits
(X %) at U us, M misses, T stale, K without a key; regular path R us a selection after the memo; key Y us; N stored;
register blocks hashed again B a key; E entries (emptied C times); check: Q compared, D differed
```

- `H/A` (hit share) should pass 95 % after the first minute of a battle; `T` and `D` must be 0.
- `U` (a hit, end to end) against `R` (the regular selection) is the saving per draw.
- With `=mesh`: an extra `Native draw paths: of these draws, N a frame had their pipeline from the selection memo
  (B4S_SELECT_MEMO) at V us/draw` line (only when there are such draws).
- Read them with `Frame stats` (GPU thread µs/draw), `CPU per frame` (GPU command thread ms on a CPU + waiting, the
  renderer threads' µs/draw) and `PM4 draws:` (memo hits count as "no prepared draw" there).

### 6.7 Phone test plan

**APK:** copy `~/ag/native/out/jniLibs/arm64-v8a/libmain.so` from rn4qsla into `build/app-native/jniLibs/arm64-v8a/`
and package (`tools/remote/README.md` step 4; `build_apk.ps1 -Mode apk`). Every arm below uses that one APK.

**Poco X6** (apps closed, Do Not Disturb, alternate the order, 120 s each, standing at the Osaka start; compare cycles
per draw, not only fps):

```sh
b() { SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh "$@"; }
# 1. Validation first: every hit compared with the regular selection (drawn with the regular result).
b nm-check-sr   120 B4S_PRESET=superringan B4S_SELECT_MEMO=check
b nm-check-kq   120 B4S_PRESET=kualitas B4S_SELECT_MEMO=check
b nm-check-mesh 120 B4S_PRESET=superringan B4S_SELECT_MEMO=check B4S_NDRAW_NATIVE=mesh
MASH=1 SERIAL=<ip:port> COOL=40 bash tools/phone/battle_bench.sh nm-check-fight 150 B4S_PRESET=superringan B4S_SELECT_MEMO=check
# 2. Only if every check arm shows "0 differed" and "0.0 stale": the CPU arms (Super Ringan has no workers by default).
b nm-sr-base    120 B4S_PRESET=superringan B4S_FPS_LIMIT=60
b nm-sr-memo    120 B4S_PRESET=superringan B4S_FPS_LIMIT=60 B4S_SELECT_MEMO=1
b nm-sr-memo2   120 B4S_PRESET=superringan B4S_FPS_LIMIT=60 B4S_SELECT_MEMO=1
b nm-sr-base2   120 B4S_PRESET=superringan B4S_FPS_LIMIT=60
# 3. Kualitas: workers vs the memo without workers.
b nm-kq-base    120 B4S_PRESET=kualitas
b nm-kq-memo    120 B4S_PRESET=kualitas B4S_SELECT_MEMO=1
b nm-kq-nowork  120 B4S_PRESET=kualitas B4S_SELECT_MEMO=1 BB_PREP_WORKERS=0
b nm-kq-base2   120 B4S_PRESET=kualitas
# 4. =mesh without workers (the G99 situation), against PM4 without workers, same session.
b nm-mesh-nw    120 B4S_PRESET=superringan B4S_FPS_LIMIT=60 B4S_NDRAW_NATIVE=mesh B4S_SELECT_MEMO=1
b nm-pm4-nw     120 B4S_PRESET=superringan B4S_FPS_LIMIT=60 B4S_SELECT_MEMO=1
```

(`battle_bench.sh` writes the KEY=VALUE arguments into `/sdcard/B4S/env.txt` after `BB_PAD_FILE`, `B4S_GPU_STATS=1`
and `BB_FRAME_STATS=1`; Super Ringan already sets `BB_PREP_WORKERS=0`.)

**Read in each arm's game.log:**
- the start-up line `GPU: pipeline selection memo (B4S_SELECT_MEMO=...)`;
- `Selection memo (...)`: hit share, `stale`, `check: ... differed` (must be 0), `U` vs `R`, entries;
- `Selection memo: check: the memo's pipeline ... differs ...` lines: must not appear; if they do, the arm is
  invalid and the lines name the programs;
- `Frame stats`: GPU thread µs/draw; `CPU per frame`: GPU command thread ms on a CPU and waiting, renderer threads
  µs/draw, draw prep row (gone in nm-kq-nowork);
- `PM4 draws:` and, with `=mesh`, `Native draw paths` and its memo line;
- `prep.png` / `battle.png`: identical to the base arms; the player standing in `battle.png` (a fight means input
  reached the game: not comparable). nm-check-fight: watch effects and characters in motion.

**Pass:**
- every check arm: `0 differed`, `0.0 stale`, no "differs" line, pictures as the base;
- nm-sr-memo/-memo2 vs nm-sr-base/-base2: GPU command thread ms on a CPU −12 % or more (expected −15 to −20 %), fps
  not lower;
- nm-kq-nowork vs nm-kq-base/-base2: fps within ±3 %, GPU thread µs/draw within +5 %, total "all ... cores busy"
  lower (the workers' CPU gone).

**For a 2-fast-core tester (Helio G99, Dimensity 7050 ...),** one session each, `/sdcard/B4S/env.txt`:

```
BB_FRAME_STATS=1
B4S_SELECT_MEMO=check
```

then (only if the check session shows `0 differed`):

```
BB_FRAME_STATS=1
B4S_SELECT_MEMO=1
```

and the same with `B4S_NDRAW_NATIVE=mesh` added. Compare the `CPU per frame` GPU command thread row (on a CPU and
waiting) and fps between the sessions; the same stage and preset.

## 7. Licensing

- shadPS4 (`runtime/gpu/shadps4/`) is GPL-2.0-or-later; so are krixsan's port and the SpartanPort/bloodborne_pc
  lineage it descends from (`NOTICE.md`). The combination ships as GPL-3.0 with source (`NOTICE.md` "License of the
  combination", PLAN.md): GPL-2.0-or-later code may be distributed under GPLv3.
- New files of this round carry `SPDX-License-Identifier: GPL-2.0-or-later`, as the shim around them, so they can
  move between the two trees without relicensing.
- "Without shadPS4" does not change the obligations: the plan keeps shadPS4's shader translator and tiling/format
  code (§3.2), and the HLE runtime is GPL-2.0-or-later as well. Removing every shadPS4 file would still leave a GPL
  combination. If the owner ever wants a non-GPL renderer, the translator would have to be replaced, which this plan
  does not propose.
- Third-party parts on the per-frame path keep their licenses (sirit, VMA, robin-map: permissive; Turnip: MIT; the
  Vauzi repository states GPL-3.0, an open owner question from 2026-12-06).

## 8. Open questions for the owner

1. **Defaults.** After the phone arms: should `B4S_SELECT_MEMO=1` become the default where the workers are off
   (Ringan presets, 2-fast-core phones), and later replace the workers everywhere? (Changing defaults needs the
   owner's look, per DEVELOPMENT.md §11.)
2. **The two-fast-core rule** sets `BB_PREP_WORKERS=0` for every such phone. With the memo the rule keeps its reason
   (no worker CPU on the little cores); without it, `=mesh` on those phones runs its slowest path. Keep the rule.
3. **N2's scope:** clears and references natively are needed for N4, not for fps; schedule them with N2 or with N4?
4. **N3's CB model** (dynamic offsets with fixed ranges) depends on shader reads never passing their CB
   (shader-offline.md §M2): accept a bounds-checked fallback, or keep pushed exact ranges for set 1?

## 9. Round 2 (2026-12-10 afternoon): the first tester sessions, two fixes

### 9.1 What the dev8 sessions showed (measured)

Infinix X6853 (Helio G99, Mali-G57 MC2, PanVK faux123 v1.1.9), Super Ringan, 30 cap; dev8 = libmain `faa34b76`.

| Session | env.txt | Result |
|---|---|---|
| 1 | `B4S_SELECT_MEMO=check` | 0 differed over 116 windows (~630 compared a frame), 99.8 % hits, 0 stale |
| 2 | `B4S_SELECT_MEMO=1` | GPU command thread in battle 12.2 ms on a CPU a frame at 18.12 µs/draw, against 15.4 ms at 23.10 µs/draw with the memo off (1.1.0, `up-085721`): **−21.6 % per draw**. FPS not comparable (blocked on GPU ticks 69 % against 52 %) |
| 3 | `B4S_SELECT_MEMO=1`, `B4S_NDRAW_NATIVE=mesh` | started with an **empty shader cache** (§9.3): 31-113 compiles per 5 s for the whole session, the memo's regular path 380 µs median; the tester saw more glitches |

The tester later reported the screen glitches in **every** session on this phone, also with an empty env.txt (no
memo, no nDraw): they predate both and belong to this GPU and driver (Mali-G57 MC2, PanVK faux123). Session 3 was
"somewhat worse", which fits its empty cache: with `BB_ASYNC_PIPELINES` on, draws go without their pipeline while it
compiles ("draws went without theirs" 3-34 per 5 s there).

The memo's own cost on this phone: "key" 4-11 µs and a hit 4-13 µs of wall time (the thread waits for a core inside
those times); its CPU per draw fell by 5 µs (session 2).

### 9.2 The memo on native (slot-layout) draws: reviewed, tightened, counted apart

`=mesh` with `check` has not run on a phone yet. The review of what the selection reads for a native draw:
- **Slot layout.** `RuntimeInfo::Initialize` takes the front end's request for the stage
  (`slot_request->stage[SlotStage(stage)]`); `GetSlotState` reads the program Info's `slot_iro_hash` and
  `slot_layout_failed`. Both are now keyed per stage (`HashStageSlot`). A stage whose Info holds another IRO's table
  (Unknown) is **not keyed**: an Unknown specialization equals nothing, so the selection translates a new permutation
  every time. In round 1 such a draw was keyed and its result never stored (the selection changes the Info's state),
  so it could not hit; now it is refused before the key.
- **Fetch shader.** A native run's VS reads the same generated fetch shader through the same user-data pointer, and
  its V#s through the table the walk wrote: the same parse (validated word for word) and the same V# fields.
- **Per-draw data.** The request's IRO comes from the run's `'NDSL'` NOP; everything else the selection reads is in
  the register file the run's packets wrote, or in the sharps.
- **No hole found.** The memo stays on for native draws (`B4S_SELECT_MEMO_NATIVE`, default 1; `0` leaves them to the
  regular selection, for an A/B).
- **Counted apart:** the `Selection memo` line gains `native draws (nDraw): check N compared, M differed, K not asked
  (B4S_SELECT_MEMO_NATIVE=0); J without a key for a slot state of another IRO`; a check difference line names the draw
  (`check (native draw, slot layout)` or `check (PM4 draw)`).
- **Offline:** `test_select_memo_spec.cpp` now gives each draw a request (none, IRO A or B) and a program slot state
  (none, A's, B's; failed), changed between draws like the sharps. Seeds 1-4, 3,000 stages × 40 pairs: 427,000 keyed
  pairs, **204,443 with equal keys (131,878 with a slot-layout draw), all with equal specializations**; 119,527
  address/size-only changes kept the key; 53,000 draws refused, each an Unknown state whose specialization is unequal
  to itself; 0 failures.

### 9.3 The shader cache guard after a clean exit

**What happened (measured, `up-102324/game-prev.log`):** the cache loaded ("[PERF] Loaded pipeline cache: 49635024
bytes"), the warm-up ran, the player left the game (onPause, onStop, onDestroy finishing, "SDL quit event ... the
game ends", `_Exit`). The marker of `bbport_cache_guard.h` was still there, so the next start said "the previous start
died while loading the shader cache ... set aside (CUSA01159-nfsg-nx, pipeline.bin -> *.bad), starting with an empty
cache": 50 MB lost, minutes of compiles.

**Fix:**
- The guard keeps this process's loading (cache directory, last progress) between `Begin` and `End`. `Progress()` is
  called for every shader module (`CompileSPV`) and pipeline (`GraphicsPipeline`, `ComputePipeline`) the driver makes,
  and after the driver cache load.
- `CleanExit()` runs on SDL's quit path (`bbgpu.cpp`) before `_Exit`. While the loading was making progress it
  removes the marker: the next start keeps the cache, and game.log says "Shaders: the game ended while the shader
  cache was loading (a clean exit, last progress X s ago): the cache is kept for the next start".
- With no progress for 10 s (a driver call that hangs on a cache entry) the marker stays: "... had made no progress
  for X s (a driver call that may hang): the next start sets the cache aside". A real death (crash, or the process
  killed) leaves the marker as before, and the next start sets the cache aside: the protection the guard exists for.
- **Not covered:** the process killed in the background (low memory) while the warm-up still ran: no quit event comes,
  so that start counts as a death, as before. The warm-up lasts seconds, so this needs the player to switch away and
  the phone to reclaim the game within them.
- **Offline:** `test_cache_guard.cpp` (47 checks): a clean exit with progress keeps the cache and the next start is not
  a death; a clean exit after 10 s without progress leaves it to be set aside; a real death still sets it aside;
  `CleanExit` after `End` does nothing.

### 9.4 Build

- Branch `native-r2` from main `bb791e9`: `35f5345` (guard), `37053e2` (memo), and this section.
- rn4qsla `~/ag/native`, lock taken, sources checked file by file against git: 17 objects rebuilt, **0 warnings**.
  `~/ag/native/out/jniLibs/arm64-v8a/libmain.so` (copy `~/ag/native/out/libmain-native-r2.so`), 21,218,368 bytes,
  sha256 `3cacabcdceccaeac67223e5e48458c0b9526b9b1cf5b9b3a14b44579fe766caf`, md5 `9250a44bd42f014687ee60163b0568e1`.
- `tools/ndraw/test/run.sh` with `GAME_CODE`: all passed (memo 106,928 checks, cache guard 47, the walk against the
  game's executor unchanged).

### 9.5 Next tester sessions (the same G99)

The cache was set aside in session 3: the first session with this build rebuilds it (expect compiles).

1. **The memo on native draws, checked** (a battle of 5 minutes or more):
   ```
   BB_FRAME_STATS=1
   B4S_SELECT_MEMO=check
   B4S_NDRAW_NATIVE=mesh
   ```
   Read: `native draws (nDraw): check N compared, 0 differed` in every `Selection memo` line; no
   `Selection memo: check (native draw ...)` line.
2. **The guard:** with any env.txt, start the game and leave it (back, or the in-game exit) during the first seconds,
   while it still loads; start again. Read `game-prev.log`: "Shaders: the game ended while the shader cache was loading
   (a clean exit ...): the cache is kept"; `game.log`: no "previous start died" line, and few compiles in the first
   battle.
3. **Optional A/B of the memo on native draws** (only after 1 shows 0 differed): `B4S_SELECT_MEMO=1
   B4S_NDRAW_NATIVE=mesh` against the same plus `B4S_SELECT_MEMO_NATIVE=0`; compare the `CPU per frame` GPU command
   thread row.

## 10. Round 3 (2026-12-10 afternoon): `=mesh` on a Mali-G57 with PanVK

### 10.1 The A/B (measured)

Infinix X6853 (Helio G99, Mali-G57 MC2, PanVK faux123 v1.1.9), dev8, Super Ringan, 30 cap, both sessions with
`BB_FRAME_STATS=1 B4S_SELECT_MEMO=check`; one without and one with `B4S_NDRAW_NATIVE=mesh` (`up-b4s-log-1.1.1-dev8-
20261210-095052`, `up-104347`). Medians over the battle windows (≥ 600 draws a frame, ≤ 3 compiles in the window):

| | no mesh (30 windows) | mesh (27 windows) |
|---|---|---|
| fps | 12.9 | 8.9 |
| fps at 600-699 draws a frame (18 / 10 windows) | 12.5 | 9.2 |
| draws a frame | 658 | 736 (672 native, all in the slot layout; 39 in 14.7 executor runs) |
| blocked on GPU ticks | 62 % | 71 % |
| `vkQueueSubmit` on the recording thread, ms a frame (600-699 draws) | 64 (64) | 104 (109) |
| GPU command thread: ms on a CPU + waiting, µs/draw | 17.8 + 15.4, 26.3 | 20.6 + 17.7, 28.6 |
| recorder: ms on a CPU, µs/draw; "commands" ms a frame | 18.1, 26.5; 6.4 | 20.6, 28.1; 6.5 |
| copy threads, ms on a CPU | 4.2 | 4.3 |
| stream copies a draw: reused / made | 8.32 / 3.20 | 8.91 / 3.41 |
| set 0 a frame (M2 line): hits / misses / rebinds | - | 464 / 3.7 / 216 |
| memo check | 0 differed | 0 differed (native draws included) |

What this says (inferred from the measured lines):
- **The cost is GPU time.** At the same draw counts the recording thread waits 40-45 ms longer a frame in
  `vkQueueSubmit` (PanVK blocks there while the GPU is behind), the GPU command thread waits for the GPU more often
  (blocked on GPU ticks 71 against 62 %), and the frame is 35-45 % longer. The CPU side grew by ~8 % per draw only (GPU command thread +2.3 µs, recorder +1.6 µs); the
  recorder's own Vulkan calls ("commands") did not change.
- **Not the stream copies** (the same per draw), **not the set-0 cache** (3.7 misses a frame), **not compiles**
  (median 0 in these windows), **not the memo** (0 differed).
- **What changes on the GPU with `=mesh`:** every native draw uses a slot-layout pipeline (M2), and only those:
  - its shaders bounds-check every constant-buffer read in the shader (`EmitReadConstBuffer`: `OpArrayLength`, a
    compare and two selects per read; the sequential layout reads directly), and force a 32-bit alias on every
    constant buffer;
  - its descriptors come in two sets: set 0 bound from the cache and set 1 pushed, every draw (216 rebinds a frame),
    where the sequential layout pushes one set;
  - its push constants carry per-stage windows (user data and buffer offsets).
  The draws, their order and their state are the same (`COMPARE=1` 100 % on the Poco X6; the memo check here).
  The Poco X6 already showed the slot layout as the slower variant: `=mesh` 25.3 fps, `=mesh B4S_NDRAW_SLOT=0` 26.0
  (2026-12-06, §19.12). A weak Mali shader core pays the extra ALU per constant read far more.
- **The extra glitches (inferred):** the tester sees glitches in every session on this phone; `=mesh` makes them
  worse. Candidates, in order: (1) PanVK pushing set 1 right after set 0 is bound again on every draw (a driver path
  the PM4 layout never uses; Turnip is fine with it); (2) the set-0 cache reusing a retired set while a GPU this far
  behind (~100 ms) still reads it (the retirement code reads right: a set is reused only when the tick of its last
  bind has completed); (3) a constant read past the bound range returning 0 in the slot layout (as on GCN; the PM4
  layout leaves it to the driver, which on a Mali without robustness2 may return the neighbour's data the game
  happened to rely on). None is proven.

### 10.2 The gate (built)

`B4S_NDRAW_NATIVE`'s native modes (1, m2, mesh) stay off on Arm Mali GPUs. The Instance notes the GPU's vendor as soon
as the physical device is known (`BbNdraw::NoteGpuVendor`, before anything asks for the mode); `GetMode()` then
returns Off on vendor 0x13B5 and logs one line:

```
GPU: nDraw native front end (B4S_NDRAW_NATIVE=mesh) left off on this Arm Mali GPU: on a Mali-G57 with PanVK it ran 30 % slower with more visual errors (docs/research/native-engine-2026-12-10.md §10); every draw goes through PM4 as without it. B4S_NDRAW_MALI=1 turns it on for a test
```

- The guest side asks `b4s_ndraw_native_ready()` before it skips the executor, so every draw goes through PM4.
- `B4S_NDRAW_MALI=1` keeps the native modes on a Mali, with the line `GPU: nDraw native front end on an Arm Mali GPU
  (B4S_NDRAW_MALI=1: a test)`.
- Unchanged: Adreno, Xclipse and every other vendor; shadow and compare modes; `B4S_NDRAW_NATIVE` unset (the mode is
  Off before the vendor is looked at).
- Test: `tools/ndraw/test/test_ndraw_gate.cpp` (the rule per vendor and override).

### 10.3 The next step: isolate the GPU cost (built: one switch)

`B4S_SLOT_CB_CHECK=0` translates slot-layout stages without the shader's own constant-buffer bounds check (default:
the check, unchanged). Only slot-layout stages change, and the shader cache folder gets `-ncb`, so the two
translations never mix (the first session with it compiles its cache). A start-up line says whether
`VK_EXT_robustness2` still returns zero past a bound range; without it such a read is unspecified, so this is an A/B
switch, not a default.

**N3 (native binding without push descriptors) is not started:** the cost measured is GPU time, and N3's target is the
recorder and driver CPU. Whether the descriptor model (two sets, set 1 pushed) is part of the GPU cost is what the arms
below tell: `B4S_NDRAW_SLOT=0` (native transport, PM4 shaders, one pushed set) against the slot layout with and without
the bounds check. If `SLOT=0` is as fast as no mesh, the slot layout is the cost: either its bounds check (then cheaper
checks or robustness2 instead) or its descriptor model (then N3 is the fix).

### 10.4 Build

- Branch `native-r3` from main `38c15cd`: `c03cd34` (gate), `cc85a07` (`B4S_SLOT_CB_CHECK`), `bb75093` (test include),
  and this section.
- rn4qsla `~/ag/native`, lock taken, sources checked file by file against git; 27 objects rebuilt, **0 warnings**.
  `~/ag/native/out/jniLibs/arm64-v8a/libmain.so` (copy `~/ag/native/out/libmain-native-r3.so`), 21,219,904 bytes,
  sha256 `c4506ef7ab0ce7a42ec17e2f60f2f8e2b26cd67541e6c8ca07b59ab80ace0363`, md5 `77f9c448e3ed84d8f5042772999c4f81`.
- Offline: `run.sh` with `GAME_CODE` all passed (gate 10 checks, memo 106,928, cache guard 47, the walk against the
  game's executor); `test_select_memo_spec` seeds 1-3 passed, with the `-ncb` suffix check.

### 10.5 Phone sessions

**G99 tester** (one battle of 5 minutes or more each, the same stage and preset; play the "-ncb" one twice and read
the second, its cache starts empty):

```
# A: the baseline of this build
BB_FRAME_STATS=1
B4S_SELECT_MEMO=1
```
```
# B: native transport, PM4 layout
BB_FRAME_STATS=1
B4S_SELECT_MEMO=1
B4S_NDRAW_NATIVE=mesh
B4S_NDRAW_MALI=1
B4S_NDRAW_SLOT=0
```
```
# C: slot layout without the shader's constant-buffer bounds check
BB_FRAME_STATS=1
B4S_SELECT_MEMO=1
B4S_NDRAW_NATIVE=mesh
B4S_NDRAW_MALI=1
B4S_SLOT_CB_CHECK=0
```
```
# D: the gate (expect the "left off on this Arm Mali GPU" line and no "Native mesh" lines)
BB_FRAME_STATS=1
B4S_NDRAW_NATIVE=mesh
```

Read in each: `Frame stats` (fps, GPU ticks), `Submit:` (`vkQueueSubmit` ms a frame), `CPU per frame`, `Native mesh` /
`M2` lines, and whether the glitches are worse than in A.

**Adreno check (Poco X6), nothing regressed:**

```sh
b() { SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh "$@"; }
b nr3-base      120 B4S_PRESET=superringan B4S_FPS_LIMIT=60
b nr3-mesh      120 B4S_PRESET=superringan B4S_FPS_LIMIT=60 B4S_NDRAW_NATIVE=mesh
b nr3-mesh-chk  120 B4S_PRESET=superringan B4S_FPS_LIMIT=60 B4S_NDRAW_NATIVE=mesh B4S_SELECT_MEMO=check
b nr3-base2     120 B4S_PRESET=superringan B4S_FPS_LIMIT=60
```

Pass: no "left off on this Arm Mali GPU" line on the Adreno; `Native mesh` lines in the mesh arms as before;
`check ... 0 differed` (native draws included); fps and µs/draw of nr3-base/-base2 as on dev8.

## 11. Round 4 (2026-12-10 afternoon): `=mesh` off without draw-preparation workers; the memo's default

### 11.1 Why (measured)

POCO X3 NFC (Snapdragon 732G: two fast cores, capped at 1209 of 2304 MHz; Adreno 618, TurnipZ 0.5.0), dev8, Super
Ringan, wide 800x360, 30 cap. Battle, from the tester's three sessions:

| Session | fps | GPU thread | GPU command thread on a CPU | other |
|---|---|---|---|---|
| `B4S_SELECT_MEMO=check` (`up-121708`) | 20.0 | 30.84 µs/draw | 27.7 ms a frame | 0 differed (73 windows, ~998 compared a frame) |
| `B4S_SELECT_MEMO=1` (`...-123425`) | 20.0 | 24.77 µs/draw | 18.3 ms | |
| `B4S_SELECT_MEMO=1`, `B4S_NDRAW_NATIVE=mesh` (`...-124115`) | 17.2 | 31.41 µs/draw | 22.0 ms | 2 GPU stalls, GPU ticks 1.7 %; stutter at the start (slot-layout pipelines compiled) |

The draw-preparation workers were off in all three ("draw preparation workers: 0"; Super Ringan sets
`BB_PREP_WORKERS=0`, and the phone has two fast cores). Without them every native draw takes the slowest of its paths
(§19.5: no prepared or identity draw), and the slot layout costs more besides (§10). This phone is not GPU-bound, so the
loss here is CPU, on an Adreno: the rule is about the workers, not the GPU.

### 11.2 The gate, extended (built)

`B4S_NDRAW_NATIVE`'s native modes (1, m2, mesh) also stay off when DrawPreparation starts no workers. The count is
DrawPreparation's own: `BbNdrawGate::PrepWorkers` (BB_PREP_WORKERS 0-16 when set, else half the hardware threads, 1-8),
which `vk_draw_prep.cpp DefaultWorkerCount` now calls too, so the two cannot disagree. The rule (`BbNdrawGate::Check`):
the Mali reason first, then the workers; `B4S_NDRAW_MALI=1` and `B4S_NDRAW_NO_WORKERS=1` each lift their own reason only.
The log line:

```
GPU: nDraw native front end (B4S_NDRAW_NATIVE=mesh) left off: the draw-preparation workers are off (BB_PREP_WORKERS=0: the light presets and phones with two fast cores), and without them every native draw takes the slowest path (a POCO X3 NFC: 17.2 against 20.0 fps; docs/research/native-engine-2026-12-10.md §11); every draw goes through PM4 as without it. B4S_NDRAW_NO_WORKERS=1 turns it on for a test
```

With the override: `GPU: nDraw native front end without draw-preparation workers (B4S_NDRAW_NO_WORKERS=1: a test)`.
Unchanged: phones with workers (Poco X6, POCO F4 on Kualitas/Seimbang), shadow and compare modes, `B4S_NDRAW_NATIVE`
unset. Test: `test_ndraw_gate.cpp`, 42 checks (the worker count as DrawPreparation takes it, and every combination of
vendor, workers and overrides).

The round-3 G99 arms (§10.5) B and C now need `B4S_NDRAW_NO_WORKERS=1` as well (Super Ringan has no workers).

### 11.3 Should the memo be the default where the workers are off? (recommendation, not done)

**Recommendation: yes, under exactly this condition:** `B4S_SELECT_MEMO` unset **and** DrawPreparation starts no
workers (`BbNdrawGate::PrepWorkers(getenv("BB_PREP_WORKERS"), BbThreads::Available()) == 0`: the Ringan, Super Ringan
and Ultra Ringan presets, and any phone or env.txt that sets `BB_PREP_WORKERS=0`). There every draw comes to the memo,
and the memo is the worker-free fast path these phones lack. `B4S_SELECT_MEMO=0` stays the opt-out; phones with workers
keep the current selection (their prepared draws do not use the memo, and their 22-26 % unprepared draws gain less).

The evidence (measured):

| Phone, session | Check | GPU command thread on a CPU, memo off → on |
|---|---|---|
| Helio G99, Mali-G57 MC2, PM4 (`check`, round 2) | 0 differed, 116 windows, ~630 compared a frame | 15.4 → 12.2 ms a frame (−21 %), 23.10 → 18.12 µs/draw |
| Helio G99, Mali-G57 MC2, `check` + `=mesh` (round 3) | 0 differed, 106 windows, ~514 a frame, native draws included | - |
| POCO X3 NFC, Adreno 618, PM4 (`check`, round 4) | 0 differed, 73 windows, ~998 a frame | 27.7 → 18.3 ms a frame (−34 %), 30.84 → 24.77 µs/draw |

FPS was not lower with it on either phone (X3 20.0 both, at its cap; the G99 GPU-bound). The offline proofs (§6.4, §9.2)
cover the sharps and the slot-layout state; the fetch-shader part is covered by these phone checks only.

How to flip it later (one place): in `PipelineCache`'s constructor, when `B4S_SELECT_MEMO` is unset, take `Mode::On` if
`PrepWorkers(...) == 0`, and say so in the start-up line. Before that, one more `check` session on a third GPU family
(an Adreno 7xx at Ringan, or an Xclipse) would widen the evidence; the owner decides.

### 11.4 Build

- Branch `native-r4` from main `efba4a2`: `68a336f` (the gate), and this section.
- rn4qsla `~/ag/native`, lock taken, sources checked file by file against git.
  - arm64 (ARMv8.2): 27 objects rebuilt, **0 warnings**; `~/ag/native/out/jniLibs/arm64-v8a/libmain.so` (copy
    `~/ag/native/out/libmain-native-r4.so`), 21,219,904 bytes, sha256
    `5a7c5830d05aa98bda3aa98c6cb50ff80c6c933f51fe9f65eaa70eff89a7b1f1`, md5 `72a1643b2e9f133a21dfaacd06dac925`.
  - ARMv8.0 (`CPU=v80`, PCPORT/SDL/ADRENOTOOLS from `~/ag/b4s-ps4/src`): 27 objects rebuilt, **0 warnings**;
    `~/ag/native/out-armv80/jniLibs/arm64-v8a/libmain.so` (copy `~/ag/native/out-armv80/libmain-native-r4-armv80.so`),
    21,248,832 bytes, sha256 `76d90101f6ef7cfda063f71c9f1f1fb76b6d29aeb18b1884d09a85c8bca959eb`, md5
    `69a0cd0a91f4e0a1884fe5084b527ada`.
- `tools/ndraw/test/run.sh` with `GAME_CODE`: all passed (gate 42 checks, memo 106,928, cache guard 47, the walk against
  the game's executor).

### 11.5 Phone checks

- **A worker-less phone (G99, X3 NFC), env.txt `BB_FRAME_STATS=1` and `B4S_NDRAW_NATIVE=mesh`:** the "left off: the
  draw-preparation workers are off" line (on the G99 the Mali line comes first), no `Native mesh` lines, fps as without
  the switch.
- **A phone with workers (Poco X6 Kualitas), nothing changed:**
  ```sh
  b() { SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh "$@"; }
  b nr4-kq-mesh 120 B4S_PRESET=kualitas B4S_NDRAW_NATIVE=mesh
  b nr4-kq-base 120 B4S_PRESET=kualitas
  ```
  Expect `Native mesh` lines and no "left off" line in nr4-kq-mesh. On Super Ringan the X6 has no workers, so `=mesh`
  now stays off there unless `B4S_NDRAW_NO_WORKERS=1`.
