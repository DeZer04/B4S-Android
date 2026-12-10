# nDraw native front end: design (M0, 2026-12-02)

Agent DRAW, owner's request (roadmap phase 3.1). Goal: draws recorded from the game's nDraw objects into
Vulkan without the game building PM4 for them and the renderer decoding it, with caches keyed by object
identity. Everything sits behind `B4S_NDRAW_NATIVE` (default off); the PM4 path stays the fallback, per
draw run. The existing GCN→SPIR-V translator, TextureCache and BufferCache are kept: no tiling, format or
shader code is rewritten. The guest-side map is in `ndraw-native-feasibility.md` §11 (executor, objects,
lifetimes) and §12 (frame protocol, memory rotation). "Verified" = read in the disassembly or the renderer
source; "inferred" = not traced to the end; "measured" = phone statistics (`B4S_NDRAW_STATS`, battle,
`build/phone-logs/20261202-ndraw/game.log`).

## 1. What a battle frame looks like (measured)

| | per frame |
|---|---|
| list entries / draws | ~1,076 / ~1,076, ~358 per context (3 contexts, balanced) |
| command types | t1 indexed 931, t0 auto 124, t4 clear 11, t5 ref 8 (+1 merged), t3 instanced indexed 3; no t2, no t6, no GS draws |
| render-target passes | ~50 (target changes within a chunk; RT-set switches 127-144; ~20 draws per pass); ~6.5 depth/stencil clears, all first in their pass |
| state | ~270-295 state-set switches (register writes: blend ~75, depth-stencil ~50, raster ~32); shader changes VS ~400-450, PS ~230 |
| distinct pipeline keys | 127-134, 99 % also in the previous frame |
| shaders / passes (progs) | 63-77 VS/PS, ~120 progs, 99 % persistent |
| textures / samplers | ~165 / ~15, 99 % persistent; ~2,600 / ~2,400 binds |
| CBs | ~1,500-1,750 distinct addresses, ~9,400-10,400 binds (~10 per draw, ~1.8-1.9 MB per frame); 53 % in cDraw's per-frame blocks, 46 % persistent |
| VBs / IBs | ~45 each, 96 % persistent |
| RT sets / state sets / bindings / geometries / commands | per frame, 100 % in cDraw's per-frame memory (triple-buffered) |
| same as the previous draw | textures+samplers ~61 %, vertex+index ~50 %, CBs ~28 %, everything ~18 %; the pipeline key changes in ~45 % of draws |

Consequences: pipeline and texture/sampler state is almost entirely persistent and repetitive (cache by
identity); CB data is per draw (a ring); per-frame objects (RT sets, state sets, bindings) are keys only
within a frame.

## 2. Approach and milestones

The front end is built in layers, each validated against the PM4 path before the next replaces anything.

1. **Capture and ordering (M1).** The wrapper on 0xdbf170 (it exists: `b4s_recomp_bridge_wrap`,
   `ndraw_stats.cpp`) splits each context's chunk into runs. A run of draws handled natively gets a private
   PM4 NOP marker in the context's DCB at its place; the other runs go to the original executor, which
   writes their PM4 as today (§3). The renderer's GPU command thread records a native run when it reaches
   its marker, in stream order with everything else.
2. **Native transport (M1).** For each native draw the recorder produces exactly the state the PM4 path
   would have: the context registers from the state objects (they are precomputed register values, §5), the
   user data and resource table the Gnmx LCUE would have built (§5.2), and then runs the renderer's existing
   draw path (`Rasterizer::Draw`: pipeline cache, binding, upscaler hooks, barriers, render passes). Nothing
   below changes. Gain: no guest PM4 for these draws, no PM4 parsing and register replay on the command
   thread. Validated by a shadow mode (§7.1) that compares the synthesized state with the decoded state of
   the very same draw before any native-only replay.
3. **Object-identity fast paths (M2).** On top of 2, the per-draw work the PM4 path repeats is skipped
   when the objects are the same: the pipeline selected by an identity key instead of the register hash,
   prepared sharps and image views per nDraw::Texture/SamplerState, bind skipping, a CB ring. This is where
   the GPU command thread's time goes (binding ~60 %, pipeline lookup 13 % of its per-draw cost).
4. **Pass planning (M3).** With the whole chunk known at capture, passes are planned before recording:
   merging, clears as loadOp, DONT_CARE/NONE stores.
5. **Later, with LIFT's offline translation:** shaders translated with the game's InputResourceOffsets
   tables, so resources bind by API slot and no user data is synthesized at all (§9.1); recording on the
   guest render threads (§4).

## 3. Ordering: the private NOP marker

### 3.1 What stays PM4 (verified)

Per frame and context the DCB holds, in order:
- context 0: begin-frame 0xdbed50 (`DrawInitDefaultHardwareState200`, compute static thread management,
  `InsertWaitFlipDone` for display buffer (frame − 1) % 3, EVENT_WRITE_EOP timestamp to [sRender+0x11008d8],
  a GfxContext reset per context);
- the executor 0xdbf170's output for the context's chunk;
- last context: end-frame 0xdbf800 (EOP timestamp to [+0x11008e0], EOP frame label to [+0x11008c8]);
- the flip NOP that `sceGnmSubmitAndFlipCommandBuffers` appends.

Only the executor's output is replaced; begin/end-frame, the labels and the flip stay PM4 and keep their
order because the marker takes the executor's place in the same DCB.

### 3.2 The marker

