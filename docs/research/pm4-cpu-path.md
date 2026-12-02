# GPU command thread CPU path (PM4 decode and per-draw binding), 2026-12-02

Agent PM4 worked on `runtime/gpu/**` only. The goal was to cut the CPU time of the GPU command thread
(`shadPS4:GpuComm`, the PM4 decoder plus the Vulkan rasterizer) per draw and at the end of each frame on
the Poco X6 (Cortex-A78, 2.0-2.4 GHz).

- Starting point: about 1150 draws per frame in battle, 16-20 fps.
- BB_FRAME_STATS showed "GPU thread 24-27 us/draw" and "blocked: host copies 27-69 %".

Everything here was compile-checked with the NDK r28c Android build (0 warnings). None of it has run on the
phone yet.

## 1. Switches and defaults

All switches live in `runtime/gpu/shim/bbport_pm4_fast.h`. Each is read once from the environment (on the
phone: `env.txt`, set with `tools/phone/app_test.sh env ...`). `BbPm4::Log()`, called from the
Rasterizer's constructor, prints one `GPU: ...` line for every switch that is on.

| Switch | Default | What it does | Kind |
|---|---|---|---|
| `BB_PM4_TLS_GATE` | on | Skips `thread_local` reads while no thread ever set the value | removed redundancy |
| `BB_PM4_SPIN_LOCK` | on | Locks the host copy source table with a spin lock instead of `std::mutex` | same exclusion, cheaper lock |
| `BB_PM4_REGION_CACHE` | on | Caches four guest mappings per thread instead of one | cache with exact invalidation |
| `BB_PM4_FASTPATH` | on | A group of small per-draw fixes (§2.4-2.8) | removed redundancy / exact caches |
| `BB_PM4_STREAM_UNTRACKED` | on | Leaves stream buffer reads out of barrier tracking | removed redundancy |
| `BB_DECODE_COPIES` | **off** | Takes guest memory snapshots on the decode thread | **changes ordering** |
| `BB_DECODE_COPIES_MAX` | 65536 | With `BB_DECODE_COPIES`: copies larger than this go to the copy threads | |
| `BB_DECODE_COPIES_LAG` | 1 | With `BB_DECODE_COPIES`: how many submissions the decoder may run ahead of the recorder | |

Setting a switch to `0` restores the old code path for an A/B run. For `BB_DECODE_COPIES`, `1` turns it on.

## 2. Per-draw changes (task 1)

The numbers below come from the 2026-12-02 battle profile
(`build/perf-app-20261202-gpuprof.data`, DWARF call graphs). They are percentages of the GpuComm thread's
user samples. That profile was taken before the main session's `WaitHostCopies` sleep fix, so roughly
19 % of the samples are the old spinning wait.

To read the profile on the PC:

```
simpleperf report -i <data> --comms shadPS4:GpuComm -g callee --symbols <sym>
```

The `simpleperf` binary is `E:/Installers/andr_1/ndk/28.2.13676358/simpleperf/bin/windows/x86_64/simpleperf.exe`.

### 2.1 `thread_local` reads (`BB_PM4_TLS_GATE`, ~1.5-2.3 %)

libmain is a dlopen'ed library. On Android, every `thread_local` access in it calls
`[linker]tlsdesc_resolver_dynamic`; that resolver was 1.5-2.3 % of the thread.

The callers ran several times per binding per draw:

- `Shader::Info::Snapshot()`, through `UserData()`, `FlatUserData()`, `ReadUdSharp()` and every `GetSharp()`.
- `Info::replay` in `ReadUdReg()`, `RefreshFlatBuf()` and `ParseFetchShader()`.
- `Rasterizer::Regs()`, `CbExtent()`, `DbExtent()` and `CsRegs()` (`stage_regs` and `stage_cs`).
- `DrawPipe::OnStageB()`.
- `BindHelper::OnHelper()`, called through `JoinBindHelper` on every image layout change.

Each of these now first checks a sticky process-wide atomic flag:

- `Info::any_ud_snapshots`
- `Info::any_replay`
- `Rasterizer::any_stage_regs`
- `DrawPipe::any_stage_b`
- `BindHelper::any_helper`

A thread sets the flag before it sets its own `thread_local`.

**Why the behaviour is the same:** a thread that reads the flag as clear cannot have set its own
`thread_local`, because it would have set the flag first and sees its own store. So its `thread_local` still
holds the default (null or false), and skipping the read gives the same answer.

