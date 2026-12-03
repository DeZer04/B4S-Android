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
