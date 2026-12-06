# GPU time per battle frame on the Adreno 710 (2026-12-06, agent GPU, offline)

**Goal:** the Osaka battle on the Poco X6 (Adreno 710, bundled Turnip Vauzi v4.6 = Mesa 27.0.0-devel
`6384fd6037`, 540p) from 26.6-27.7 fps to a steady 30, which means under ~33 ms of GPU work per frame.

**Where it stands (dev19):** the battle is GPU-bound. The presenter waits 24-28 ms per frame for the previous
frame's GPU work and the GPU command thread is idle 16-18 % (`20261206-q19-base`), so the GPU's frame is about
the frame time, ~36.5 ms. About 3.5 ms has to go.

**Short answer:**

- The tiler-specific waste in our command stream is real but small: about **1-2.5 ms** per frame, mostly the
  ~140-170 render passes per frame that buffer uploads split (`BB_TBR_HOIST`, built on 12-02, never measured
  while the GPU was the limit). Load/store ops matter only for passes Turnip runs in GMEM, and we do not yet know
  which those are.
- The two biggest reducible items are game content, not tiling: the water reflection (480x270 passes, ~2.7 ms)
  and the motion-blur tile max (48x27 pass, ~1.6 ms). Both have game patches ready
  (`build/out/patches-540p-shadow512-mobile.bin`, mobile-preset.md) that were never measured. Together they are
  the most likely way to 30 fps.
- Built this round, all off by default: a Turnip trace reader that shows for every kind of pass whether Turnip
  ran it in GMEM or sysmem, why, its GPU time and LRZ (`BB_TU_TRACE=1`); a cheaper per-pass profile
  (`BB_GPU_PROFILE=2`) with draws per pass and a summary by target set; and learned DONT_CARE stores for depth
  and stencil that nothing reads (`BB_TBR_DISCARD=1`).
- The phone arms (end of this file) settle the GMEM/sysmem question first. Then come the existing tiler flags,
  the patch, and the new store flag.

"Verified" = read in our code, in Mesa source or in a log; "inferred" = not checked to the end; "measured" =
phone logs.

## 1. Where the GPU time goes

**Sources** (measured, both from `build/phone-logs`, not in git):

- `20261203-m-all`: 30 profile blocks of heavy battle (1,300-1,800 draws per frame, 2,546 frames), 512² shadows
  (the current default). All the TBR flags were on (HOIST, MERGE, CLEARATT, DEPTHRW, STORE, BARRIER), so passes
  were not split by uploads.