The flags never get set with this game's defaults: the draw pipe is off, the texture helper is off, and
replay only runs in the prebuild. With the gate off (`BB_PM4_TLS_GATE=0`), the constructor sets all the
flags at startup, which restores the old reads.

What is left after this change:

- `region_cache` in `ClampRangeSize` and `CopySparseMemory`.
- `resident_memo` and `sync_memos` in the arena path.

These are one access per call.

### 2.2 Host copy source lock (`BB_PM4_SPIN_LOCK`, ~2 % with copies on the recorder)

`Scheduler::NoteHostCopySource` runs for every deferred constant copy, thousands per frame. It locked a
`std::mutex`. bionic's `pthread_mutex` uses libc's out-of-line atomics, which is what the profile showed as
`__aarch64_cas2_acq` (1.0-1.3 %) and `__aarch64_swp2_rel` (1.4-1.6 %). The callers were `NoteHostCopySource`
and its unlock inlined into `SmallGuestCopy`.

`BbPm4::SpinMutex` (in `bbport_pm4_fast.h`, used as `Scheduler::host_copy_sources_mutex`) replaces it. It is
an inline LSE exchange with acquire and a release store; when contended it spins 128 times, then yields.
Only the GPU command thread takes this lock in practice, and it holds it for a few slot updates.

The host test (§5) checks mutual exclusion in both modes. On the x86 build host, an uncontended
lock and unlock pair takes 8 ns, against 17 ns for `std::mutex`.

So the outline atomics came from bionic's own mutex code, not from our code: our `std::atomic` operations
are inline under `-march=armv8.2-a`. The remaining `__aarch64_ldadd4_rel` calls are scudo's mutex inside
malloc and free; §2.4 removes the per-draw allocation.

### 2.3 Mapped-region cache (`BB_PM4_REGION_CACHE`, ~0.5 %)

The per-thread cache in `shim/bbgpu.cpp` (`CachedMapped`, used by `ClampRangeSize` and
`CopySparseMemory`) now holds 4 regions instead of 1, using `BbPm4::RegionWays<4>`. All 4 belong to one
mapping generation, and a new generation empties the cache, as before.

The cache is constant-initialized, so the `thread_local` needs no init guard. The host test compares it,
over 2 million random operations, with a reference model, in both 4-way and 1-way mode.

With one entry, `runtime_memory_region` was about 40 % of `ClampRangeSize`: a draw's bindings alternate
between the command buffer, the heaps and the VRAM pool.

### 2.4 FetchShaderData copied per draw (`BB_PM4_FASTPATH`, ~1.5-2 %)

`GetDrawOffsets` took a `const std::optional<FetchShaderData>&`, but `GraphicsPipeline::GetFetchShader()`
returns an `optional<const FetchShaderData>`. The call therefore built a converted temporary on every draw:
the attribute vector was copied, which meant `operator new`, a memcpy and a free. In the profile this was
`optional<FetchShaderData>::optional<FetchShaderData const>` at 1.22 %, plus scudo.

`GetDrawOffsets` is now a template over the optional type, so no copy is made. `BB_PM4_FASTPATH=0` makes
the copy again.

### 2.5 Stream buffer reads (`BB_PM4_STREAM_UNTRACKED`, ~2.5-3 %)

These bindings are copied by the host into `BufferCache::stream_buffer` when they are bound:

- constant buffers;
- inline vertex buffers;
- inline index buffers.

The old code did two things per binding:

- At the end of every draw, `ResetBindings` called `Runtime::AccessBuffer` for each one. That cost 3.68 %
  inclusive, 58 % of it from here, through the `BarrierTracker` insert path.
- `IsBufferAccessed` was called for the binding at bind time (0.7 %).

Reads of the stream buffer are now left out of both.

**Why the behaviour is the same:**

- The host writes each ring range once, before the submission that reads it. It writes only at offsets the
  GPU has finished with (`StreamBuffer::WaitPendingOperations`).
- No GPU command writes a tracked range of that buffer. Two other users exist, and neither is tracked:
  - the LDS emulation scratch (compute only; this game has no compute);
  - the tile manager parameters (host writes).

So a recorded read could never produce a barrier, and the write lookup could never find a write.
Written bindings and arena buffers are tracked as before.

### 2.6 Sampler lookups (`BB_PM4_FASTPATH`, ~1 %)

