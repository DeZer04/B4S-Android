# Native nDraw backend instead of PM4: feasibility (phase 0, 2026-12-02)

Question: can the PS4 backend of MT Framework's low-level graphics layer in Sengoku Basara 4 Sumeragi
(CUSA01159 v1.02) be hooked and implemented natively on Vulkan, so the game builds no PM4 and the
renderer decodes none? The high-level engine (sRender, cDraw, scenes, materials, pass order) stays guest
code. Study only: nothing in the engine, the runtime or third_party was changed.

All addresses are image offsets (the eboot's vaddr; at run time add 0x800000000). "Verified" means read in
the disassembly; "inferred" means a reading of the code that was not traced to the end.

## 0. Answer in short

- **There is one choke point.** Every draw of a frame goes through one guest function, the sRender
  command-list executor **0xdbf170**. It walks a flat list of `{u64 sort key, command*}` entries made by
  cDraw and translates each command into Gnmx/Gnm calls. Only two functions in the eboot write draw
  packets: `drawIndexAuto` 0xee8240 and `drawIndexOffset` 0xee8310. All five call sites are inside 0xdbf170.
  There are no compute dispatches (no DISPATCH packets in the code; GPU stats show "0 dispatches"),
  no indirect draws, no GPU queries (`nDraw::Query`/`OcclusionQuery` methods are 1-byte stubs), and one
  submit per frame (`sceGnmSubmitAndFlipCommandBuffers`, from 0xdbce00 only).
- **The guest objects are the PS4 hardware state.** The nDraw state objects hold precomputed GCN register
  values. Textures, render targets and samplers hold `sce::Gnm` descriptors (T#/S#/render-target structs).
  Shaders are `sce::Gnmx` shader structs with precomputed resource-offset tables. A native backend
  therefore still needs the GCN-level translation (registers to Vulkan state, GCN to SPIR-V) that the
  shadPS4-derived renderer already has. What it saves is PM4 encoding and decoding, and, more importantly,
  re-deriving everything per draw. It can cache Vulkan objects per guest object pointer.
- **Where the time goes limits the gain.** The renderer's per-draw cost (23-27 us) is mostly binding
  (simpleperf: DrawRecord 60 % = BindResources 27 % + BindBuffers 15 % + ObtainBuffer 14 % + BindTextures
  10 %; GetGraphicsPipeline 13 %; WaitHostCopies 19 %), not PM4 parsing. A native transport that still
  binds through the same generic path would gain little. The gain comes only from object-identity caches
  in a new front end. Even at zero decode cost, the GPU is busy about 37 ms per battle frame at 540p
  (BB_GPU_PROFILE). That caps the result near 25-27 fps unless the new front end also cuts GPU time
  (fewer render passes, clears through loadOp, fewer barriers).
- **Verdict: feasible.** Hooking is easy: about 5 guest functions at the top, using the existing
  `b4s_host_stub`. The data structures are compact: 7 command types and 4 state objects per draw. The real
  work is a new renderer front end: a shader resource-binding bridge, object caches, and memory coherence
  for textures and buffers. Estimate: 4-6 developer-months to battle parity, and a first measurable number
  after about 2 months. Recommendation: do the cheap Phase 1 (shadow decoder and statistics, 1-2 weeks)
  now. In parallel, try incremental state and binding caching inside the existing PM4 path. Commit to the
  full native front end only if Phase 1 shows high object reuse and the PM4-path work cannot get the
  GPU-thread time below the GPU time.

## 1. Method

- Image: `make_patches.eboot_image` bytes with the eboot's 125,502 `R_X86_64_RELATIVE` relocations applied
  (taken from `build/out/boot.bin`). Without them, vtables and pointer tables read as zeros.
- Function bounds come from the 48,537 FDEs (same list as `jit_profile.py`). Import stubs are mapped to
  names through `docs/research/import-map/imports.json` (PLT at 0x1061000-0x1080000).
- A capstone sweep (3.54 M instructions, 4 s) records per function the direct calls, RIP-relative
  references and PM4-like immediates (`0xC0xxxx00/02`). A call graph comes from that.
- Profile: `build/phone-logs/20261202-jitprof2/jitprof-3781.txt` (186 s of battle, ~15 fps, 1090-1472
  draws per frame, GPU thread 22.8-25.1 us/draw according to that run's `Frame stats` lines).
- The scripts were throwaway: Python and capstone in the session scratchpad, not in the repo. Everything
  below can be reproduced from the addresses.

## 2. MtDTI layout (verified, constructor 0x9c9820)

Call: `MtDTI::MtDTI(this, name, parent, size, r8 = id or 0, r9 = 3-bit flags, [stack] = 6-bit flags)`.
After the call, the per-class DTI subclass vtable is stored at `+0` (`lea rax,[vt]; add rax,0x10;
mov [obj],rax`). That vtable holds `newInstance` and the other DTI methods.

| Offset | Field |
|---|---|
| +0x00 | vtable (base MtDTI vtable 0x13cd550+0x10, then replaced by the class's DTI subclass) |
| +0x08 | `const char* name` |
| +0x10 | next sibling DTI |
| +0x18 | first child DTI |
| +0x20 | parent DTI (null means the root taken from [0x13fc630]) |
| +0x28 | next DTI in the same hash bucket. The hash table is at 0x142fbb0, 256 buckets keyed by the low byte of the id |
| +0x30 | bits 0-22 = instance size / 4; bits 23-28 = flags (stack argument); bits 29-31 = flags (r9) |
| +0x34 | 32-bit id: the given r8, or `crc(name) & 0x7fffffff` (0x9dea50) when r8 is 0 |

2,321 constructor calls in 1,194 static-initialiser functions. Each class has a `getDTI()` virtual
(`lea rax,[DTI]; ret`) in vtable slot 5. That slot leads to the class vtable. MT singletons keep their
instance pointer 8 bytes before their DTI object: sRender at 0x1521d10, sShader2 at 0x1521ef8.

## 3. The nDraw classes

DTI = DTI object; size = instance size from the DTI; vt = class vtable (first function pointer);
ctor/dtor = functions that store the vtable. Every resource class has only the 7 MtObject virtuals
(9 for the Buffer family). The "PS4 implementation" is non-virtual code plus data that the executor reads
directly.

| Class | DTI | Size | Parent | vt | ctor / dtor refs | Role in the draw path |
|---|---|---|---|---|---|---|
| nDraw::Resource | 0x151f6e0 | 0x18 | MtObject | 0x13e12b0 | 0xd11930 | base of all |
| nDraw::Buffer | 0x151f590 | 0x30 | Resource | 0x13e0e90 | 0xd0e000, 0xd0e0c0 | base of VB/IB/Texture/Query |
| nDraw::VertexBuffer | 0x151f8f8 | 0x38 | Buffer | 0x13e1540 | 0xd177a0, 0xd178b0, 0xd17960, 0xd179d0 | geometry: GPU address at +0x20, size at +0x18; deferred release 0xd17950 |
| nDraw::IndexBuffer | 0x151f638 | 0x38 | Buffer | 0x13e1020 | 0xd0ff50, 0xd10060, 0xd10120, 0xd10190 | geometry (same fields); deferred release 0xd10110 |
| nDraw::InputLayout | 0x151f670 | 0x40 | Resource | 0x13e11b0 | 0xd10330, 0xd10c80, 0xd10cd0 | `{count, elements[16 B]: stream, offset, ?, format}` used to build V#s |
| nDraw::Texture | 0x151f7d0 | 0x90 | Buffer | 0x13e1450 | 0xd15780, 0xd15860, 0xd162a0, 0xd16350, 0xd163f0, 0xd16610; uMovie 0xb3d290 | +0x20 data address, +0x40 `sce::Gnm::Texture*` (T#). Init 0xd16fe0; CPU upload with GpuAddress tiling 0xd17200 → 0xef5ea0 (inferred `tileSurface`) |
| nDraw::RenderTargetView | 0x151f760 | 0x70 | Resource | 0x13e13b0 | 0xd15100, 0xd15220, 0xd15390, 0xd153e0 | +0x20 `sce::Gnm::RenderTarget*` |
| nDraw::DepthStencilView | 0x151f798 | 0x88 | Resource | 0x13e1400 | 0xd154b0, 0xd15680, 0xd15710 | +0x20 `sce::Gnm::DepthRenderTarget*` |
| nDraw::BlendState | 0x151f558 | 0x30 | Resource | 0x13e0e10 | 0xd0dcd0 | raw registers: +0x24 CB_BLEND0_CONTROL, +0x28 CB_TARGET_MASK, +0x2c DB_ALPHA_TO_MASK |
| nDraw::DepthStencilState | 0x151f600 | 0x28 | Resource | 0x13e0fa0 | 0xd0fcb0 | +0x10 id, +0x1c DB_DEPTH_CONTROL, +0x21 stencil masks, +0x24 DB_STENCIL_CONTROL |
| nDraw::RasterizerState | 0x151f6a8 | 0x68 | Resource | 0x13e1230 | 0xd11580, 0xd11670 | 32-byte variants: PA_SU_SC_MODE_CNTL, PA_SC_MODE_CNTL_0/1, poly-offset front/back/clamp |
| nDraw::SamplerState | 0x1524f68 | 0x60 | Resource | 0x13f2990 | 0xe9e440 | +0x40 border colour (4 floats), +0x50 S# (16 B) |
| nDraw::CBuffer | 0x151f968 | 0x30 | Resource | 0x13e1620 | 0xd18180, 0xd18240, 0xd182c0, 0xd18790 | CB storage. The draw only sees `address \| flags` plus a size (§5.3) |
| nDraw::CBufferSystem | 0x151f9a0 | 0x28 | Resource | 0x13e1670 | 0xd186b0, 0xd18ac0, 0xd18b30, 0xd19260 | CB allocator (inferred) |
| nDraw::CommandCache | 0x151f5c8 | 0x2e8 | Resource | 0x13e0f20 | 0xd0e270, 0xd0e3d0, 0xd0ef00, 0xd0ef50 | saved cDraw command list (§6) |
| nDraw::Scene | 0x151f720 | 0x610 | Resource | 0x13e1330 | 0xd11f40, 0xd13ab0 | not read by the executor; role not traced |
| nDraw::Animation | 0x151f930 | 0x28 | Resource | 0x13e15d0 | 0xd17a90, 0xd17b80, 0xd17ff0 | not in the draw path |
| nDraw::Query / OcclusionQuery | 0x1524ef8 / 0x1524f30 | 0x78 | Buffer / Query | 0x13f2870 / 0x13f28d0 | (ctor not traced) | slots 7-8 are `ret` stubs (0xe9e020, 0xe9e030): **no GPU queries** |
| nDraw::Material, MaterialNull/Std/StdEst/StdDM/StdPN/Constant/SSS, BasaraMaterial* | 0x151f9d8 … 0x142e9f0 | 0x140 (SSS 0x1f0) | Material | 24-slot vtables (0x13e16c0 …) | | engine level: produce cDraw commands; stay guest |
| cDraw | 0x151a5b8 | 0x67750 | | 0x13d1460 | 0xa61240, 0xa61800 | high-level recorder, embedded in sRender at +0x148 |
| sRender | 0x1521d18 | 0x11009b8 | | 0x13e9a90 | 0xdbd080 (init), 0xdbe380 | owns contexts, threads and labels (§4) |
| sPrimitive | 0x1521cd8 | 0x210 | | 0x13e9990 | 0xdb50b0, 0xdb51a0, 0xdb53a0 | 2D/debug primitives through cDraw |
| sShader2 / rShaderPackage / rShader2 / rShaderCache | 0x1521f00 / 0x15207c0 / 0x1520788 / 0x1525710 | 0x67638 / 0xa8 / 0x88 / 0x78 | | 0x13ea580 / 0x13e5120 / 0x13e5060 / 0x13f4290 | | shaders (§7) |
| sUnit::CommandCacheUpdateThread | 0x1522548 | 0x88 | | 0x13eccf0 | 0xe05730, 0xe08470 | thread that updates units' command caches (§6) |

## 4. Architecture and frame flow (verified unless noted)

There are three layers. Only the bottom one is the PS4 backend:

1. **Engine → cDraw** (guest; main thread, JobThreads, CommandCacheUpd). Units, sPrimitive and materials
   record platform-neutral commands. The cDraw API is at 0xa61000-0xa70000; 0xa6a550 (3.6 KB, 81
   callers) is probably the main draw entry (inferred). Commands and their data go into sRender's
   2 × 4 MB command memory (+0x678c0 + buf*0x400000).
2. **sRender::render** (vtable slot 7, 0xdc2590, main thread). Finalises cDraw and flattens the sorted list
   with 0xdbcfb0 (nested lists, type 6, are expanded recursively) into 2 × 4 MB of 16-byte entries
   (+0x8678c0, up to 0x40000 entries). It splits the list into N equal chunks, N = [+0x11009ac + buf*4] = 3,
   one per context: `{GfxContext*, entries*, count}` at sRender+0x1100900 + i*0x20 (+8/+0x10/+0x18).
3. **PS4 backend.** For each context, executor 0xdbf170(sRender, i) runs. Below it are Gnmx (the
   statically linked LightweightConstantUpdateEngine-style CUE at GfxContext+0x2c8) and Gnm
   DrawCommandBuffer methods. These write PM4 into the context's DCB.

Threads (created in 0xdbd080, names at 0x110b8dc/0x110b8fb):
- `rendering`, entry **0xdbe020**: waits sema [sRender+0xd8]; then 0xdbed50 (begin frame on context 0),
  0xdbf170(ctx 0), 0xdbf800 (end frame); then signals [sRender+0xe0].
- `renderingSub` ×2, entry **0xdbe0a0**: wait for event-flag bit 2i in [sRender+0x11009a0]; 0xdbf170(ctx i);
  set bit 2i+1.
- Main thread, sRender vtable slot 6 0xdc0090 → present **0xdbfdf0**: an optional pacing spin on the
  label. Then **0xdbec30**: wait sema [+0xe0] (recording done), then spin until `*[+0x11008c8] ==
  [+0x11008d0]`, i.e. the GPU finished the previous frame (one frame in flight); GPU frame time =
  *[+0x11008e0] − *[+0x11008d8] → [+0x1067970]. Then **0xdbce00**: gather every context's DCB chunks
  (GfxContext +0x130 table, +0x2b0 count) → 0xeec5e0 → `sceGnmSubmitAndFlipCommandBuffers`. Then
  [+0x11008d0] = frame number, and `sceGnmSubmitDone` (0xeec6a0).
- Begin frame 0xdbed50: `sceGnmDrawInitDefaultHardwareState200`, `sceGnmDispatchInitDefaultHardwareState`,
  COMPUTE_STATIC_THREAD_MGMT (0xeec920 ×2), `sceGnmInsertWaitFlipDone`, an EOP timestamp to [+0x11008d8],
  and a GfxContext reset per context (0xeefd60).
- End frame 0xdbf800: wait for the sub threads, then on the last context an EOP timestamp to [+0x11008e0]
  and an **EOP label** (frame counter [+0x6789c]) to [+0x11008c8].

Profile check: the main thread spends 66.9 % in 0xdbec30 (the label spin). The three render threads together
used about 8 s of CPU in 186 s (4.4 % of one core), so building PM4 on the guest side costs about 2-3 ms
of CPU per frame. Hot functions on renderingSub: 0xdc1060 8.2 %, 0xeef620 3.8 %, 0xdc0dd0 2.6 %, 0xeee100
1.9 %, 0xee9040 1.9 %, 0xdbf170 1.7 %; plus the HLE `sceGnmSetPsShader`/`SetVsShader` (10-13 %).

## 5. The draw path

### 5.1 Executor 0xdbf170 (1,680 B)

Per context it keeps a 0x2278-byte "current state" record (memset at entry). Its fields: +8 GfxContext*;
current RT set +0x10; state set +0x18; geometry +0x28; blend +0x30; rasterizer +0x38; depth-stencil +0x40;
input layout +0x58; IB +0x60; bound RTs +0x128..; sampler[slot] +0x150; texture[slot] +0x250; a ring of
the last 4 cache-flushed surfaces +0x225c. Context 0 also sets VGT_MULTI_PRIM_IB_RESET_EN = 1, the
restart index 0xffff and PA_CL_CLIP_CNTL = [sRender+0x11008b8]. Contexts 1 and 2 inherit these.

Command header: `dword[cmd+0] bits 16-19 = type` (jump table 0xdbf7e4, 7 entries). Every draw command
has four object pointers, and each goes to one helper:

| Field | Object | Helper | What it emits |
|---|---|---|---|
| +0x08 | RT set: 4 RTV* (+0..+0x18), DSV* (+0x20), flags +0x28, viewports/scissors +0x2c..+0x7c, size +0xd4 | **0xdc02a0** (+0xdc0870 viewport) | setRenderTarget ×4 (Gnmx 0xeed180 → CB_COLOR*), setDepthRenderTarget 0xee7f40, screen scissor, viewport/guard band/VTE |
| +0x10 | state set: +0 blend colour RGBA8, +4 stencil ref/variant bits, +8 BlendState*, +0x10 DepthStencilState*, +0x18 RasterizerState* | **0xdc0b10** | the register writes listed in §3 (pointer compares skip unchanged objects) |
| +0x18 | shader binding: +8 pass object, +0x10.. resource array (8 B each) | **0xdc1060** (4.2 KB, hottest) | shaders → LCUE, GS rings, textures/samplers/CBs → LCUE, cache flush (ACQUIRE_MEM) for RT/depth surfaces used as textures, border-colour table, VGT_PRIMITIVE_TYPE |
| +0x20 | geometry: VB* ×4 (+0..+0x18), strides +0x20..+0x23, offsets +0x24.., IB* +0x38 | **0xdc0dd0** | INDEX_BASE/INDEX_BUFFER_SIZE/INDEX_TYPE when the IB changes; a V# per input-layout element (0xee5e80) → LCUE setVertexBuffers (VS stage 2, or ES stage 4 when a GS is bound) |

Then come LCUE commit **0xeee100** (`preDraw`) and the draw:

| Type | Meaning | Fields | Draw call |
|---|---|---|---|
| 0 | draw | +0x28 vertex count, +0x2c first vertex (VGT_INDX_OFFSET) | drawIndexAuto 0xee8240 |
| 1 | indexed draw | +0x28 index count, +0x2c start index, +0x30 base vertex | drawIndexOffset 0xee8310 |
| 2 | instanced draw | as 0, +0x30 instances, +0x34 instance step (to 0xdc0dd0) | NUM_INSTANCES 0xee87d0, then 0xee8240 |
| 3 | instanced indexed | as 1, +0x34 instances, +0x38 step | 0xee87d0, then 0xee8310 |
| 4 | depth/stencil clear by full-screen draw | +4 flags (0x10 depth, 0x20 stencil), +8 depth float, +0xc stencil byte, +0x20 → inner type-0 command | DB_RENDER_CONTROL clear bits, DB_DEPTH_CLEAR/DB_STENCIL_CLEAR, 0xee8240 |
| 5 | reference to a shared draw ([cmd+0x30]); runs of identical type-5 entries collapse into one draw (inferred) | +8, +0x14..+0x28 compared | 0xee8240 |
| 6 | nested list (stack of 0x18-byte frames) | +0x10 entries, +0x18 count | (normally already flattened by 0xdbcfb0) |

### 5.2 Gnm DrawCommandBuffer methods (statically linked, 0xee7720-0xeecbe0)

There are 62 functions with the DCB "reserve, else call callback [dcb+0x18]" pattern. DCB layout: +0 begin,
+8 end, +0x10 cursor, +0x18/+0x20 out-of-space callback and argument, +0x28 predication bits. Every one has
callers, and all callers are in the executor family, Gnmx or begin/end frame. The register map, from the
`SET_*_REG` offsets in their code:

| Function | Packet / register |
|---|---|
| 0xee8240 / 0xee8310 | DRAW_INDEX_AUTO / DRAW_INDEX_OFFSET_2, each followed by EVENT_WRITE THREAD_TRACE_MARKER (when `sceGnmIsUserPaEnabled`) or a 2-dword NOP |
| 0xee86d0, 0xee8720, 0xee8780, 0xee87d0 | INDEX_TYPE, INDEX_BASE, INDEX_BUFFER_SIZE, NUM_INSTANCES |
| 0xee81d0 / 0xee8170 | VGT_INDX_OFFSET (0x102) / VGT_PRIMITIVE_TYPE (uconfig 0x242) |
| 0xee7950, 0xee7890, 0xee78f0, 0xee79c0 | CB_BLEND{n}_CONTROL, CB_TARGET_MASK 0x8e, DB_ALPHA_TO_MASK 0x2dc, CB_BLEND_RED..ALPHA 0x105 |
| 0xee7af0, 0xee7a50, 0xee7b50 | DB_DEPTH_CONTROL 0x200, DB_STENCILREFMASK(_BF) 0x10c, DB_STENCIL_CONTROL 0x10b |
| 0xee95c0, 0xee9800, 0xee96b0, 0xee9720, 0xee9790, 0xee9650 | PA_SU_SC_MODE_CNTL 0x205, PA_SC_MODE_CNTL_0/1 0x292, POLY_OFFSET_DB_FMT 0x2de, POLY_OFFSET front 0x2e0 / back 0x2e2 / clamp 0x2df |
| 0xee93f0, 0xee7be0, 0xee7c40 | DB_RENDER_CONTROL 0x0, DB_DEPTH_CLEAR 0xb, DB_STENCIL_CLEAR 0xa |
| 0xee7e40, 0xee7f40, 0xee92a0, 0xee91b0, 0xee9390, 0xee7ca0/0xee7d20/0xee7da0 | CB_COLOR{n}_* (11 regs), DB_* depth target, scissor, viewport, PA_CL_VTE_CNTL 0x206, screen offset / guard band |
| 0xee8a00, 0xee8c20, 0xee8c80, 0xee8ea0 | VGT_GS_MODE 0x290, GS ring item sizes 0x2ab/0x2d7.., VGT_SHADER_STAGES_EN 0x2d5 |
| 0xee8b30, 0xee84b0 | TA_BC_BASE_ADDR 0x20 (border-colour table), SPI_PS_INPUT_CNTL_n 0x191 |
| 0xee9040 (45 call sites in 0xeee100), 0xee90e0 | SET_SH_REG user data (pointer pairs and descriptor runs) |
| 0xee8dc0, 0xee9b50, 0xee80e0 | ACQUIRE_MEM (cache flush for RT/depth used as textures), ACQUIRE_MEM, DMA_DATA (6 sites in 0xeee100) |
| 0xee9920 / 0xee99f0, 0xee9ce0, 0xeec920 | EVENT_WRITE_EOP timestamp / label, 63-dword flip NOP, COMPUTE_STATIC_THREAD_MGMT |
| 0xee8820/8890/8910/8980/8ab0/8bb0 | wrappers over the HLE imports `sceGnmSet{Ps,Vs,Es,Hs,Ls,Gs}Shader` (called only from 0xeee100) |

PM4 immediates found anywhere in the eboot: 54 functions. All the real ones are in this range; the other
hits are float constants. **No DRAW_INDEX_2, DISPATCH_*, DRAW_*_INDIRECT, OCCLUSION_QUERY, ZPASS
EVENT_WRITE, INDIRECT_BUFFER or CE packets.** `import-map/imports.json` lists 50 libSceGnmDriver
symbols for the eboot, but only 12 have relocations (are actually called):
`DrawInitDefaultHardwareState200`, `Set{Ps,Vs,Es,Hs,Ls,Gs}Shader`, `InsertWaitFlipDone`,
`SubmitAndFlipCommandBuffers`, `SubmitDone`, `IsUserPaEnabled`, `DispatchInitDefaultHardwareState`. In
particular there is no `sceGnmSubmitCommandBuffers`: every GPU command of the game reaches the GPU in the
per-frame flip submit.

### 5.3 Device/context object

There is no MT "device" class with a method table. The device-like objects are sRender (contexts, labels,
threads) and, per context, a `sce::Gnmx` GfxContext (DCB at +0, LCUE at +0x2c8). Every draw goes through
0xdbf170 and its 5 helpers. The full static call-graph closure below the executor and the frame functions
(0xdbf170, 0xdc1060, 0xdc02a0, 0xdc0870, 0xdc0b10, 0xdc0dd0, 0xdbed50, 0xdbf800, 0xdbce00, 0xdbfdf0,
0xdbec30) is **137 guest functions, about 31 KB of code**: 12 sRender backend, 84 Gnm DCB and small
getters, 16 Gnmx LCUE/context, 17 Gnm/Gnmx utilities, and 8 others (mutex, memcpy, deferred VB/IB
release).

## 6. Threads and caching

- PM4 is built only by `rendering` (context 0, plus begin and end of frame) and the two `renderingSub`
  threads (contexts 1-2). The three DCBs go out in one submit.
- cDraw commands are recorded on the main thread, the JobThreads (cDraw/unit code such as 0xa628d0,
  0xa6d1a0, 0xa7c240 is hot there) and CommandCacheUpd.
- **nDraw::CommandCache caches cDraw commands, not PM4.** cDraw 0xa63640 takes the entries recorded since a
  mark ([cDraw+0xa0]..[+0x70]), allocates a CommandCache (0x2e8 bytes, via 0xd0e340) and deep-copies the
  entries and command data into it (0xd0e480, 2.7 KB). Later frames reference it through a type-6 nested
  list, which 0xdbcfb0 flattens every frame. PM4 is regenerated every frame; nothing is replayed at the PM4
  level. This is good for a native backend.
- `sUnit::CommandCacheUpdateThread` (thread "CommandCacheUpd", 97 % in sceKernelWaitSema) walks units and
  calls their virtual update/draw methods (0xe07bd0) to refresh those caches off the main thread
  (inferred; not traced to the end).

## 7. Shaders and resource binding

- **Storage.** `rShaderPackage::load` (vtable slot 11, 0xd54530) checks the magic `'SPK'` (0x4b5053). The
  binaries are MT's own package format holding `sce::Gnmx` shader structs; there is no `OrbShdr` footer
  string in the eboot. `nativePS4/BasaraShader/BasaraShaderPackage.mfx` holds the effect metadata
  (techniques, input layouts such as `IASkin*`, `IAInstancing`). Which arc holds the .spk was not traced.
- **Fetch shaders are generated at run time** by Gnmx (0xee5790 → size 0xeed2a0/0xeed430, generate
  0xeed310/0xeed4a0; VS and ES variants). This happens per (vertex shader, InputLayout), from
  rShaderPackage load and sShader2 (0xdd9790).
- **Binding model.** The pass object (`[cmd+0x18]+8`) has +0x28 VS (or ES) object, +0x30 PS object, +0x38 GS
  object, +0x58 InputLayout*, +8 a dword list of bindings, and +0x10/+0x14 per-stage group counts (bytes:
  samplers, textures, CBs). Each binding dword holds: bits 0-5 = **API slot**; bits 6-15 = index into the
  command's resource array; bits 16-31 = CB size. Per resource the executor calls the LCUE setters with
  (stage, apiSlot, 1, descriptor):
  - textures: **0xeef880** (T#, 8 dwords, from `nDraw::Texture`+0x40)
  - samplers: **0xeef9f0** (S#, 4 dwords, `SamplerState`+0x50)
  - CBs: **0xeef620** (V# built by 0xee5fa0 from `address & ~0xf`, size)
  - VBs: **0xeef750**
  - shaders: 0xeef550 / 0xeef5a0 / 0xeef350 / 0xeef3b0 (VS, PS, ES, GS)
- **API slot → GCN layout** is a per-shader **InputResourceOffsets** table of u16 entries. The pass passes
  it (VS object +0x34) to `setVsShader`, and the LCUE keeps it at `[cue + stage*8 + 0xc158]`. Entry
  positions: textures at +0x22 + 2·slot, samplers at +0x62, CBs at +0x82, VBs at +0xaa. Value 0xffff
  means unused. Bit 15 set means the descriptor goes directly into user SGPR (value & 0x3fff). Otherwise
  the value is a dword offset into the stage's resource table (CPU scratch at cue+0x70+stage·0x600 dwords).
  preDraw 0xeee100 copies that table to GPU memory and points a user-SGPR pair at it.
- **What a native backend needs.** At pipeline creation, invert this table per shader:
  (user SGPR | table offset) → (class, API slot) → Vulkan binding. Then tell the GCN→SPIR-V recompiler
  which sharp each `s_load`/user SGPR refers to. At draw time, bind from the command's resource array, which
  holds the nDraw objects; no descriptor memory has to be read. The existing shadPS4 resource tracking
  already finds "descriptor in user SGPR n" or "descriptor at [SGPR pair]+offset". The bridge maps those
  to API slots instead of reading guest memory.
- Vertex input can come straight from InputLayout + VB objects, which avoids fetch-shader parsing.
  Geometry shaders are used: there is ES/GS setup and GS ring registers (0xeeffd0, 0xef0080).

## 8. Surface area and other GPU touch points

For a native backend that replaces everything below the executor:

| Hook (replace) | Why |
|---|---|
| 0xdbf170 executor | all draws (the 5 helpers and the LCUE become dead code for draws) |
| 0xdbed50 begin frame, 0xdbf800 end frame | default state, wait-flip, timestamps, **label** |
| 0xdbce00 submit+flip (or keep it and intercept the HLE `sceGnmSubmitAndFlipCommandBuffers`) | present |
| optional: 0xdbe020 / 0xdbe0a0 | to record Vulkan on the three guest render threads in parallel |

**About 5 hooks** cover a battle frame. Invalidation needs more. Pointer-keyed caches must hear about object
destruction and reuse, or validate descriptor words per use:
- Texture dtors (0xd16610/0xd165e0) and CPU upload 0xd17200. Hooking that function also gives linear
  source data before tiling.
- VB/IB/RTV/DSV/Sampler/state create and destroy (table in §3).
- Deferred releases 0xd17950/0xd10110 from 0xdbfdf0.

That is roughly 15-25 more small hooks, or none with lazy validation.

Outside the executor:
- **Label and timestamps.** The game's CPU readbacks of GPU results are *[+0x11008c8] (frame label, the
  0xdbec30 and 0xdbfdf0 spins) and the two timestamps. The backend must write the label when the frame's
  GPU work completes, or earlier to let the CPU run ahead (today's no-BB_HONEST_LABELS behaviour).
- `sceGnmSubmitDone` loops (0xa1ec50, 5 callers, e.g. loading).
- **No compute, no occlusion queries, no indirect draws** (verified statically; runtime "0 dispatches").
- CPU work that produces GPU data: Gnm struct builders (Texture 0xef52a0/0xef59a0, RenderTarget
  0xeeb2b0/0xeeba50/0xeebf70/0xef0a00, Sampler 0xeeb760-0xeeb940, Blend/DSS/RS builders 0xeea840.., 0xeaba0..,
  0xeea8e0..). GpuAddress tiling of texture uploads (0xef5ea0) and fetch-shader generation.
- **Unverified:** whether the CPU ever reads render-target or other GPU-written memory, e.g. for
  screenshots or luminance. That needs a runtime check, for example write-protecting RT pages and logging
  CPU reads.

## 9. Options, verdict, effort

| Option | What | Gain | Cost |
|---|---|---|---|
| A. Native front end at the executor (recommended *if* pursued) | Hook 0xdbf170 and the frame functions. A native executor captures `{rtset*, state*, binding*, geom*, counts}` plus CB bytes per draw on the guest render threads. The renderer replays it with caches keyed by object pointer: pipelines keyed by (pass, blend, dss, rs variant, RT formats, input layout); image views per nDraw::Texture; VkSampler per SamplerState; buffers per VB/IB; a CB ring. It reuses the renderer's texture cache, detiler, recompiler and scheduler. | Removes PM4 encode/decode, full-state pipeline hashing and per-draw descriptor parsing. Can record on 3 threads. Can merge render passes (same RT-set pointer) and turn type-4 clears into loadOp/clear-attachment. Estimated 23-27 → 5-10 us/draw (not measured). | 4-6 months; new code in the riskiest parts (binding bridge, coherence) |
| B. PM4-free transport only | Hook the 62 DCB methods (or the executor), but drive the existing register state and `Rasterizer::Draw` directly | Small: PM4 parsing is a minor part of the 27 us | 3-5 weeks; low value alone |
| C. Renderer-side, no guest hooks | Incremental state: the guest already emits only changed state, so pipeline keys and bindings can be recomputed only for dirty registers or user data. Cache by descriptor words. Optionally decode the 3 per-context DCBs in parallel. Each starts from an empty executor and LCUE cache, so its first draw re-emits RT, state, shader and geometry. Contexts 1-2 rely on context 0 only for the begin-frame defaults and 3 registers (IB reset enable, reset index, PA_CL_CLIP_CNTL); not verified for every register. | Maybe 1.5-2× on the GPU thread (estimate) | 3-6 weeks; no RE risk |

**Verdict.** Feasible, and the guest side is unusually favourable: one executor, 7 command types, 4 state
objects per draw, no compute or queries or indirect draws, one submit per frame, and a hook mechanism that
already exists (`b4s_host_stub` / `b4s_guest_call`). It is still a new renderer front end, not a hook job.
The payoff is capped by GPU time (about 37 ms per battle frame at 540p today). Realistic battle outcome
with A: about 15-17 fps → 22-27 fps, more only if the render-pass and clear changes also cut GPU time.

Effort for A (one developer):

1. **Shadow decoder and statistics, 1-2 weeks.** Hook 0xdbf170 entry, pass through to the guest, and
   decode the list natively. Per frame, log the type histogram and distinct RT sets, state sets, passes,
   textures and geometry, and how often each repeats. Cross-check the predicted draws (counts, RT
   addresses, VB/IB addresses, shader addresses) against the draws Liverpool decodes in the same frame.
   This proves the structure decoding on the title screen and in battle with no visual risk, and it
   measures the cache hit rates that decide whether A pays off.
2. **Title screen native, 4-6 weeks.** Types 0/1, one RT, no GS. Build the binding bridge for VS/PS,
   textures, samplers and CBs, and implement labels and flip. Decide per frame: if any command or feature
   is unsupported, run the guest executor (PM4 path) for that frame. Both paths share the renderer's
   texture and buffer caches, so they can alternate.
3. **Battle coverage, 4-8 weeks.** Instancing; type-4 clears; type 5; MRT; depth-only shadow passes;
   RT-as-texture flushes (resource types 5 and 2); GS/ES rings; every register field the state objects
   use; dynamic VBs; movie and CPU-updated textures.
4. **Speed, 3-6 weeks.** Record on the 3 guest render threads (secondary command buffers), merge render
   passes, turn clears into loadOp, cut barriers, persistent CB ring.
5. **Long tail, 3-6 weeks.** Visual bugs, A/B toggles, soak.

Smallest milestone that shows the path works: the title screen drawn entirely by the native executor (step
2), with `B4S_GPU_STATS` showing 0 PM4 draws for those frames and pixels matching the PM4 path.

**Main risks**
1. GPU-time ceiling (above). Measure the GPU time with A's render-pass merging early, in step 2.
2. The binding bridge: InputResourceOffsets to recompiler sharp tracking is new code in the most complex
   part of the renderer. Unusual shaders, such as ones reading descriptors indirectly, would need the
   generic path.
3. Coherence and lifetime: pointer-keyed caches versus freed and reused objects; CPU-written textures
   (tiled uploads, movies), dynamic VBs, RT-as-texture aliasing, CB memory reused the next frame (must be
   copied at capture time).
4. Two paths to keep correct. Mitigation: the per-frame fallback and the step-1 cross-check stay in place.
5. Unverified items: type-5 semantics; the role of nDraw::Scene; CPU readback of GPU-written memory; which
   arc holds the shader package; whether tessellation (HS/LS) is ever used (the setters exist).

## 10. Key addresses

| What | Address |
|---|---|
| MtDTI ctor / DTI hash table | 0x9c9820 / 0x142fbb0 |
| sRender instance / DTI / vtable | [0x1521d10] / 0x1521d18 / 0x13e9a90 |
| sRender init / render (split) / present / wait / submit+flip | 0xdbd080 / 0xdc2590 / 0xdbfdf0 / 0xdbec30 / 0xdbce00 |
| Flatten list | 0xdbcfb0 |
| Render threads | 0xdbe020 (`rendering`), 0xdbe0a0 (`renderingSub`) |
| Executor + helpers | 0xdbf170; 0xdc02a0 (+0xdc0870), 0xdc0b10, 0xdc1060, 0xdc0dd0 |
| Begin / end frame | 0xdbed50 / 0xdbf800 |
| LCUE preDraw / setters | 0xeee100 / 0xeef880 tex, 0xeef9f0 smp, 0xeef620 CB, 0xeef750 VB, 0xeef550 VS, 0xeef5a0 PS, 0xeef350 ES, 0xeef3b0 GS |
| Draw packets | 0xee8240 (DRAW_INDEX_AUTO), 0xee8310 (DRAW_INDEX_OFFSET_2) |
| Gnm DCB methods | 0xee7720-0xeecbe0 (62) |
| sRender fields | +0x148 cDraw; +0x67898 buffer index; +0x6789c frame no.; +0x678c0 command memory; +0x8678c0 lists; +0x1100900+i·0x20 contexts; +0x11008c8 label ptr; +0x11008d0 expected label; +0x11008d8/+0x11008e0 timestamps; +0x11009a0 event flag; +0x11009ac context count (3) |
| Shader package load / fetch-shader generation | 0xd54530 / 0xee5790 (→ 0xeed310, 0xeed4a0) |
