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
- **Phase 1 (§11, 2026-12-02)** confirms the map against the recompiled code and corrects details: type 5
  skips one duplicate, not a run; only the RT-set and state-set helpers skip unchanged objects; RT sets,
  state sets, bindings and commands are rebuilt every frame. `B4S_NDRAW_STATS=1` measures object reuse on
  the phone.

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
| sRender fields | +0x148 cDraw; +0x67898 buffer index; +0x6789c frame no.; +0x678a0 cDraw per-frame memory (3 blocks, size +0x678bc; §11.4); +0x678c0 recorder entry lists; +0x8678c0 lists; +0x1100900+i·0x20 contexts; +0x11008c8 label ptr; +0x11008d0 expected label; +0x11008d8/+0x11008e0 timestamps; +0x11009a0 event flag; +0x11009ac context count (3) |
| Shader package load / fetch-shader generation | 0xd54530 / 0xee5790 (→ 0xeed310, 0xeed4a0) |

## 11. Phase 1 (2026-12-02): the map against the recompiled code, and the shadow decoder

Agent DRAW. Same method as above (disassembly of `build/out/boot-linked.bin` with the kind-0 relocations
applied), plus the lifted C and the all6b module on rn4qsla (`~/ag/recomp/lift/out/all6`,
`build/all6b/recomp.unstripped.so`). "Verified" = read in the disassembly; "inferred" = not traced to the end.
Nothing in the game changes; the decoder only reads.

### 11.1 What changes in the phase-0 picture

- **The choke point holds.** 0xdbf170 is called from exactly three places: the `rendering` thread 0xdbe020
  (context 0), the two `renderingSub` threads 0xdbe0a0 (context = `[thread param + 0x1c]`), and, in
  single-threaded mode, the main thread inside 0xdbec30 (verified). In the module, g_dbe020 and g_dbe0a0
  call g_dbf170 with a direct `bl` (module +0x5825edc and +0x582a040; g_dbf170 at +0x582709c; text 106 MB,
  so no linker thunks). 0xdbec30 is not in the module (label wait) and reaches 0xdbf170 from FEX through
  its trampoline.