`TextureCache::GetSampler` did the following for every sampler of every draw: a mutex, XXH3 over the S#, a
`robin_map` probe and an LRU touch.

`Rasterizer::sampler_memo` is a 64-entry direct-mapped memo in front of it, used on the GPU command thread
only. Its key is exactly GetSampler's own: the S# after `ForceAnisotropy`, the depth compare and the LOD
bias. An entry is stamped with `TextureCache::GcTick()`.

**Why it is exact:**

- Samplers are destroyed only in `GarbageCollectSamplers`, which runs at the end of a tick (then `++gc_tick`).
- GC never destroys a sampler touched in the current tick.
- A second touch in the same tick does not change which samplers the GC picks.

So a hit returns the handle GetSampler would return.

Also under `BB_PM4_FASTPATH`, `ForceAnisotropy` first does a plain load of its once-per-kind bitmask. Before,
it did an atomic OR per sampler.

### 2.7 Image LRU touch (`BB_PM4_FASTPATH`, ~0.5-1 %)

`TextureCache::GetImage` called the out-of-line `TouchImage` on every lookup. Most of those calls returned
at once (`lru_touched_tick == gc_tick`). That first test is now inline in `GetImage`.

### 2.8 Smaller items (`BB_PM4_FASTPATH`)

- `TraceShaderBinding`'s arguments (`IsInPlace`/`IsAnyInPlace` residency lookups) are evaluated only when
  `BB_TRACE_SHADER` is set.
- `PipelineCache::MaybeSavePipelineCache` reads the clock on every 64th call instead of every draw.
  A save is due 20 s after the previous one at the earliest, and the flip calls it too.

### 2.9 Expected effect

Before the main session's wait fix, the GpuComm thread's non-wait work was about 81 % of its samples.
These changes remove about 10-12 % of that work with the defaults, roughly 2-3 us per draw.

That is well short of the 2x target. The rest of the per-draw cost is spread over dozens of items of
0.3-1.5 % each:

- `TryPreparedPipeline` (8 %): the SRT walk and memcmp per stage, and the hash of a 300-byte key;
- the stream copies themselves;
- `ApplyGraphicsRegisterPacket`;
- `BeginRendering` and `UpdateDynamicState`;
- descriptor write copies into the recording chunk.

The remaining large lever is structural (§3, §4). The ndraw document reaches the same conclusion.

**Candidates not done** (none of them exact without more proof, or not worth it alone):

- **Skip `setVertexInputEXT` when it equals the previous draw's, within one `DynamicState::Epoch`.**
  Today it is recorded on every draw: the bindings and attributes are copied into the chunk, and the
  driver call is made on the recorder. The vertex bind cache already uses the same epoch rule. Doing this
  would need proof that no graphics pipeline with static vertex input is bound into a game segment.
- **A `TryPreparedPipeline` key-hash memo.** A 300-byte XXH3 per draw, about 0.3 %.
- **Avoiding `ParseFetchShader`'s result copy on the unprepared path.**
- **Moving the arena path's thread_local memos to the GPU thread.** These are `resident_memo` and
  `sync_memos`, one TLSDESC call each per call.

## 3. End-of-frame stall (task 2)

### 3.1 Why the command thread waits for the recording thread

With `BB_HONEST_LABELS` off and the draw pipe off (the defaults), `EVENT_WRITE_EOP` runs
`RunEventWriteEop` (in `liverpool.cpp`) directly on GpuComm, through `Rasterizer::RunInOrder`. It does
three things, in order:

1. `WaitHostCopies()`
2. `WaitDeferredSignals()`
3. `SignalEop()`, which writes the label.

`WaitHostCopies` waits for two kinds of copies.

**(a) Every `RecordHostCopy` issued so far.** These are the deferred snapshot copies of guest memory:

- small read-only buffers (constants, inline vertices and indices) going into the stream buffer
  (`ObtainBuffer`);
- staging of small buffer and texture uploads (`UploadCopies` and `ObtainBufferForImage` below 1 MiB).

They are queued as ordered tasks (`Scheduler::RecordOrdered`). An ordered chunk runs only once every
command handed over before it has been recorded (`Scheduler::OrderedReady`). The last host copy of a frame
belongs to one of its last draws. So waiting for it means waiting until `bb:VkRecorder` has recorded,
through the driver, practically the whole frame's Vulkan commands.

**(b) `BbCopy::WaitAsync`:** the copy threads, which handle uploads of 1 MiB and more.