- **Where it is written.** By the wrapper, on the render thread, into the GfxContext's DCB (GfxContext +0:
  +0 begin, +8 end, +0x10 cursor, +0x18 out-of-space callback, +0x20 its argument; verified, §5.2 of
  the feasibility doc). Space check as every Gnm DCB method does: if fewer than N dwords remain, call the
  callback (guest code, through `b4s_recomp_call` with the wrapper's context). Type-3 NOP header
  (opcode 0x10, count N − 2) with payload: magic `'NDRW'`, version, the run descriptor (§3.3) pointer,
  context index, frame number. The decoder's NOP handling (`liverpool.cpp`, `PayloadType` switch) gets a
  case for the magic; unknown payloads are ignored today, so an old renderer skips markers (it would then
  draw nothing for those runs: the toggle must be set on both sides; the wrapper checks a renderer flag).
- **Runs.** The chunk is split at top-level entries into runs of native-eligible and PM4 draws. For a PM4
  run the wrapper sets the context descriptor (sRender +0x1100900 + ctx·0x20: entries, count) to the run's
  sub-range and calls the original executor, then restores it. The executor reads entries/count only at
  its entry (verified), starts with a cleared state record each call (so every run re-emits its state:
  correct, slightly more PM4) and on context 0 re-emits the 3 context-0 registers (harmless). Type-5 pairs
  never straddle a run boundary (the second entry joins the first's run); type-6 nested lists are one
  entry (PM4 when they contain anything ineligible; none in battle).
- **Native-only chunk.** If every entry is eligible, the wrapper writes one marker and does not call the
  executor; it then returns like the function would (`rsp += 8`, callee-saved registers untouched: the
  wrapper does not modify c otherwise).
- **Fallback.** Any capture problem (unknown type, null object the executor would also reject, DCB out of
  space without a callback) makes the run PM4. The PM4 path is complete on its own at every run boundary.

### 3.3 What a run descriptor holds, and lifetimes

M1 keeps the descriptor small: `{entries*, count, ctx, frame}` plus a per-run arena for anything the
capture resolves (keys, snapshot of CB data if needed). The objects it points to are read by the command
thread when it reaches the marker:
- the flattened list (sRender +0x8678c0, 2 × 4 MB, buffer = frame & 1): **corrected in §15.1**. It is
  rewritten by sRender::render(j+2), possibly while D(j) is still being decoded, so the marker carries a copy of
  the entries;
- commands, RT sets, state sets, bindings, geometries live in cDraw's frame % 3 blocks (rewritten from frame
  F + 3 on): safe;
- CB data is read at record time through the buffer cache as today (snapshot rules of lever 2 apply).
The arena is per context and double-buffered by frame parity, freed when the next-but-one frame's first
marker of the context is decoded.

## 4. Threading

- **Capture** runs on the three render threads (`rendering` 0xdbe020 for context 0, `renderingSub`
  0xdbe0a0 for 1-2, or the main thread in 0xdbec30 in single-threaded mode), in parallel, before the
  submit. It only reads guest objects and writes the marker (and in M2+, keys into the run arena).
- **Recording (M1-M3)** runs on the GPU command thread at the marker, in stream order, through the existing
  Rasterizer and scheduler. This is the only thread that owns the TextureCache/BufferCache/pipeline cache
  state today (the draw pipe aside, which stays off), so no new locking is needed. The Vulkan recording
  thread(s) keep executing the recorded closures as today.
- **Moving work off the command thread (M2+).** Everything that depends only on immutable objects can be
  computed at capture on the render threads: the identity keys (pipeline key, texture/sampler tuple, IL +
  strides), CB sizes and addresses, pass boundaries. The command thread then does cache lookups and records.
  Lookups by key into caches the command thread owns need no lock if capture only computes keys.
- **Parallel recording (later).** Recording the three contexts on three threads into secondary command
  buffers needs thread-safe texture/buffer caches; out of scope until M3 shows the command thread is still
  the limit.

## 5. State synthesis (M1)

### 5.1 Registers from the objects (verified field offsets, feasibility doc §11.3)

| Source | Registers |
|---|---|
| RT set | CB_COLOR0..3_* from each bound RTV's `sce::Gnm::RenderTarget` (11 dwords at RTV+0x20 → struct), DB_* from the DSV's DepthRenderTarget (12 dwords), with the executor's rules (a null RTV keeps the slot; the DSV is replaced, null included); viewports (scale/offset from the rect, z 0..1), PA_CL_VTE_CNTL, guard band, screen scissor and per-viewport scissors as 0xdc0870 / 0xee92a0 compute them (inferred formulas: transcribe from the disassembly, verify in shadow mode) |
| state set | CB_BLEND0_CONTROL, CB_TARGET_MASK, DB_ALPHA_TO_MASK, CB_BLEND_RED..ALPHA (colour/255); DB_DEPTH_CONTROL, DB_STENCILREFMASK(_BF), DB_STENCIL_CONTROL; PA_SU_SC_MODE_CNTL, PA_SC_MODE_CNTL_0/1, POLY_OFFSET_* of the raster variant |
| binding | VGT_PRIMITIVE_TYPE from the header; shader registers from the VsShader/PsShader structs (what `sceGnmSetVsShader`/`SetPsShader` write: 29 dwords from the struct, the HLE already parses them); VGT_SHADER_STAGES_EN 0 (no GS in battle) |
| geometry | INDEX_BASE / INDEX_BUFFER_SIZE / INDEX_TYPE 16-bit from the IB; VGT_INDX_OFFSET from the command; NUM_INSTANCES |
| type 4 | DB_RENDER_CONTROL depth/stencil clear enables, DB_DEPTH_CLEAR, DB_STENCIL_CLEAR around the full-screen draw |
| context 0 start | VGT_MULTI_PRIM_IB_RESET_EN = 1, VGT_MULTI_PRIM_IB_RESET_INDX = 0xffff, PA_CL_CLIP_CNTL = [sRender+0x11008b8] |
| begin-frame defaults | `DrawInitDefaultHardwareState200` (PM4, stays in the stream: the decoder applies it as today) |

The recorder keeps its own register file per context (a copy of the decoder's at the marker, so the
begin-frame defaults are in it) and writes only what the executor would emit, with the executor's change
rules (pointer/id compares, §11.3): the state matches the PM4 path's register for register, which the
shadow mode checks.

### 5.2 User data and the resource table: the LCUE (the riskiest part; inferred)

The shaders read their descriptors from user SGPRs or from a table a user-SGPR pair points to
(`Shader::Info::ReadUdSharp/ReadUdReg`, verified). In the PM4 path the Gnmx LCUE (GfxContext+0x2c8)
builds both: the setters record the shader, fetch shader, modifier and InputResourceOffsets pointers (VS:
cue+0xc088/+0xc108/+0xc140/+0xc168; PS: +0xc080/+0xc160; verified) and the API-slot descriptors; preDraw
0xeee100 (4.7 KB, not traced) lays them out per the InputResourceOffsets table (u16 per API slot: textures
+0x22 + 2·slot, samplers +0x62, CBs +0x82, VBs +0xaa; bit 15 = user SGPR (value & 0x3fff), else dword
offset in the stage's table; 0xffff unused; feasibility doc §7) and writes the table into DCB memory, the
pointer into a user-SGPR pair, the fetch shader address into the VS's fetch-shader SGPRs.

The recorder does the same into a host-memory table per draw (the translator dereferences the pointer as
a host address; tables live in the run arena) and user data per stage. Open points, all checked by the
shadow mode before use: the user-SGPR numbers of the table pointer and of the fetch shader (from the
shader's input usage slots, which the VsShader/PsShader structs carry), whether preDraw copies descriptors
verbatim (T# from Texture+0x40 → 8 dwords, S# from SamplerState+0x50, CB V# as 0xee5fa0 builds it, VB V#s
as 0xee5e80 builds them) and DMA_DATA (6 sites in preDraw) uses. If the LCUE layout proves hard to match,
the fallback is to read the user data and table the PM4 path produced for the same pass/IRO once and reuse
the layout (a per-(shader, IRO) layout cache learned in shadow mode).

## 6. Side effects of 0xdbf170 the game depends on

From the executor and its helpers (verified for the executor, 0xdc02a0, 0xdc0870, 0xdc0b10, 0xdc0dd0,
0xdc1060; inferred for LCUE preDraw 0xeee100):
1. **PM4 in the context's DCB.** Replaced by the marker. The game never reads it back (only the submit).
2. **DCB chunk bookkeeping.** The out-of-space callback may add chunks (GfxContext +0x130 table, count
   +0x2b0) that the submit 0xdbce00 gathers. A marker is a few dwords; the callback is called the same way
   when needed, so the bookkeeping stays consistent.
3. **GfxContext/LCUE state** (the CUE's recorded pointers, dirty flags, the GS-mode record at +0xc338/
   +0xc818, the CPU-side resource tables). Reset at every frame's begin (0xeefd60 → LCUE reset 0xeedfe0);
   not read by the game outside the executor; nothing after the executor in the same frame uses it except
   end-frame's EOP writes (DCB methods only). A PM4 run after a native run starts with a cleared executor
   record and re-binds everything (the LCUE re-emits on first use).
4. **HLE `sceGnmSet{Vs,Ps,Es,Gs}Shader`** (via 0xee8820.. from preDraw): they only write packets into the
   DCB (verified for `sceGnmSetVsShader` in gnmdriver.cpp: SPI_SHADER_PGM_LO_VS = regs[0], RSRC1/RSRC2 =
   regs[2] (with the modifier applied) / regs[3], PA_CL_VS_OUT_CNTL = regs[6], SPI_VS_OUT_CONFIG = regs[4],
   SPI_SHADER_POS_FORMAT = regs[5]; the PS setters likewise). No other state.
5. **Memory the executor writes:** its stack record, the GfxContext, DCB memory (packets, 16-byte border
   colour blocks from the DCB, LCUE tables). No game object is written (verified for the helpers; preDraw
   inferred).
6. **GPU-visible effects the native path must reproduce:** draws, the type-4 depth/stencil clears,
   ACQUIRE_MEM cache flushes for render targets read as textures (the renderer's barriers handle these from
   the image usage; the native path need not emit them), the border-colour table (TA_BC_BASE_ADDR: samplers
   with border-colour type 3 need the float4 at SamplerState+0x40), VGT/PA state above.
7. **Nothing reads GPU results back** (no queries, no compute, labels only from begin/end frame; phase 0).

## 7. Validation

### 7.1 Shadow mode (`B4S_NDRAW_NATIVE=shadow`, M1 first deliverable)

The wrapper writes a marker before each chunk and still calls the original executor. At the marker the
recorder synthesizes the state for the chunk's draws without drawing; at each following PM4 draw of the
same context the decoder compares, draw by draw: the register blocks the draw uses (CB/DB/PA/VGT/SPI), the
user data per stage, every sharp the pipeline reads (T#/S#/V#), the pipeline key, vertex inputs, index
buffer and counts. Per-draw mismatches are counted by field and logged with the first differing values
(rate-limited), and draws that match become eligible per (command type, pass class). Zero visual risk; it
proves the synthesis on real frames before anything is drawn natively. The `B4S_NDRAW_DUMP` captures plus
`tools/ndraw/ndraw_decode.py` reproduce the synthesis offline for debugging.

### 7.2 Image compare (M1 for the first pass class, then per milestone)

- **Offline:** the same scene captured twice is not frame-exact (the game is not deterministic), so the
  compare runs inside one frame: `B4S_NDRAW_NATIVE=compare` renders a native-eligible run twice, once from
  the PM4 path into the real targets, once natively into shadow copies of its targets (same input images,
  same CB snapshots), and copies both to a staging buffer every N frames; a tool computes per-pass SSIM and
  max absolute difference and writes PNGs of the worst passes (BB_FINAL_DUMP_TRIGGER-style, pulled by the
  main session). Expected: bit-identical for M1 (same pipelines and sharps), so any difference is a bug.
- **Phone A/B:** `B4S_NDRAW_NATIVE=0/1` with Frame stats (GPU thread µs/draw, fps), plus screenshots of the
  battle scene for eyeballing.

## 8. Caches (M2)

| Cache | Key | Value | Validation |
|---|---|---|---|
| pipeline | (VsShader*, PsShader*, fetch shader, InputLayout*, strides, BlendState id, DSS id, RS id + variant, prim type, RT/DSV format words, sample count, render-target scale flags the renderer adds) | `GraphicsPipeline*` and its stage infos | the objects are persistent (99 %); content words are part of the key, so a freed and reused pointer with other content misses |
| prepared sharps | binding resource tuple: Texture* list (+ the T# words), SamplerState* list (+ S#) per stage | resolved image views, samplers, the texture cache's image ids | T# words compared on hit (32 B per texture) |
| bind skipping | previous draw's tuple per stage | skip descriptor writes / pushes when equal | — |
| vertex inputs | (InputLayout*, VB* ×4, offsets, strides, instance step) | prepared vertex inputs | VB address/size words |
| CB ring | per draw: (address, size) list | ring offsets | data copied every draw (per-frame CBs) or reused while the source is unchanged (persistent CBs, write tracked) |

**CB ring and descriptors.** Today every CB is a storage buffer bound through push descriptors
(`GraphicsPipeline::BuildDescSetLayout`: eStorageBuffer, push-descriptor layout when it fits; verified).
Push-descriptor layouts cannot contain dynamic-offset descriptors, so a ring with dynamic offsets needs a
non-push layout for the native pipelines: one descriptor set per (pipeline layout, texture/sampler tuple)
cached, and the CBs as STORAGE_BUFFER_DYNAMIC (or UNIFORM_BUFFER_DYNAMIC where the translator's access
allows) into one ring buffer, so a draw only sets offsets. On Qualcomm's driver push descriptors are
costly (roadmap), on Turnip cheap; both layouts are kept selectable. With LIFT's offline translation the
layout is ours from the start (§9.1).

## 9. Interfaces with other agents

### 9.1 LIFT (offline shader translation)

What the front end needs per shader (proposal):
- **Key:** the shader's code address and size (from the VsShader/PsShader struct's SPI_SHADER_PGM_LO/HI
  registers; the struct pointer is persistent), a hash of the code, the stage; for VS the fetch shader
  address or, better, the InputLayout's element list (stream, offset, per-instance, format) so vertex input
  comes from the layout directly.
- **Resource model:** the game's InputResourceOffsets table for the shader (VS object +0x34, PS +0x20).
  Translated SPIR-V should address resources **by API slot class**: textures t0..tN, samplers s0..sN, CBs
  c0..cN, VBs v0..vN, each with a fixed binding number derived from (class, slot), so the front end binds
  from the binding object's resource array without synthesizing user data or tables.
- **Out:** SPIR-V, the binding table {class, slot, binding, descriptor type, written}, vertex attribute
  locations, PS interpolants / VS outputs for pipeline linking, and the specialization data the renderer
  needs (formats that change codegen: the renderer's current key fields).
- **Pipeline creation** stays in the renderer (keys from §8); a persistent VkPipelineCache warmed at load.

### 9.2 GPU agent (render passes, vk_scheduler)

- M1-M2 go through `Rasterizer::Draw` and the scheduler's existing BeginRendering/EndRendering: no change
  there.
- M3 needs: begin a planned pass with explicit loadOp (CLEAR with values, LOAD, DONT_CARE) and storeOp
  (STORE, DONT_CARE, NONE) per attachment, and to keep the generic pass-break and MaybeSplit logic from
  cutting a planned pass. Proposal: a `PlannedPass` struct handed to the scheduler (attachments, ops, clear
  values) and a scope during which the native recorder owns pass boundaries.

## 10. Risks

1. **LCUE layout (§5.2).** Mitigation: shadow mode before use; the per-(shader, IRO) layout learned from
   the PM4 path as fallback; long term LIFT's API-slot translation removes it.
2. **Renderer features keyed on register state** (upscaler's display-pass and scene detection, motion
   vectors, fast-clear elimination, depth copies, `FilterDraw`): M1 reuses `Rasterizer::Draw`, so they see
   the same registers; M2 fast paths must not skip their hooks (they run per draw today).
3. **Mixed runs cost more PM4** at run boundaries (cold state per executor call): acceptable while pass
   classes are enabled one by one; native-only chunks have none.
4. **Two paths to keep correct:** the shadow compare stays available as a regression check.
5. **Unverified:** preDraw 0xeee100 in full; the viewport and guard-band formulas of 0xdc0870 transcribed
   exactly.

## 11. M1 plan (next)

1. Marker plumbing: wrapper runs and markers (`B4S_NDRAW_NATIVE=shadow|1`), the NOP case in the decoder,
   the run arena; unit test with the synthetic sRender of `tools/ndraw/test` (marker bytes in a fake DCB,
   run splitting, type-5 pairs).
2. State synthesis for the simplest pass class: full-screen post passes (type 0, no VB/IB, 3-6 vertices,
   one RT, few textures, few CBs) — then the type-4 clears.
3. Shadow compare on the phone (counts of mismatching fields per draw class).
4. Native replay of that class (`B4S_NDRAW_NATIVE=1` only for it) and the in-frame image compare.

## 12. M1 status (2026-12-02): shadow mode built

`B4S_NDRAW_NATIVE=shadow` is built (libmain 43bbbdee…); nothing is drawn natively yet.

- **Guest side** (`runtime/b4s/ndraw_stats.cpp`, `WriteMarker`): the 0xdbf170 wrapper writes the marker NOP
  (header 0xC0081000, payload `MarkerMagic`, version 1, sRender, entries, count, context, frame number) at
  the context's command-buffer cursor and moves the cursor, then calls the executor unchanged. A buffer with
  no room gets no marker (logged once). Unit test: `tools/ndraw/test/test_marker.cpp` (22 checks: bytes,
  cursor, the executor writing after it, the no-room path).
- **Renderer side** (`runtime/gpu/shim/bbport_ndraw.{h,cpp}`):
  - The decoder's NOP case (`liverpool.cpp`) hands the marker to `BbNdraw::OnMarker`, which walks the chunk
    with the executor's exact change rules and records per draw the expected registers (only those the chunk
    has written so far), draw parameters and descriptors.
  - `Rasterizer::Draw` calls `OnDraw` (before filtering: registers, count, start, base vertex, instances,
    index base and type) and `OnPipeline` (after pipeline selection: every T#/S#/buffer V# the stages fetch
    must be one the draw's binding object implies, or for buffers lie in one of its vertex buffers).
  - Skipped with the draw pipe on.
- **Register encodings used (verified, the Gnm methods' SET_*_REG numbers and masks):** CB_COLORn_* 0x318 + 15n
  (RenderTarget dwords 0-10, or only CB_COLORn_INFO = 0 when its base is 0); DB 0x10-0x17, 0x0f, 0x02, 0x05,
  0x2af (or Z/stencil info 0 when both read bases are 0); CB_BLEND0_CONTROL 0x1e0 & 0xffff1fff;
  CB_TARGET_MASK 0x8e; DB_ALPHA_TO_MASK 0x2dc; CB_BLEND_RED..ALPHA 0x105-0x108; DB_DEPTH_CONTROL 0x200
  & 0xc07007ff; DB_STENCIL_CONTROL 0x10b & 0xffffff; DB_STENCILREFMASK(_BF) 0x10c/0x10d;
  PA_SU_SC_MODE_CNTL 0x205 & 0x393fff; PA_SC_MODE_CNTL_0 0x292 = (w+0x2c & 1) | ((w+0x28 << 1) & 2);
  POLY_OFFSET 0x2df-0x2e3; VGT_INDX_OFFSET 0x102; VGT_PRIMITIVE_TYPE uconfig 0x242 & 0x3f;
  SPI_SHADER_PGM_LO_VS sh 0x48 / _PS sh 0x08 = [shader struct + 8] (the HLE setters' regs[0]).
- **Not compared yet:** (viewports and scissors: added in §14.1) POLY_OFFSET_DB_FMT_CNTL, the user-data
  layout itself (descriptors are compared by content, which is what decides correctness), vertex input
  formats, the ES/GS stages (none in battle).

**Reading the result** (stats window, `BB_FRAME_STATS=1`): `Native shadow (B4S_NDRAW_NATIVE): M markers/frame;
draws compared N/frame, X % fully matched (post …, clear …, other …); PM4 draws without a marker …, expected
draws not seen …; mismatches per frame by field: …; descriptors read per frame: T# … (… unexplained), S# …,
buffers …`, then up to 12 `Native shadow: first difference: <field> reg <n>: expected <v>, got <v> (type, class)`
lines. Expected: about 3 markers per frame, draws compared equal to the frame's draws, no draws without a
marker; every mismatch field and every unexplained descriptor is a gap in the synthesis to fix before native
replay of that class.

## 13. Status (paused 2026-12-02, owner's request)

**Done:**
- M0: this design.
- M1 step 1: `B4S_NDRAW_NATIVE=shadow` (§12): markers, chunk walk, per-draw compare of registers, draw
  parameters and descriptors, the stats-window report.
  - Unit tests: `tools/ndraw/test/run.sh`, including `test_marker.cpp`.
  - Built: libmain 43bbbdee…, 0 warnings; the tree is buildable.
- The BB_DECODE_COPIES / BB_EARLY_LABEL back-pressure in `Rasterizer::Flush` counts frame-end flushes, not
  scheduler ticks (for GPU's BB_EARLY_SUBMIT).

**Not yet run:** the shadow mode on the phone (env: `B4S_RECOMP` as usual, `B4S_NDRAW_NATIVE=shadow`,
`BB_FRAME_STATS=1`, draw pipe off; what to look for: §12).

**Next, in order:**
1. Phone shadow run; fix every mismatch field and unexplained descriptor, starting with the post-pass class.
2. Viewport and scissor synthesis (0xdc0870's math), added to the compare.
3. The per-pass dump with shader code bytes for LIFT (pass → VS/PS code address, size and bytes, both
   InputResourceOffsets, InputLayout elements, fetch-shader address), and its format sent to LIFT.
4. Native replay of the post-pass class (`B4S_NDRAW_NATIVE=1`): run splitting in the wrapper, register and
   user-data synthesis feeding `Rasterizer::Draw`, the in-frame image compare (§7.2).
5. Then type-4 clears, M2 (all types, identity caches, CB ring), M3 (planned passes via GPU's agreed
   `PassOps` / `BeginPlannedPass` / `EndPlannedPass`, §9.2).

**Agreed with other agents:**
- LIFT: shader key = code hash + stage + InputLayout + InputResourceOffsets. From LIFT's
  `docs/research/shader-offline.md` (paused the same round):
  - The shaders live in 100 `nativePS4/sa/PS4/*.arc` packages, each one zlib `rShaderPackage` (`SPK `): 64,899
    unique programs (63,968 PS, 928 VS).
  - Each program has a Shdr metadata block (resource and semantic names, input-usage slots) before its GCN code;
    the `OrbShdr` footer's shader_hash is what the renderer keys on today.
  - The InputResourceOffsets can probably be computed at Prepare from the input-usage slots (Gnmx
    generateInputResourceOffsetTable; not verified: the per-pass dump is the check).
  - The InputLayout is not in the packages: it needs the per-pass dump (step 3 above).
  - Today's backend has one push-descriptor set, all buffers as SSBOs, bindings numbered across the stages;
    slot-addressed bindings with dynamic-offset UBOs need a SPIR-V backend change (M2).
- GPU: the PassOps API for M3. `is_clear` / `clear_value` stay the load-op carrier; store ops are picked in
  one place (BB_TBR_STORE in `Scheduler::BeginRendering`).

## 14. M1, second round (2026-12-02): viewports and scissors, the pass dump

Only the phone tests were paused, so this round ran off the phone.

### 14.1 Viewports and scissors in the shadow compare

0xdc02a0 handles the viewports and scissors after the render-target and depth slots. It calls 0xdc0870 and the
Gnm methods 0xee91b0, 0xee9390, 0xee7ca0, 0xee7d20, 0xee7da0 and 0xee92a0. The rules are in the header of
`runtime/gpu/shim/bbport_ndraw_viewport.h` (`RectState::Apply`):
- The rects are clamped to the target size and compared with the state record's copies (+0xa8, +0xe8).
- Viewports 0..count-1 are written only when one below the count changed:
  - scale w/2, −h/2, 1;
  - offset x0 + w/2, y0 + h/2, 0;
  - z range 0..1.
- With them come:
  - PA_CL_VTE_CNTL = 0x43f;
  - PA_SU_HARDWARE_SCREEN_OFFSET from viewport 0's centre, in 16-pixel units, masked with 0x1fc;
  - the guard band's CLIP_ADJ from viewport 0, and DISC_ADJ = 1.
- A scissor is the intersection with viewport rect i. An empty result means the whole viewport. TL bit 31 is set.

`Walk::RtSet` applies these rules. The compare gains two fields: `viewport` (0xb4.., 0x10f.., 0x206, 0x8d,
0x2fa-0x2fd) and `scissor` (0x94..).

**Verified against the game's own code:**
- `tools/ndraw/test/game_code.py` copies 0xdc02a0, its callees and their constants out of the boot image into a
  blob. The blob stays under build/.
- `tools/ndraw/test/test_viewport.cpp` maps the blob at its image offsets on x86-64 Linux and calls 0xdc02a0
  natively on random RT-set records. Sequences start from a zeroed state record, and some rects repeat. The PM4
  it writes is compared with `RectState::Apply`, bit for bit and in order.
- Result on rn4qsla at -O2: 130,917 calls, 2.33 M register writes, 0 differences. `run.sh` runs this test when
  `GAME_CODE` is set.
- The float math is IEEE single with one rounding per operation (`#pragma clang fp contract(off)`), so arm64
  gives the same bits. The one exception is a NaN guard band from an empty viewport 0 (0/0): the sign of the
  default NaN differs between x86 and arm64. Random rects never produced it.
- unicorn 2.1 was tried first and is unusable here: it ignores VEX.vvvv in 3-operand AVX instructions.

### 14.2 The pass dump for the offline shader work (`B4S_NDRAW_PASSES=1`)

`runtime/b4s/ndraw_stats.cpp` writes each distinct pass the executor binds once, to
`<dir>/ndraw-passes-<date>-<time>.bin`:
- `<dir>` is `B4S_NDRAW_DUMP_DIR`, else the log folder.
- The option implies the statistics walk.
- The file is flushed after each pass.
- Passes are deduplicated by content (binding dwords, layout, shader hashes, tables, fetch shader, modifier), not
  by pointer.
- All bytes go through the pipe-based SafeCopy, so a bad pointer sets a flag instead of crashing.
- The 5 s report gets a line `ndraw: passes: N distinct written ...`.

The reader is `tools/ndraw/ndraw_passes.py <file> [--extract <dir>]`. The extract gives:
- per shader: `<stage>-<hash>.sb` and `.gnmx`;
- per pass: `pass<n>.txt` (bindings by class and API slot, layout elements), `pass<n>-iro<object>.bin` and
  `pass<n>-fetch.bin`.

Format (little endian; records are {char tag[4]; u32 0; u64 size; payload}, as in the capture):

| Record | Payload |
|---|---|
| file header | "B4SPASS1", u32 version 1, u32 0, u64 image base |
| `PASS` | u64 pass*, VS object*, PS object*, GS object*, content key; u32 frame, u32 flags (bit 0 ES+GS, bit 1 something unreadable); the records below follow inside this payload |
| `BIND` | u32 group counts for VS/ES, PS and GS (byte 0 dwords, 1 samplers, 2 textures, 3 CBs), u32 n; then n binding dwords (bits 0-5 API slot, 6-15 resource index, 16-31 CB size) |
| `ILAY` | u64 InputLayout*, u32 n, u32 0; then n elements of 16 B (+0 stream, +4 offset, +8 per-instance byte, +0xc format) |
| `SHDR` (per shader) | u32 stage (0 = the VS object's VS, 1 = PS, 2 = GS, 3 = the VS object's ES), u32 flags (1 footer after `s_mov_b32 vcc_hi`, 2 found by search, 4 missing), u64 Gnmx struct*, u64 code address (PGM_LO/HI), u64 OrbShdr shader_hash, u32 length (from the footer), u32 struct bytes (0x40), u32 code bytes, u32 0; then the struct's first 0x40 bytes, then the code from its start through the footer (28 bytes) |
| `IRO ` (per shader object) | u32 object (0 = VS object +0x34, 1 = PS object +0x20, 2 = GS object +0x20), u32 bytes (0xdc), u64 address; then the table |
| `FTCH` | u64 address, u32 modifier (VS object +0x30), u32 bytes, u32 ended at s_setpc_b64, u32 0; then the fetch shader |

- **Not verified:** the size of the InputResourceOffsets table. The LCUE reads fields up to +0xca, and 0xdc bytes
  are dumped.
- **Unit test:** `test_ndraw.cpp` builds two passes, plus a fetch shader. One pass is VS + PS with the footer
  found by the token. The other is ES + GS + PS, with one footer found by search. `run.sh` checks the reader's
  lines against the expected ones.

### 14.3 Next: native replay of the post-pass class

The registers the executor writes are now all modelled (§12, §14.1). A native draw still needs what the Gnmx
LCUE writes (§5.2):
- the user-data SGPRs;
- the resource tables;
- the embedded-constant V#;
- the shader registers;
- the PS input table.

Read this round (verified in the disassembly):

**Setters.** Textures (0xeef880), samplers (0xeef9f0), CBs (0xeef620) and VBs (0xeef750) share one template:
- Per slot, the IRO entry (+0x22, +0x62, +0x82 or +0xaa, plus 2·slot) is skipped when it is 0xffff.
- With bit 15 set, the descriptor goes straight to user SGPRs (0xee90e0: a 0x6875000d NOP, then SET_SH_REG).
- Otherwise it goes into the stage's CPU table, at GfxContext+0x2c8+0x70+stage·0x1800 + 4·offset.
- The stage is then marked dirty.

**preDraw 0xeee100, VS + PS path (0xeeed91):**
1. Dirty shaders are set through the HLE `sceGnmSetVsShader` (0x1d dwords, plus the modifier) and
   `sceGnmSetPsShader` (0x28 dwords).
2. Embedded constants:
   - VS: a V# of code + size with [+4]·16 bytes goes to CB slot 15.
   - PS: IRO +0xa0 is handled inline.
3. For each dirty stage, the table (IRO +0 dwords long) is copied into the resource buffer. The cursor is at +8,
   and there is no bounds check.
4. The user-data pointers are written by 0xee9040 (SET_SH_REG of two dwords at the stage's base + sgpr):

   | IRO byte | Pointer |
   |---|---|
   | +7 | the table |
   | +8 / +9 / +0xa / +0xb | table + 4·(+0x16 / +0x1a / +0x1c / +0x1e) |
   | +0xc | [cue+0x58] |
   | +0xd / +0xe | one dword from the cue |
   | +4 (VS only) | the fetch shader |
   | +5 (VS only) | table + 4·(+0x18) |
   | +6 (VS only) | table + 4·(+0x20) |
   | +0xf (VS only) | one dword |
5. The PS input table is built from the VS export and PS input semantics (0xf045f0, 6 bits per entry) and
   written to SPI_PS_INPUT_CNTL_0.. (0xee84b0).

**Reset 0xeedfe0** (frame begin):
- Clears the dirty flags and the pointers, and marks the PS dirty.
- Does not clear the CPU tables. The executor's binding helper sets all of a pass's resources on every draw, so
  stale table dwords are only ones that no bound slot maps.

**Plan:**
1. `bbport_ndraw_lcue.h`, a header-only transcription of the above, checked the same way as the viewports:
   - the game's setters and preDraw run natively from a `game_code.py` blob, with the HLE imports stubbed and
     memcpy taken from the host;
   - their PM4 and resource-buffer bytes are compared with the transcription.
2. Add the user data and the table contents to the shadow compare.
3. Under `B4S_NDRAW_NATIVE=1`:
   - the wrapper splits chunks into runs: post-class runs get a v2 marker, and the rest go to the executor with
     a narrowed descriptor;
   - the renderer applies the synthesized registers and user data to its register file and calls
     `Rasterizer::Draw`;
   - `=compare` keeps the PM4 path and renders the native run into shadow copies of its targets, for the image
     compare (§7.2).

## 15. M1, overnight (2026-12-02/03): the LCUE, verified; user data and shader registers in the shadow compare

### 15.1 The frame protocol, corrected (verified; feasibility doc §12.9)

The lists of frame j are built in iteration j. Their command buffer D(j) is built in iteration j+1 and carries
label j+1. The game rewrites:
- cDraw slot j % 3 (commands, RT sets, state sets, bindings, geometries, per-frame CBs) and the dynamic VB/IB:
  right after D(j)'s **own** label;
- the GfxContexts (D(j)'s DCB, the CUE, its resource buffer): from the frame begin of j+3 on, also after D(j)'s
  label;
- the flattened list half (j & 1): by render(j+2), which can run **while D(j) is still being decoded**.

What this means for §3.3:
- Everything a marker's run needs is stable until the label at the end of its own command buffer, which the
  decoder reaches after the marker.
- The exception is the flattened list. The marker therefore carries a host copy of the chunk's entries (marker
  version 2), taken by the wrapper on the render thread into a 4 MB ring per context.
- The marker also carries the GfxContext, from which the walk reads the CUE's fields.

### 15.2 The Gnmx LCUE: `runtime/gpu/shim/bbport_ndraw_lcue.h`

A transcription of the VS + PS path (the setters, preDraw, the CB and VB V# builders, the PS input table).

**Checked against the game's own x86 code, run natively** (`tools/ndraw/test/test_lcue.cpp`, blob from
`game_code.py`):
- Random Gnmx shaders, InputResourceOffsets tables and draws: 52,360 draws, 4.9 M command-buffer dwords and
  table bytes, 0 differences.
- `sceGnmSetVsShader` and `sceGnmSetPsShader` are stubbed in the test; their register writes are taken from the
  HLE in `gnmdriver.cpp`.
- The VB V# builder 0xee5e80: 200,000 random inputs, 0 differences.

### 15.3 The shadow compare, extended

The walk now drives an Lcue model with the executor's calls:
- `SetVsShader` / `SetPsShader`;
- every sampler, texture and CB, by stage and API slot;
- the VB V#s per InputLayout element (0xdc0dd0);
- `preDraw` before each draw.

At each draw it compares:
- **the user data** (SPI_SHADER_USER_DATA_PS/VS_0..15). Dwords are compared as values. Pointers into the CUE's
  tables are compared by content: the dwords this chunk's setters wrote, read through the decoded pointer. New
  fields `user_data` and `table`.
- **the PS input table** (SPI_PS_INPUT_CNTL_0..31). New field `ps_inputs`.
- **the HLE shader registers**, under `vs` and `ps`: SPI_SHADER_PGM_LO/HI/RSRC1/RSRC2 for VS and PS,
  PA_CL_VS_OUT_CNTL, SPI_VS_OUT_CONFIG, SPI_SHADER_POS_FORMAT, SPI_SHADER_Z/COL_FORMAT, SPI_PS_INPUT_ENA/ADDR,
  SPI_PS_IN_CONTROL, SPI_BARYC_CNTL, DB_SHADER_CONTROL and CB_SHADER_MASK.

Not modelled: ES/GS pipelines (none in battle) and the CUE's dispatch-draw mirror ([cue+0xc58c]). Such draws
are counted without the CUE part.

### 15.4 Native replay of the post-pass class: what the code needs (read this round, not built yet)

- **Run splitting (wrapper):**
  - The executor may be called once per PM4 run, with the context descriptor's entries and count narrowed. It
    reads them only at its entry and clears its state record per call.
  - A recompiled function pops its return address. So before each further call the wrapper restores rsp to the
    entry value (the return address is still at [rsp]) and sets rdi and rsi again.
  - After a native run the guest CUE has not seen its shaders. So the wrapper marks the CUE's VS and PS dirty
    ([cue+0xc19a] = [cue+0xc199] = 1). The next PM4 draw's preDraw then sets its shaders again, and the
    register file and the CUE agree.
- **Registers (renderer, liverpool.cpp):**
  - Write the synthesized state as SET_*_REG packets through `Liverpool::ApplyGraphicsRegisterPacket`, not into
    `reg_array` directly. That function also updates the register checksum (`gfx_reg_checksum`) and the dirty
    marks.
  - The draw-preparation workers validate prepared draws against that checksum. They cannot see a native run,
    so the prepared draws after it fall back to the normal path: correct, but slower. M1 accepts this; M2 can
    let the workers synthesize the run too, since the objects are stable until the label.
  - Then set `num_indices` and `draw_initiator` and call `Rasterizer::Draw(false, 0, nullptr)`.
  - User-data pointers point at host tables in a per-context arena. It is kept for a few frames, because the
    renderer reads sharps through them at Draw time.
- **Image compare (`=compare`):**
  - Keep the PM4 run. Around it: copy the target, run the PM4 draws, copy again, restore the first copy,
    replay natively, copy again, and compare the two results on the CPU after the GPU is done.
  - These copies live in the scheduler and the texture cache, so this needs the GPU agent, as for the PassOps
    work.
- **Order of work:**
  1. Phone shadow run with the fields of §15.3. Every mismatching field is a gap to close before any replay.
  2. Replay with `=compare`.
  3. `=1` for the post class only.

### 15.5 Native replay of the post-pass class (`B4S_NDRAW_NATIVE=1`): built, not run yet

**Guest side, `runtime/b4s/ndraw_stats.cpp` (`NativeSplit`).**
- It acts only when the renderer reports ready (`b4s_ndraw_native_ready`: mode 1 and no `BB_DRAW_PIPE`).
- An entry is eligible when it is an auto draw of at most 6 vertices without an index buffer, with an RT set, a
  state set and a VS + PS pass whose VS object has no ES. A run of eligible entries:
  - gets a version-3 marker carrying a copy of its entries;
  - gets no PM4;
  - then the CUE's VS and PS are marked dirty (+0xc19a, +0xc199).
- Every other run:
  - gets its version-2 marker;
  - then the executor, with the descriptor narrowed to the run and rsp back at the entry value (the return
    address is still there), rdi and rsi set again.
- At the end the descriptor is restored and rsp is popped, as the executor's `ret` would do.
- A CUE that mirrors draws for dispatch (+0xc58c), or a chunk with nothing eligible, goes to the executor whole.
- Counters appear in the 5 s report when the statistics walk is on.

**Renderer side, `runtime/gpu/shim/bbport_ndraw.cpp` and `liverpool.cpp`.**
- At a version-3 marker the shadow walk runs as usual. It also emits, per draw, the PM4 the executor would have
  written for the run:
  - every tracked register whose value changed (context, sh and uconfig);
  - the user data, with table pointers into a 4 MB host ring;
  - NUM_INSTANCES = 1;
  - DRAW_INDEX_AUTO (initiator 2).
- The decoder applies these packets with `ApplyGraphicsRegisterPacket`, and calls `Rasterizer::Draw(false, 0,
  nullptr)` at each draw. The draw-preparation workers' checksum chain then no longer matches, so later prepared
  draws fall back to the normal path.
- The native draws are compared like the PM4 ones: their expected state is the same walk. So the shadow fields
  also check the emission round trip through the decoder.
- The `Native runs (B4S_NDRAW_NATIVE=1): …` line gives runs and draws per frame.

**`=compare`:** a stub. It runs the shadow compare only, and its log line says the image compare is a TODO. The
copy sequence of §15.4 needs the GPU agent.

**Tests:**
- `tools/ndraw/test/test_native.cpp` builds a fake sRender, GfxContext and executor, and a chunk of
  [indexed, post, post, indexed, post with ES, post] (32 checks):
  - the runs and their markers, in order with the executor's PM4;
  - the entry copies;
  - the executor's two calls with the narrowed descriptor and the restored rsp;
  - the CUE dirty flags;
  - the descriptor and rsp at the end;
  - a chunk with nothing eligible;
  - the dispatch-mirror case.
- The renderer side has no offline test: it needs the phone.

**Not covered** (the executor writes these, but neither the walk nor the replay does):
- POLY_OFFSET_DB_FMT_CNTL (3);
- VGT_SHADER_STAGES_EN / VGT_GS_MODE (changed only around GS pipelines; none in battle);
- the context-0 entry registers.

A native run keeps what the PM4 before it left in these. They are expected to be the same values; the image
compare would show it if not.

## 16. M2 interfaces, agreed with GPU (2026-12-03; LIFT's part pending)

Components shared by the nDraw front end and the PM4 path. GPU wires PM4's `Pipeline::BindResources` to them
behind a toggle once they exist.

**Descriptor-set cache (`runtime/gpu/shim/bbport_desc_cache.{h,cpp}`, owner DRAW)**
- Each pipeline gets two sets. Set 0 holds images and samplers and is cached. Set 1 holds the buffers and is
  pushed per draw. Every other image goes in set 1, never in the cached set 0:
  - storage (written) images;
  - feedback-loop / GENERAL-layout images;
  - a depth target sampled while attached.
- The call is `VkDescriptorSet Get(VkDescriptorSetLayout, std::span<const ImageSlot>, std::span<const
  SamplerSlot>, u64 record_tick)`. The slots are:
  - `ImageSlot {binding, VkImageView, VkImageLayout, u64 view_serial}`;
  - `SamplerSlot {binding, VkSampler}`.
- **View identity:** every view carries a 64-bit serial taken from one global `std::atomic<u64>` when its creator
  makes it. The creators are TextureCache, SceneTargets proxies, upscaler redirects, FSR output and
  NullResources.
  - A creator that is missed costs a cache miss, never a wrong hit.
  - So no destruction hooks are needed.
- **Immutability:** a cached set is written (`vkUpdateDescriptorSets`) on the owner thread before any bind of it
  is recorded, and never again.
- **Retire:** `Retire(completed_tick)` keys on the tick of the submission the bind was recorded into
  (`scheduler.CurrentTick()` at record time), not the tick at which the recording closure runs.
- **Threading:** one owner thread at a time.
  - That is the GPU command thread, or stage B with `BB_DRAW_PIPE=1`.
  - If nDraw ever records on another thread while PM4 is live, we need per-thread caches or a lock.
- **Pipeline cache:** the pipeline-cache key carries the layout split. The layouts come from
  `GraphicsPipeline::BuildDescSetLayout` (buffers, images, samplers today), so LIFT's renumbering has to cover
  both front ends.

**CB ring:** one host-visible ring shared with the PM4 stream buffer (GPU's `BB_TBR_HOIST` uses it too).
- First step: push set 1 with **exact per-draw ranges**. An out-of-range CB read then returns 0 under
  robustness, as on GCN.
- Dynamic offsets with a fixed range per binding would read the next CB's bytes instead. They come later, only if
  shader reads are shown never to go past their CB.

**Pipeline-by-object cache:** nDraw only. The key is the VsShader*, PsShader*, fetch shader, the InputLayout
content hash, the strides, the blend / depth-stencil / raster ids and variant, the primitive type, the RT/DSV
format words, the sample count and the renderer's specialization bits.

**M3:** GPU's PassOps / BeginPlannedPass / EndPlannedPass. DRAW does not touch vk_scheduler.

**Pending from LIFT:**
- set-0 bindings fixed by (stage, class, API slot);
- the set-1 buffer layout;
- whether the flag is per Profile or per Info.

## 17. M2 binding (`B4S_NDRAW_NATIVE=m2`, 2026-12-03): built, not run yet

`=m2` is `=1` (§15.5) plus LIFT's API-slot layout for the native draws. `=1` and the default path are unchanged.

**Opt-in.** At a version-3 marker the walk records, per post-class draw, its pass (binding +8) and a
`Shader::SlotLayout` per stage from the VS object's table (+0x34) and the PS object's (+0x20), 0xdc bytes each
(`bbport_ndraw.cpp` `SlotFor`; reused while a run repeats its pass). `Rasterizer::SelectSlotPipeline` puts them in
`Shader::slot_request` (a thread-local in `runtime_info.h`) around `GetGraphicsPipeline`, and
`RuntimeInfo::Initialize` copies the stage's layout into the runtime info. This avoids changing `BuildRuntimeInfo`
in `vk_pipeline_cache.cpp`, which LIFT was editing at the time. The stages get a permutation of their own, so the
pipeline key differs from the PM4 path's.

**Layout.** `GraphicsPipeline::CheckSlotLayout` accepts a pipeline when every stage is in `SlotMode` and its table
has one entry per buffer, image and sampler. Set-0 entries must be single sampled images or samplers, and no image
may use mip-level arrays. `BuildSlotSetLayouts` then builds set 0 as a plain layout and set 1 as a push layout below
the device's push limit (else a descriptor-heap set). A pipeline that asked for the slot layout but does not fit is
not built: it has no `Handle`.

**Binding.** `BindResources` resolves images, samplers and buffers as before, on the serial (non-helper) path,
and also records each `image_infos` entry's creation serial. A serial is 0 for:
- null and proxy views;
- upscaler and FSR redirects;
- storage, feedback-loop and attached images.

`PrepareSlotSets` then moves the descriptors to the slot layout:
- set-1 writes to their slot bindings;
- set 0 into `ImageSlot` / `SamplerSlot` lists sorted by binding;
- user data and buffer offsets into each stage's window.

`AcquireSlotSet0` runs right before the bind is recorded, on the GPU command thread. It calls `Touch` when the
previous draw's set 0 is identical, else `Get(layout, …, CurrentTick())`. If the cache cannot allocate, set 0
comes from the descriptor heap. `Pipeline::BindResources` binds set 0, then pushes set 1. Each layout is registered
with the cache at its first bind, on the owner thread.

**Retire.** `Rasterizer::OnSubmit`, once per guest submission: `Retire(KnownGpuTick())`, then the memo is cleared.

**Fallbacks.** Each fallback is counted:

| Fallback | This draw | Pass refused |
|---|---|---|
| no pipeline yet | drawn the M1 way | no |
| stage does not fit | drawn the M1 way | yes |
| unsupported table | drawn the M1 way | yes |
| bind mismatch | dropped (`CheckSlotLayout` rules it out) | yes |

The guest side (`NativeEligible`, `=m2` only) asks `b4s_ndraw_pass_refused` and gives refused passes to the
executor from then on.

**Stats.** With BB_FRAME_STATS, every 5 s, one line: `M2 (B4S_NDRAW_NATIVE=m2): …`. It has:
- draws per frame in the slot layout;
- set-0 hits, misses, one-shots and rebinds per frame;
- sets allocated, reused, retired and alive;
- fallbacks per frame by reason;
- passes refused.

**Tests.** `tools/ndraw/test`:
- `test_desc_cache` also checks the allocated, reused and retired counts;
- `test_native` also runs as `m2`: a refused pass goes to the executor with `=m2`, and `=1` never asks.

The renderer side needs the phone.

**Known limits:**
- A pipeline destroyed while the game runs leaves its set-0 layout registered in the cache. The handle can come
  back for another layout. This does not happen today: pipelines live until exit.
- One-shot sets are as costly as the push path. Draws that sample scene proxies or the upscaler's output stay
  one-shots, because those creators have no serials.

## 18. The mesh class (`B4S_NDRAW_NATIVE=mesh`, 2026-12-03): built, checked against the game's executor, not run on the phone

`=mesh` makes the indexed meshes native, and the post passes with them: about 95 % of a battle frame's draws. `=1`,
`=m2` and the default PM4 path are unchanged.

### 18.1 Why M1 and M2 cannot move fps (measured)

| Phone run | Draws/frame | GPU thread µs/draw | Prepared pipelines used / not, per 5 s |
|---|---|---|---|
| `20261203-t5-base` (default) | ~1,570 | 13.5-14.9 | 115-122 K / 31-37 K |
| `20261203-t5-shadow` (`=shadow`) | ~1,570 | 18.3-18.7 | 134-138 K / 16-21 K |
| `20261203-d7-native` (`=1`) | 505-724 | 26.6-28.7 | **0** / 57-87 K |

There are two causes:
- **The compare:** `=shadow`, `=1` and `=m2` walk and compare every executor run on the GPU command thread. That costs
  about 4 µs/draw.
- **Draw preparation is lost for good:**
  - The workers (vk_draw_prep.h) prepare each draw ahead of the GPU command thread. The thread uses a prepared draw
    only when a running checksum of the register writes matches.
  - A version-3 run's registers are applied on the GPU command thread only, so the scanner's checksum chain never
    matches again. While the scanner keeps up it is never rebased.
  - From the first native run on, no draw of any kind is prepared: about +8 µs/draw.

A third finding, a latent bug:
- The version-3 runs write the CB/DB registers one register per packet. The game's target packets are each followed
  by a NOP carrying the target's size (0xee7e40, 0xee7f40), and those NOPs are not written.
- The texture cache sizes render targets by these hints (`last_cb_extent`, `last_db_extent`). After a native run that
  changes targets, the hints are stale.
- `=1` and `=m2` keep this behaviour. The compare's new `extent` field reports it on their native draws.

### 18.2 The class and its state

**Eligibility** (`runtime/gpu/shim/bbport_ndraw_class.h` `ClassOf`, shared by the guest side and the walk):
- Every entry needs an RT set, a state set, a binding, a VS object without an ES (GS pipelines are not modelled), and
  a PS object.
- **post** (M1's class): type 0, at most 6 vertices, no index buffer.
- **mesh:** type 1 or type 3 (instanced), a geometry with an index buffer, and the pass's InputLayout.
- These stay with the executor:
  - a sampler with border colour type 3 (`UsesBorderColorTable`: TA_BC_BASE_ADDR is not modelled);
  - a pass the renderer refused (the slot layout);
  - a CUE that mirrors draws for dispatch;
  - the first 60 chunks after a pause of the executor (a scene change).
- Runs are the maximal runs of eligible entries (`NativeSplit`, as for M1). Each run starts from a fresh state record,
  as each executor call does.

**State per draw**, in the game's own packet forms (`Walk::game_form`, `runtime/gpu/shim/bbport_ndraw_walk.h`):

| From | Registers and packets |
|---|---|
| RT set | CB_COLORn_* as one 11-dword SET_CONTEXT_REG plus the size-hint NOP (0xee7e40), after the Gnmx setRenderTarget FMASK patch (0xeed180); DB_* as 0xee7f40 writes them, with its hint; null targets the game's way; viewports, scissors, guard band |
| state set | blend, depth-stencil and raster registers; POLY_OFFSET_DB_FMT_CNTL = 0x1e9 |
| binding | VGT_PRIMITIVE_TYPE; VGT_SHADER_STAGES_EN (and VGT_GS_MODE after a GS); the shader registers the HLE `sceGnmSetVsShader`/`SetPsShader` write; textures, samplers and CBs into the CUE model |
| geometry | INDEX_BASE, INDEX_BUFFER_SIZE, INDEX_TYPE when the IB changes (0xee8720, 0xee8780, 0xee86d0); a VB V# per InputLayout element into the CUE model (0xee5e80) |
| preDraw | the user data (table pointers into the context's table ring); the PS input table |
| context 0 | VGT_MULTI_PRIM_IB_RESET_EN, VGT_MULTI_PRIM_IB_RESET_INDX, PA_CL_CLIP_CNTL at the run's start |
| draw | DRAW_INDEX_OFFSET_2 (max size = count, start, count, initiator 0); NUM_INSTANCES n before and 1 after a type-3 draw; DRAW_INDEX_AUTO for post |
| private | a NOP `'NDSL'` before each draw: the pass, and host copies of the VS and PS objects' InputResourceOffsets tables |

Notes on the state:
- **Registers** are sent only when changed within the run. Consecutive ones go into one SET_*_REG packet. The CB and
  DB target registers only come in their game-form blocks, so no other packet starts where the decoder looks for a
  size hint.
- **Vertex layout:** as in the PM4 path. The VS reads its V#s through the table the CUE model builds (the same words
  0xee5e80 builds). The renderer's fetch-shader parse and dynamic vertex input are used unchanged, and the workers
  prepare them.
- **Pipeline key:** the renderer's own, from the registers and the specialization. With the slot layout, M2's
  permutation.

### 18.3 Transport: built on the render threads, applied in the marker's place by everyone

1. **Guest side (render thread).** `NativeSplit` calls the renderer's `b4s_ndraw_build_run` for each native run, at
   the moment the executor would have run.
   - The walk runs in game form: PM4 into the context's stream ring, tables and IRO copies into its table ring (4 MB
     each, `bbport_ndraw.cpp` `MeshRings`).
   - A version-4 marker (12 dwords: magic, 4, sRender, the PM4's address, its dwords, context, frame, GfxContext) goes
     into the DCB.
   - The CUE's VS and PS are marked dirty, as for M1.
   - If the build fails, the run goes to the executor.
   - The objects read are the ones the executor would read at that moment, so there are no stale pointers at decode
     time.
2. **Submit.**
   - The draw-preparation `Build` counts the run's draws.
   - The scanner and the workers apply the run's packets in the marker's place (`ForEachPacketNative`,
     vk_draw_prep.cpp). The checksums and the register state stay the GPU thread's.
   - The workers prepare the native draws like any other draw.
3. **GPU command thread** (liverpool.cpp, marker case).
   - `NativeStream` checks the pointer against the rings.
   - Each packet is applied with `ApplyGraphicsRegisterPacket`. The CB/DB size hints are taken exactly as the
     SetContextReg case takes them.
   - `'NDSL'` NOPs go to `NativeSlot`.
   - Each draw goes to `Rasterizer::Draw(indexed, offset, draw_prep->NextDraw())`.
4. **No compare by default:** no version-2 markers, and no walk on the GPU command thread. `B4S_NDRAW_COMPARE=1`
   brings back the compare of the executor's runs.

### 18.4 Reuse of M2

- `=mesh` binds native draws in the slot layout by default:
  - The `'NDSL'` NOP gives the pass and the IRO copies.
  - `NativeSlot` turns them into a `SlotDraw`, rebuilt only when the pass or its tables change.
  - `SelectSlotPipeline` then picks the pipeline; set 0 comes from the cache and set 1 is pushed (§17).
  - Fallbacks and refused passes work as in §17. The guest side asks `b4s_ndraw_pass_refused` for every native
    entry.
- **Cost:** a slot-layout pipeline is selected the unprepared way, because the workers prepare the PM4-layout one.
  `B4S_NDRAW_SLOT=0` binds the native draws the PM4 way, with their prepared state. The phone A/B decides (§18.8).
- `Rasterizer::Draw` no longer counts a slot-layout draw as a prepared draw used (one delimited line).

### 18.5 Fallback to PM4

| Case | Where | Effect |
|---|---|---|
| entry not of the classes, border colour table, refused pass | guest `NativeEligible` | the entry is in an executor run |
| null object (`Walk::Invalid`), draw type other than 0/1/3, draw without the CUE's user data, GS, fault on an object pointer, ring full | `b4s_ndraw_build_run` returns 0 | the run goes to the executor (counted) |
| no room in the DCB for the marker | `WriteMeshMarker` | the run goes to the executor |
| executor paused over 250 ms (scene change) | `NativeSplit` | the next 60 chunks of the context go to the executor whole |
| a marker whose pointer is not in a ring | `NativeStream` | the run is lost (counted as "bad markers"; expected 0) |
| slot layout: no pipeline yet, or a stage that does not fit | `Rasterizer::Draw` | drawn the PM4 way / pass refused |

### 18.6 Verified and inferred

**Verified offline** (rn4qsla, x86-64; `tools/ndraw/test/test_walk.cpp`):
- `game_code.py` now also extracts the executor 0xdbf170 with its whole static call closure: 113 functions, 27 KB,
  found by a capstone sweep. Its imports are host memcpy/memset, `sceGnmSetVsShader`/`SetPsShader` written as
  gnmdriver.cpp writes them, and `IsUserPaEnabled` = 0.
- The game's own executor runs natively on random synthetic chunks. They contain:
  - command types 0, 1, 3, 4 and 5;
  - RT sets with repeating targets;
  - state objects with repeating ids;
  - Gnmx shaders and InputResourceOffsets tables laid out as a compiler would;
  - samplers, textures and CBs;
  - geometries with VBs and IBs.
- **(a) Whole chunks.** Every draw of every class is checked against the compare walk: registers, user data and table
  contents, size hints, draw parameters.
- **(b) Each native run alone.** The executor's PM4 and the game-form PM4, decoded as liverpool.cpp applies them, give
  the same state at every draw:
  - all 1,024 context registers;
  - 256 SH registers, with user-data tables compared by content;
  - VGT_PRIMITIVE_TYPE, the size hints, the index state, NUM_INSTANCES and the draw packet;
  - plus the `'NDSL'` NOPs.
- **Result:**
  - 2 seeds × 1,500 chunks, plus 60 battle-like chunks of 100-360 entries;
  - 73 K whole-chunk draws (mesh 50 K, post 6 K, clear 5.8 K, other 11.6 K);
  - 55 K native-run draws;
  - 86 M register compares;
  - 0 differences.
- **Battle-like chunks:** per draw, the native PM4 has 122 dwords in 28 packets; the executor's has 176 dwords in 44
  packets.
- **Fixed on the way.** These were wrong or missing in the model, and are now also in the shadow compare:
  - POLY_OFFSET_DB_FMT_CNTL is 0x1e9, not 3 (feasibility doc §11.3 corrected);
  - the Gnmx setRenderTarget FMASK patch;
  - VGT_SHADER_STAGES_EN = 0 at a chunk's first binding, and VGT_GS_MODE after a GS;
  - the context-0 entry registers;
  - NUM_INSTANCES of a type-3 draw with 0 instances;
  - the size hints.
- **Guest side:** `test_native mesh` and `mesh-compare` cover:
  - the run splitting with version-4 markers;
  - builds that fail;
  - refused passes;
  - border-colour entries;
  - the dispatch mirror.
- All earlier tests still pass (`run.sh`, with `GAME_CODE`).

**Read, not tested offline:**
- the draw-preparation integration (vk_draw_prep.cpp): its workers need the renderer;
- the liverpool.cpp replay loop: it mirrors the decoder's own register and hint code.

**Inferred (needs the phone):**
- the renderer side at run time: the replay, the hints, prepared draws used by native draws, and M2's slot layout for
  mesh passes (M2 itself has not run yet);
- the rings' lifetime;
- fault recovery on the render threads;
- the coverage and costs below.

### 18.7 Coverage and cost (estimates, not measured)

- **Coverage per battle frame:**
  - mesh: t1 931 + t3 3, about 87 % of draws;
  - post: 60-120 draws;
  - together about 93-97 % of draws, less draws with border colour tables (counted by the new line).
  - Clears, type-5 references and auto draws over 6 vertices stay PM4: about 20-40 draws in 20-40 executor runs.
- **Render threads:**
  - The build replaces the executor for those draws. Estimate: 1.5-3 µs/draw for the walk with the CUE model and the
    table copies. The executor costs about 2.4 µs/draw (feasibility §4: about 2.9 ms of CPU per frame).
  - The render threads are not the limit (the main thread waits on the label). The new line measures the build.
- **GPU command thread, against the default PM4 path:** about the same, ±1 µs/draw.
  - It is the same `Rasterizer::Draw` with the same prepared state.
  - The PM4 is about 30 % smaller.
- **Against `=1`/`=m2`:** about −4 µs/draw (no compare) and −8 µs/draw (draw preparation kept), on every draw.
- **Conclusion:** `=mesh` alone is about even with the default path. It is the transport the fps work builds on, since
  every native draw now arrives with its objects. The gains come from fast paths keyed by object identity (estimates,
  per native draw):
  1. **Pipeline by object** (§16): key the selection on (pass, blend/depth-stencil/raster objects and variant,
     primitive type, target format words, plus a hash of the specialization-relevant T#/V# words). This skips
     `TryPreparedPipeline` and the key refresh: 1.5-2.5 µs. It also makes slot-layout draws as cheap as prepared ones.
  2. **Bind skipping:** reuse the previous native draw's resolved image views and samplers when its texture and sampler
     objects and T#/S# words are the same (about 61 % of draws; set 0 is already cached by M2): 1-2 µs on those draws.
  3. **Vertex and index buffer identity:** VB/IB objects are 96 % persistent and the same as the previous draw's in
     about 50 % of draws. Skip their buffer-cache lookups: 0.5-1 µs.
  - Together: 3-5 µs of ~14.5 µs/draw, i.e. 20-35 % less GPU command thread time. The GPU itself (~37 ms/frame at
    540p, feasibility §0) then becomes the cap.

### 18.8 Phone test plan

All runs: `B4S_RECOMP` as usual, `BB_FRAME_STATS=1`, draw pipe off, Osaka battle, 3 minutes. libmain `55d84bb7…`
or later.

1. **`B4S_NDRAW_NATIVE=shadow`:** the compare with the new fields (`extent`, `stages`, `entry`, `poly_offset` 0x2de)
   and the `mesh` class.
   - Expect 100 % matched in post, clear, mesh and other, and "mismatches per frame by field: none".
2. **`B4S_NDRAW_NATIVE=mesh B4S_NDRAW_SLOT=0`:** the transport alone, every draw bound the PM4 way.
   - Compare with a default run on the same APK: FPS and GPU thread µs/draw in "Frame stats".
   - Check the "Draw preparation:" line: used should stay about as high as in the default run.
   - Screenshots: shadows, G-buffer, post passes and HUD must look the same.
3. **`B4S_NDRAW_NATIVE=mesh`** (slot layout): as run 2, plus the "M2 (B4S_NDRAW_NATIVE=mesh)" line.
4. **`B4S_NDRAW_NATIVE=mesh B4S_NDRAW_COMPARE=1`:** the executor's runs that follow native runs must still match 100 %.
   This checks the CUE hand-over.

### 18.9 Stats lines to read

- `Native mesh (B4S_NDRAW_NATIVE=mesh): built on the render threads R runs/frame, D draws/frame (post P, mesh M),
  U us/draw (T ms a frame); left to the executor: E runs/frame (X draws), of them F runs (G draws) the walk did not
  build, and B entries/frame with a border colour table; GPU thread: R' runs/frame, D' draws/frame replayed, Q % with a
  prepared pipeline ready, V us/draw (the draws included); N bad markers; rings wrapped W times (Z within 4 frames of
  the previous wrap: memory reused too early)`. What to look for:
  - D close to the frame's draws (about 95 %), and D' = D.
  - With `B4S_NDRAW_SLOT=0`, Q about as high as the default run's prepared share.
  - V close to the default run's GPU thread µs/draw.
  - F and G low. B tells whether border-colour tables are worth modelling.
  - N = 0 and Z = 0.
- `M2 (B4S_NDRAW_NATIVE=mesh): …` (§17): slot-layout draws, set-0 hits and the fallbacks.
- `Draw preparation: … prepared pipelines used, … not`.
- `Native shadow (B4S_NDRAW_NATIVE): …` with `B4S_NDRAW_COMPARE=1` or `=shadow`: the classes now read post, clear,
  mesh, other; the fields gain `extent`, `stages`, `entry`.

### 18.10 Remaining

1. The phone runs of §18.8.
2. If `=mesh B4S_NDRAW_SLOT=0` holds up (visuals and µs/draw), build the identity fast paths of §18.7 for native
   draws, pipeline by object first.
3. Let the workers prepare slot-layout draws, by handing the `'NDSL'` slot request to `PrepareGraphicsPipeline`.
4. Type-4 clears natively (DB_RENDER_CONTROL and the clear values around the draw, then back to the default), and
   type-5 references (a type-0 draw).
5. Border colour tables natively, only if the stats line shows many: the 16-byte colours in 256-aligned blocks inside
   the marker's DCB space, TA_BC_BASE_ADDR pointing there.
6. `=1`/`=m2`: retire them (`=mesh` covers the post class with draw preparation kept and the size hints), or port both
   fixes to them.

## 19. Stage 2: making `=mesh` faster than the PM4 path (2026-12-06, agent FAST): built, not run on the phone

Starting point, Poco X6, Osaka battle, 2026-12-06 (`build/phone-logs/20261206-*`):

| Run | FPS | GPU thread µs/draw | Native draws (µs/draw in the replay) | Prepared |
|---|---|---|---|---|
| default PM4 (`bat-C`) | 26.2 | 14.5-14.7 | - | ~77 % |
| `=mesh B4S_NDRAW_SLOT=0` (`nd-mesh0`) | 26.0 | 14.47 | 1,500 of 1,569 (15.58) | 76.5 % |
| `=mesh`, slot layout (`nd-mesh`) | 25.3 | 18.78 | 1,500 (19.56) | 7 K used / 183 K not, per 5 s |

The same `nd-mesh0` log shows the recording thread spending 21 ms of each frame on about 20,770 guest copies
(`Submit:` line, "ordered tasks"), next to 11.8 ms of commands: about 14 copies per draw. Each copy is a small
read-only range (constants, index ranges, small vertex buffers) put into the stream ring (`ObtainBuffer`'s
stream path, ranges up to 128 KB).

Everything below is behind `B4S_NDRAW_NATIVE=mesh`, except §19.1, which is a fix that is always on.
`B4S_NDRAW_FAST=0` turns §19.3-19.7 off for an A/B; then `=mesh` behaves as on 2026-12-06, apart from §19.2 and the
extra flag dword of §19.4.

### 19.1 Fix: slot-layout pipelines poisoned the shader cache (always on)

**What happened (phone, 2026-12-06).**
- `nd-mesh` saved new pipelines.
- The next two starts without the native env died in the warm-up, before "Shaders: … loaded". The crash was
  SIGSEGV in `libvulkan_freedreno.so` on SDLThread (`20261206-d15-default`, `-d15-pool`).
- A start with an empty cache was fine (`d15-freshcache`). `nd-mesh0` added one pipeline and the start after it was
  fine too.

**Root cause (read in the code; consistent with the logs).**
- `GraphicsPipeline` decides the slot layout from the runtime infos it gets (`CheckSlotLayout`).
- The warm-up (`PreparePreload`, `LoadGraphicsPipeline`) passed `sel.runtime_infos`. `LoadPipelineStage` never sets
  those, so at start-up they are defaults, with the slot layout off.
- A stored slot-layout pipeline was therefore rebuilt in the sequential layout (one push set) over SPIR-V translated
  for the slot layout (sets 0 and 1). The driver crashed on that layout mismatch.
- A second hazard: a slot permutation is stored under its permutation index (`<hash>_<perm>.meta/.spv`). In another
  session that index can belong to a sequential permutation, so its files could be replaced.

**Fix** (`vk_pipeline_serialization.cpp`, `vk_pipeline_cache.cpp`):
- Slot-layout permutations are never stored: no meta (`RegisterShaderMeta`), no SPIR-V (`CompileModule`). Their
  pipelines are not stored either (`AnySlotStage`; also on the `BB_ASYNC_PIPELINES` path).
- Why not store them with their request: the slot table belongs to one pass's InputResourceOffsets, and the
  program's Info holds only the table of the pass drawn last. The warm-up has no request to rebuild from.
- They are translated again in each `=mesh` session. The driver's own `pipeline.bin` still keeps their binaries,
  so the cost is the GCN-to-SPIR-V translation of about 100-200 permutations in the first battle.
- `LoadShaderMeta` rejects a meta with the slot flag, as builds before this fix wrote them. Their pipelines count
  as stale and are skipped, so **an existing poisoned cache starts normally**: the sequential pipelines load and
  the slot ones are left out.
- The warm-up builds every pipeline with empty runtime infos, never `sel`'s. They are not used when preloading
  except for the slot check, so a slot layout can no longer come from stale values.

**Start-up guard** (`runtime/gpu/shim/bbport_cache_guard.h`, called in `PipelineCache`'s constructor):
- Before the warm-up, a marker file `warmup.inprogress` (holding the archive folder's path) goes into the cache
  directory. It is removed once the warm-up and the driver-cache load (`pipeline.bin`) are done.
- A marker found at start means the previous start died in between. That start's archive folder (`<serial><suffix>`)
  and `pipeline.bin` are renamed to `*.bad`, replacing an older `.bad`, so one is kept. One line is logged:
  `Shaders: the previous start died while loading the shader cache …: set aside (…), starting with an empty cache`.
  Then the start goes on empty.
- Cost: a player who force-closes the app during the 5-6 s warm-up loses the cache once, and it is rebuilt while
  playing.
- Test: `tools/ndraw/test/test_cache_guard.cpp` (28 checks): clean start; death in the warm-up; one `.bad` kept;
  another shader set's folder named in the marker; a marker naming a path outside the cache directory; an empty
  marker.

### 19.2 Ring sizing (task 1)

- **Before:** the rings had a fixed 4 MB each. `nd-mesh` showed 23-28 wraps per 5 s.
- **A counting bug:** the early-wrap stat shared one record between a context's two rings. A stream-ring wrap 2
  frames after a table-ring wrap therefore counted as early.
- **Now** (`NativeRing` in `bbport_ndraw_walk.h`; `MeshRings` in `bbport_ndraw.cpp`):
  - Each ring starts at 4 MB inside a 64 MB reservation (`mmap` with `MAP_NORESERVE`: pages are committed only when
    written).
  - A wrap that would come less than `kGrowFrames` = 8 frames after that ring's previous wrap (or after its first
    use) doubles the ring instead. The allocation then goes on past the old end, so nothing is reused.
  - A ring settles at 8 frames or more of its context's use. Memory comes back only when a wrap takes 8 frames or
    more (twice the 4-frame limit), or when the 64 MB reserve is used up.
  - Early wraps are counted per ring.
  - The frame number is `sRender +0x6789c`, read before the walk.
- **Stats line, Native mesh:** `rings X MB (grew G times), wrapped W times (Z within 4 frames of that ring's previous
  wrap …; fewest frames between two wraps of a ring F)`. Expected: Z = 0 and F ≥ 8.
- **Memory:** about 1 MB per frame per busy ring at most, so about 8-16 MB per busy ring and 20-50 MB committed in all
  (estimate).
- **Test:** `test_ring.cpp` (13 checks):
  - growth to 8 frames' worth;
  - no allocation overlapping memory handed out in the last 8 frames;
  - early wraps counted once the reserve is exhausted;
  - a ring without a reserve (`=1`) wraps as before;
  - the one-eighth limit.

### 19.3 Draw preparation for slot-layout draws (task 2, §18.10 item 3)

- The workers (`vk_draw_prep.cpp`) read each run's `'NDSL'` NOP as the decoder does (`BbNdraw::ReadSlotNop`, shared
  with `NativeSlot`). When the draw binds in the slot layout (`SlotWanted`: M2 on and the pass not refused), they set
  `Shader::slot_request` around `PrepareGraphicsPipeline`.
- `PreparedDraw::slot_tag` records the NOP's address, which is unique per native draw.
- The GPU thread (`Rasterizer::Draw`) uses a prepared draw only when the layouts agree:
  - a slot-layout draw only if its `slot_tag` is its own `'NDSL'` (passed through `SelectSlotPipeline`);
  - a sequential-layout draw only if `slot_tag` is 0.
  - So a pass refused between preparation and decode never gets a slot pipeline the PM4 way.
- The worker's Info copy takes the slot table from `info_template` when the request's IRO matches. Without that,
  `GetSlotState` was Unknown and no permutation ever matched.
- `TryPreparedPipeline` returns null for a slot-prepared pipeline without a Handle, as the regular path does.
- Under `=mesh`, "Draw preparation: used" now counts prepared draws actually used, in either layout. It used to
  count "ready and registers matched".

### 19.4 Pipeline by identity (task 3, first part)

What `TryPreparedPipeline` costs on a prepared draw (pm4-cpu-path.md §2.9: about 8 % of the thread, about
1.2 µs/draw):
- the SRT walk (`RefreshFlatBuf`, a bytecode interpreter on arm64);
- the compare of the flattened user data;
- XXH3 of the 300-byte key.

The register checksum already says the worker saw the same registers, so the same user-data pointers. For a native
draw, those pointers lead into the run's table ring, which does not change for 8 frames (§19.2). Then the walk's
result is a function of the registers alone.

**The ring-only flag.**
- The walk now adds a flags dword to each `'NDSL'` (9 dwords). Bit 0 is ring-only (`Walk::Emit`), set when:
  - neither stage's InputResourceOffsets has the global-table pointer (+0xc = 0xff), the one pointer the LCUE writes
    that leads into game memory (`[cue+0x58]`);
  - and no PS is left bound from before the run. The VS is always rewritten in a run (fresh CUE); the PS is
    rewritten when the pass has a PS shader; without one, only if the run wrote `SPI_SHADER_PGM_LO_PS = 0`.
- The fetch shader pointer (+4) is code, read by the fetch-shader parse, not by the SRT walk.

**On a ring-only native draw with a prepared draw whose registers matched** (`B4S_NDRAW_FAST`), `TryPreparedPipeline`:
- keeps the program-hash check;
- takes the worker's flattened user data as it is (a copy into the program's Info), skipping the SRT walk and the
  compare;
- looks the key up with the hash the worker computed (`PreparedDraw::key_hash`).

Everything after that is unchanged: FilterDraw, `DrawRecord`, upscaler and scene detection, fast clears, depth copies.

**Test:** `test_walk.cpp CheckRingOnly`. At every native draw with the flag:
- every pointer field the stages' IROs name for the SRT walk (+5/+6 VS, +7..+0xb both) points into the run's ring;
- the IROs have no global-table field;
- no PS from before the run is bound.

Results: 0 failures. The walk-only run had 2,668 ring-only draws and 9,936 pointers checked. The three
executor-checked seeds had 9,293 / 8,986 / 7,844 ring-only draws.

The test IROs set +0xc at random. How many battle draws are ring-only shows on the phone ("identity" in §19.8).

### 19.5 Per-path counters

`Rasterizer::Draw` times each native draw, from its start to the end of `DrawRecord`, with `__rdtsc`, which is
`cntvct_el0` in ns on arm64. It sorts the draw into one of four paths:
- **identity:** prepared, with the worker's user data;
- **prepared:** user data walked and compared;
- **not prepared:** `RefreshGraphicsKey` on the GPU thread;
- **skipped:** FilterDraw, or no pipeline.

For each draw that was not prepared it records why:
- no prepared draw;
- the worker was not there yet (Pending);
- unavailable;
- registers differ;
- the other layout;
- user data, program or pipeline differ.

### 19.6 Bind skipping (task 3, second part)

- The texture-set memo (`BindTexturesFromSet`) skips the per-image resolution when the same T# hashes (from the
  prepared stage) come back. It validates each image as before:
  - backing, `needs_rebind`, `is_target`, `IsUpToDate`;
  - scene proxies;
  - FSR and upscaler redirects.
- The memo used to be off in the slot layout, because the descriptor-set cache needs the views' serials.
- Now each memo entry keeps its view's serial. Under `B4S_NDRAW_FAST` the memo also serves slot-layout draws, and
  gives serial 0 (a one-shot set 0) to an image the draw also binds as storage.
- With M2's set-0 cache, a slot-layout draw whose textures repeat now skips the resolution and the set write.
- Samplers already had a memo (`sampler_memo`, `BB_PM4_FASTPATH`).

### 19.7 Vertex, index and constant buffer identity: stream copies reused within a run (task 3, third part)

**What it does.** Between the packets of one version-4 run (liverpool.cpp brackets it: `Rasterizer::NativeRunBegin`
/ `End`), `BufferCache::ObtainBuffer`'s stream path binds a range already copied earlier in the same run, in the
same submission, from that copy. It covers:
- constant buffers: the shaders' embedded constants and per-pass constants repeat for every draw of a pass;
- vertex buffers, for submeshes of one mesh;
- index ranges, when the same range is drawn twice.

**Why it is exact:**
- A run holds registers, NOPs and draws only. No WRITE_DATA, DMA, label or CE packet comes between its draws, so no
  command changes guest memory there.
- A binding the GPU writes (`is_written`) ends the reuse for the rest of the run (an epoch).
- The ring keeps a submission's space until the GPU has finished it. The memo checks the scheduler tick, so a copy
  is never reused across a submission.
- `IsRegionGpuModified` is still checked before the memo.

**What it does not cover:** a CPU write into a submitted frame's memory between two draws of the same run. The game's
frame memory rotates every third frame, so this is not expected; `B4S_NDRAW_FAST=0` rules it out.

The draw-time host-copy source notes are unchanged: a later WRITE_DATA still waits for the first copy.

### 19.8 Expected numbers (estimates, not measured)

| Step | `=mesh` GPU thread µs/draw | Notes |
|---|---|---|
| 2026-12-06 `=mesh` (slot) | 18.8 | measured |
| + §19.3 slot draws prepared | ~14.5-15 | as `=mesh B4S_NDRAW_SLOT=0` (14.47); prepared share 75-80 % |
| + §19.4 identity | -0.6 to -1.2 on prepared ring-only draws | most of `TryPreparedPipeline`; the share of ring-only draws is unknown |
| + §19.6 texture sets in the slot layout | -0.3 to -0.8 on hits | the PM4-layout path already had it |
| + §19.7 stream copies reused | -1 to -2.5 | if 30-50 % of the ~14 copies per draw repeat within a run; each copy costs the GPU thread 0.2-0.4 µs (reserve, closure, source note) |
| all | **~11-12.5** | against 14.5 for the PM4 path: 15-25 % less GPU thread time |

The recording thread loses about 30-50 % of its 21 ms of copies, roughly 7-10 ms a frame. It was busy about
37 ms of a 38 ms frame.

FPS stays capped by the GPU (about 37 ms a frame of Adreno work). Expect 26 to 27 fps, plus fewer frame-time spikes
from the recording thread.

`=mesh B4S_NDRAW_SLOT=0` with the fast paths gets §19.4 and §19.7, not §19.3 or §19.6.

### 19.9 Verified and inferred

**Verified offline:**
- **Builds:** rn4qsla, NDK r28c, 0 warnings.
  - All of §19: `~/ag/fast/out/libmain.so`, sha256 `10715a16…5891`, md5 `9e0e0fe0…b109f8`.
  - The cache fix of §19.1 alone, on HEAD 6716d30: `~/ag/fast/out-cachefix/libmain.so`, sha256 `b9efb33d…3dc2b`,
    md5 `ab6d5539…db4e6`.
- **`tools/ndraw/test/run.sh`, all passed, with `GAME_CODE`:**
  - the new `test_cache_guard` and `test_ring`;
  - `test_walk`'s ring-only check: 0 failures over 1,500 + 1,500 + 60 chunks against the game's executor, plus 400
    chunks of the walk alone;
  - all earlier tests: guest side, marker, desc cache, LCUE and viewports against the game's code, and the walk
    against the executor (32.6 M registers compared, 0 differences).

**Read, not tested** (they need the renderer and Vulkan):
- the serialization skip and the preload rejection;
- the guard's call site;
- the workers' slot request;
- the identity path;
- the texture-set serials;
- the stream reuse;
- the per-path timing.

**Inferred:**
- the root cause of the crash: read in the code; it fits all four logs, but the driver's crash site was not
  symbolized;
- every number in §19.8;
- the share of ring-only draws in battle;
- that no CPU write lands in a submitted frame's constants between two draws of one run.

### 19.10 Phone test plan

All runs use the dev15 defaults: the swapchain kept, `BB_PRESENT_UNLOCKED=2`, `BB_FRAME_STATS=1`, the draw pipe off,
Osaka battle, 3 minutes. The libmain is `10715a16…` (§19.9) or later.

1. **Cache fix, first, with no native env.**
   - Start with the cache the 2026-12-06 `=mesh` run left, without deleting it.
   - Expect: a normal start, "Shaders: N pipelines loaded", and no "previous start died" line.
2. **`B4S_NDRAW_NATIVE=mesh`:** the main arm.
   - Native mesh line: Z = 0, F ≥ 8, the rings' MB, 0 bad markers.
   - Native draw paths line: identity plus prepared at 75 % or more of the draws, and the µs/draw per path.
   - Draw preparation line: used about as high as in arm 4.
   - Submit line: guest copies per frame well below 20,770.
   - Frame stats: GPU thread µs/draw, the target being below the default's 14.5.
   - Screenshots as in §18.8.
3. **Restart with no native env** (the cache after a `=mesh` run): expect a normal start. This is the regression
   test for §19.1.
4. **Default, no native env,** on the same APK and in the same session: the PM4 reference (FPS, µs/draw, Draw
   preparation).
5. **`=mesh B4S_NDRAW_FAST=0`:** the 2026-12-06 behaviour with the new rings. It isolates what §19.3-19.7 bring.
   Expect about 18.8 µs/draw again.
6. **`=mesh B4S_NDRAW_SLOT=0`:** fast paths in the sequential layout (§19.4 and §19.7 only).
7. **`=mesh B4S_NDRAW_COMPARE=1`:** the executor's runs after native runs still match 100 %.
8. **`=shadow`:** a sanity check, 100 % matched (this path is unchanged).
9. **Optional, the guard:** force-close the app during the warm-up (the first seconds after the start), then start
   again. Expect the "previous start died … set aside" line, a working start, and `*.bad` next to the cache.

**Stats lines to read:**
- `Native mesh (B4S_NDRAW_NATIVE=mesh): …`, with the new ring part (§19.2).
- `Native draw paths (B4S_NDRAW_FAST): per frame D draws, S in the slot layout; identity N at U us/draw; prepared …;
  not prepared …; skipped …; Rasterizer::Draw U us/draw over all; no prepared state: no prepared draw …, worker not
  there yet …, unavailable …, registers differ …, other layout …, user data, program or pipeline differ …;
  slot-layout texture sets from the memo H of M; stream copies in the runs: R reused (K KB), C made`.
  - If "worker not there yet" is large, the workers are the limit, not the GPU thread.
  - If "identity" is small next to "prepared", most passes use the global table.
- `M2 (B4S_NDRAW_NATIVE=mesh): …`: the slot-layout draws, set-0 hits and rebinds.
- `Draw preparation: …` and `Frame stats: … GPU thread … us/draw`.
- `Submit: … recording thread: commands …, ordered tasks … (… guest copies …)`.

### 19.11 Remaining

1. The phone runs of §19.10.
2. If "worker not there yet" dominates the draws that were not prepared: let workers start a buffer once the scanner
   has *started* it, not finished it. The worker needs only the previous buffers' deltas and the start checksum.
3. Type-4 clears and type-5 references natively (§18.10 item 4). Not done this round. The draws are few (about 10
   clears and 54 others per frame), but their executor runs split the native runs, and with them the stream reuse
   of §19.7.
4. A memo for draws that were not prepared, if they stay at about 20 %. It needs an exact key for the registers
   outside the run, so it is not done.
5. Slot-layout pipelines are not stored in the shader cache (§19.1). To store them, the meta would need the pass's
   InputResourceOffsets table and the warm-up a slot request per pipeline.

**Files changed this round:**
- `runtime/gpu/shadps4/video_core/renderer_vulkan/`: `vk_pipeline_serialization.cpp`, `vk_pipeline_cache.{h,cpp}`,
  `vk_draw_prep.{h,cpp}`, `vk_rasterizer.{h,cpp}`;
- `runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.{h,cpp}`;
- `runtime/gpu/shadps4/video_core/amdgpu/liverpool.cpp`;
- `runtime/gpu/shim/`: `bbport_ndraw.{h,cpp}`, `bbport_ndraw_walk.h`, and the new `bbport_cache_guard.h`;
- tests: `tools/ndraw/test/run.sh`, `test_walk.cpp`, and the new `test_cache_guard.cpp` and `test_ring.cpp`.

`vk_presenter.cpp`, `vk_scheduler.cpp` and `vk_swapchain.cpp` are untouched.

### 19.12 Phone results (2026-12-06, Poco X6, Osaka battle, dev17/dev18)

Logs: `build/phone-logs/20261206-f17-*` and `20261206-d18-*` (not in git).

- **Cache fix (dev17, the shader cache that crashed dev15):** started normally, "418 pipelines loaded from the
  cache", no crash. dev18 started normally on it four more times.
- **`=mesh` (fast paths on):** 24.9 fps, GPU thread 14.6-14.8 µs/draw overall (the PM4 path 14.5-15.7).
  - "Native draw paths": identity 1,249 draws/frame at 13.5 µs/draw; not prepared 251 at 21.3 µs/draw, all "worker
    not there yet".
  - Texture sets from the memo 98 %; stream copies reused 14,810/frame (7 MB), 5,579 made.
  - Rings 24 MB, grew 0 times, 0 early wraps, fewest frames between two wraps 14; 0 bad markers.
  - Screenshot identical to the PM4 path.
- **`=mesh B4S_NDRAW_COMPARE=1`:** 100.0 % of the executor's draws after native runs matched (clear 10, other 54 per
  frame), mismatches: none.
- **`=mesh B4S_NDRAW_FAST=0`:** 22.5 µs/draw, so the fast paths save about 7.7 µs per native draw. With FAST=0 the
  slot draws are also not prepared ("other layout" 1,252/frame).
- **Conclusion:** `=mesh` now costs the same as the PM4 path, not less (estimate was 11-12.5). The next step is
  §19.11's: let the workers reach the draws before the GPU thread does, so the 17 % "worker not there yet" draws
  (21 µs) get the identity path too.

## 20. Stage 2b (2026-12-06, agent FAST): workers ahead of the GPU thread, the identity path measured, auto draws native; built, not run on the phone

Starting point: §19.12 (`20261206-d18-mesh`).
- GPU thread 14.6-14.8 µs/draw, the same as the PM4 path (14.5-15.7).
- Identity path: 1,249 draws/frame at 13.5 µs/draw.
- 251/frame "not prepared" at 21.3 µs/draw, all "worker not there yet".

Everything below is behind `B4S_NDRAW_NATIVE=mesh`. §20.1 and the cut in §20.2 are off with `B4S_NDRAW_FAST=0`; §20.3
is not.

### 20.1 Workers reach the native draws first (task 1)

Why they were late (read in `vk_draw_prep.cpp`; the cause is inferred):
- A worker could take a buffer only once the scanner had scanned **all** of it. Meanwhile the GPU thread, which
  starts on a buffer as soon as it is submitted, was already decoding its first draws.
- One worker prepared a whole buffer alone. The helpers are SCHED_IDLE and mostly run on the A55 cores, so a worker
  preparing every draw can be slower than the GPU thread's 13.5 µs.
- A worker the GPU thread had overtaken went on preparing draws nobody would use.

Now (`DrawPreparation::early`):
- **Claimed when the scan starts.** The scanner marks a buffer `started` (with its start checksum) before it scans
  it, and workers may take it from then on. They apply its packets themselves; they only need the earlier buffers'
  deltas, which are complete, because the scanner works in order.
- **Lanes.** A buffer of 64 draws or more takes up to `B4S_NDRAW_PREP_LANES` workers (default 2, at most the worker
  count).
  - Each of them applies every packet.
  - Each prepares only the draws no other worker has claimed: a CAS from `Pending` to `Claimed` on
    `PreparedDraw::state`.
  - Two workers leapfrog through the buffer, and one alone still covers every draw.
  - The GPU thread counts `Claimed` as "worker not there yet".
- **Skip-ahead.** The GPU thread publishes its next draw in the buffer (`Submission::gpu_draw`, set in `NextDraw`). A
  worker skips the draws below it, applying their registers only, so it catches up instead of preparing for nobody.
- **Stats:** the extra line `Draw preparation (B4S_NDRAW_NATIVE=mesh): … N lanes; D draws skipped by workers the GPU
  thread had passed`. Read it with "Native draw paths … worker not there yet".
- Without the fast paths (the PM4 path, or `B4S_NDRAW_FAST=0`) none of this runs: one worker per scanned buffer, as
  before.

### 20.2 The identity path's 13.5 µs (task 2)

**Profile.** `B4S_NDRAW_PHASES=1` (default off) prints a new line,
`Identity draw parts (B4S_NDRAW_PHASES, us per draw, N draws/frame timed): select, targets, bind, begin, inputs,
descriptors, dynamic, record, kick; sum`. The parts, in the order they run in `Rasterizer::Draw` and `DrawRecord`:

| Part | What it covers |
|---|---|
| select | FilterDraw and the pipeline: the identity check |
| targets | DrawRecord's head and `PrepareRenderState` |
| bind | `BindResources` (buffers, textures, samplers) and `PrepareSlotSets` |
| begin | `BeginRendering` |
| inputs | vertex and index buffers (resolve and emit), barriers |
| descriptors | `AcquireSlotSet0`, `Pipeline::BindResources` (push constants, set 1) |
| dynamic | `UpdateDynamicState` |
| record | the pass and the draw's closure |
| kick | `ResetBindings`, `KickRecording` |

- The marks are raw `cntvct_el0` reads with no conversion per mark, about 0.1-0.2 µs per draw in all, and only on
  identity-path draws.
- `BB_SECTIONS=1` still gives the finer inclusive breakdown (`Sections …` with the Submit line).
- The 2026-12-02 PM4 profile (`build/perf-app-20261202-gpuprof.data`, simpleperf on this PC; percentages of the
  GpuComm thread's samples) gives a first guess at where the time goes:
  - `BindResources` 27.5 %, of which `BindBuffers` 15 % and `BindTextures` 10 %;
  - `ResolveVertexBuffers` 8.5 %, `TryPreparedPipeline` 8 %, `Pipeline::BindResources` 3.3 %, `BeginRendering`
    3.2 %, `UpdateDynamicState` 2.9 %, `EmitVertexBuffers` 2.2 %;
  - about 19 % was the old spinning wait.
  - The identity path no longer pays `TryPreparedPipeline`'s walk, the texture resolution (98 % from the memo) or
    most guest copies (§19.7), but this profile is older than all three. **The phone line is what decides the next
    cut.**

**Cuts made now** (both exact, under `B4S_NDRAW_FAST`):
- **Stream reuse checked first.** `BufferCache::ObtainBuffer` looks up §19.7's run memo before anything else: the
  stats, the in-place branch and `IsRegionGpuModified`, a page-tracker walk per binding.
  - Why it is exact: inside a run, a read-only range the run copied keeps both answers. The only GPU-modified marking
    is a written binding (`SynchronizeMemory` with `is_written`), and that ends the reuse.
  - About 14,800 reused bindings a frame skip the lookups: about -0.2 to -0.5 µs/draw (estimate).
- **Set-0 layout registration.** `AcquireSlotSet0` registered the layout through an `unordered_set` insert on every
  draw. It now does so only when the layout differs from the previous draw's, so about −0.05 µs.

**Not done without the profile.** Reusing the whole previous binding for consecutive draws with identical user data
was weighed. Each image would still need its validity checks and layout transition, so it saves only the buffer
loop and the slot sets (about 1-3 µs on maybe 20-30 % of draws), and it is easy to get wrong. It waits for the
phases line.

**A lever outside the front end (not built, a phone arm).**
- GPU breadcrumbs are on by default (`vk_breadcrumbs.cpp` `DefaultOn`): two `vkCmdWriteBufferMarkerAMD` (bottom of
  pipe) per draw, about 3,100 per frame in battle.
- The battle is GPU-bound (about 37 ms of Adreno work a frame), and on Turnip each marker is an event write in the
  draw stream, replayed per bin (adreno-tbr-audit.md).
- `BB_BREADCRUMBS=0` may give back GPU time. Inferred, never measured; the arm below measures it.

### 20.3 Auto draws native (task 3, part)

- `ClassOf` (`bbport_ndraw_class.h`, used only by `=mesh` and the tests) now also takes:
  - auto draws of more than 6 vertices (type 0);
  - instanced auto draws (type 2);
  - both without an index buffer, as class `Auto`.
- The walk already modelled both as the executor writes them; the game-form emission now accepts type 2 and gives it
  `NUM_INSTANCES` like type 3.
- Clears (type 4) and references (type 5) stay with the executor. A reference merges with the next identical entry,
  so splitting such a pair across a run boundary would change the draw count, and a clear's state after the draw would
  need a check at the end of each run.
- **Offline:** `test_walk` against the game's executor now makes these entries native as well. Results:

| Seed | Native draws | Native runs | Differences |
|---|---|---|---|
| 1 | 22,667 (was 20,821) | 5,928 (was 6,710) | 0 |
| 2 | 22,806 (was 20,880) | 6,085 | 0 |
| 3 (battle-like) | 14,347, every draw of every chunk | one per chunk | 0 |

- `test_native` checks the run splitting with them (34 / 35 checks).
- **On the phone:** part of the 54 "other" draws per frame become native. Native runs get longer, fewer executor runs
  split them, and the stream reuse of §19.7 spans more draws. The "Native mesh" line counts them under "mesh".

### 20.4 Expected numbers (estimates, not measured)

| Change | Effect |
|---|---|
| §20.1 | "worker not there yet" from 251 to about 0-40/frame. Those draws move from 21.3 to about 13.5 µs, about 1.8 ms a frame, so about −1.2 µs per native draw |
| §20.2 cuts | −0.2 to −0.6 µs/draw |
| §20.3 | about −0.1 µs/draw (longer runs) |
| **`=mesh` in all** | **GPU thread about 13.0-13.4 µs/draw**, against 14.5-15.7 for PM4: 10-15 % less |
| if `B4S_NDRAW_SLOT=0` with the fast paths is cheaper (§20.5 arm 3) | a further −1 to −2 µs (inferred from §19.12: the identity draws in the slot layout cost about what prepared draws in the sequential layout cost on 2026-12-06) |

- Frames stay capped by the GPU unless `BB_BREADCRUMBS=0` gives back GPU time.
- The workers use more CPU: each extra lane applies every packet again, about 1.5 µs per draw on an A55.

### 20.5 Phone test plan

All runs use the dev18 defaults, `BB_FRAME_STATS=1`, Osaka battle, 3 minutes, with the libmain of §20.6.

1. **`B4S_NDRAW_NATIVE=mesh`:**
   - Native draw paths: "worker not there yet" near 0, and identity close to all the native draws.
   - Draw preparation lines: used versus not, and draws skipped.
   - Native mesh line: built draws/frame (with the auto draws, up from 1,500) and executor runs/frame (down from 20).
   - GPU thread µs/draw.
   - Screenshot.
2. **`=mesh B4S_NDRAW_PHASES=1`:** the identity parts line. It decides the next cut.
3. **`=mesh B4S_NDRAW_SLOT=0`:** the sequential layout with all fast paths. If its GPU thread µs/draw is lower than
   arm 1's, `=mesh` should default to it.
4. **`=mesh B4S_NDRAW_PREP_LANES=1`, then `=4`:** whether a second, or fourth, worker per buffer pays.
5. **Default, no native env:** the PM4 reference.
6. **`BB_BREADCRUMBS=0`, with `=mesh` and with the default:** GPU time. Read FPS and the frame time with the GPU busy;
   the GPU thread µs/draw also loses the breadcrumb notes.
7. **`=mesh B4S_NDRAW_COMPARE=1`:** the remaining executor runs (clears, references, GS and border-colour draws) match
   100 %.
8. **`=mesh B4S_NDRAW_FAST=0`:** baseline. Note that the auto draws of §20.3 stay native here.

### 20.6 Build and files

- **libmain (rn4qsla):** `~/ag/fast/out/libmain.so`, sha256 `010e16ba…deee4c`, md5 `0ee24230…9e8`
  (NDK r28c, 0 warnings; base HEAD 3f92b97).
- **Changed files:**
  - `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_draw_prep.{h,cpp}` (§20.1)
  - `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.{h,cpp}` (phases, the `Claimed` count, the layout check)
  - `runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.{h,cpp}` (stream reuse first)
  - `runtime/gpu/shim/bbport_ndraw.{h,cpp}` (phases, the stats line)
  - `runtime/gpu/shim/bbport_ndraw_class.h` and `bbport_ndraw_walk.h` (§20.3)
  - `tools/ndraw/test/test_native.cpp`
- **Offline tests:** `tools/ndraw/test/run.sh` passed with `GAME_CODE`.
- **Read, not tested** (they need the renderer): §20.1's claims, lanes and skip-ahead; the phases; the early memo.

### 20.7 Phone results (2026-12-06, Poco X6, dev19 = libmain f4553c07, Osaka battle)

Logs: `build/phone-logs/20261206-s19-mesh`, `20261206-q19-mesh` (not in git). Both runs were disturbed by other apps
(s19: lmkd killed 10 apps and 7 restarted; q19: Telegram up to 1.7 cores, Facebook restarting), so their fps is
not the comparison; the per-draw numbers are.
- "worker not there yet": 251 → 62-91 draws/frame; "Draw preparation (B4S_NDRAW_NATIVE=mesh)": 2 lanes, ~34,000
  draws skipped by workers the GPU thread had passed (per 5 s).
- Identity path 13.5-14.0 µs/draw (1,420-1,449 draws/frame); not prepared 22-26 µs. Rasterizer::Draw over all native
  draws 14.0-14.5 µs; GPU thread overall 14.1-14.3 µs/draw against 15.9-16.2 on the PM4 path in the same session
  (q19-base, q19-nice): about 10 % less.
- FPS in the undisturbed intervals: `=mesh` 27.0, PM4 27.7. The battle is GPU-bound (the PM4 GPU thread idles
  22-23 %), and the extra lane adds CPU on the four big cores.
- 100-185 shader/pipeline compiles in the first battle of a `=mesh` session (slot permutations are no longer stored,
  §19.1): a hitch at the battle start.
- Not run: `B4S_NDRAW_PHASES=1`, `SLOT=0`, `COMPARE=1`, `PREP_LANES=1/4` (the owner paused the phone tests).
- Next: store slot pipelines with what they need to be rebuilt (removes the hitch), the lanes A/B, the phases run.

## 21. Phase 4 (2026-12-06, agent FAST): slot-layout pipelines stored again, workers off the big cores; built, not run on the phone

Starting point (§20.7):
- GPU thread 14.1-14.3 µs/draw against 15.9-16.2 for PM4 (−10 %), but FPS was not higher.
- 100-185 compiles in the first battle of each `=mesh` session, because slot-layout permutations had not been stored
  since §19.1.
- CPU contention: 2.5-4 threads waiting for the four big cores, the draw-preparation workers among them in `=mesh`
  (`q19-mesh` "CPU contention" lines).

Everything below is behind `B4S_NDRAW_NATIVE=mesh`.

### 21.1 Slot-layout pipelines in the shader cache, by content

**The format** (`runtime/gpu/shim/bbport_slot_cache.h`; files in the same cache folder):

| What | File | What it holds |
|---|---|---|
| A slot-layout permutation (meta) | `slot_<pgm>_<content>.meta` | The meta as the slot layout always wrote it: version with `SlotMetaFlag`, specialization, Info, fetch V#s, slot block. Its permutation hash and index are 0. |
| Its SPIR-V | `slot_<pgm>_<content>_v<binary version>.spv` | The translated stage. |
| A slot-layout pipeline (record) | `slotpipe_<name>.key` | The pipeline key (stage hashes as the writing session had them), the pipeline's serialization data, and per stage the program hash and the permutation's content. |

- `content` is a hash of the permutation's specialization and its slot state: the runtime info with the slot layout,
  the resources, the IRO hash, the binding table.
- A record's name leaves the session's stage indices out, so the same pipeline gets the same file in every session.
- **No index collisions:**
  - A slot permutation's index in a session never names a file, so it can never take a sequential permutation's
    place (§19.1's second hazard).
  - The warm-up appends slot permutations after every index the sequential pipelines put back, then writes the
    indices they got now into the record's key.
  - New sequential permutations still take the next free index, and their files are named by it, as before.

**Written** (`vk_pipeline_cache.cpp`):
- `GetProgram` stores a new slot permutation's meta and SPIR-V through `RegisterSlotPermutation`; `CompileModule`
  keeps that SPIR-V aside for it. The content is kept in `Program::Module::slot_content`.
- A slot pipeline that was built in the slot layout (it has a Handle and `SlotLayout()`) gets its record
  (`RegisterSlotPipeline`), on the synchronous and the `BB_ASYNC_PIPELINES` paths. Its stages' contents are found
  through the modules (`SlotStages`).
- A pipeline with a stage whose permutation was not stored gets no record.

**Rebuilt** (`vk_pipeline_serialization.cpp`, `PreloadSlotPipelines`):
- The regular warm-up hands records over: their first dword is never a pipeline-key version.
- The slot pass runs after it, only with `=mesh` in the slot layout (and `B4S_NDRAW_SLOT_CACHE` not 0, the default).
  For each record:
  1. Each stage's meta is loaded (`LoadShaderMeta` with `allow_slot`; every other caller still refuses slot metas).
  2. It must carry the slot layout in its runtime info and the binding table of that IRO, its `SlotState` must be
     Fixed, and **the content recomputed from what was loaded must equal the file's**. That checks the round trip
     of the serialization on the phone, every start.
  3. The stage's SPIR-V is loaded (the magic is checked) and its module created.
  4. The permutation goes into its program: an equal one again, else a new index after all the others. The
     program's Info takes this IRO's table (one IRO per program binary, which `GetProgram` matches on; the
     `info_template` too when it exists).
  5. The pipeline is built only when `CheckSlotLayout` says the stages fit. It is kept only with a Handle and in
     the slot layout.
- Anything that does not check skips that record, and its draws compile at run time as before. A damaged record
  costs nothing else: the regular cache is not cleared for it.
- **Line:** `Shaders: N slot-layout pipelines rebuilt from the cache in T ms (B4S_NDRAW_NATIVE=mesh), S skipped`.

**The driver cache first.** With `=mesh` only, `pipeline.bin` is loaded before the warm-up, so the warm-up's
pipelines (sequential and slot) come out of the driver's cache instead of a full compile. Without `=mesh` the order is
unchanged.

**Why §19.1's crash cannot come back:**
- Slot pipelines are built only from their own records, with their own runtime infos and tables, and only after the
  layout check.
- Every other path (the regular warm-up, the recipe, builds before this round) skips the `slot_` files and the
  records. Older builds only load metas named by `<pgm+index>` hashes, and they skip a key whose version they do not
  know.
- The start-up guard (§19.1) still covers the warm-up and the driver-cache load. With `=mesh` the slot pass runs
  inside that window too.

**Tests:**
- `tools/ndraw/test/test_slot_cache.cpp` (17 checks) covers the record layer:
  - the encode/decode round trip;
  - every cut-short length and every flipped byte rejected (a trailing check hash);
  - another key size rejected;
  - a regular pipeline-key blob never taken for a record;
  - the name independent of the stage indices and dependent on everything else;
  - the file names.
- The meta's own serialization (`StageSpecialization`, `Info`, the slot block) needs the shader recompiler and cannot
  be tested offline. On the phone it is checked by step 2 above at every start.

### 21.2 The workers' CPU budget

**Adaptive lanes.** `B4S_NDRAW_PREP_LANES` unset or `auto` is the new default; a number still fixes the lanes.
- Buffers start with one worker. The GPU thread counts, over each 1,024 draws, the draws whose prepared state was
  not ready (Pending or Claimed).
  - Above 6 %, buffers get one more lane, up to 2.
  - Below 1.5 %, one lane less.
- Without misses, the second worker's duplicate packet replay (about 1.5 µs per draw on an A55) is not paid.

**Helpers off the big cores.** `B4S_NDRAW_PREP_CORES=little` is the default; `any` restores the old behaviour.
- The scanner and the workers pin themselves to the CPUs with the lowest `cpuinfo_max_freq` they may run on. On the
  Poco X6 these are the four Cortex-A55.
- So their speculative work, including draws prepared late and draws skipped past, never queues on the big cores.
- Nothing changes on a CPU whose cores are all alike, or when the frequencies cannot be read.

**Stats:** the "Draw preparation (B4S_NDRAW_NATIVE=mesh)" line now reads lanes on average (adaptive or fixed, the
maximum), the share of draws whose prepared state was not ready, the draws skipped, and where the helpers run.

### 21.3 Expected numbers (estimates, not measured)

- **Hitch.** The first battle of a `=mesh` session goes from 100-185 compiles to about 0, from the second `=mesh`
  session after this build on. The first one writes the records. Only pipelines never seen before still compile.
- **Warm-up with `=mesh`.** It gains the slot pass (100-185 pipelines from the driver cache, about 0.2-1 s). It loses
  most of the regular pass's compile time (also from the driver cache now; it was 418 pipelines in 5.7 s). Overall
  about the same or faster.
- **Workers on the A55s.** Each draw takes longer to prepare. Expect "not ready" to rise a little and the adaptive
  lanes to settle at 2: "worker not there yet" about 60-120/frame against 62-91, so GPU thread µs/draw about the
  same, within ±0.3.
- **Big cores.** About 0.2-0.5 cores less work queued on them in battle. FPS +0 to +0.7 where §20.7 lost it to
  contention (27.0 against 27.7); whether `=mesh` reaches the PM4 path's FPS is open.

### 21.4 Phone test plan

All arms run on dev defaults, `BB_FRAME_STATS=1`, Osaka battle, with other apps closed: §20.7's runs were disturbed
by them.

1. **`=mesh`, first start with this build:**
   - The first battle still compiles about 100-185.
   - Check that no "previous start died" line appears.
2. **`=mesh`, second start:**
   - The "slot-layout pipelines rebuilt" line shows N of about 100-180, with about 0 skipped.
   - "Shaders: … compiles" in the first battle should be about 0.
   - Read the warm-up time ("warm-up:" / "Shaders: … loaded … in").
3. **No native env, on the same cache:** a normal start (records skipped, no crash). This is the regression test for
   §19.1.
4. **`=mesh B4S_NDRAW_SLOT_CACHE=0`:** compiles as in §20.7, for the A/B.
5. **`=mesh`, steady battle:**
   - "Draw preparation (B4S_NDRAW_NATIVE=mesh)": lanes, % not ready.
   - "Native draw paths".
   - GPU thread µs/draw, FPS.
   - "CPU contention": the DrawPrep threads should drop out of the waiting list.
6. **`=mesh B4S_NDRAW_PREP_LANES=2 B4S_NDRAW_PREP_CORES=any`:** stage 2b's behaviour, for the A/B of §21.2. Also try
   `B4S_NDRAW_PREP_LANES=1`.
7. **§20.5's arms not run yet:** `B4S_NDRAW_PHASES=1`, `B4S_NDRAW_SLOT=0`, `B4S_NDRAW_COMPARE=1`.
8. **Default (no native env):** the PM4 reference in the same session.

### 21.5 What `=mesh` still needs before it can be the default

The bar is FPS at or above the PM4 path's, and no hitch.

1. **No hitch.** §21.1 should remove it from the second `=mesh` session on (arms 1-2). The first session after a fresh
   install, or after a cache rebuild, still compiles once. So does the PM4 path; its pipelines are stored like any
   others, so it has no such hitch.
2. **FPS ≥ PM4 in a clean A/B.** Same session, the same cooling, other apps closed, and enough minutes to beat the
   ±1 fps noise.
   - So far: 27.0 against 27.7 in undisturbed intervals (§20.7). The battle is GPU-bound, so 10 % less GPU thread
     time does not show.
   - What could make the difference: §21.2's lower big-core load. Also `B4S_NDRAW_SLOT=0`, if its µs/draw is lower,
     and the next cut from the phases line.
3. **Correctness.**
   - `COMPARE=1` again at 100 %.
   - A soak of several sessions: battle, menus, cutscenes, scene changes, pause/resume. Until now only Osaka battles
     of 2-3 minutes have run.
4. **What stays with the executor:** clears (10/frame) and references, GS draws, border-colour draws. These are
   correct as they are; they only limit the gains.
5. **Ownership.** The slot-layout pipelines' cache is new code on the start-up path. A few sessions without a "set
   aside" line are needed before default use.

**Build:** rn4qsla `~/ag/fast/out/libmain.so`, sha256 `ed1edc53…ac9132e`, md5 `b135fda4…7974d799`
(NDK r28c, 0 warnings, base HEAD 596c813). `tools/ndraw/test/run.sh` passed with `GAME_CODE`.

**Files this round:**
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.{h,cpp}`
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_cache.{h,cpp}`
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_draw_prep.{h,cpp}`
- `runtime/gpu/shim/bbport_slot_cache.h` (new)
- `tools/ndraw/test/test_slot_cache.cpp` (new), `tools/ndraw/test/run.sh`

`vk_rasterizer.cpp`, `buffer_cache/*`, `texture_cache/*` and `vk_scheduler.*` were not touched.

### 21.6 Phone results (2026-12-06, dev20 = libmain f27906ad)

- Second `=mesh` start (20261206-d20-mesh2): "Shaders: 208 slot-layout pipelines rebuilt from the cache in 48 ms
  (B4S_NDRAW_NATIVE=mesh), 0 skipped" and 0 shader/pipeline compiles in battle: the first-battle hitch is gone.
- Draw preparation: lanes 1.50-1.51 on average (adaptive), helpers on the slowest cores, 8.7-9.6 % of draws not
  ready ("worker not there yet" 116-143/frame, up from 62-91 with two lanes on any core). Identity path 13.5-13.9
  µs/draw; GPU thread 14.2-14.7 µs/draw overall against 16.7-16.8 on the PM4 path in the same session.
- FPS not comparable: the phone ran hot (1,901-2,054 MHz). No crash, screenshots identical.

## 22. Next: the native renderer plan (2026-12-10, agent NATIVE)

The audit of what shadPS4 still does per frame, the target architecture and milestones N1-N9 are in
`native-engine-2026-12-10.md`. Two findings for `=mesh`:
- On phones with two fast cores (Helio G99 tester, 2026-12-10) and on the Ringan presets the app runs without
  draw-preparation workers (`BB_PREP_WORKERS=0`), so every native draw takes the "not prepared" path (identity 0 %).
- Milestone N1, `B4S_SELECT_MEMO`, gives those draws (and PM4 draws) a worker-free fast path: the pipeline by the
  identity of what the selection reads. With `=mesh`, memo-selected native draws are reported on their own
  `Native draw paths: of these draws, ...` line.