- **Only the RT-set and state-set helpers skip unchanged objects.** The binding helper 0xdc1060 and the
  geometry helper 0xdc0dd0 have no early-out: every draw rebinds both shaders and every sampler, texture,
  CB and vertex buffer into the LCUE (which then decides in preDraw what to upload). That matches the
  phase-0 profile (binding dominates the PM4 path's per-draw cost), and it is what a native front end can
  skip.
- **Type 5** draws the command at +0x30 and skips *one* directly following type-5 entry whose fields
  match, not a run (phase 0 said runs collapse). Types 7..15 are skipped. The primitive type is in the
  binding's header, indices are always 16-bit, and a null RTV in an RT set does not unbind its slot.
- **cDraw already shares objects between consecutive draws, but only within a frame.** RT sets, state
  sets, bindings and the commands themselves are rebuilt every frame in cDraw's triple-buffered per-frame
  memory (11.4). Pointer-keyed caches across frames can only use the inner objects (RTVs, state objects,
  passes, shaders, textures, samplers, VBs, IBs, input layouts), not these four. The shadow decoder
  measures that split (11.6).
- **Each context starts from an empty state record**, so the first draw of each of the three chunks
  re-emits targets, state, shaders and geometry. A Vulkan front end would map a chunk to one recording
  (for example a secondary command buffer), with the same cold start.

### 11.2 The executor 0xdbf170 (1,680 B; verified)

`(sRender* rdi, u32 context esi)`. It reads the context descriptor at sRender + 0x1100900 + ctx·0x20 (+8
GfxContext*, +0x10 entries, +0x18 count u32), clears its 0x2278-byte state record, and sets
VGT_INDX_OFFSET = 0 (cached in a local). On context 0 only, it also sets VGT_MULTI_PRIM_IB_RESET_EN = 1
(0xee9500), the reset index 0xffff (0xee9560) and PA_CL_CLIP_CNTL = [sRender+0x11008b8] (0xee9470). Then
it walks the list:
- Entries are 16 bytes {u64 sort key, command*}; it prefetches the command two entries ahead.
- type = `word[cmd+2] & 0xf` (jump table 0xdbf7e4).
- Nested lists go onto a stack of {saved cmd+8, cursor, end} frames inside the state record (+0xa50,
  depth at +0x2250; 80 frames fit).

Every draw calls, in this order:
1. binding 0xdc1060(sRender, record, [c+0x18]);
2. RT set 0xdc02a0(sRender, record, [c+8]);
3. state set 0xdc0b10(-, record, [c+0x10]);
4. geometry 0xdc0dd0(-, record, [c+0x20], instance step);
5. VGT_INDX_OFFSET 0xee81d0 when the value changed;
6. LCUE preDraw 0xeee100(GfxContext+0x2c8);
7. the packet on the GfxContext's DCB.

| Type | Handler | Fields (verified) | Packets |
|---|---|---|---|
| 0 | 0xdbf74b | +0x28 vertex count, +0x2c first vertex (VGT_INDX_OFFSET) | drawIndexAuto 0xee8240 |
| 1 | 0xdbf330 | +0x28 index count, +0x2c start index, +0x30 base vertex (VGT_INDX_OFFSET) | drawIndexOffset 0xee8310(start, count) |
| 2 | 0xdbf3a7 | as 0, +0x30 instances, +0x34 instance step (geometry) | NUM_INSTANCES 0xee87d0, 0xee8240, NUM_INSTANCES = 1 |
| 3 | 0xdbf425 | as 1, +0x34 instances, +0x38 instance step | NUM_INSTANCES, 0xee8310, NUM_INSTANCES = 1 |
| 4 | 0xdbf4b7 | +4 flags (0x10 depth, 0x20 stencil), +8 depth value (float), +0xc stencil value (byte), +0x20 inner command (its +8/+0x10/+0x18/+0x20, +0x28 count, +0x2c first vertex) | DB_RENDER_CONTROL clear enables (0xeea990/9a0/9b0 → 0xee93f0), DB_DEPTH_CLEAR 0xee7be0, DB_STENCIL_CLEAR 0xee7c40, 0xee8240, DB_RENDER_CONTROL back to default |
| 5 | 0xdbf606 | +0x30 the command to draw (as type 0); +8 (u64), +0x14..+0x24 (u32 ×5), +0x28 (u64) compared with the next entry | one following type-5 entry with the same fields is skipped |
| 6 | 0xdbf6f2 | +8 (kept in the frame), +0x10 entries, +0x18 count | none: a push (0xdbcfb0 normally flattens these first) |
| 7-15 | - | - | skipped |

State record (offsets verified, slot counts inferred):

| Offset | Field |
|---|---|
| +8 | GfxContext* |
| +0x10 / +0x18 / +0x20 / +0x28 | RT set / state set / binding / geometry |
| +0x30 / +0x38 / +0x40 | BlendState / RasterizerState / DepthStencilState |
| +0x58 | InputLayout (from the pass) |
| +0x60 / +0x68 | IB GPU address / VB0 GPU address |
| +0xa8 / +0xe8 | viewport rects / scissor rects (4 × 16 B each) |
| +0x128..+0x140, +0x148 | RTV per slot, DSV |
| +0x150 / +0x1d0 | VS / PS samplers (8 B per API slot) |
| +0x250 / +0x2d0 / +0x4d0 | VS / PS / GS textures |
| +0x225c, +0x226c | ring of the last 4 flushed surfaces (base >> 8), its index |

### 11.3 The four objects of a draw (verified)

**RT set** (0xd8 B; helper 0xdc02a0, viewports 0xdc0870).
- Layout: +0..+0x18 RTV* per slot, +0x20 DSV*, +0x28 flags (bit 9: a single viewport and scissor), +0x2c
  viewport rects {x0, y0, x1, y1} ×4, +0x6c viewport count, +0x70 the single viewport, +0x80 scissor
  rects ×4, +0xc4 the single scissor, +0xd4 size (u16 width, u16 height).
- Same pointer as the record: nothing is emitted.
- Otherwise, per slot: a non-null RTV that differs → setRenderTarget(ctx, slot, RTV+0x20) (Gnmx 0xeed180 →
  DCB 0xee7e40), and the surface leaves the flush ring. A null RTV leaves the slot as it is.
- The DSV is replaced when it differs, null included (setDepthRenderTarget 0xee7f40).
- Viewports are clamped to the size and written (0xdc0870: viewport transform, PA_CL_VTE_CNTL, guard band)
  when any of them differs from the record. Scissors are intersected with the viewport and a global rect
  (0x1519000) and written per changed slot (0xee92a0).
- `sce::Gnm::RenderTarget` (RTV+0x20): 11 dwords CB_COLOR*_BASE..FMASK_SLICE, written at 0xa318 + 15·slot.
  +0 BASE (256-byte units; 0 = unbound, then CB_COLOR_INFO = 0), +0x10 INFO (format, number type), +0x14
  ATTRIB (samples).
- `DepthRenderTarget` (DSV+0x20): +0 DB_Z_INFO, +4 DB_STENCIL_INFO, +8/+0xc Z/STENCIL_READ_BASE,
  +0x10/+0x14 Z/STENCIL_WRITE_BASE, +0x18 DB_DEPTH_SIZE, +0x1c DB_DEPTH_SLICE, +0x20 DB_DEPTH_VIEW, +0x24
  DB_HTILE_DATA_BASE, +0x28 DB_HTILE_SURFACE, +0x2c DB_DEPTH_INFO.

**State set** (0x20 B; helper 0xdc0b10).
- Layout: +0 blend colour RGBA8 (×1/255 → CB_BLEND_RED..ALPHA), +4 stencil reference (byte 0) and
  rasterizer variant (bit 8), +8 BlendState*, +0x10 DepthStencilState*, +0x18 RasterizerState*.
- Same pointer: nothing. Otherwise, per object, the registers are written when the pointer differs and the
  id (+0x10) differs too (or there is no previous object). Depth-stencil is also written for a changed
  stencil reference, the rasterizer for a changed variant bit.
- The blend colour is written only together with a new BlendState pointer: a colour change under the same
  BlendState is not emitted.
- BlendState: +0x24 CB_BLEND0_CONTROL, +0x28 CB_TARGET_MASK, +0x2c DB_ALPHA_TO_MASK.
- DepthStencilState: +0x1c DB_DEPTH_CONTROL; +0x21 stencil masks (u16), giving DB_STENCILREFMASK(_BF) =
  ref | masks << 8 | ref << 24; +0x24 DB_STENCIL_CONTROL.
- RasterizerState, variant v at +0x24 + 0x20·v: PA_SU_SC_MODE_CNTL, PA_SC_MODE_CNTL_0/1 (+0x28/+0x2c),
  front scale/offset +0x30/+0x34, back +0x38/+0x3c, clamp +0x40; POLY_OFFSET_DB_FMT_CNTL is written through
  0xee96b0(3), which takes entry 3 of the table at 0x1115240: the register gets 0x1e9 (corrected 2026-12-03, design
  doc §18.2; checked by running the executor natively).

**Binding** (0x10 + 8·n B; helper 0xdc1060, no early-out).
- Header dword bits 21..28: the primitive type index (table 0x1097ee0: 0..4 → point list, line list, line
  strip, triangle list, triangle strip; anything else → point list). Written as VGT_PRIMITIVE_TYPE
  (0xee8170) when these bits differ from the previous binding's.
- +8 the pass, +0x10 the resource array.
- The **pass** (MT's shader pass object):
  - +8 binding dwords;
  - +0x10/+0x14/+0x18 group counts of the VS (or ES) / PS / GS stage: byte 0 is the stage's dword count,
    bytes 1-3 its samplers, textures and CBs; the PS dwords start after the VS ones, the GS ones after both;
  - +0x28 VS object, +0x30 PS object, +0x38 GS object (read only with a GS), +0x58 InputLayout.
- VS object: +0x18 VsShader*, +0x20 EsShader* (non-null means a GS pipeline), +0x28 fetch shader, +0x30 its
  modifier (u32), +0x34 InputResourceOffsets (embedded). PS object: +0x18 PsShader*, +0x20 its offsets. GS
  object: +0x18 GsShader*, +0x20 offsets.
- Without a GS: VGT_SHADER_STAGES_EN = 0 (and VGT_GS_MODE = 0 when it was on), setVsShader 0xeef550
  (VsShader, fetch shader, modifier, offsets) and setPsShader 0xeef5a0. The VS resources go to stage 2.
- With a GS (when the previous binding had none):
  - VGT_SHADER_STAGES_EN = 0xb0;
  - the ES→GS ring (sRender +0x11008f0, 4 MB, item size EsShader+0x1c, 0xeeffd0) and the GS→VS ring
    (+0x11008f8, 4 MB, GsShader+0x24.., max vertices +0x34 & 0x7ff, 0xef0080);
  - setEsShader 0xeef350, setGsShader 0xeef3b0, setPsShader. The VS resources go to stage 4 (ES).
- Binding dword: bits 0-5 API slot, bits 6-15 index into the resource array, bits 16-31 CB size in bytes.
  - Samplers: SamplerState+0x50 (S#) → 0xeef9f0(stage, slot, 1, S#). A border-colour type 3 also copies
    SamplerState+0x40..0x4c into 16 DCB bytes and sets TA_BC_BASE_ADDR.
  - Textures: Texture+0x40 (T#) → 0xeef880. When Texture+0x14 is 2 (colour target) or 5 (depth target),
    each of its +0x60 views (+0x50 RTVs or +0x58 DSVs) is first flushed with ACQUIRE_MEM (CB or DB action,
    0xee8dc0), unless the surface is in the 4-entry ring.
  - CBs: address = resource & ~0xf; a V# (0xee5fa0: stride 16, (size+15)/16 records) → 0xeef620.

**Geometry** (0x40 B; helper 0xdc0dd0, no early-out).
- Layout: +0..+0x18 VB* per stream, +0x20 strides (one byte per stream), +0x24..+0x30 offsets (u32 per
  stream), +0x38 IB*.
- When IB+0x20 (GPU address) differs from the record: INDEX_BASE, INDEX_BUFFER_SIZE = IB+0x18 / 2, and
  INDEX_TYPE 16-bit.
- Per InputLayout element (+0 count, +8 elements of 16 B: +0 stream, +4 offset, +8 per-instance flag
  (byte), +0xc format): a V# (0xee5e80) at VB+0x20 + stream offset + element offset (+ stride·instance step
  for per-instance elements), with (VB+0x18 − stream offset) / stride records.
- Then setVertexBuffers(stage 2, or 4 with an ES; slot 0, count) 0xeef750.

### 11.4 Where cDraw builds the list, and object lifetimes (verified unless noted)

- **Per-frame memory.** sRender +0x678a0/+0x678a8/+0x678b0 are three heap blocks of [+0x678bc] bytes (half
  of an init parameter, allocated in sRender's init 0xdbd080).
  - The bump allocator 0xdc2100 (`lock xadd` on +0x678b8) serves the block of frame number % 3
    ([+0x6789c]).
  - sRender::render 0xdc2590 resets it, and holds back the last 128 KB while it runs.
  - cDraw recorders take 4 KB pages from it: 16 cDraw functions call 0xdc2100; the recorder's cursor is
    at +0x28, the page end at +0x30.
- **The draw call** 0xa6a550 (64 callers: units, effects, UI).
  - The recorder keeps "current" objects. Each is built lazily on the next draw after a state change
    cleared it:
    - RT set at recorder+0x2d0 (0xe0 B; 0xd8 copied from the recorder's target state at +0x108);
    - state set at +0x2d8 (0x20 B);
    - binding at +0x2c8 (header from +0x248, the pass, then each resource from the recorder's slot table
      +0x358 + 16·(dword & 0xfff)).
  - Per draw it copies the caller's command template (0x30 or 0x40 B by type) into frame memory, sets +8
    RT set, +0x10 state set and +0x18 binding, and appends {sort key, command} to the recorder's entry list
    (+0x68, count +0x70).
  - The geometry pointer and the counts come from the template. Geometry objects are nonetheless built per
    frame in cDraw's blocks (phone statistics, §12.3), so the template is itself per-frame data.
- **Lists.** sRender::render flattens the recorder's entries (0xdbcfb0, nested lists expanded
  recursively) into sRender + 0x8678c0 + (buffer << 22); buffer = [+0x67898] alternates per frame.
  - When byte [sRender + buffer + 0x17] is set, it splits the list into [+0x11009ac + buffer·4] = 3 equal
    chunks (the last takes the rest).
  - Otherwise context 0 gets the whole list, and the main thread runs it in 0xdbec30.
- **Dynamic geometry.** sRender's init makes three nDraw::VertexBuffers (+0x10678e0/e8/f0) and three
  IndexBuffers (+0x10678f8, +0x1067900, +0x1067908). Their bump allocators 0xdc2140 (vertex bytes, mapped
  base +0x1067910) and 0xdc2170 (16-bit indices, +0x1067918) are reset per frame. Callers: 0xa6bc10,
  0xa6c2c0 (sPrimitive-style immediate draws) and 0xbe0960.
- **CommandCache** (§6): deep copies of commands and their data in its own heap allocation, referenced
  every frame through a type-6 entry. These command pointers are persistent.
- **Lifetimes.**
  - Per frame (rebuilt, triple-buffered): list entries, commands (except cached ones), RT sets, state
    sets, bindings with their resource arrays, and the dynamic VB/IB contents.
  - Persistent (asset or scene lifetime): RTVs/DSVs and their Gnm structs, textures and T#s, samplers,
    blend/depth/raster state objects, passes and shader objects, input layouts, VBs/IBs. (Geometry objects:
    per frame, measured; §12.3.)
  - CB data: only addresses are in the resource arrays; their allocator (nDraw::CBufferSystem) was not
    traced.
  - The shadow decoder measures the per-frame share of each class.

### 11.5 Hooking the executor natively: `b4s_recomp_bridge_wrap`

`runtime/b4s/recomp_bridge.{h,cpp}` adds `int b4s_recomp_bridge_wrap(image_offset, wrapper, &original)`.
It is called after the module is loaded and before any guest code runs (b4s_recomp_bridge_init calls
`b4s_ndraw_init` at its end).
- It replaces the entry's function (the FEX trampoline's target) and the lookup slot (`b4s_recomp_call`).
- On arm64 it also redirects the module's direct `b`/`bl` to the function, found by a scan of the
  module's text (106 MB) at load. They go through a veneer page within branch reach: `ldr x16, #8 ; br x16
  ; .quad wrapper`.
- The module text is a file mapping. Making a written file page executable again needs SELinux `execmod`,
  which apps lack. The patched page is therefore an anonymous copy (anonymous executable memory is
  allowed: FEX's JIT uses it), which `mremap` puts in place atomically.
- Without a wrap nothing changes, and the dispatch path is not touched.
- Tests (`tools/recomp/bridge_test`): a wrapped function reached from FEX, through `b4s_recomp_call`, and
  through a direct `bl` redirected on arm64 under qemu; a wrap refused after guest code ran and for an
  offset that is no function.

### 11.6 The shadow decoder (`runtime/b4s/ndraw_stats.cpp`, B4S_NDRAW_STATS)

The wrapper of 0xdbf170 walks the context's chunk exactly as the executor will: the types, the type-5
skip, nested lists, and the state record's rules from 11.2-11.3, so the counts are what the executor
emits. Then it calls the recompiled executor unchanged.
- The three render threads walk in parallel; each merges into the frame under one lock.
- A new frame starts when a chunk's list lies in the other half of the list memory, or when its context
  was already seen in the open frame.
- Off by default: nothing runs without the variables.

| Variable | Effect |
|---|---|
| `B4S_NDRAW_STATS=1` | the walk and a summary every 5 s (needs `B4S_RECOMP` with 0xdbf170 in the module) |
| `B4S_NDRAW_STATS=2` | also one `ndraw-frame N:` line per frame (all counters) |
| `B4S_NDRAW_DUMP=<n>` | captures n complete frames (lists, every object the walk reads, CB contents) to `<dir>/ndraw-<date>-<time>-<k>.bin`; implies the statistics |
| `B4S_NDRAW_DUMP_TRIGGER=<file>` | a capture starts when the file exists (checked once a second, then deleted); default `<dir>/ndraw.trigger` |
| `B4S_NDRAW_DUMP_AT=<s>` | also one capture s seconds after the first frame |
| `B4S_NDRAW_DUMP_DIR=<dir>` | default: the folder of `B4S_LOG_FILE` (the app: `/sdcard/B4S/logs`) |

The 5 s report goes to game.log as `[INFO ] [ndraw   ]` lines (logcat tag `B4S/ndraw`). Values are averages
per frame:
```
ndraw: in 5.0 s: 76 frames; per frame: <entries> list entries in <chunks> chunks (draws per context a/b/c/d);
  commands t0..t6 other; <draws> draws (max): auto, indexed, instanced, instanced indexed, clears,
  type-5 refs (+merged); indices/vertices, instances
ndraw: per frame: <passes> passes (target changes; RT-set switches, draws per pass); clears: depth, stencil,
  first in their pass; state-set switches (register writes: blend, depth-stencil, raster); shader changes
  VS PS; GS draws; primitive-type changes
ndraw: per frame: <n> distinct pipeline keys (% also in the previous frame; the key changes in % of draws);
  same as the previous draw: all bindings %, textures+samplers %, CBs %, vertex+index %; binds: textures
  (render targets), samplers, CBs (KB), vertex elements
ndraw: distinct per frame (also in the previous frame / in cDraw frame memory; uses): cmds rtsets statesets
  bindings geoms progs vs ps gs textures samplers cbufs vbs ibs rtvs dsvs layouts blends dss raster
  pipelines bindsigs
ndraw: cost: walk <us>/draw, merge <us>/draw (ms a frame on the render threads, the worst frame)
```

Definitions:
- **Pass**: a change of the bound surfaces (four colour bases and the depth base) within a chunk; the first
  draw of a chunk counts as one.
- **Pipeline key**: a hash of what a Vulkan pipeline would bake in: the VS/ES, PS and GS shader structs,
  the fetch shader, the input layout and strides, the state set's blend/depth/raster registers, the
  primitive type, and the bound targets' format words (CB_COLOR_INFO/ATTRIB, DB_Z_INFO/STENCIL_INFO).
- **Binding signature**: a hash of the draw's textures and samplers (with stage and slot), CB addresses and
  sizes, and VB/IB pointers, offsets, strides and instance step. "Same as the previous draw" compares
  within a chunk.
- **Distinct objects** are keyed by guest pointer (CBs by address). "Also in the previous frame": the same
  pointer was used in the previous frame. "In cDraw frame memory": inside the three per-frame blocks of
  11.4.

Cost on rn4qsla (x86-64, -O1 test build, synthetic frames of 1,100-3,300 draws): the walk takes 0.20-0.30
us and the merge 0.08-0.12 us per draw on the render threads. The phone's number is in the cost line (not
measured yet). The walk also loads the executor's cache lines ahead of it.

Offline tools:
- `tools/ndraw/ndraw_decode.py <capture>` repeats the walk on a capture and prints the same per-frame lines
  and summary; `--draws [N]` lists draws, `--objects [N]` the most used objects of each class.
- `tools/ndraw/test/run.sh` (rn4qsla) runs the runtime code on a synthetic sRender frame with every command
  type, and checks the runtime's per-frame lines against the decoder's and against the expected counts
  (passed: 2 captured frames, 0 differences). No capture from the game exists yet.

### 11.7 What the statistics decide

- **Pipeline cache.** If the distinct pipeline keys per frame are a few hundred and repeat across frames, a
  pipeline cache keyed on (pass, state objects, target formats) removes `GetGraphicsPipeline` (13 % of the
  GPU thread) without hashing register state per draw.
- **Binding caches.** High "same as the previous draw" shares for textures+samplers and vertex+index, and
  textures/samplers/VBs that the previous frame used too, favour persistent descriptor sets per (pass,
  texture set) and incremental binding. CB addresses that are new every draw (expected: a per-frame ring)
  need a CB ring with dynamic offsets.
- **GPU time.** Passes per frame, draws per pass and clears that come first in their pass show how much
  render-pass merging and clears as loadOp can cut GPU time (the ~37 ms ceiling of §0).
- **Parallel recording.** Draws per context show whether recording the three chunks on the guest's render
  threads would be balanced.
- **Option C versus A.** If keys and resource sets repeat strongly, incremental caching inside the existing
  PM4 path (option C) captures much of the gain at a fraction of the cost. Option A's extra value is then
  mainly in skipping the per-draw rebinding that the binding and geometry helpers always emit, and in pass
  merging.

## 12. Lever 2 (2026-12-02): the end-of-frame label without the wait for this frame's host copies

Agent DRAW. Same method as §11. "Verified" = read in the disassembly or the renderer source; "inferred" =
not traced to the end. Code: `runtime/gpu/shim/bbport_frame_memory.{h,cpp}`, the BB_EARLY_LABEL parts of
`vk_scheduler.{h,cpp}`, `vk_rasterizer.h`, `liverpool.cpp`, `buffer_cache.cpp` and `videoout/driver.cpp`.

### 12.1 Which label the main thread waits for (verified)

- **It is an end-of-pipe event, not an end-of-shader one.** The frame end 0xdbf800 (on the last context)
  writes two `EVENT_WRITE_EOP` packets (header 0xC0044700) through the DCB methods 0xee9920 and 0xee99f0:
  1. a GPU timestamp to [sRender+0x11008e0];
  2. the **frame label**: the 32-bit frame number [sRender+0x6789c] to [sRender+0x11008c8].

  The frame begin 0xdbed50 writes a third EOP, a timestamp to [sRender+0x11008d8], at the start of context
  0. The game emits no `EVENT_WRITE_EOS`: a scan of the eboot finds the opcode-0x48 header only as bytes
  inside other instructions, and the 12 Gnm imports it calls emit none.
- After the label comes the flip: the PatchedFlip NOP that `sceGnmSubmitAndFlipCommandBuffers` appends.
- The main thread spins on the label in 0xdbec30, from present 0xdbfdf0, before it submits the next frame
  (0xdbce00).
- In the renderer, the frame's EOPs run `RunEventWriteEop` (`liverpool.cpp`). With the draw pipe off (the
  default) it runs on the GPU command thread: `WaitHostCopies`, `WaitDeferredSignals`, `SignalEop`.
- The end timestamp, the first EOP at the end of the frame, does the full wait. That is the "1/frame" of
  "blocked: host copies". The label right after it finds nothing pending.
- `RunEventWriteEos` is not involved in this game.
- With `BB_ASYNC_SUBMIT` (the default) the submission goes out on the recording thread, so this wait is the
  only one that holds the GPU command thread at the end of the frame.

### 12.2 What the wait protects (verified in the renderer source)

`WaitHostCopies` waits for two kinds of copy:
- **Recorder copies** (`Scheduler::RecordHostCopy`): snapshots of guest memory that the recording thread
  takes when it reaches them. These are small read-only buffers going to the stream buffer (constants,
  inline vertices and indices) and the staging of small buffer and texture uploads.
- **Copy-thread copies** (`BbCopy`): uploads of 1 MiB and more.

Every copy notes its source (`NoteHostCopySource`). Once the game has seen a label, it may rewrite what the
frame read, so a copy that is still pending would read the next data.

### 12.3 The game's frame protocol and how its memory rotates (verified)

- **Frame begin 0xdbfb90** (main thread, start of each frame):
  - increments the frame number +0x6789c;
  - flips the buffer index +0x67898;
  - points the context descriptors at the GfxContexts sRender + 0x1081960 + buffer·0x3f7a0 + i·0xcb20;
  - sets [+0x1067948] = [+0x11008a0 + (frame % 3)·8];
  - maps the dynamic VertexBuffer and IndexBuffer of frame % 3 into +0x1067910 and +0x1067918.

  The command buffers are therefore double-buffered by GfxContext (each GfxContext's DCB is reset to its
  own base every time it is used).
- **Present 0xdbfdf0** waits for the label of the previous frame (0xdbec30), unmaps that frame's dynamic
  VB/IB, and submits.
- The cDraw allocator 0xdc2100 uses the block of frame % 3, and the frame begin increments the frame number
  before the frame's allocations.
- With one frame in flight, frame F begins only after the game has seen label F − 2. So memory reused every
  third frame (the slot of F written again from frame begin F + 3 on) is rewritten only after the game has
  seen label F + 1.

| Memory | Reuse distance |
|---|---|
| cDraw blocks (+0x678a0, three; size +0x678bc) | 3 frames |
| dynamic VBs (+0x10678e0/e8/f0) and IBs (+0x10678f8, +0x1067900, +0x1067908); GPU address +0x20, size +0x18 | 3 frames |
| command buffers (GfxContexts) | 2 frames |
| textures, static buffers, anything updated in place | unknown: treated as fixed |
| [+0x11008a0] ×3 (per frame % 3) | 3 frames, but the size is unknown: logged, not used |
| the flattened list (+0x8678c0, 2 × 4 MB) | 2 frames, but no host copy reads it: only the guest executor does |
| constant buffers | about half per frame in cDraw's blocks (3), about half persistent (see below) |

**Where the constant buffers are (measured).** The phase-1 statistics from the phone (battle, 2026-12-02,
`build/phone-logs/20261202-ndraw/game.log`) give per frame `cbufs 1758 distinct (46 % also in the previous
frame / 53 % in cDraw frame memory; 10411 uses)`. So:
- about half the CB addresses are per-frame data in the depth-3 blocks;
- the other half are persistent addresses, outside every rotating region, reused frame after frame. They
  are static material constants or buffers updated in place: not traced (inferred).

The same lines correct §11.4 on geometry objects: `geoms 511 (0 % / 100 %)` per frame, so they are built per
frame in cDraw's blocks, not persistent.

Consequence: every frame has copies from non-rotating memory. A label that waits whenever such a copy is
pending would never be early. Hence the hybrid below.

### 12.4 The rule (BB_EARLY_LABEL=1 and =strict)

**Copies.** Each copy is classified by its source when it is issued (`Classify`: inside one of the nine
rotating regions, or "fixed"):
- `BB_EARLY_LABEL=1` (the hybrid): a copy of fixed memory is taken right away, on the GPU command thread
  at decode time, as `BB_DECODE_COPIES` does for every copy. Copies above `BB_DECODE_COPIES_MAX` go to the
  copy threads, which every label waits for. Only copies of depth-3 memory stay deferred to the recording
  thread.
- `BB_EARLY_LABEL=strict`: nothing is snapshotted; a pending copy of fixed memory forces the full wait.


- **Frame label of frame F** (its address is read from [sRender+0x11008c8]). It waits for:
  - every recorder copy issued before the flip of F − 1 (all of frame F − 1);
  - every recorder copy of fixed memory;
  - the copy threads.

  Frame F's copies from depth-3 memory may still be pending.
- **The other end-of-pipe writes** (the two timestamps, which the game reads after the label) wait for what
  the last frame label waited for: copies before the flip of F − 2, plus fixed memory and the copy threads.
  Under the single "before the last flip" rule, the begin-frame timestamp of F, which comes right after flip
  F − 1, would wait for all of frame F − 1's copies and serialize decoding and recording again.
- **If a copy of fixed memory is among the last ones** (strict only; the hybrid never leaves one pending),
  the full wait runs, as today.
- **Back-pressure.** At most `BB_DECODE_COPIES_LAG` (default 1) submissions stay queued for the recording
  thread (`Rasterizer::Flush`, as with `BB_DECODE_COPIES`). A frame whose copies were all snapshotted would
  otherwise leave nothing to bound the backlog.

Safety:
- After label F the game rewrites the frame-F slot of depth-3 memory only from frame begin F + 3 on, which
  follows label F + 1.
- Label F + 1 waits for all of frame F's copies.
- The recorder is therefore never more than one frame behind, which also bounds the backlog (like
  `BB_DECODE_COPIES_LAG=1`).

`tools/ndraw/test/early_label_sim.py` models this protocol with random timings (20 runs each):
- No source is overwritten before its copy, with any rule, while the command buffers count as fixed.
- With half the copies from fixed memory, the strict rule waits at every frame label; the hybrid is early
  at every one.
- With the command buffers wrongly taken as rotating, the model shows tens of thousands of wrong copies:
  depth 2 is not enough.

Not covered (inferred, unchanged from today):
- memory the GPU reads in place (`BB_GUEST_IN_PLACE`);
- the guest's own non-label waits (`sceGnmSubmitDone`; the GPU-idle signal, which never waited for host
  copies).

### 12.5 The simpler variant: the label written by the recording thread

This is the RecorderFences path (`SignalAfterHostCopies` without blocking the GPU command thread). Expected:
no gain in this game, so it is not built.
- The label is written when the recorder reaches it, which is when today's wait ends anyway.
- The flip NOP right after it must not overtake it. `SignalFlip` and the decode loop call
  `WaitDeferredSignals`, so the GPU command thread would block at the flip instead of the label.
- The game submits the next frame only after it sees the label, so there is no next frame for the command
  thread to decode meanwhile.

### 12.6 Relation to BB_DECODE_COPIES (pm4-cpu-path.md §3.2)

- `BB_DECODE_COPIES=1` (with `BB_DECODE_COPIES_LAG`) snapshots every small copy on the GPU command thread
  at decode time. It is memory-safe without any knowledge of the game, and it removes the same wait, but it
  moves all of the memcpy onto the command thread.
- `BB_EARLY_LABEL=1` snapshots only the copies of non-rotating memory (about half the CB copies in battle)
  and leaves the depth-3 ones on the recorder. It is the same mechanism for the risky half, and deferred
  copies only where the game's own triple buffering makes them safe. It costs the command thread less than
  `BB_DECODE_COPIES`, which matters on the X6 (16.7 µs/draw on that thread).
- On the 8 Elite (command thread 4-5 µs/draw, the recorder the critical path), `BB_DECODE_COPIES` may be the
  better arm, because it takes all the memcpy off the recorder.
- Nothing is known to be broken in `BB_DECODE_COPIES`. It is off by default because it changes ordering
  (labels before the frame is recorded) and its closure audit was by reading. The new `decode-time
  snapshots` figure in the stats window (`BB_FRAME_STATS=1`) gives its cost on the command thread: count,
  KB and ms per frame.
- Both share the back-pressure bound (`BB_DECODE_COPIES_LAG`, default 1; 2 for the second arm).
  `BB_FRAMES_AHEAD=2` (better than 3 on the phone) is independent and stays as it is.

### 12.7 What to measure, and notes for phase 2

- `BB_EARLY_LABEL=stats` changes nothing but logs the decision. The `Early labels:` line in the stats window
  gives frame labels per frame that would be early or would wait, the deferred copy sources by class, and the
  largest fixed sources by MiB.
- With `BB_EARLY_LABEL=1` the same line adds the decode-time snapshots (count, KB, ms on the command
  thread). Recurring fixed sources point to more rotating memory that could stay deferred (for example the
  +0x11008a0 buffers, once their size is known).
- Phase 2 (a CB ring and object-identity caches): per-frame constants and geometry live in the three
  depth-3 blocks and the dynamic VB/IB, and the command buffers alternate by parity. A native front end can
  copy CB data at capture time into its own ring, and can key persistent objects by pointer, but not the
  per-frame ones (§11.4).

### 12.8 Correction (2026-12-02, phone): corrupted frames with BB_EARLY_LABEL=1; only the own slot is deferred

**Superseded by §12.9:** the cause below was wrong. The code's rule turned out to be the safe one, under the wrong names.

**Measured.** Run 0.1.3-dev3, libmain 43bbbdee, all6c, Osaka battle; files in
`build/phone-logs/20261202-r3b-c/`:
- Every frame label went early (~10.7 k pending copies skipped per frame, 0 waited), at 18-19 fps.
- The screenshots show colourful flicker: stripes on a roof (flicker-2), and a whole broken frame with an
  orange smeared post-process, missing scene geometry and a large black triangle (flicker-3).
- The baseline (`stats`) on the same APK was clean.
- The log has no anomaly beyond that. Built and submitted frames match, so frames are not being skipped,
  and the label waits mostly find the label already written.

**Cause (inferred: the diagnostic below confirms or refutes it on the next run).**
- §12.3 is right that frame N's slot is written again only from frame N+3 on, after label N+1.
- But §12.4 deferred every copy from any of the three slots. A frame that reads **another frame's slot**
  breaks the argument. Example: frame N reads frame N−1's block, as for previous-frame matrices or dynamic
  vertices kept for two frames.
  - That slot, (N−1) % 3, is written again from frame N+2 on, which only needs label N.
  - Early label N waits only for the copies issued before the flip of N−1, not for frame N's own copies.
- The real GPU never shows the race: it executes frame N before it writes label N.
- `tools/ndraw/test/early_label_sim.py` now models this with a quarter of the copies reading the previous
  frame's slot, over 20 runs:
  - every slot deferred (the first rule): 71 wrong copies;
  - only the own slot deferred: none.
- Which draws read another frame's slot was not traced in the game.

**The rule now** (`bbport_frame_memory.cpp`):
- A copy is deferred only when its source lies in the slot of the frame being decoded. The frame being
  decoded is the last frame label's value + 1:
  - the label carries the frame number, [sRender+0x6789c] at the frame end;
  - `NoteFrameLabel` is called from `RunEventWriteEop`;
  - the copies of frame N are decoded after label N−1.
- A source in another frame's slot counts as fixed. With `=1` it is snapshotted at decode; with `=strict` it
  makes the label wait.
- Until the first label, everything counts as fixed.
- The `Early labels:` line now also gives `another frame's slot (taken as fixed)/frame` by class (count and
  KB). In `stats` mode this measures how often the game does it, without changing anything.

**Diagnostic `BB_EARLY_LABEL_CHECK=1`** (with any `BB_EARLY_LABEL` mode):
- Every deferred copy of rotating memory is hashed when it is queued (GPU command thread) and again right
  before the recording thread runs it.
- The `Early labels:` line counts the sources that changed in between, by class.
- The first 40 changes are logged as `GPU: BB_EARLY_LABEL_CHECK: a deferred copy's source changed before it
  ran: <address>+<size> (<class>, slot <s> +<offset>), queued while frame <n> was decoded (slot <n % 3>), ran
  <k> flips later, now decoding frame <m>`.
- Expected with the new rule: no changes. Any line still printed points at a region or a frame relation this
  model does not cover.
- Cost: two hashes of ~4.6 MB per frame.

**Status:** `BB_EARLY_LABEL=1` stays unsafe until a phone run with `BB_EARLY_LABEL_CHECK=1` shows no change
and the screenshots are clean.

### 12.9 Correction 2 (2026-12-02, verified): the lists are a frame ahead of their command buffer; lever 2 has no safe gain

**Status: lever 2 is dropped.**
- The overnight review (`night-review-agy.md` §1) reaches the same conclusion independently: MT Framework's own
  three-stage pipeline (render(k) writes slot k % 3, the render threads build D(k−1), the GPU runs D(k−2)) uses
  all three slots, so there is no slack.
- The code stays because it costs nothing while off: `BB_EARLY_LABEL` unset means nothing runs. `=stats` is kept
  as a diagnostic: the source classes and the slot of each rotating source. `=1` is safe but snapshots
  everything, so it never makes a label early.

**Phone, libmain 93de7d5f, `BB_EARLY_LABEL=1 BB_EARLY_LABEL_CHECK=1`** (`build/phone-logs/20261202-man2/`;
Osaka, 309 s, 16.8 fps). The run was clean: no flicker and 0 check mismatches. But no label was early and
nothing was deferred. Every rotating source fell into a slot the §12.8 rule took as "another frame's".

**The protocol, read again in the disassembly (verified):**
- The main loop at 0x13f0 calls, in iteration k:
  1. the frame begin 0xdbfb90 (at 0x14a8);
  2. the systems;
  3. sRender::render 0xdc2590 (vtable +0x38, at 0x16d1);
  4. present 0xdbfdf0 (at 0x170d).
- The frame begin increments the frame number to k (0xdbfc30), flips the buffer index and points the context
  descriptors at the previous buffer's GfxContexts. Only then does it wake the render threads: it sets event
  flag +0xd8 at 0xdbfd44, which `rendering` 0xdbe020 waits for.
- The render threads build the command buffer D(k−1) from the lists that render(k−1) split into the
  descriptors. Its frame end 0xdbf800 writes the frame number current at that time, **k**, as the label.
- In single-threaded mode, present's 0xdbec30 builds D(k−1) the same way, after the same increment.
- render(k) resets the cDraw, VB and IB allocators (+0x678b8, +0x1067928, +0x106792c) at its start. It then
  writes frame k's lists, constants and dynamic vertices into slot k % 3.
- present(k):
  - waits for the render threads (+0xe0);
  - waits until the label equals [+0x11008d0], the frame number stored at the last submit (k−1, the label of
    D(k−2));
  - submits D(k−1);
  - stores k into [+0x11008d0].

**Consequences:**
- D(j) reads slot j % 3 and carries label j+1. Slot j % 3 is written again by render(j+3), right after
  present(j+2) has seen label j+1, which is D(j)'s **own** label.
- A command buffer's copies of its own slot therefore cannot stay pending past its label. The first rule
  (§12.4) did exactly that and corrupted frames. The "other frame's slot" explanation in §12.8 was wrong.
- The only slot whose rewrite waits for a later label is the next one, (L+1) % 3 (L = the last label
  decoded). D(j) never reads it, because render(j+1) is still writing it while D(j) is built. The phone
  confirms this: all sources were in L % 3.
- The §12.8 code defers only slot (L+1) % 3, under the name "decode frame = L+1". So it is the safe rule,
  just misnamed. It now carries the right names, and the `Early labels:` line counts rotating sources by slot
  relative to L: own (L % 3), next (deferred), other.
- In this game `BB_EARLY_LABEL=1` is safe but never early: every copy is snapshotted at decode, as with
  `BB_DECODE_COPIES`. The 20 fps of the first runs came from the race.
- The command buffers (GfxContexts, by parity) are likewise rebuilt only after their own label: D(j+2) is
  built at frame begin j+3.
- `tools/ndraw/test/early_label_sim.py` now models this protocol, 20 runs each:

  | Rule | Wrong copies | Deferred | Early labels |
  |---|---|---|---|
  | wait (today) | 0 | | |
  | own slot deferred (the first rule) | 119,149 | | 5,980 |
  | current rule | 0 | 0 | 0 |

**What could still shorten the frame-end wait without a race:** the copies must be done before the label of
the command buffer that issued them. They only need to finish sooner than the recording thread finishes them.
- The renderer already has that path: toggle `PoolSmallCopies` (bit 524288 in `BB_TOGGLE_FILE`) sends small
  guest copies in batches to the copy threads at decode, instead of to the recording thread.
- The label still waits for them (`WaitHostCopies` → `BbCopy::WaitAsync`), and every submission waits for
  them before `vkQueueSubmit` (the submit task that `Scheduler` queues calls `BbCopy::WaitAsync` first, vk_scheduler.cpp). So it is safe by
  construction.
- They run in parallel right after decode, so the label waits for the copy threads, not for the recording
  thread's backlog.
- Not measured in this game. Phone arm: `BB_TOGGLE_FILE=<file containing 524288>`, without `BB_EARLY_LABEL`.