The label waits for these copies because the game may overwrite the memory they read once it sees the
label: the command buffers with their inline constants and vertices, and the per-frame heaps.

The recorder records while the frame is decoded: chunks are handed over every 32 KiB. The wait is
therefore the recorder's backlog at the frame's end, made of:

- the driver calls;
- the copies' memcpy, about 21 % of the recorder in the profile;
- before today's fix, a `notify_all` for every copy, about 32 % of the recorder.

When the recorder is the slower side, decode and recording become largely serial. That is the 27-69 %
"blocked: host copies".

### 3.2 `BB_DECODE_COPIES=1` (default off)

**Change.** `BufferCache::SmallGuestCopy` runs copies of up to `BB_DECODE_COPIES_MAX` bytes (64 KiB) at
once, on the decode thread, when the draw is decoded. Nothing is left pending: no closure, no source note.
Larger copies (upload staging) go to the copy threads (`BbCopy::Async`, with a source note).

**Effect at the EOP.** `WaitHostCopies` now has no recorder copy to wait for. It waits only for the copy
threads, as before, and the label is written as soon as the EOP is decoded. The game's main thread spins
on that label (guest 0xdbec30), so the decoder's frame-end wait disappears.

**Why snapshots on the decode thread are sound:**

- They capture guest memory at the point in the stream where the hardware reads it. A later WRITE_DATA or
  DMA in the stream cannot change them, so `WaitHostCopiesFor` has nothing to wait for.
- Every guest read the renderer defers is then either done (decode-time snapshots) or on the copy threads,
  which the label still waits for.
- The recorded closures own their data. Pipeline, vertex input, descriptor and `UpdateBuffer` data all go
  through `RecordData`. The audit found no closure that reads guest memory.

**Backlog bound.** The decoder could now run ahead of the recorder without limit: chunk memory, stream
ring use and latency would all grow. `Rasterizer::Flush`, at the end of each guest submission, therefore
waits until submission `tick - BB_DECODE_COPIES_LAG` has been handed to the queue. The wait uses
`Scheduler::WaitSubmitted` and is counted as "blocked: recorder". With the default lag of 1, the decoder
works on frame N+1 while the recorder records frame N.

**Cost.** The memcpy moves from the recorder to the decode thread, about 17 % of GpuComm's user samples in
the profile. In exchange the thread no longer builds a closure per copy, takes the lock or makes the source
note (`SmallGuestCopy` plus `NoteHostCopySource`, about 6 %). It nets out to roughly +10 % of the decode
thread's CPU, against removing a wait that was 27-69 % of its time.

**Why it is default off:**

- It changes ordering: labels are written before the frame's commands are recorded.
- The closure audit is by reading, not by test.
- Input latency grows by up to one frame of recording.

**Alternative that needs no new code:** toggle bit 524288 in `BB_TOGGLE_FILE` (`PoolSmallCopies` off).
Small copies are then batched to the copy threads (`BbCopy::QueueCopy`) instead of the recorder. The EOP
then waits only for the copy threads, and the decode thread runs its own unflushed batch inline. On the X6
there are 2 copy threads. They may run on A55 cores, and the batches flush every 256 items or 512 KiB.

### 3.3 What to look at

After the main session's sleep fix, check "blocked: host copies" first.

- **Still above about 10 %:** compare three runs.
  - Base run.
  - `BB_DECODE_COPIES=1`.
  - Toggle 524288.

  For each run compare:
  - FPS;
  - "GPU thread us/draw" (it should rise by about 10 % with `BB_DECODE_COPIES`);
  - "blocked: host copies" (it should drop to about 0);
  - "blocked: recorder" (the new lag wait).

  If "blocked: recorder" is large, the recorder is now the bottleneck: try `BB_DECODE_COPIES_LAG=2`.
- **Near 0:** the recorder already keeps up and `BB_DECODE_COPIES` is not worth its cost.

## 4. Decoding the 3 contexts of a frame in parallel (task 3, design only)

**Facts:**

- One submit per frame carries 3 DCBs (contexts 0-2), built by 3 guest threads.
- Each context starts from an empty executor and an empty CUE cache, so it re-emits its render targets,
  state, shaders and geometry.
- Contexts 1-2 depend on context 0 only for the begin-frame defaults and 3 registers
  (VGT_MULTI_PRIM_IB_RESET_EN, the reset index, PA_CL_CLIP_CNTL). This was not verified for every register.

