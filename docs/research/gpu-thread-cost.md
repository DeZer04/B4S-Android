# The GPU command thread's 16-19 µs per draw, and two cuts on the PM4 path (2026-12-06, agent DECODE, offline)

**Question** (graphics-presets.md, "Phone results"): in the Osaka battle on the Poco X6 the GPU command thread
(`shadPS4:GpuComm`: PM4 decode and `Rasterizer::Draw`) is the limit: 16.1-19 µs/draw × ~1,550 draws, idle 2-7 % in
the fast intervals, ~27-28 fps under the 30 fps cap. Where do those microseconds go on the default (PM4) path, what
can be cut there, and why did the Seimbang preset not lower the draw count?

**Status:** built (libmain below, 0 warnings), offline tests passed, nothing run on the phone. Both cuts are behind
their own variable and off by default; the measurement additions only print with `BB_FRAME_STATS=1` /
`BB_SECTIONS=1`.

"Verified" = read in our code, the game's code or a log; "inferred" = estimated, not checked to the end;
"measured" = phone logs.

## 1. What the logs say (measured, `build/phone-logs/20261206-*`, not in git)

| Run | GPU thread µs/draw | big-core cap | cycles/draw | draws/frame | idle |
|---|---|---|---|---|---|
| pr-kualitas (static battle start) | 15.6-16.5 (median 16.1) | 2,054-2,111 MHz | ~33k | 1,564 | 2-7 % (fast intervals) |
| pr-seimbang, last two windows | 18.1-19.1 | 1,900 MHz (now 1,497-1,900) | ~34-36k | 1,546 | 5-6 % |
| q19-base / q19-nice (PM4) | 15.8-16.2 | 2,054 MHz | ~33k | 1,565 | 5-22 % |
| q19-mesh (`B4S_NDRAW_NATIVE=mesh`) | 14.0-14.6 | 2,054 MHz | ~29k | 1,565 | 1-6 % |

- **Seimbang's 18-19 µs is the clock, not more work.** Its cap was 1,900 MHz (Kualitas 2,054-2,111): per draw the
  thread did the same ~34k cycles. The preset changes GPU work only.
- **The thread is on a CPU only ~75 % of its busy time.** Kualitas: 28 fps = 35.7 ms a frame; GPU thread CPU time
  (getrusage) 25.3 ms, idle (waiting for a submission) ~1.4 ms, "blocked" counters ~0.2 ms. It makes only ~3
  voluntary context switches a frame, but 32 involuntary ones in a typical long frame (354 `Stall:` frames, median).
  So ~8-9 ms a frame it is runnable and waiting for a big core (inferred from the accounting; the new schedstat field
  in §4.3 measures it). The four big cores were 3.62 busy on average, with 2.9 threads queued for a CPU
  (`CPU contention` line). Big-core users besides GpuComm (82 %): VkRecorder 55 %, SDLThread 51 %, AudioOut 24 %,
  4 JobThreads 15 % each, **bb:Copy0/1 15 % each and bb:DrawPrep0-3 12-13 % each, 80-92 % of it on big cores**.
- **Inside `Rasterizer::Draw` is ≥ 92 % of it.** On the native path (same build family, q19-mesh) "Rasterizer::Draw
  13.9-14.5 µs/draw over all" of 15.1-15.7 µs/draw for the whole thread: ~1.2 µs/draw is decode outside the draws.
- **Prepared state:** "Draw preparation: N used, M not": 76-79 % used, 21-24 % not (why is not logged on the PM4
  path; §4.3 adds it). On the native path an unprepared draw costs 22-26 µs against 13.5-14 for a prepared one.
