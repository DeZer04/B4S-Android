# CPU per draw: ranking, three switches, phone arms (2026-12-07, agent CPUDRAW, offline)

**Question.** On weak phones the CPU side sets the frame rate. The GPU command thread (`shadPS4:GpuComm`) costs
~14-16 µs a draw on the Poco X6 (Cortex-A78) and 33-50 µs on a Helio G99 (2x A76 + 6x A55); a battle has
1,000-1,600 draws. Which cuts of CPU per draw (or of PM4-path draws) give the most for the least risk, and what can
be switched on and measured now?

**Status.** Three switches and the stats that measure them are built into one libmain (below, 0 warnings); all
default to the current behaviour. Nothing here has run on a phone. The ranking's first item is an existing switch
whose phone data (dev23) is already strong.

"Measured" = phone logs (`build/phone-logs/2026120[67]-*`, not in git); "verified" = read in our code;
"inferred" = estimated.

## 1. What the logs already say

### 1.1 `B4S_PM4_STREAM_REUSE=1` (DECODE, gpu-thread-cost.md §4.1): the one clean pair (measured)

Osaka battle start, Kasuga route (1,208 draws/frame), 30 fps cap, all three at a 1,901 MHz big-core cap, same
dev23 libmain. Only these three t23 runs measured the battle (input-path.md §2: t23-early, -both, -base2 measured the
出陣 screen).

| | t23-base | t23-reuse | t23-both2 (reuse + PREP_EARLY) |
|---|---|---|---|
| GPU thread µs/draw (Frame stats, last 12 battle lines) | 14.89 | **12.22** | 11.65 |
| cycles/draw (µs × cap) | 28.3k | **23.2k (−18 %)** | 22.6k |
| GPU thread on a CPU, ms/frame (`PM4 draws` schedstat) | 17.7-18.8 | **13.7-14.9** | 14.0-14.5 |
| recorder "commands" ms/frame (`Submit:` line, wall) | 10.2-13.5 | **8.0-9.3** | 8.1-10.6 |
| GpuComm / VkRecorder / bb:Copy0 / bb:Copy1, % of a core | 65 / 44 / 15 / 15 | 54 / 39 / 7 / <5 | 49 / 36 / 6 / <5 |
| all threads, % of a core | 346 | 313 | 299 |
| fps (lowest, samples < 18) | 29.4 (15.5, 5) | 29.8 (17.9, 1) | 27.6 (12.0, 16) |

- Reuse binds **11,660 of ~16,130 stream copies a frame** from an earlier copy (72 %, 11.2 MB/frame not copied);
  4,450 copies are still made, in 20 windows a frame.
- t23-both2's 16 slow samples are the background, not the switch: its slow intervals had system_server at 1.1 cores,
  kswapd, Instagram/Telegram and 18 lmkd kills (sysstat summary).
- PREP_EARLY adds nothing on the X6 here: prepared state is used for 98-100 % of the PM4 draws without it
  ("worker not there yet" 0-1.6 %); d24-early vs d24-base differed only by the clock cap.
- The fps column is at the 30 fps cap, where the X6 is not CPU-bound on this route. The gain is CPU: −3.5 to −4.5 ms
  a frame on the GPU thread, about −0.35 to −0.45 of a core over all threads.

### 1.2 Where the 14 µs go after that (measured, t23-sec, `BB_SECTIONS=1`, no reuse, 2,054 MHz)

Inclusive wall µs/draw: draw 11.4 (bind 5.6 = buffers 3.6 [stream copy 2.5, of it guest copy 1.9] + textures 1.5;
vertex 1.66; descriptors 0.66; dynamic 0.57; begin render 0.55; kick 0.74; emit vertex 0.35; render state 0.3;
index 0.25), select 1.8, decode outside the draws ~1. Reuse removes most of "stream copy". What is left is spread
over a dozen parts of 0.3-1.8 µs, each already memoised (texture sets 98.8 % hits, render state 94 %, access memo,
vertex/index bind caches).