**What already runs in parallel.** The `DrawPreparation` workers (`bb:DrawPrep0-3`) replay register writes
per command buffer and select pipelines and sharps ahead of the decoder. So the PM4 front end is already
parallel. The serial remainder on GpuComm is three steps:

- validation (`TryPreparedPipeline`);
- binding (`BindResources`, `ObtainBuffer`, textures);
- command recording.

**Shared state, and how each piece would be handled:**

| Shared state | Plan |
|---|---|
| `Liverpool::regs` | Becomes one register file per lane. A lane's start state is context 0's final state, from a register-only pre-scan of context 0 (`ApplyGraphicsRegisterPacket`, about 2.5 % of a frame's decode, or the `DrawPrep` scanner's deltas). This is exact for every register, not only the 3 known ones. |
| `PipelineCache` | Lookups take a shared lock (`programs_mutex` already exists). Inserts and compiles take an exclusive lock. `sel`, `used_prepared` and the memos become per lane. |
| `BufferCache` | Each lane reserves from its own sub-range of the stream ring, with `BB_DECODE_COPIES` semantics: snapshots at decode, nothing deferred. The arena path (`SynchronizeMemory`, `EnsureResident`, `memory_tracker`, page protection) is not thread-safe and stays behind a lock. It is a small share of draws in battle (inline data takes the stream path). |
| `TextureCache` | `FindImage`, registration, uploads and the LRU take one lock. Image *state* (layout, `binding.*` flags, usage) is stream-ordered: lane k cannot know the layout an image has at the start of its context. |
| `Runtime` barrier tracker and image layouts | Strictly sequential. A lane would record barrier **requests** ("image X needs layout L from stage S") into its command list instead of barriers. A serial fix-up pass then resolves them, in context order 0, 1, 2, against the global state, and inserts real barriers at the lane boundaries and inside. |
| `Scheduler` | Each lane records into its own segment range, using the existing segment and `MaxSegments` machinery. That needs a segment range per lane and render-pass and dynamic-state reset at lane boundaries; `MaybeSplit` already does both. The ordered tasks (EOP labels, copies) stay on one ordered queue, merged in context order. |
| Rasterizer bind arrays | Become per lane: `set_writes`, `buffer_infos`, `image_infos`, `vertex_binds`, `cb_descs`, the memos (`image_desc_cache`, `texture_sets`, `sampler_memo`) and the render-state memo. |

**Staged plan:**

1. **Measure** draws per context per frame, with a counter at each DCB start in `Liverpool::ProcessGraphics`.
   If context 0 holds about 80 % of the draws (the main scene), parallelising the others gains little:
   Amdahl's law.
2. **Lanes for contexts 1-2 only.** Context 0 stays on GpuComm. Contexts 1-2 decode on two lane threads up
   to their recorded command lists, with barrier requests, while GpuComm decodes context 0. The fix-up and
   the hand-over run on GpuComm after context 0.
3. **Prerequisites that pay off on their own first:**
   - `BB_DECODE_COPIES` as the default, so no deferred guest reads are left;
   - a per-lane stream ring;
   - barrier requests as data. This also makes the per-draw `Transit` and `GetBarriers` work batchable.

**Risks:**

- **Image state transitions across contexts.** For example, a render target of context 0 is sampled in
  context 1. Handling it requires the barrier-request fix-up. Without that fix-up, lanes are wrong.
- **Fast clears and EliminateFastClear, and `FilterDraw` passes.** These change image metadata mid-stream;
  run them as lane barriers (serial).
- **The texture cache's CPU-write invalidation.** Page faults during decode may come from any lane.

**Estimate:** 2-3 weeks for stage 2 after the prerequisites. Worth it only if stage 1 shows that contexts
1-2 hold a large share of the draws.

## 5. Files changed

All paths are under `runtime/gpu/`.