- **Stream copies:** ~20,500 guest copies a frame, ~13 per draw (`d20-hoist` TBR line: 18,766 shader-buffer and
  1,379 index copies a frame; the rest are HOIST's vertex parts, off by default). In the native runs 73 % of them
  repeat a copy made earlier in the run (q19-mesh: 14,974 reused, 5,522 made a frame).
- Memos that already work: texture sets 98.8 % hits, render-state memo 94 %.
- No log has a `Sections` line (BB_SECTIONS was never run on the phone), so the per-stage split below is from the
  profile.

## 2. Ranked breakdown of the 16.2 µs (inferred)

**Source:** `build/perf-app-20261202-gpuprof.data` (simpleperf, DWARF call graphs, 9,133 GpuComm samples). Its
libmain kept a symbol table, so it reports by name directly:
`simpleperf report -i build/perf-app-20261202-gpuprof.data --comms shadPS4:GpuComm --children --sort symbol`.
No newer profile exists (`20261206-d20-prof` stopped: another app in front).

**Scaling:** in that profile 18.9 % was the old spinning `WaitHostCopies` and ~9 % was work removed since
(the FetchShaderData copy 1.2 %, `AccessBuffer` of stream reads ~2.1 %, TLSDESC 1.5 %, libc's outline atomics 2.4 %,
the sampler and LRU-touch calls ~1.6 %; pm4-cpu-path.md). The remaining ~72 % is taken as today's 16.2 µs
(~0.23 µs per percent). Shares are inclusive.

| # | Stage | Old share | ≈ µs/draw today | What is in it |
|---|---|---|---|---|
| 1 | **Resource binding** (`BindResources`) | 27.5 % → ~26 % | **~5.8** | `BindBuffers` ~3.4 µs: ~10 constant buffers a draw, each a `ClampRangeSize` and an `ObtainBuffer` whose stream path is two `IsRegionGpuModified` lookups, a ring `Reserve`, `SmallGuestCopy` (batch queue + `NoteHostCopySource` under the spin lock) and the BB_SECTION guards. `BindTextures` ~2.1 µs (memo hit: per image `GetImage`, `IsUpToDate`, redirects, `Transit`), samplers |
| 2 | **Pipeline selection** (`GetGraphicsPipeline`) | 13 % | **~2.9** | prepared draws: `TryPreparedPipeline` (SRT walk `RefreshFlatBuf`, compare of the flat user data, the 300-byte key's XXH3 and lookup) ~1.8; unprepared draws (~22 %): `RefreshGraphicsKey` ~0.9 averaged, ~4 µs each |
| 3 | **Draw recording** (DrawRecord's own work) | ~15.5 % | **~3.5** | `BeginRendering` 0.7, `Pipeline::BindResources` (push constants, push-descriptor writes copied into the chunk) 0.75, `UpdateDynamicState` 0.65, `PrepareRenderState`, `MarkPass`, the draw closure, `ResetBindings`, `KickRecording` |
| 4 | **Vertex and index buffers** | 12 % | **~2.7** | `ResolveVertexBuffers` ~1.9 (prepared inputs copied, merged ranges → `ObtainBuffer`: arena `EnsureResident` + `SynchronizeMemory` for static meshes, stream copies for small ones), `ResolveIndexBuffer` ~0.3, `EmitVertexBuffers` ~0.5 |
| 5 | **PM4 decode outside the draws** | ~8 % | **~1.2-1.8** | the packet loop (~48 packets / 197 dwords per draw from the executor: `test_walk`), `ApplyGraphicsRegisterPacket` with the checksum chain, labels and flips run in order |
| | sum | | ~16.1-16.7 | |

Rows 1, 2 and 4 together hold the ~13 stream copies per draw: about 1.5-2.5 µs of the thread (inferred: 0.12-0.2 µs a
copy; `SmallGuestCopy` + `Reserve` + `IsRegionGpuModified` + `PrepareMap` + ObtainBuffer's own were ~9.5 % in the
profile). The wall-clock side (§1) adds ~5 µs/draw of waiting for a big core on top of the 16.2.

**Per-draw work that runs with statistics off (verified by reading; no change made):** one relaxed
`BbStats::draws` add; the breadcrumb ring entry (an atomic add and a 64-byte store; `BB_BREADCRUMBS` is on by
default, its two GPU markers per draw are the recorder's); ~28 relaxed stores of `Tbr::upload_origin`; a few
`FrameCapture::Active()` loads; ~40-50 `BB_SECTION` guards (a static-local guard load each); the `Texture helper`
counter test; `ScopeMarker`'s flag test; `b4s_gpu_progress()` every 64 packets. All `getenv` calls in the draw path are
in static initializers. Together ≲ 0.2-0.4 µs/draw (inferred): not worth a switch.

## 3. Ideas weighed (from nDraw stage 2, design doc §19-20)

| Idea | On the PM4 path | Done? |
|---|---|---|
| Stream copies reused within a run (§19.7) | Exact on the PM4 path with a packet whitelist (§4.1) | **yes, `B4S_PM4_STREAM_REUSE`** |
| Workers ahead of the GPU thread (§20.1), helpers on the slow cores (§21.2) | The same code applies to PM4 buffers | **yes, `B4S_PM4_PREP_EARLY`** |
| Key hash from the worker (§19.4) | Exact (std::hash of the same key) | yes, part of `B4S_PM4_PREP_EARLY` |
| Identity: skip the SRT walk when the registers match (§19.4) | **Not safe on PM4:** the walk reads the LCUE's resource tables in a ring the game rewrites (~14,000 times a second); the compare is the guard against a table rewritten between the worker's walk and the draw (the cause of issue #44's DOF streaks) | no |
| Texture-set memo (§19.6) | Already on for PM4 (98.8 % hits) | - |
| Skip identical push descriptors / push constants | Needs identical buffer offsets: only with stream reuse, and then ~18-28 % of draws (ndraw design §1: "everything same as the previous draw ~18 %, CBs ~28 %"): ~0.05-0.1 µs/draw on this thread; the saving is mostly the recorder's | no (candidate after reuse is measured) |
| Memo of arena vertex ranges (`EnsureResident` + `SynchronizeMemory`) | `SynchronizeMemory` already skips the page walk while no CPU write happened (`WriteEpoch`); a memo would skip unmap/late-write housekeeping that game threads feed | no |
| Cheaper flag guards (`BB_SECTION`, static locals) | ≲ 0.2 µs/draw, no behaviour to switch | no |

## 4. Changes (all off by default)

### 4.1 `B4S_PM4_STREAM_REUSE=1`: stream copies reused by later direct draws

**What:** design doc §19.7's rule on the PM4 path. A read-only range (≤ 128 KiB: constants, small index and vertex
ranges) that a direct draw copied into the stream ring is bound from that copy by a later direct draw, as long as only
register writes, NOPs, direct draws and cache flushes came between, in the same submission.

**How** (liverpool.cpp, buffer_cache.h, vk_rasterizer.cpp):
- `KeepsStreamReuse` lists the packets that leave guest memory, and what the buffer cache knows of it, unchanged:
  `SET_*_REG`, `CONTEXT_CONTROL`, `CLEAR_STATE`, `INDEX_TYPE`, `NUM_INSTANCES`, `INDEX_BASE`, `INDEX_BUFFER_SIZE`,
  `SET_BASE`, the three direct draws, `ACQUIRE_MEM`, `PFP_SYNC_ME`, NOPs other than the flip markers (0x687507xx),
  `DMA_DATA` to 0x3022C (the Gnmx LCUE's shader-code prefetch, 0xee80e0, which the decoder skips) and `EVENT_WRITE`
  other than ZPASS_DONE. Every other packet (WRITE_DATA, DMA, labels, WAIT_REG_MEM, nested buffers, the constant
  engine, dispatches, indirect draws, unknown or clobbered packets) ends the window **before it is handled and again
  after it**, since it may have yielded to other queues. So do each command buffer's start and end and any command
  `ProcessCommands` runs (mapping, invalidation, readback from other threads).
- `Rasterizer::Draw` turns the buffer cache's reuse on for the draw and puts the previous value back after it, so a
  native run's own window (`=mesh`) goes on. Not with the draw pipe (its draws bind on another thread).
- Unchanged from §19.7: the memo is checked first in `ObtainBuffer`; it matches address, size, window and scheduler
  tick (a copy is never reused across a submission; the ring keeps a submission's space until the GPU is done); a
  binding the GPU writes ends the window.

**Why it is exact:** inside a window no command changes guest memory or the GPU-modified state (the only markings
are written bindings, which end the window, and command writes, which are not in the list). Both bindings would read
the same bytes; the second gets the first copy. A game thread writing the range of a submitted frame between two of
its draws would race the hardware as well. The deferred copy still runs before the submission and before the label,
as before.

**Counters:** the "PM4 draws" line (§4.3): bindings reused per frame and KB, copies made in windows, window breaks.

**Expected (inferred):** 60-75 % of the ~13 copies a draw reused (73 % in the native runs; the PM4 windows are
longer, but each command buffer starts a new one) → **−0.8 to −1.8 µs/draw**; the copy threads lose the same share of
~20k copies and ~7 MB of memcpy a frame (bb:Copy0/1, ~0.3 of a big core today).

### 4.2 `B4S_PM4_PREP_EARLY=1`: draw preparation ahead of the PM4 draws

**What:** `DrawPreparation::early` (design doc §20.1, §21.2) for the PM4 path: a worker takes a buffer once its scan
starts, adaptive lanes (1-2 workers per buffer of ≥ 64 draws), workers skip draws the GPU thread has passed, the
scanner and workers on the slowest cores (`B4S_NDRAW_PREP_CORES=any`: anywhere; `B4S_NDRAW_PREP_LANES=N`: fixed
lanes), and the worker hashes the pipeline key (std::hash of the same key: the GPU thread's lookup no longer
hashes 300 bytes).

**Counters:** the existing line "Draw preparation (B4S_PM4_PREP_EARLY): … lanes, % not ready, draws skipped",
and the "PM4 draws" line's reasons.

**Expected (inferred):** if most of today's 21-24 % misses are "worker not there yet" (the new line tells), they fall
to ~9-10 % (as on the mesh path with the same code) at ~7-9 µs more per unprepared draw → **−0.8 to −1.4 µs/draw**,
plus ~0.05 for the key hash. The helpers' ~0.5 core moves off the big cores (less waiting for a CPU, §1). If the
misses are "registers differ" or "user data differ", it gains little.

### 4.3 Measurement (prints only with `BB_FRAME_STATS=1` / `BB_SECTIONS=1`)

- **"PM4 draws:" line** every 5 s (GPU thread): draws per frame; prepared state used, and why not: no prepared draw,
  worker not there yet, unavailable, registers differ, user data/program/pipeline differ; with
  `B4S_PM4_STREAM_REUSE` the reuse counters; and **the GPU thread's own `/proc/thread-self/schedstat`: ms per frame on
  a CPU and ms per frame waiting runnable for one** (the preemption of §1, verified on the phone at last).
- **BB_SECTIONS timer:** on arm64 a part is now timed with the raw `cntvct_el0` (no `isb`, no 128-bit division; the
  compat `__rdtsc()` costs an estimated ~100+ cycles a call, and every enclosing part counted it) and the timed thread is found by
  its thread pointer instead of a `thread_local` (a TLSDESC call in the dlopen'ed libmain). A new part "select" covers
  the pipeline selection. The parts are wall time: compare their sum with the CPU µs/draw.

### 4.4 Combined (inferred)

| | GPU thread µs/draw at 2.05 GHz | Notes |
|---|---|---|
| today (Kualitas) | 16.1 | measured |
| + `B4S_PM4_STREAM_REUSE=1` | 14.3-15.3 | |
| + `B4S_PM4_PREP_EARLY=1` | 13.0-14.5 | |
| both | **~13-14** | −3 to −5 ms of CPU a frame, and ~0.6 of a big core freed (copies, helpers) |

FPS: the GPU's own frame is probably about as long as the GPU thread's (the presenter waited 33.9 ms a frame for the
previous present's work in pr-kualitas), so the cuts alone may give 1-2 fps; with Seimbang's −4 ms of GPU work the two together are the way to
30 (inferred).

## 5. The water reflection (task 3)

**The patch is right for the water classes (verified, v1.02 eboot):**
- `mDynamicReflection` (byte +0x2b5) is an accessor property of both uWater (property list 0xb73140) and
  uBasaraWater (0x1f3a90): type 0x800003, get 0xb78930, set 0xb78940. Data can only reach it through that setter.
- The only stores of a value there are the setter (0xb78965) and the constructors' clears (uWater 0xb7259c, dword 0;
  uBasaraWater 0x1feef5, qword 0 over +0x2b0..). The mResolution setter (0xb79470) and the refraction setter create the
  reflection map only when +0x2b5 is set.
- In the Seimbang run the patched setter ran natively ("19 writes", "13 use a variant, 0 match none (FEX)").

**Osaka's water (verified, game data):** Osaka (大坂・豊臣瓢城) is stage st004, the only stage with a water-control
gimmick (`st004-Ctrl-Water` in `st004/m004/gimmick`; the Seimbang screenshot shows 水位下降, "the water level fell").
Its mission schedulers (`st004_004`, `_033`, `_133_105`, `sdl\mission_ps4`) drive two **uBasaraWater** units
(BasaraWater_00/_01) with `mDynamicReflection` keys, and the sky and background models carry `mEnableReflection`.
No mResolution key: uBasaraWater's constructor sets mode 0 (0x1feed7), a quarter of [sRender+0xb8]. With the 540p patch
that is 960x540 (verified: the constructor and the size table are patched; the post chains' downsampled targets come
out at 480x270/240x135/120x67), so **Osaka's water reflection map is 240x135**. A scan of all 3,171 stage archives finds
`mDynamicReflection` only in the mission schedulers of st002-004, 008, 010, 014, 015, 017, 018, 020 and 028, and no
"Mirage" or "uMirror" anywhere.

**So the 480x270 pass is probably not the water reflection (inferred):** no GPU profile of the Osaka battle ever had a
240x135 pass with depth; the 480x270 RGBA8 + D32S8 pass (scene vertex shaders 83b62ec4/1249a401 with their own pixel
shaders, then effect draws 2ed6c486/093b44cd, then two full-screen f842a908 passes, 0.5-4.9 ms) has the size of a
"half" mode: uWater's default (no uWater unit in st004's data), uMirage quality 1 (not in any stage's data), or the
renderer's own half-size work such as SSAO's targets (uAmbientOcclusionFilter 0xac3290 creates RGBA8 and depth
targets at half and quarter size). Not proven.

**Why the draw count did not drop:** the two runs were not the same scene. pr-kualitas stood at the battle start
(1,564-1,565 draws in every window). In pr-seimbang the player fought (the screenshot: a 325-hit combo, enemies, the
water-level event), its draws went 602-2,158 a frame and settled at 1,546 only in the last 10 s, somewhere else.
Input reached the game during the measurement (inferred: a held pad button or the owner). The 18-draw difference says nothing
about the reflection; even a working reflection pass would draw only the reflected models (sky, background: a few
dozen draws, but heavy ones).

**Proposed:**
1. Re-run Kualitas and Seimbang at the still battle start with `BB_GPU_PROFILE=2` (§7 arms 9-10), no touches: whether
   the 480x270 pass and any 240x135 pass with depth stay, and their draws per pass.
2. If the 480x270 pass stays with Seimbang: a profile arm with `--skip-filters ssao` added (the switch exists; medium
   risk, mobile-preset.md) tells whether it is SSAO's. Nothing to change in `--no-water-reflection` itself.
3. graphics-presets.md §6 counts 2.7 ms for the reflection in Seimbang; until (1), count ~0 ms at the Osaka start.

## 6. Build and tests

- **libmain** (rn4qsla, `~/ag/decode`, NDK r28c, 0 warnings): `build/decode/libmain.so`, sha256
  `6d0b0a0dad1fe1c10c8a1f60a7ed5d8d5777215da0daa4e53a8df86599ee11e7`, md5 `d3b1d1e319eb64800cdaf23ce28065db`, build id
  `5edad103…87439`. Symbols for simpleperf: `build/decode/symdir/libmain.so` (symbol table, same build id); the
  unstripped one stays on rn4qsla as `~/ag/decode/out/libmain.unstripped.so`.
- **Base:** HEAD f1b78b0 for every file of this change (no `runtime/gpu` file changed since). The shared tree's other
  runtime files were those of a2193b9 (another session's `runtime/b4s/{loader.c,perf_android.c,recomp_bridge.cpp}`,
  committed meanwhile), so this libmain is a2193b9's runtime plus this change. Compare the arms within this one
  libmain.
- **Offline tests:** `tools/ndraw/test/run.sh` with `GAME_CODE`, from HEAD's tools and shim plus this change's two shim
  headers: all passed (frame memory 26 checks, marker, descriptor cache, cache guard, slot cache, run splitting in all
  modes, walk, rings, viewports 13,215 calls, LCUE 3,369 draws, the executor walk seeds 1-3). The shared tree's older
  copy of `test_frame_memory.cpp` fails 8 checks; that copy predates HEAD and is not this change's.
  `tools/bench/pm4_fast_test.cpp` (the switches header): all passed.
- Not tested off the phone: the decoder windows, the early preparation on PM4 buffers, the new lines.

## 7. Phone arms

Install an APK with `build/decode/libmain.so` (e.g. copy it to `build/app-native/jniLibs/arm64-v8a/` and
`build_apk.ps1 -Mode apk`). One session, apps closed, Do Not Disturb, each arm 120 s, alternating to spread the heat;
compare **cycles per draw** (µs/draw × the cap the bench prints) and the fast-interval fps.

```sh
b() { SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh "$@"; }
b dc-base   120 B4S_PRESET=kualitas
b dc-reuse  120 B4S_PRESET=kualitas B4S_PM4_STREAM_REUSE=1
b dc-early  120 B4S_PRESET=kualitas B4S_PM4_PREP_EARLY=1
b dc-both   120 B4S_PRESET=kualitas B4S_PM4_STREAM_REUSE=1 B4S_PM4_PREP_EARLY=1
b dc-base2  120 B4S_PRESET=kualitas
b dc-both2  120 B4S_PRESET=kualitas B4S_PM4_STREAM_REUSE=1 B4S_PM4_PREP_EARLY=1
# 7, the verified breakdown (wall-time parts; fps not comparable):
b dc-sec    120 B4S_PRESET=kualitas BB_SECTIONS=1
# 8, simpleperf over 20 s of the default:
PROFILE=1 SERIAL=<ip:port> COOL=40 bash tools/phone/battle_bench.sh dc-prof 120 B4S_PRESET=kualitas
# the fps target:
b dc-sb-base 120 B4S_PRESET=seimbang
b dc-sb-both 120 B4S_PRESET=seimbang B4S_PM4_STREAM_REUSE=1 B4S_PM4_PREP_EARLY=1
# 9-10, the water question (no touches; GPU time per pass, not fps):
b dc-kq-gp  120 B4S_PRESET=kualitas BB_GPU_PROFILE=2
b dc-sb-gp  120 B4S_PRESET=seimbang BB_GPU_PROFILE=2
```

**Read:**
- `Frame stats`: µs/draw, idle; the `PM4 draws:` line: the prepared reasons (before/after early), stream copies reused
  per frame, and "waiting runnable for one" ms/frame; `Draw preparation (B4S_PM4_PREP_EARLY)`: % not ready (< 10 %
  wanted), lanes; the thread table: bb:Copy0/1 and bb:DrawPrep on big cores.
- Screenshots (prep.png, battle.png) identical to dc-base; no vertex or constant glitches in motion.
- dc-sec: `Sections (GPU command thread, us per draw, inclusive)` with "select" replaces §2's inferred table.
- dc-prof: `simpleperf report -i build/perf-app-dc-prof.data --comms shadPS4:GpuComm --symdir build/decode/symdir
  --children --sort symbol`.
- battle.png of every arm must show the player standing at the start: a fight means input reached the game, and the
  run is not comparable (§5).

**Keep a flag** when its arms show ≥ 1.5k fewer cycles/draw than the bases in both rounds, the same pictures, and no new
stalls. Then a default only after a longer play session (performance-plan.md rules).

## 8. Files

- `runtime/gpu/shim/bbport_pm4_fast.h`: `StreamReuse()`, `PrepEarly()`, their start-up lines.
- `runtime/gpu/shim/bbport_sections.h`: raw-counter timing, the thread-pointer check, `select`.
- `runtime/gpu/shadps4/video_core/amdgpu/liverpool.cpp`: `KeepsStreamReuse`, the window breaks.
- `runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.h`: `SetStreamReuse`, `BreakStreamReuse`, counter.
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.{h,cpp}`: the draw's window, `CountPm4Draw` /
  `ReportPm4` (the "PM4 draws" line, schedstat), the select section, the sections printers.
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_draw_prep.cpp`: early mode and worker key hashes with
  `B4S_PM4_PREP_EARLY`.
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp`, `vk_draw_pipe.h`: the sections clock.
- This file.