### 1.3 Other threads (measured)

- **Recorder** (`bb:VkRecorder`, ~40-46 %): ~8-11 µs of wall time a draw. Per draw it records push constants, a
  push-descriptor set, `vkCmdSetVertexInputEXT` (**1,208 recorded, 0 skipped a frame**: `BB_REC_DEDUP` is off),
  two GPU breadcrumb markers (`vkCmdWriteBufferMarkerAMD`, ~2,400 a frame; on a tiler each is an event write
  replayed per bin), dynamic state, the draw.
- **Job threads** (4x ~13 %): the 2026-12-02 profile has their time in game code (JIT, now recompiled), futex waits
  and stdio, no yield loop. Nothing points at a spin. The new line counts guest yields to settle it.
- **Draw preparation** (4x 11-12 %): SCHED_IDLE workers; they only take idle time. The X6 lets nobody pin threads
  after ~8 s (thread-budget.md §2), so "helpers on the little cores" does not happen there.
- **nDraw native (`=mesh`)**: 14.0-15.0 µs/draw vs 15.8-16.8 for PM4 without reuse (d20, q19: −8-10 %, the older
  1,568-draw route). PM4 with reuse (23.2k cycles/draw on the 1,208-draw route) is already below mesh (29-30k there);
  the routes differ, so this is indicative, and mesh still has the first-battle slot-shader hitch.

## 2. Ranking

Gain = GPU command thread on the X6 unless marked; G99 ≈ 2.5-3x the µs (inferred from 33-50 vs 14-16 µs/draw).

| # | Cut | Gain | Risk | State | Action |
|---|---|---|---|---|---|
| 1 | **`B4S_PM4_STREAM_REUSE=1` as the default** | **−2.7 µs/draw (−18 % cycles), −3.5 to −4.5 ms/frame; copy threads −50 %; recorder −2 to −3 ms/frame** (measured) | low: exact by construction (packet whitelist, windows end at any memory-writing packet, GPU-written bindings, submissions); no glitch seen in 2 battle runs | existing switch, off | arms R1 below, then the owner's look; flip the default (one line in `bbport_pm4_fast.h`) |
| 2 | **`B4S_STREAM_REUSE_SLOTS=2048`** (new): a larger reuse memo with a better slot hash | ~−0.2 to −0.4 µs/draw if the host model holds (§3.1: the old slot function crowds 256-byte-aligned ranges into few slots; 256 → 2,048 slots made ~30 % fewer copies there); the new counter says how many of the 4,450 copies a frame are re-copies | very low: same rule, same windows; only hit rate | **new, off** | R1; if "lost to another range" is > ~500/frame at 256 and ~0 at 2048, default with #1 |
| 3 | **Recorder per draw: `BB_REC_DEDUP=1` + `B4S_CRUMB_EVERY=16`** (crumbs new) | recorder: −1,208 → fewer `vkCmdSetVertexInputEXT`, −2,400 → ~150 marker calls a frame (inferred −1 to −2 ms/frame of recorder wall); GPU: fewer per-bin event writes | low-medium: DEDUP keys on the dynamic-state epoch (never isolated on a phone: watch for wrong-pass glitches); CRUMB_EVERY only coarsens hang reports to a group of 16 | DEDUP existing, CRUMB new; both off | R1/R2; matters most where the recorder shares two fast cores with GpuComm (G99) |
| 4 | Threads on 2+6 phones: `B4S_THREAD_BUDGET=1`, `BB_PREP_WORKERS=2`, `B4S_RECORDER_SPIN_US=0` | G99: fewer threads queued for the two A76; nothing on the X6 (no affinity after 8 s) | low | existing, off | tester env.txt (§5); the new line's "waiting" column shows it |
| 5 | `B4S_PM4_PREP_EARLY=1` | ~0 on the X6 (prepared 98-100 % already); maybe on the G99 if "worker not there yet" is high there | low | existing, off | only if a G99 log shows > 5 % "not there yet" |
| 6 | nDraw native `=mesh` as default | below PM4+reuse on CPU (§1.3) | medium-high (slot hitch, past crashes, cache poisoning) | off | not now |
| 7 | Skip draws without a primitive | ~12 µs per skipped draw | medium: pending clears and frame-boundary detection ride on draws | **counter only (new)** | decide from the `PM4 draws` line |
| 8 | Dynamic-state memo, push-constant / push-descriptor dedup | ≤ 0.3-0.5 µs/draw; dedup hit rate low on PM4 (user data pointers change every draw) | medium-high: host passes record into the same command buffer and not all bump the epoch | not done | after #1-#3 |
| 9 | JobThread spin, HLE yield → futex | unknown; no evidence of spinning | — | **counter only (new)** | the `CPU per frame` line's "guest yields/frame" |