- `20261202-gpuprof`: 13 blocks, 880 frames, 2048² shadows, TBR flags off (today's pass structure).

Both sessions were CPU-bound (21.7 and 29.6 ms per frame of "GPU idle between submissions"), so the GPU clock was
probably below its maximum (inferred: the governor follows load). Absolute ms from them run high. The table
therefore uses each item's **share of GPU busy time** in m-all and scales it to today's ~36.5 ms.

| # | What (BB_GPU_PROFILE labels) | m-all ms (share) | ≈ ms today | Reducible how | Tiler lever? |
|---|---|---|---|---|---|
| 1 | 960x540 RGBA8 + D32S8: scene, characters, decals (first-draw labels vary; 9.3 begins/frame) | 13.29 (35 %) | 12.9 | shader cost; LRZ; GMEM vs sysmem choice | partly (mode, LRZ, stores) |
| 2 | 960x540 colour only: the post chain (f842a908/c13b95af 3.4 ms at 2.9 begins; full-screen vs d5df186b with 5 pixel shaders, 4.4 ms; its R32F linear depth 0.74 ms) and sprites/effects (2ed6c486/093b44cd 1.65 ms at 5.4 begins) | 12.54 (33 %) | 12.2 | `--skip-filters` (mobile-max), fewer splits | splits only |
| 3 | labels below the top 30 (the tail) | 3.88 (10 %) | 3.8 | - | - |
| 4 | 480x270 RGBA8 + D32S8: the water reflection (scene drawn again, vs 83b62ec4 / 1249a401) | 2.79 (7.4 %) | 2.7 | patch `--no-water-reflection` | no |
| 5 | 512² R32F + D32S8 shadow casters (3-4 begins/frame) | 2.60 (6.9 %) | 2.5 | 512² already; depth not stored | small (stores, reopenings) |
| 6 | 48x27 A2B10G10R10 motion blur tile max (20×20 taps per pixel, latency-bound) | 1.62 (4.3 %) | 1.6 | patch `--motion-blur simple` | no |
| 7 | presenter post process | 0.69 (1.8 %) | 0.7 | (vk_presenter.cpp, not this agent's) | no |
| 8 | 480x270 colour only | 0.19 (0.5 %) | 0.2 | - | - |
| - | sum (GPU busy) | 37.60 | 36.5 | | |

In `20261202-gpuprof`, the default pass structure, the ~100 tiny sprite passes on one 960x540 target
(vs 3cd93830, 46.3 + 33.6 begins per frame) cost 1.32 ms together. That is 16.5 µs per begin, including the
sprites' own draws and the profiler's timestamp (verified, profile lines).

**What BB_TBR_STATS says about the default frame** (`20261203-m-ctl`, measured):

- 232 render passes per frame: 85 on new attachments and 147 begun again on the same ones.
- Of the 147: 139.5 split by a buffer copy (vertex uploads: the per-frame vertex buffer's V# reaches to its
  end), 3.4 by an image barrier, 3.0 by a clear in the pass and 1.0 by an image upload.
- 227 barriers per frame, 114 of them image barriers.
- With the TBR flags on (m-all): 52-60 passes per frame (46-54 new, 5 begun again) and 44-53 barriers.
- Load ops: 12 clears per frame already begin as `LOAD_OP_CLEAR`, and every depth clear is first in its pass
  (ndraw-native-design.md §1). `ClearImage` (`vkCmdClearColorImage` outside a pass) does not occur in battle.

## 2. What a tiler could save, item by item

| Item | Our frame (verified unless noted) | Expected saving at ~36.5 ms | Flag |
|---|---|---|---|
| **Passes split by buffer uploads** | 139-173 per frame at 960x540, 7 at 512². Each is an `endRendering`, a `vkCmdCopyBuffer`, a transfer→vertex barrier and a new begin with `LOAD`. Each piece then has 1-3 draws, so Turnip renders it in sysmem ("Too few draws to tune", §3) | **−0.7 to −1.5 ms** (inferred: 5-10 µs of drain and pass overhead per split, bounded by the 1.32 ms the 80 sprite pieces cost with their draws) | `BB_TBR_HOIST=1` (exists) |
| **Pass begun again after a clear / a depth-write toggle** | 2-3 clears in a pass and 2-3 depth-write toggles per frame | sysmem: ~0.05 ms. GMEM (shadow 512², 2.4 MB per store or load): up to −0.3 to −0.6 ms | `BB_TBR_MERGE=1`, `BB_TBR_CLEARATT=1`, `BB_TBR_DEPTHRW=1` (exist) |
| **LOAD where CLEAR or DONT_CARE would do** | All clears are already load ops. The remaining LOADs are of real contents (passes on targets drawn earlier). Post passes that overwrite everything have 1-4 draws, so they run in sysmem, where load ops cost nothing | ~0 | - |
| **STORE of attachments nobody reads** | Depth and stencil of the shadow maps (only the R32F colour is sampled), the last depth pass of a frame. Colour targets are sampled later | **0 to −0.5 ms**, and only for GMEM passes: 2.6 MB per 960x540 D32S8 store, 1.3 MB per 512² | `BB_TBR_DISCARD=1` (new) |
| **Resolves / MSAA** | None in battle: every pass is single-sample, no resolve labels in either profile | 0 | - |
| **Full-screen passes larger than needed** | The post chain runs at 960x540 (the game's own 1080p chain, scaled by the 540p patch). The 48x27 tile max is small but 1.6 ms | −1.4 to −1.6 ms (tile max), −1 to −4 ms (filters) | game patches |
| **Shadow maps** | 512² already (2048² cost 11 ms in gpuprof). Their depth is not sampled | covered by DISCARD/MERGE above | - |
| **Water reflection** | The scene drawn a second time at 480x270 | −2.5 to −3.5 ms | game patch |
| **Turnip's GMEM/sysmem choice** | Unknown which passes go GMEM | unknown, ±1-3 ms either way | `TU_DEBUG=sysmem`, `TU_AUTOTUNE_ALGO=prefer_gmem` (env only) |

**Renderer-side total: about −1 to −2.5 ms.** That alone is probably not enough for 30 fps. The two content
patches (−4 to −5 ms) are.

## 3. When Turnip renders in sysmem, and what triggers it in our frame

**Sources:**

- Mesa main `cc47bb0b` (2026-12-03, shallow clone on rn4qsla `~/ag/recomp/lift/mesa`): `tu_cmd_buffer.cc`
  `use_sysmem_rendering`, `tu_autotune.cc` `get_optimal_mode`, `tu_pass.cc` `tu_render_pass_bandwidth_config`,
  `tu_lrz.cc`, `freedreno_devices.py`.
- The Vauzi build itself (`third_party/drivers/vauzi-710-v4.6/libvulkan_freedreno.so`, its strings). It holds the
  same reason strings: "Too few draws to tune", "Non-framebuffer-space barrier", "VK_EXT_attachment_feedback_loop_layout
  may involve textures", "Can't fit attachments into gmem", "Too many tiles and HW binning is not possible",
  `prefer_sysmem`/`prefer_gmem`, `big_gmem`/`tune_small`. It has no "bandwidth"/"profiled" algorithm names.
  So its autotuner is the new one with the default algorithm only (inferred from the strings; the source of
  `6384fd6037` could not be fetched: gitlab answered with a bot check).

**Triggers, in Turnip's order, and our frame against each:**

| Trigger (`force_render_mode_reason`) | Our frame |
|---|---|
| `TU_DEBUG=sysmem` | not set |
| Can't fit attachments into GMEM | no. FD710 = A7XX gen1, 512 KiB GMEM, 1 CCU (Mesa main's table). 960x540 RGBA8 + D32S8 is 9 B/px, 4.7 MB, so 10 or more bins |
| Render area empty / tessellation / XFB / primitives-generated query without binning | no |
| **`disable_gmem`**: a pipeline created with feedback-loop flags | no: our pipelines do not set them (vk_graphics_pipeline.cpp) |
| **`disable_gmem`**: dynamic `ATTACHMENT_FEEDBACK_LOOP_ENABLE` on | the one feedback draw per frame (`feedback draws 1.0`), in a pass of its own (its layout change begins one) |
| **`disable_gmem`**: a pipeline barrier inside a pass with non-framebuffer stages | `Runtime::FlushBarriers` ends the pass before every barrier. Other barrier sites (buffer_cache.cpp:197, fault_manager.cpp) were not traced, so this is inferred for those. `BB_TU_TRACE` reports it if it happens |
| Too many tiles and HW binning not possible | possible for 2048² shadows (37.7 MB), not for 512² (inferred) |
| **Autotuner: fewer than 5 draws → SYSMEM** ("Too few draws to tune", unless `TU_AUTOTUNE_FLAGS=tune_small`) | **most of our passes**: the upload splits leave 1-3 draws per piece, and post passes have 1-4 |
| Autotuner, 5+ draws: bandwidth estimate. sysmem = clear bytes + samples × bytes per sample; GMEM = 1.1 × (load + store bytes per pixel) × pixels + draw bytes / 10 | our `LOAD` + `STORE` of every attachment makes GMEM look expensive. HOIST makes passes long enough to be tuned at all |

**LRZ** (`tu_lrz.cc`): off for a pass whose depth is neither cleared nor loaded, and after a depth-write with
`ALWAYS`/`NOT_EQUAL`, a compare-direction change with writes, or a pixel shader that writes depth. On A7XX
(`has_lrz_feedback`) it also works in sysmem. `BB_TU_TRACE` prints the reason per kind of pass. It is the next
lever for the 13 ms scene passes if they show LRZ off.

**What this means:** today nearly every pass runs in sysmem, so load/store ops cost little. What costs is the
number of passes: drains, pass setup, and the copy plus barrier per split. Once HOIST makes the scene passes
long, Turnip may move them to GMEM. With 10+ bins on a one-SP GPU, every draw's state is then replayed per bin,
and this can be slower than sysmem (inferred). That is why `TU_DEBUG=sysmem` is an arm next to HOIST, and why
`BB_TU_TRACE` comes first.

## 4. What was built (2026-12-06; off by default; built, not run on the phone)

### 4.1 `BB_TU_TRACE=1`: Turnip's own pass trace, summed in game.log (vk_tu_trace.{h,cpp}, vk_platform.cpp)

- **Mechanism:**
  - Before `vkCreateInstance`, it creates a pipe and sets `MESA_GPU_TRACEFILE=/proc/self/fd/<pipe>`,
    `MESA_GPU_TRACES=print` and `TU_GPU_TRACEPOINT=-all,+render_pass` (the last only if unset, so env.txt can
    add tracepoints like `+gmem_load,+gmem_store`).
  - Turnip's u_trace writes its text trace into the pipe. A thread `bb:TuTrace` parses it.
  - It checks first that the path opens. If it did not, u_trace would write to stdout, the game log.
- **Every 5 s it prints:**
  - `Turnip passes (BB_TU_TRACE, 5.0 s, N frames shown): P passes/frame, X ms/frame between their start and end
    timestamps; GMEM a passes b ms, sysmem c passes d ms; mode reasons per frame: ...`
  - Then up to 14 kinds of pass. A kind is width x height, attachment count, depth, and the bytes per pixel
    Turnip loads, stores and clears. For each: ms/frame, passes/frame, GMEM %, its ms and bins, draws per pass,
    LRZ on %, the mode reasons and the LRZ-off reasons.
  - Pairs of other tracepoints, if enabled, on one line.
- **Verified:**
  - The print format comes from the Vauzi binary's strings: `%016lu %+9d: `,
    `start_render_pass ... loadCPP=%u, storeCPP=%u, ... numberOfBins=%u` and
    `end_render_pass tiledRender=%s, forceRenderModeReason=%s, drawCount=%u, ..., lrz=%s, lrzDisableReason=%s`.
  - The variable names come from Mesa main's `u_trace.c` and `tu_tracepoints.py`. Turnip reads them in
    `tu_CreateDevice`.
  - Host test on rn4qsla (the file built with the NDK clang for x86-64, static, `~/ag/gpu2/test`): synthetic
    lines in that format went through `/proc/self/fd`, the parser and the summary, and gave the expected sums.
- **Inferred:**
  - That the Vauzi build emits these events on KGSL.
  - The cost: two GPU timestamps per pass, and the parsing on a little core.
  - Diagnostic arms only.

### 4.2 `BB_GPU_PROFILE=1|2`: draws per label, a summary by target set, and a cheaper mode (vk_gpu_profiler.{h,cpp}, vk_rasterizer.cpp `MarkPass`)

- **`=1`:** the timestamps are the same as before, so the numbers stay comparable with the old logs.
  - Each label row now also shows draws/frame.
  - A new block `GPU profile by target set` sums all labels of one target set (the label up to its shaders:
    size, formats, depth). The scene pass, whose first draw varies, adds up there instead of being spread over
    ten labels.
- **`=2`:** a pass begun again on the attachments of the open segment's pass gets no timestamp.
  - "Begun again" covers the same views with other layouts or clears, or a pass ended by a copy, barrier or
    upload. Its time stays with the pass, and the begin is counted in the begins/frame column.
  - One row per pass, and up to ~150 fewer `eAllCommands` timestamps per frame. Each of those serializes the
    GPU, so the profile disturbs less (inferred).

### 4.3 `BB_TBR_DISCARD=1`: learned DONT_CARE stores for depth and stencil (vk_tbr_discard.h, vk_scheduler.*, vk_rasterizer.cpp, vk_runtime.cpp)

- **Why learned, not proven:** the store op is fixed when the pass begins, and the PM4 path cannot see the rest
  of the frame. A proof needs the planned passes of nDraw M3 (ndraw-native-design.md §2 item 4).
- **Keys:**
  - Each pass on a depth image is keyed by (image, view, its order among that image's passes in the frame).
  - The rasterizer notes which image each depth view belongs to (`Scheduler::TbrDepthView`). Upscaler and
    proxy views are not noted, so they keep STORE.
- **Fate of a store:** the next thing that happens to that image on the GPU command thread decides it.
  - **Dead:** a pass that clears the aspect.
  - **Read:** any of these:
    - a pass that loads it (`LOAD`, a pass begun again, a resumed pass);
    - a `Runtime::Transit` with any access other than a depth attachment access (sampled, copied, cleared by
      copy, uploaded, downloaded).
- **Decision:** after 60 dead frames in a row (~2 s), that key's aspect is stored `DONT_CARE`.
- **Late read:** a read of contents stored `DONT_CARE` is a "late read". It blocks the key for the rest of the
  run and prints a line (the first 16).
  - That frame may have drawn with undefined depth, but only if the pass ran in GMEM. In sysmem the memory was
    written anyway.
- **Forgetting:** keys not seen for more than 2 frames start learning again (freed images, reused handles).
- **Colour:** not touched; colour targets are what later passes sample.
- **Stats line every 5 s:**
  - `TBR: BB_TBR_DISCARD per frame: depth stores, stored DONT_CARE (stencil), what was stored then: dead / read
    by a load / read by a sample/copy; late reads (and in the run); passes on an unknown view; keys, learned,
    blocked`.
- **Verified:**
  - Built.
  - Host test of the predictor (`~/ag/gpu2/test`), with these results:
    - a shadow-style depth cleared every frame is `DONT_CARE` from frame 61;
    - a depth sampled after its pass never is;
    - a pass whose contents the next pass loads never is, while that next pass is from frame 61;
    - a load after `DONT_CARE` counts as a late read and blocks the key;
    - an unknown view keeps STORE;
    - after a gap, the key learns again.
- **Inferred:** that every non-attachment access of a depth image goes through `Runtime::Transit`. The texture
  cache, copies, clears and downloads do, per the grep in renderer_vulkan and texture_cache.
- **Saving:** only for passes Turnip runs in GMEM. See §2.

### 4.4 Already in the tree (2026-12-02/03, off by default; never measured while GPU-bound)

`BB_TBR_HOIST` (no upload splits), `BB_TBR_MERGE`, `BB_TBR_CLEARATT`, `BB_TBR_DEPTHRW` (no reopenings after clears
and depth-write toggles), `BB_TBR_STORE` (never fires with DEPTHRW), `BB_TBR_BARRIER` (never fires),
`BB_TBR_STATS` (counts). Details in adreno-tbr-audit.md. They ran without problems in the 12-03 sessions (m-all,
d7-*, m-hoist); their effect on GPU time was never isolated.

### 4.5 Exactly what changed in the shared files

- **vk_scheduler.h:**
  - includes vk_tbr_discard.h;
  - adds the inline `TbrDepthView`, `TbrDepthRead` and `TbrDiscarding`;
  - adds the member `std::unique_ptr<Tbr::DiscardPredictor> tbr_discard`.
- **vk_scheduler.cpp:**
  - the constructor creates the predictor for the threaded (game) scheduler when `BB_TBR_DISCARD=1`;
  - in `BeginRendering`, after the `BB_TBR_STORE` block, when it is on: `OnBegin` decides `eDontCare` for the
    depth/stencil store ops, then `Report`.
  - Off, nothing changes.
- **vk_rasterizer.cpp:**
  - `BeginRenderingFull`, at the end of the depth branch: when DISCARD is on, `scheduler.TbrDepthView(view,
    image)`.
  - `MarkPass` (only with BB_GPU_PROFILE): it counts draws (`NoteDraw`); with `=2` it keeps the segment of a
    pass begun again on the same views (function-local `last_targets`/`last_key`).
- **vk_runtime.cpp:** `Transit`, when DISCARD is on, calls `scheduler.TbrDepthRead` for a depth/stencil image
  accessed other than as a depth attachment.
- **vk_platform.cpp:** `CreateInstance` calls `TuTrace::Prepare()` first.
- **vk_tbr.h:** the `Discard()` flag.
- **vk_gpu_profiler.{h,cpp}:** as in §4.2.
- **New:** vk_tbr_discard.h, vk_tu_trace.h, vk_tu_trace.cpp.

## 5. Build

- **Where:** shared tree on rn4qsla with `C:/Users/user/b4sps4_merge_build_gpu2.sh`, workspace `~/ag/gpu2`,
  base = HEAD 596c813 (the shared tree's copies of all 8 changed files matched it). Built in 81 s with 0
  warnings.
- **Output:** `~/ag/gpu2/out/libmain.so`, copy in `build/gpu2/libmain.so`:
  - sha256 `fe0e46c7a20813225ace86f7291496ccdd3aed90610baf66574e2582f087bc35`
  - md5 `f27906ad21a3885ad55356dfcfec5c50`
- **Also in it:** whatever other agents had applied to the shared tree by 17:04 (their deltas).

## 6. Phone arms, in order

- **Setup:**
  - Close the background apps and turn on Do Not Disturb (battle-stutter.md: other apps cost up to 10 fps).
  - One session, `COOL=40`, 120 s per arm.
  - Compare each arm only with the default run of the same session.
- **Command:** `SERIAL=<ip:port> COOL=40 bash tools/phone/battle_bench.sh <label> 120 KEY=VALUE...`
- **Diagnostic arms** (profile or trace on) give per-pass numbers, not fps.

| # | Label | KEY=VALUE | What to read |
|---|---|---|---|
| 1 | `gt-base` | (none) | fps, lowest, presenter wait ("waited outside the lock") |
| 2 | `gt-tu` | `BB_TU_TRACE=1 BB_TBR_STATS=1` | `Turnip passes`: GMEM vs sysmem passes and ms, reasons (expect "Too few draws to tune" ~150+/frame), the 960x540 +depth kinds' LRZ |
| 3 | `gt-prof` | `BB_GPU_PROFILE=2 BB_TBR_STATS=1` | `GPU profile by target set`: ms per kind of pass today (1.2 of the ranking, at today's clock) |
| 4 | `gt-hoist` | `BB_TBR_HOIST=1 BB_TBR_DEPTHRW=1 BB_TBR_MERGE=1 BB_TBR_CLEARATT=1` | fps vs 1 |
| 5 | `gt-hoist-tu` | 4 + `BB_TU_TRACE=1 BB_GPU_PROFILE=2 BB_TBR_STATS=1` | passes/frame ~55; which kinds now go GMEM; their ms vs arm 2/3 |
| 6 | `gt-sysmem` | `TU_DEBUG=sysmem` | fps vs 1 |
| 7 | `gt-hoist-sysmem` | 4 + `TU_DEBUG=sysmem` | fps vs 4 |
| 8 | `gt-discard` | 4 + `BB_TBR_DISCARD=1 BB_TBR_STATS=1` | fps vs 4; the `BB_TBR_DISCARD` line: stored DONT_CARE per frame, **late reads 0**; shadows and water look right |
| 9 | `gt-mobile` | `PATCH=build/out/patches-540p-shadow512-mobile.bin` before the command (launcher on "540p + scene views (eksperimen)" once; put it back after) | fps vs 1; water has no live reflection, motion blur simpler |
| 10 | `gt-mobile-hoist` | 9 + arm 4's flags (+ the winner of 6/7) | fps: the candidate default |
| 11-14 | repeat 10, 9, 4, 1 | | the order effect (heat) |

**Decisions:**

- **2:** if most GPU ms is in sysmem passes with "Too few draws to tune", the splits are the tiler waste (§2).
  If "Non-framebuffer-space barrier" or a feedback-loop reason shows up on big kinds, that is a new lever (a
  barrier inside a pass) and arm 2's line names the kind.
- **4 vs 1:**
  - ≥ +0.8 fps (≈ −1 ms): make HOIST, DEPTHRW, MERGE and CLEARATT the default.
  - If 4 is not better, read 5. Scene kinds now in GMEM with more ms than in 3 mean Turnip picked GMEM badly,
    and 7 should then beat 4. In that case set `TU_DEBUG=sysmem` (or `TU_AUTOTUNE_ALGO=prefer_sysmem`) in the
    app's env defaults.
- **6/7:** sysmem everywhere winning means GMEM is not worth it on this one-SP GPU at 540p. DISCARD (8) can
  then not pay, and only the pass count matters.
- **8 vs 4:** keep DISCARD only if it is faster, late reads are 0 and the visual check passes. It can only pay
  where 5 shows GMEM passes.
- **9/10:** the patch is the largest expected step (−4 to −5 ms). If 10 holds ≥ 29.5 fps with lowest ≥ 25, it
  is the default candidate. It is a visual change, so the owner decides. `mobile-max` (also skips DOF, bokeh,
  bloom and god rays) is the next step if needed.

## 7. Risks

- **`BB_TBR_DISCARD`:**
  - After a change in the frame's pattern (a new effect, a scene change), the first frame may draw with
    undefined depth in a GMEM pass: a one-frame shadow or depth flicker. The key is then blocked.
  - A depth access outside `Runtime::Transit` would be missed (none found).
  - Opt-in, visual check required.
- **`BB_TU_TRACE`:**
  - If the Vauzi build lacks the print path, nothing is printed (harmless).
  - If the reader thread falls behind, the driver's trace queue grows (memory) but the GPU thread does not wait.
  - It perturbs timing: diagnostic arms only.
  - With `MESA_GPU_TRACEFILE` already set in env.txt it does nothing.
- **`BB_GPU_PROFILE=2`:** a pass begun again because its layout changed is merged with the previous segment,
  so a short pass of another kind cannot hide in it (the views must match). The label's draw count includes
  every piece.
- **The ms estimates are inferred from old CPU-bound profiles** (scaled by share). The arm-3 profile at today's
  clock replaces them.
- **The mobile patch:**
  - It changes how water and motion blur look.
  - It patches code the recompiled module also holds. Those two setters then run under FEX (rarely called;
    inferred from the recomp bridge's rule that functions whose bytes differ run under FEX).

## 8. Phone results (2026-12-06, dev20)

- `gt-hoist` arm (`BB_TBR_HOIST=1 BB_TBR_DEPTHRW=1 BB_TBR_MERGE=1 BB_TBR_CLEARATT=1 BB_TBR_STATS=1`,
  20261206-d20-hoist): **16.3 fps, 127 of 131 samples under 18**, at a normal clock (2,044 MHz average). The owner
  saw grass and shadows flicker on the battle preparation screen in that run. Do not use the combination; next,
  each flag alone, with a screen recording of the preparation screen (build/phone-tools-tmp/prep_record.sh).
- Two 12 s recordings of the preparation screen with the default settings showed no flicker (grass, ground
  shadow and sky regions change by under one grey level between frames).
- The other arms were not run.