| File | Change |
|---|---|
| `shim/bbport_pm4_fast.h` | New: the switches, `SpinMutex` and `RegionWays`. |
| `shim/bbgpu.cpp` | 4-entry region cache. |
| `shadps4/shader_recompiler/info.h` | TLS gate flags. |
| `shadps4/shader_recompiler/frontend/fetch_shader.cpp` | `any_replay` check. |
| `shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp` | Sets `any_replay`. |
| `shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp` | Gated `Regs()`, `GetDrawOffsets` template, trace arguments, sampler memo, stream untracked, decode-copies lag bound, switch log. |
| `shadps4/video_core/renderer_vulkan/vk_rasterizer.h` | `any_stage_regs`, `SamplerMemo`, `StreamUntracked()`. |
| `shadps4/video_core/renderer_vulkan/vk_draw_pipe.h` | `any_stage_b`. |
| `shadps4/video_core/renderer_vulkan/vk_bind_helper.h` | `any_helper`. |
| `shadps4/video_core/renderer_vulkan/vk_scheduler.h` | `host_copy_sources_mutex` becomes a `BbPm4::SpinMutex`. |
| `shadps4/video_core/renderer_vulkan/vk_pipeline_cache.cpp` | `MaybeSavePipelineCache` throttle. |
| `shadps4/video_core/renderer_vulkan/vk_pipeline_cache.h` | `save_polls`. |
| `shadps4/video_core/texture_cache/texture_cache.h` | Inline touch test, `GcTick()`. |
| `shadps4/video_core/buffer_cache/buffer_cache.cpp` | `BB_DECODE_COPIES` in `SmallGuestCopy`. |

`liverpool.cpp` is unchanged, and the `b4s_label_written` hook in `SignalEop` is intact.

There is a new host test: `tools/bench/pm4_fast_test.cpp` and `.sh`. Run it on a Linux PC:

```
WS=~/ag/b4s-ps4 bash tools/bench/pm4_fast_test.sh
```

It tests `SpinMutex` (contention in both modes), `RegionWays` against a reference model, and the switch
parser. It passed on rn4qsla (WSL Ubuntu, clang).

## 6. How to measure

Use `tools/phone/app_bench.sh` battle runs with `BB_FRAME_STATS=1` in `env.txt`. Read these fields from
"Frame stats":

- FPS;
- "GPU thread X us/draw": the thread's CPU time per draw;
- "blocked: host copies";
- "blocked: recorder".

Plan of runs:

1. **Defaults vs `BB_PM4_*=0`.** Compare the new build with defaults against the same build with all five
   `BB_PM4_*` switches set to 0. Expect about 2-3 us/draw less, with the same picture.
2. **The three host-copy runs of §3.3.**
3. **A simpleperf run** (`--call-graph dwarf`, GpuComm). Check that `tlsdesc_resolver_dynamic`,
   `__aarch64_*`, `optional<FetchShaderData>` and `AccessBuffer`-from-`DrawRecord` are gone from the top
   of the profile.

## The Vulkan recording thread's cost (2026-12-02 night, agent GPU; built, not run)

**Profile (`build/perf-app-20261202-gpuprof.data`, bb:VkRecorder, user samples):**
- Turnip 35 %, libmain 40 %, libc 24 %.
- Within libmain:
  - `__cxx_atomic_notify_all` → +1113e94: 31.5 %. That is the per-copy notify which the main session
    has since fixed; it now notifies only when a waiter is due.
  - `RunGuestCopy` → `memcpy`: 22 %, and `runtime_memory_region`: ~1 %.
- With the notify gone, the rest is about half driver calls and two fifths guest copies.

**Changes, each behind its own variable (`renderer_vulkan/vk_rec.h`):**
- **`BB_REC_NOTIFY=1`:**
  - Today every recorder copy does a seq_cst store of `host_copies_done` and then a seq_cst load of
    `host_copies_wake_at`: an STLR followed by an LDAR. That drains the copy's write-combined
    staging stores (the same stall as the old ldarb guard).
  - Inside the ordered loop the copy now publishes with a release store. The wake check (seq_cst
    fence, then `wake_at`) runs after each ordered chunk and before every other ordered task.
  - The waiter is unchanged; DRAW reviewed the C++20 fence argument.
  - Combine it with the existing `B4S_FAST_COPY=1` (relaxed mapping generation), so that no acquire
    is left per copy.
- **`BB_REC_DEDUP=1`:**
  - `vkCmdSetVertexInputEXT` is not recorded again when the input is unchanged in the same command
    buffer (DynamicState epoch).
  - Graphics pipeline binds are keyed on the epoch too, with one cache for direct and indirect draws.
    Before, each draw lambda had its own thread_local, and a pass bound in between (scene resample)
    was not seen.
- **The "Submit:" line (`BB_FRAME_STATS=1`)** now adds:
  - the recording thread's commands / ordered tasks (submissions apart) / idle ms per frame;
  - guest copies per frame;
  - vertex inputs recorded and skipped.

**Left alone:** push constants and push descriptors (DRAW's nDraw M2).