## 3. What this round built

### 3.1 `B4S_STREAM_REUSE_SLOTS=N` (default 256: unchanged)

- **What:** the stream-reuse memo (`BufferCache::stream_reuse_memo`, used by `B4S_PM4_STREAM_REUSE` and by `=mesh`
  native runs) takes N slots, a power of two up to 8192. 256 keeps the original table and slot function; a larger
  table hashes the range multiplicatively (2048 slots = 80 KB).
- **Why exact:** a hit still needs the same address, size, window epoch and submission tick. The table size only
  decides how often a live copy is pushed out of its slot by another range of the same window, which made the later
  binding copy again.
- **Why it may matter (verified by reading, host model):** the old slot function `((a >> 4) ^ (a >> 13) ^ (size << 3))
  % 256` takes its low four bits only from address bits 13-16 and the size for 256-byte-aligned ranges, so the ranges
  of one window crowd into few slots. A host model (`tools/bench/stream_reuse_slots_test.cpp`, run on rn4qsla:
  200 windows of 60 draws x 13 bindings, 72 % of the bindings repeat an earlier range, new ranges 256-byte aligned
  from a ring) gives:

  | slots | copies made | reused | made again after losing the slot |
  |---|---|---|---|
  | 256 (old function) | 63,159 | 59.5 % | 30,510 |
  | 1,024 | 44,438 | 71.5 % | 2,345 |
  | 2,048 | 43,949 | 71.8 % | 1,068 |
  | 4,096 | 43,683 | 72.0 % | 409 |

  The game's real alignment and repeat pattern decide the phone number; the counter below measures it. If the model
  holds, 2,048 slots make ~30 % fewer copies than 256 (inferred: up to ~1.5 copies and ~0.2-0.4 µs less a draw).
- **Counter:** the store path counts a slot that still held a live copy of the same window for another range.
- **Stats:** the `PM4 draws:` line (every 5 s, `BB_FRAME_STATS=1`), with reuse on: `…, N/frame of a window's copies
  lost to another range in the memo's slot (B4S_STREAM_REUSE_SLOTS=256)`. The `=mesh` path's own line does not show
  it.

### 3.2 `B4S_CRUMB_EVERY=N` (default 1: unchanged)

- **What:** draws and dispatches recorded with `Scheduler::RecordCrumb` get their GPU breadcrumb markers in groups of
  N: one before the group's first command, one after its last. Every command is still noted on the GPU thread.
  Passes recorded with `Breadcrumbs::Scope` keep both markers.
- **Hang reports:** with N > 1 the report says the stuck command is the group's first or one of the N−1 after it, and
  prints them as "candidate". For hunting a hang, run with the default (the app's after-a-stall run sets
  `BB_BREADCRUMBS=1`, which keeps N = 1 unless env.txt says otherwise).
- **Stats:** the `PM4 draws:` line: `GPU breadcrumb markers N/frame (B4S_CRUMB_EVERY=k)` (~2,400 at k = 1 in battle;
  ~150 expected at 16). The recorder's time is in the `Submit:` line (`recording thread: commands … ms`) and in the
  new line below.

### 3.3 Measurement: the `CPU per frame` line and two counters

