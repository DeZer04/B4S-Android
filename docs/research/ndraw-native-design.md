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
- the flattened list (sRender +0x8678c0, 2 × 4 MB, buffer = frame & 1) is rewritten by sRender::render of
  frame F + 2, which runs after the game has seen label F; the command thread decodes the marker before it
  writes label F (the EOP is after the marker in the stream), also with `BB_EARLY_LABEL` (the label is
  written when it is decoded, after the markers) — safe (verified ordering, §12 of the feasibility doc);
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
- **Not compared yet:** viewports and scissors (0xdc0870's float math), POLY_OFFSET_DB_FMT_CNTL, the user-data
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