- **`CPU per frame (B4S_CPU_STATS, …)`** every 5 s from a thread of its own (`bb:CpuStats`, nice 10; it reads
  `/proc/self/task/*/schedstat`, never on the GPU thread). On with `BB_FRAME_STATS=1`; `B4S_CPU_STATS=0/1`
  overrides. Per group: threads with CPU time, **ms on a CPU + ms runnable but waiting for one, per presented frame**,
  and for the renderer groups **µs per draw** (format; the numbers are made up):

  `CPU per frame (B4S_CPU_STATS, 5.0 s, 30.0 fps, 1208 draws/frame; ms on a CPU + ms waiting for one): GPU command
  thread 1x 14.9 + 0.6 (12.33 us/draw); recorder 1x …; copies 2x …; draw prep 5x …; game main …; game jobs …; game
  render …; sound …; other …; all 103.5 + 6.1 (3.11 cores busy, 0.18 waiting); renderer threads 26.0 us/draw; guest
  yields 0/frame`

  "waiting" is the number that matters on two-fast-core phones (GpuComm runnable while the A76s are taken).
  "game main" is `SDLThread`; the three AudioOut feeders carry that name too (~0.75 % each) unless
  `B4S_THREAD_BUDGET`/`B4S_AUDIO_LEAN` name them.
- **Guest yields:** `scePthreadYield` and the `sched_yield` import (pcport `runtime_thread.c`, `runtime_kernel.c`) count
  into `b4s_guest_yield_count()`; the line prints them per frame.
- **Draws without a primitive:** the `PM4 draws:` line counts PM4 draws with 0 indices/vertices or 0 instances
  (they pay the whole bind path).

## 4. Build

- **libmain:** `build/cpudraw/libmain.so`, md5 `f7a1927321f694a7f6662540ac06df64`, sha256
  `dc935540232fb3dee3804ac11483157314b91eaca6708eeae63066e923b0299c` (20,380,504 bytes), NDK r28c on rn4qsla, 0
  warnings.
- **Base:** HEAD `04913e2` (runtime as committed: `git archive`) plus this change only (the patch in §7's files; the
  shared working tree's other uncommitted edits were left out). Built with the hotfix pattern
  (`b4sps4_cpudraw_build.sh`, workspace `~/ag/cpudraw`, `flock -x /home/worklabs/ag/b4s-ps4.buildlock`); the shared
  tree on rn4qsla was restored (and a guard script confirmed it: "already restored").
- **Defaults:** every switch here is off; with them off the only change is the two stats lines' new fields and the
  `bb:CpuStats` thread when `BB_FRAME_STATS=1` (one directory scan every 5 s on a nice-10 thread; `B4S_CPU_STATS=0`
  removes it). Compare arms within this libmain.
- **Not tested off the phone:** the switches have no host test (the slot function and group rule are a few lines;
  the arms' counters check them).

## 5. Phone arms (Poco X6; the main session runs them)

APK from this libmain (copy it to `build/app-native/jniLibs/arm64-v8a/libmain.so`, then
`powershell -File tools\app\build_apk.ps1 -Mode apk`). Apps closed, Do Not Disturb, each arm 120 s, **alternating
order** (the phone warms over a session). Compare cycles/draw (µs/draw × the cap the bench prints) and the new line,
not only fps.

```sh
b() { SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh "$@"; }
K="B4S_PRESET=kualitas"
L="B4S_PM4_STREAM_REUSE=1 B4S_STREAM_REUSE_SLOTS=2048"
R="BB_REC_DEDUP=1 B4S_CRUMB_EVERY=16"
# R1: Kualitas, 30 fps cap (CPU per draw; the GPU thread is not the fps limit here)
b cd-base    120 $K
b cd-reuse   120 $K B4S_PM4_STREAM_REUSE=1
b cd-slots   120 $K $L
b cd-lean    120 $K $L $R
b cd-lean2   120 $K $L $R
b cd-slots2  120 $K $L
b cd-reuse2  120 $K B4S_PM4_STREAM_REUSE=1
b cd-base2   120 $K
# R2: Super Ringan at a 60 fps limit (~38 fps, GPU thread idle ~22 %: where CPU cuts can show as fps)
S="B4S_PRESET=superringan B4S_FPS_LIMIT=60"
b cd-sr-base  120 $S
b cd-sr-lean  120 $S $L $R
b cd-sr-lean2 120 $S $L $R
b cd-sr-base2 120 $S
# R3 (optional): the per-part breakdown with reuse, and a profile of the lean arm
b cd-sec      120 $K $L BB_SECTIONS=1
PROFILE=1 SERIAL=<ip:port> COOL=40 bash tools/phone/battle_bench.sh cd-prof 120 $K $L $R
```

**Read in each arm's game.log:**
- `Frame stats`: GPU thread µs/draw, idle.
- `PM4 draws:` reuse counts; **"lost to another range"** (cd-reuse: at 256 slots; cd-slots: at 2048: should fall
  to near 0, and "made in windows" by the same amount); GPU thread on a CPU / waiting ms per frame; draws without a
  primitive; breadcrumb markers per frame (cd-lean: ~1/16 of the others).
- `Submit:`: `recording thread: commands … ms`, `vertex inputs recorded …, skipped …` (cd-lean: skipped > 0).
- `CPU per frame`: GPU command thread, recorder, copies µs/draw; "all … cores busy"; guest yields/frame.
- battle.png: the player standing at the start (a fight means input reached the game; the arm does not count);
  prep.png and battle.png identical to cd-base; no flicker, missing or stretched geometry in motion (watch the
  preparation screen and grass for cd-lean: `BB_REC_DEDUP`).

**Decide:**
- **#1 default** when cd-reuse/-reuse2 show ≥ 1.5k fewer cycles/draw than cd-base/-base2 (dev23 showed 5.1k), the
  same pictures, no new stalls; then the owner's look (performance-plan.md rules).
- **#2 with it** when cd-slots shows a further drop in copies made and in µs/draw; else leave 256.
- **#3:** keep `BB_REC_DEDUP` if the recorder's commands ms/frame drops and pictures match; `B4S_CRUMB_EVERY=16` if
  the recorder or cd-sr fps gains (hang reports stay usable with it).
- R2 decides whether the CPU cuts show as fps on the X6 at all (they are expected to matter more on the G99).

## 6. For a G99 (or other two-fast-core) tester

With an APK from this libmain, `/sdcard/B4S/env.txt`:

```
B4S_CPU_STATS=1
B4S_GPU_STATS=1
B4S_PM4_STREAM_REUSE=1
B4S_STREAM_REUSE_SLOTS=2048
BB_REC_DEDUP=1
B4S_CRUMB_EVERY=16
```

and a second session with `B4S_THREAD_BUDGET=1` and `B4S_RECORDER_SPIN_US=0` added. The `CPU per frame` line's
"waiting" ms for the GPU command thread and the recorder show whether the two A76 are the queue.

## 7. Files (this change)

- `runtime/gpu/shim/bbport_pm4_fast.h`: `StreamReuseSlots()`, its start-up line, the switch notes.
- `runtime/gpu/shim/bbport_cpu_stats.h` (new): the `CPU per frame` line.
- `runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.h`: the memo as a sized vector, its slot function,
  `evicted`, `StreamReuseSlotCount()`.
- `runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp`: one hunk in `ObtainBuffer`'s stream path (the
  eviction count). No residency code touched.
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_breadcrumbs.{h,cpp}`: `Every()`, `Wanted()`, `TakeMarks()`, the
  group report.
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.h`: `RecordCrumb`'s grouped markers.
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.{h,cpp}`: the `PM4 draws` fields, `BbCpuStats::Start()`.
- `runtime/pcport/runtime_thread.c`, `runtime_kernel.c`: the guest yield counter.
- `tools/bench/stream_reuse_slots_test.cpp` (new): the host model of §3.1 and the crumb rule.
- This file.
