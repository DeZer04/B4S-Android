# Thread budget and lean audio: fewer threads waiting for the four big cores (2026-12-06, agent THREADS, offline)

**Question:** on the Poco X6 (Snapdragon 7s Gen 2: cpu4-7 Cortex-A78 at up to 2.4 GHz, cpu0-3 Cortex-A55 at 1.96 GHz)
the battle's threads queue for the big cores. The `CPU contention` lines show 2.5-4.8 of the process's threads waiting
runnable on average, and the GPU command thread waits for a CPU ~25 % of its busy time (8-9 ms a frame;
gpu-thread-cost.md §1). Which threads must have the big cores, which can do with less, and how much does the sound
thread (`AudioOutThread`, ~25 % of a core) really need?

**Status:** built (libmain below, 0 warnings). The lean sound render is bit-exact on the host test. Nothing has run on
the phone yet. Both switches are off by default.

"Verified" = read in our code or a log; "inferred" = estimated, not checked to the end; "measured" = phone logs or the
host test.

## 1. Inventory: the threads in a battle

The thread table is from `20261206-pr-kualitas` and `s19-head` (bench `threads.txt`: % of one core, share of it last
seen on cpu4-7). The callers are from the 2026-12-02 profiles (`build/perf-app-20261202-*.data`). The current priority
is verified in code: the app's native threads inherit nice -4 from SDLThread (SDL sets `THREAD_PRIORITY_DISPLAY`).

| Thread (Linux name) | Created by | Role | CPU (battle) | On big cores | Priority / placement today | Budget role |
|---|---|---|---|---|---|---|
| `shadPS4:GpuComm` | renderer (`Liverpool::Process`) | PM4 decode + `Rasterizer::Draw`: **the limit** | 82-84 % | 98-100 % | -4; kept on cpu4-7 (only in the first seconds, see §2) | GPU path |
| `bb:VkRecorder` | `Scheduler` (1 thread, `BB_VK_RECORD_THREADS`) | Vulkan recording + async submit | 55-58 % | 71-93 % | -4, kept on big | GPU path |
| `SDLThread` (hook name `main`) | SDL | the game's main thread (update, submissions) | 45-52 % | 92 % | -4, kept on big | game main |
| `AudioOutThread` | game | Ngs2 `SystemRender` (mix, ATRAC9, game effects) + `sceAudioOutOutput` | 24-26 % | 92-98 % | **-10** (`B4S_AUDIO_NICE`) | sound |
| `JobThread` ×5 (4 busy) | game | the game's job system | 15 % each | 81-97 % | -4 | other named |
| `bb:Copy0`, `bb:Copy1` | `BbCopy::Pool` (a quarter of the hardware threads its creating thread may use) | guest-to-host copies; fences and labels wait for them | 15-17 % each (PoolSmallCopies default) | 78-90 % | -4 | GPU path |
| `bb:DrawPrep0-3` + `bb:DrawScan` | `DrawPreparation` (`BB_PREP_WORKERS`, default half the hardware threads = 4) | speculative draw preparation | 11-13 % each, scan ~0.6 % | 80-100 % | **SCHED_IDLE** (`BbThreads::MakeBackground`) | helpers |
| `renderingSub` ×4 (2 busy), `rendering` | game | render workers, render thread | 8-11 % each; ~0.7 % | 82-99 % | -4; `rendering` kept on big | other named; `rendering` too |
| `bb:Present`, `shadPS4:Present` | VideoOut driver | swap/present, vblank | ~1.5-2 %, ~0.5 % | | -4 | GPU path |
| `bb:GpuSignals`, `shadPS4:GpuSche` | rasterizer, scheduler | GPU completion → label writes; priority pending ops | small | | -4 | GPU path |
| `sSound::UpdateThread` | game | sound logic, VoiceControl | 1-1.5 % | | -10 | sound |
| 3 AudioOut feeders (named **`SDLThread`**: inherited) | `runtime_audio.c` (`pthread_create` per port 0, 1, 8) | ring → SDL stream, every 4 ms | ~0.75 % each (~750 wakes/s together) | | -4 (SDL's TIME_CRITICAL does nothing on Android) | sound once named `bb:AudioFeed<port>` |
| `AudioTrack`, `SDLAudioP15` | Android, SDL | AAudio callback, SDL device thread | 1.4-1.5 %, 0.3 % | 12-44 % | system | unnamed |
| `PtrUpdateThread`, `CollisionMoveThread`, `SubThread`, `MtThread`, `CommandCacheUpdateThread`, `update GLSL/GLSS/REC` | game | gameplay side threads | 0.1-0.8 % | | -4 | other named |
| `Resource Loader`, `readAsyncThread` ×3, `decodeProc` ×3, `sSound::LoadThread`, `uMovie soundDecodeThread` | game (PS4 priorities 679-700: as high as the job threads) | loading, streaming, decoding | bursts (decodeProc 11 % each during movies) | | -4 | other named (left alone on purpose) |
| `DelayJobThread` ×6, `Storage access thread`, `Trophy register context thread` | game (DelayJob at PS4 priority 730: the game's lowest) | deferred jobs, save data, trophies | ~0 | | -4 | background |
| `shadPS4:PipelineCacheIO`, `bb:Warmup0`, `bb:kernel_service`, `bb:Uffd` (opt-in), `AvDecoder`, `bb:FrameGap`, `bbFreeCheck`, `B4S:recomp` reporter | renderer, runtime | file I/O, start-up warm-up, services, watchdogs | ~0 in battle | | -4 | PipelineCacheIO, bbFreeCheck, B4S:recomp: background; the rest other named (warm-up would only take longer on slow cores) |
| `b4s:perf`, `b4s:headroom` (opt-in) | `perf_android.c`, `mem_pressure.c` | 1 Hz monitor (stats every 5 s), memory headroom | ~0.1 % | | -4; headroom at nice 19 on the little cores | background (by name) |
| `RenderThread`, `io.github.dezer04.b4s:game`, `Thread-N`, `binder:*` | Java/Android | UI, input, binder | 1-5 % | | system | unnamed |

**Sum on the big cores (inferred):** the threads at -4 or above want ~3.4 cores: GpuComm 0.84, recorder 0.58, main
0.52, sound 0.26, copies 0.34, jobs 0.6 and render subs 0.22. The SCHED_IDLE helpers add 0.48, and system work
(surfaceflinger, composer, audio HAL) about 0.6 more. The sysstat summary of `s19-head` shows the big cores 3.73 busy
of 4 in the fast intervals, and the little cores 3.34 busy too.

## 2. What the logs say about placement and priority (verified)

- **HyperOS refuses `sched_setaffinity` to the app a few seconds after start (EPERM).**
  - Every 12-06 log shows the same sequence: `'shadPS4:GpuComm' kept on the big cores` and `'bb:VkRecorder' kept`
    in the first seconds, then from `'main'` on (~8 s in, after the 6 s warm-up) every placement gets `Operation not
    permitted`. The owner's session `owner-2037` was refused from the first call.
  - `setpriority` keeps working all session (the sound threads get their nice -10 later), so this is not SELinux. It
    is a vendor check on affinity only (inferred: HyperOS game management).
  - **So nDraw's little-core helpers (`B4S_NDRAW_PREP_CORES=little`) do not take effect on the X6.** In the mesh runs
    (`d20-mesh1/2`, `q19-mesh`) the log says "helpers on the slowest cores", yet the thread table puts `bb:DrawPrep*`
    on the big cores 83-100 % of the time. `DrawPreparation::PlaceHelper` ignores the return value of
    `sched_setaffinity`. That file is nDraw's: reported here, not changed.
  - Any plan that pins threads therefore works only on phones that allow it. On the X6, the nice values and the pool
    sizes are what take effect.
- **The waiting count includes threads that are meant to wait.** The top waiters in many `CPU contention` lines are
  the four `bb:DrawPrep` workers (12 % each). They are SCHED_IDLE: they run in the big cores' gaps and are preempted at
  once by any normal thread. About 0.5 of the 2.5-4.8 waiting threads is that. The new role split (§4) separates them.
- **`B4S_CRIT_NICE=-10` (q19-nice, s19-nice: 26.3 vs 26.2-26.1 fps) raised everything on the frame path at once.** It
  covered the GPU command thread, the recorder, main, rendering, the job threads, the copies and the draw preparation.
  Their order relative to each other stayed the same. This round gives them different priorities instead (§3).
- **The copy pool's size depends on which thread creates it.** `BbThreads::Available()` reads the affinity of the
  creating thread. With 8 CPUs it gives 2 threads; created from a thread pinned to cpu4-7 it would give 1. The budget
  sets the size explicitly.
- **The AudioOut feeders inherited the name `SDLThread`.** The thread tables mixed them with the game's main thread
  (three extra `SDLThread` rows at ~0.33 % in the profiles). With either switch on they are named `bb:AudioFeed<port>`.
- **Side fix:** the contention monitor read each thread's name only once, when it first saw the thread. A new thread
  first carries the name it inherited (`SDLThread`, `Thread-6`) until it names itself. Names are now read again every
  window.

## 3. The plan: `B4S_THREAD_BUDGET=1` (default off; `runtime/b4s/thread_placement.c`)

**Roles.** Every thread that names itself through `b4s_thread_placed()` gets a role from its name. The role is kept with
its tid, whether the budget is on or not.

| Role | Default names (`*` = prefix) | Budget action |
|---|---|---|
| GPU path | `shadPS4:GpuComm`, `bb:VkRecorder*`, `bb:Copy*`, `bb:Present`, `shadPS4:Present`, `bb:GpuSignals`, `shadPS4:GpuSche`, `bb:TexBind`, `bb:DrawRec` (`B4S_BUDGET_GPU` replaces the list) | nice `B4S_BUDGET_NICE_GPU` (default **-8**, Android's URGENT_DISPLAY); kept on the fast cores like `B4S_BIG_THREADS` (EPERM on the X6 after the start) |
| game main | `main` (the hook name of SDLThread) | nice `B4S_BUDGET_NICE_MAIN` (default 0: unchanged); on the fast cores as before |
| sound | `B4S_AUDIO_THREADS` (AudioOutThread, sSound::Update*) + `bb:AudioFeed*` | unchanged: `B4S_AUDIO_NICE` (-10), now also for the named feeders |
| helpers | `bb:DrawPrep*`, `bb:DrawScan` | policy unchanged (SCHED_IDLE); fewer of them when tight |
| background | `DelayJobThread`, `Trophy registe*`, `Storage access*`, `shadPS4:Pipelin*`, `bbFreeCheck`, `bb:pgo`, `B4S:recomp`, `b4s:perf`, `b4s:headroom`, `bb:TuTrace` (`B4S_BUDGET_BG`) | nice `B4S_BUDGET_NICE_BG` (default 10); asked onto the slow cores |
| other named | everything else that names itself (jobs, render subs, loaders, ...) | unchanged |
| unnamed | Java, binder, Android's and SDL's audio threads | unchanged |

**The cores.** Read at start from `cpuinfo_max_freq`, with no device list:
- fast cores: within 85 % of the fastest, as `B4S_BIG_THREADS` uses;
- slow cores: the slowest cluster.

The plan is **tight** when all three hold:
- there are 4 fast cores or fewer;
- the slowest cluster runs at `B4S_BUDGET_SLOW_MHZ` (default 2200) MHz or less, i.e. efficiency-class cores;
- there are slow cores at all.

Examples:
- **X6:** 4 fast cores at 2.4 GHz and 4 slow ones at 1.96 GHz: tight.
- **X7 Pro:** 1 + 3 fast cores and 4 slow ones at 2.1 GHz: tight.
- **8 Elite:** 2 fast cores, and its second cluster runs at 3.5 GHz: not tight.
- **Single-cluster phones:** not tight.

**Pools when tight.** These are written into the environment from `SDL_main` before the GPU starts, only when the
pool's own variable is unset. A negative value keeps the pool's default.
- `BB_PREP_WORKERS` = `B4S_BUDGET_PREP`, default **2** (today 4). The workers are SCHED_IDLE and only soak the big
  cores' gaps. With ~0.8 big core idle on average, two can take most of them. There are half as many speculative
  threads to preempt, and the involuntary switches that land on the frame threads drop too (inferred). The risk is
  that more draws find their prepared state not ready: the arms check that.
- `BB_COPY_THREADS` = `B4S_BUDGET_COPY`, default fast/2 within 1..2 (**2** on the X6, as today). The value is now set
  explicitly and no longer depends on the creating thread.
- The nDraw files are not changed. The worker count goes through the existing `BB_PREP_WORKERS` variable that
  `vk_draw_prep.cpp` already reads.

**Why the GPU path goes above the game's threads.** The battle is bound by the GPU command thread: it uses 16-19 µs a
draw and is idle only 2-7 % of the time in the fast intervals. The main thread waits on its labels (asleep since
B4S_LABEL_SLEEP), and the copies and the recorder gate its fences. The job and render-sub threads feed main, not
the GPU command thread. Main stays at -4 by default so that main and its job threads keep the same order as before.
Raising main as well is an arm (`B4S_BUDGET_NICE_MAIN=-8`).

**Log lines:**
- at start: `thread budget (B4S_THREAD_BUDGET=1): 8 cores, fast 4 (cpus 4-7, 2400 MHz), slow 4 (cpus 0-3, 1958 MHz):
  tight ...; GPU path (...) at nice -8 ...; helpers ... BB_PREP_WORKERS=2, guest copies BB_COPY_THREADS=2; background
  ...`;
- one line per thread re-prioritised: `'shadPS4:GpuComm' at nice -8 (thread budget: GPU path)`;
- 20 s later: `thread budget applied: nice -8 on N GPU-path threads, 10 on M background threads (k refused);
  fast-core placement a kept, b refused ...; slow cores for background c, refused d: Operation not permitted; ...`.

With the budget off, one line gives the cores: `thread budget off (...); 8 cores: fast 4 ..., slow 4 ...`.

## 4. The `CPU contention` line, split by role (`runtime/b4s/mem_pressure.c`, budget or not)

The line now ends with each role's cores waiting runnable / running, and the wait as a share of its busy time (running
+ waiting):

```
CPU contention (5.0 s): threads waiting runnable for a CPU 2.84 on average (...): SDLThread 25%, ...; context switches ...;
  CPUs busy n/a (...); by role, cores waiting/running (wait share of busy): GPU path 0.52/1.62 (24%), game main 0.25/0.50 (33%),
  other named 0.95/0.85 (53%), sound 0.18/0.26 (41%), helpers 0.48/0.47 (51%), background 0.00/0.01 (2%), unnamed 0.10/0.25 (29%)
```

(The numbers above are illustrative, not measured.) **GPU path's share is the number the budget must lower.** It
should be around today's ~25 % (gpu-thread-cost.md §1) with the budget off. The helpers' share may rise and does not
matter: they are idle-priority by design.

## 5. Sound: what AudioOutThread spends its quarter core on, and `B4S_AUDIO_LEAN=1`

**Profile (measured, `perf-app-20261202-gpuprof.data`, DWARF call graphs, 4,203 AudioOutThread samples in 20 s = 21 %
of a core).** The game's effect callbacks still ran under FEX in this profile. Self time:

| What | Share of AudioOutThread | Notes |
|---|---|---|
| `__memset_aarch64` | 15.3 % | callers: the render's input clears (`v->in`, every playing voice), the output clears before each voice runs, the effect's unused-channel clears (8 unrolled sites); about half without a caller in the unwind |
| `__memcpy_aarch64_simd` | 10.4 % | ~46 %: the submixer/mastering `in → out` copy (8 channels × 1 KiB each) |
| LibAtrac9 (`RunImdct`, `ReadHuffmanValue`, `UnpackFrame`, `DequantizeSpectra`, `PeekInt`, `Decode`, ...) | ~14-16 % | includes `InitHuffmanCodebook`/`CreateGradient`: `InitDecoder` regenerates the library's global tables for every new decoder (each stream block) |
| the mix loops (`libmain+a3e3d8`, `a3f740`, ...: sampler interpolation, sends) | ~15-20 % | |
| game effect code (FEX JIT `unknown[...]`, `b4s_guest_call`) | ~6-10 % | native since the recompiled module |
| `clock_gettime`, `pthread_mutex_lock`, `__aarch64_ldadd4_rel` | ~3.4 % | registry lock on every VoiceControl/GetState/GetStateFlags; effect callbacks call those too |
| the three feeders (`SDLThread` rows) | 3 × ~0.75 % of a core | 750 wakes/s |

`B4S_NGS2_STATS` (2026-12-02) gave the same picture: render 300-390 ms/s, with game effects 79-98, ATRAC9 27-55 and the
rest (mixing) 198-241. In battle 89-92 voices of 861 were playing, at 187 renders/s.

**Not found:** no busy wait. `sceAudioOutOutput` sleeps on an absolute clock outside the port lock, and NGS2 logging is
off unless `B4S_NGS2_LOG`. The resampling is linear interpolation: cheap per sample. The cost was in the memory work
around it.

**`B4S_AUDIO_LEAN=1` (default off; `runtime/pcport/runtime_ngs2_graph.c`, `runtime_audio.c`). Every change keeps the
output bit for bit:**
1. **Submix/mastering: buffers swapped instead of cleared and copied.** `out = in` is a pointer swap. The render
   already cleared the voice's input before the sends; the old output becomes the next render's input and is cleared
   then. The effect still gets its unused channels cleared.
2. **Samplers' input buffers are no longer cleared.** No code reads them.
3. **A PCM sampler's output is cleared only where it wrote nothing.** The sampler now returns how many frames it wrote,
   and only the tail and the channels it did not write are cleared. ATRAC9 voices keep the clear before decoding: their
   channel count can change mid-render.
4. **PCM16 at exactly the system rate converts whole runs.** With step 1.0 from a whole position the interpolation
   weight is 0. `a/32768·(1−0) + b/32768·0` equals `a/32768` exactly, a zero's sign included, with or without a fused
   multiply-add. So the samples up to the block's end convert in a run. `position` and `consumed` add up exactly below
   2^53; `consumed` goes one frame at a time when it carries a fraction from an earlier pitch.
5. **The render walks the voices that may be playing,** instead of reading all ~860 voices (~9 KiB apart) every
   render. A bit per voice is set at the three places a voice starts (Play, Resume, the autoplay A/B switch) and
   cleared when a lean render finds the voice stopped. A voice that is not playing keeps its last `level`: that value
   is read only when the voice is a patch target, which is never run and never a source. The order (rack, voice) is
   the same.
6. **Handle checks without the registry lock.** The registry only grows, and its count is now published with a
   release store. This covers every VoiceControl/GetState/GetStateFlags and the effect callbacks' calls.
7. **The start-time twin search walks the playing voices only.** It is Razz's pairing of mono voices started within
   50 ms, which scanned the whole rack per start. The first match in voice order is the same one.
8. **Feeders:** named `bb:AudioFeed<port>`, at the sound threads' nice. A feeder that found the device queue at its
   target sleeps `B4S_AUDIO_FEED_MS` (default 8) ms instead of 4. The device pulls 960 frames every 20 ms, and the
   target keeps two pulls plus a period queued. Below target it stays at 4 ms. The samples are the same; only when
   they move changes. **This is the one change that is not bit-identical in timing:** queue levels move. The stats
   line `queue below a device pull` (BB_AUDIO_STATS=1) watches it.

**Test (measured on rn4qsla, x86-64 clang -O3):**
- `tools/bench/ngs2_lean_test.sh` runs a scripted 6,000-render session twice and compares an FNV hash of every render
  buffer and, every 16 renders, every voice's GetState and flags.
- The session uses the game's graph: 3 sampler racks of 287 voices, submixers with effect callbacks that start and
  stop voices from inside the render, a wet rack, and two mastering voices into 2 and 8 channels. The voices play PCM16
  stereo and mono at the system rate and pitched, float at 44.1 kHz, one-shots ending mid-render, repeats, and a
  streaming voice running dry. The script also uses pauses and resumes, pitch changes, re-patching, channel-count
  changes and matrix sends.
- Result: `SAME: the lean render is bit-exact (2b71259cdf5049c6)`.
- Mutation check: breaking the tail clear, or the Resume bit, makes the hashes differ.
- Time per render on a battle-like mix (60 of 861 voices playing, two effect submixes, no ATRAC9): **101.5 µs → 59.7 µs
  (−41 %)**.

**Expected on the phone (inferred):**
- **AudioOutThread:** −3 to −6 points of a core, from ~24-26 % to ~19-22 %. Memset and memcpy were 26 % of it, the
  registry locks and the voice walk a few % more. ATRAC9 decoding and the game's effects stay.
- **Feeders:** about −1 point of a core and ~350 fewer wakes a second.
- **Not done:** ATRAC9 decoding (LibAtrac9 is upstream code, read-only here). Its per-decoder rebuild of the global
  tables is a candidate for a later round with a vendored copy. (2026-12-07: done without touching LibAtrac9, §10.)

## 6. Expected effect of the budget (inferred)

- **GPU path wait share** (§4): from ~25 % toward ~10-15 % in battle.
  - At nice -8 against -4 a GPU-path thread outweighs a job thread 2.4 to 1, and preempts it on wake-up.
  - If the GPU command thread loses half of its 8-9 ms a frame of runnable waiting, the CPU-bound fast intervals gain
    up to ~10 % (27-28 → ~30 fps, against the 30 fps cap).
  - The waiting moves to the job and render-sub threads. If main then waits on its jobs, the gain shrinks: the arms
    decide.
- **Fewer helpers:** two draw-preparation threads instead of four, so fewer runnable threads and preemptions. Watch
  `Draw preparation: N used, M not`: if the "not" share rises by more than ~5 points the default goes back to 3.
- **On the X6 the core placement mostly cannot apply** (EPERM). The plan's effect there is the nice values plus the
  pool sizes. On phones that allow affinity, the GPU path and main stay on the fast cores and the background threads
  move to the slow ones.
- **Risks:**
  - The main thread on a little core, if the scheduler moves it while the GPU path holds the big ones. The arm with
    main at -8 covers that.
  - Starved loaders: not touched (they stay at -4).
  - A warm-up that takes longer: not touched either.

## 7. Phone arms

The APK must carry this libmain: copy `build/threads/libmain.so` to `build/app-native/jniLibs/arm64-v8a/libmain.so`,
then run `tools\app\build_apk.ps1 -Mode apk`.

Before each run, check that the focused app is ours or none. The bench force-stops the game at the end. Each arm also
takes `B4S_PRESET=kualitas BB_FRAME_STATS=1 B4S_GPU_STATS=1`. Run the order twice (thermal drift; compare in cycles per
draw).

```
b() { SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh "$@"; }
K="B4S_PRESET=kualitas BB_FRAME_STATS=1 B4S_GPU_STATS=1"
b tb-base    120 $K
b tb-budget  120 $K B4S_THREAD_BUDGET=1
b tb-lean    120 $K B4S_AUDIO_LEAN=1 BB_AUDIO_STATS=1
b tb-both    120 $K B4S_THREAD_BUDGET=1 B4S_AUDIO_LEAN=1 BB_AUDIO_STATS=1
b tb-base2   120 $K
b tb-both2   120 $K B4S_THREAD_BUDGET=1 B4S_AUDIO_LEAN=1 BB_AUDIO_STATS=1
# what the budget's parts do:
b tb-tiers   120 $K B4S_THREAD_BUDGET=1 B4S_BUDGET_PREP=-1 B4S_BUDGET_COPY=-1   # nice values only, pools as today
b tb-pools   120 $K B4S_THREAD_BUDGET=1 B4S_BUDGET_NICE_GPU=0 B4S_BUDGET_NICE_BG=0  # pools only
b tb-main    120 $K B4S_THREAD_BUDGET=1 B4S_BUDGET_NICE_MAIN=-8
b tb-prep3   120 $K B4S_THREAD_BUDGET=1 B4S_BUDGET_PREP=3
# with DECODE's early preparation (its workers then adapt 1-2 lanes per buffer):
b tb-early   120 $K B4S_PM4_PREP_EARLY=1
b tb-earlybg 120 $K B4S_PM4_PREP_EARLY=1 B4S_THREAD_BUDGET=1
```

**What to read:**
- `game.log`:
  - the `thread budget` lines: the plan, the per-thread nice lines, and the "applied" line with what was refused;
  - `CPU contention ... by role`: the GPU path's wait share against tb-base;
  - `Frame stats`: µs/draw, the GPU thread's idle %, the "blocked: copy threads" %;
  - `PM4 draws`: the GPU thread's ms/frame "waiting runnable for one" (DECODE's schedstat field) and the prepared
    state's reasons ("worker not there yet");
  - `Draw preparation: N used, M not`.
- `threads.txt`:
  - `AudioOutThread` % (lean: expect ~19-22 % against ~24-26 %);
  - the `bb:AudioFeed*` rows;
  - `bb:DrawPrep*`: two rows with the budget.
- Lean arms, `Audio stats port N`: underruns and `queue below a device pull` no higher than in tb-base.
- **Listening (owner):** a lean session with sound on, covering title movie, menu, battle music, voices and hits.
  The output is bit-identical by test; this checks the feeder timing and anything the host test cannot cover (ATRAC9
  streams).

**Keep a switch when:**
- the budget: its arms give a lower GPU path wait share and a fps or µs/draw gain in both rounds, with no new stalls;
- lean: AudioOutThread drops with the same audio stats and nothing audible.

The defaults change only after a longer play session (performance-plan.md rules).

## 8. Files and build

- `runtime/b4s/thread_placement.c`:
  - roles (`b4s_thread_role`), the budget (`b4s_thread_budget_init`, `budget_apply`, `budget_report`);
  - the sound nice for the named feeders.
- `runtime/b4s/app_android.c`: `b4s_thread_budget_init()` before the loader. The adb binaries decide at their first
  named thread.
- `runtime/b4s/mem_pressure.c`: the role split in `CPU contention`, and names read again each window.
- `runtime/pcport/runtime_ngs2_graph.c`: `B4S_AUDIO_LEAN` render, active-voice bits, lock-free handle checks.
- `runtime/pcport/runtime_audio.c`: feeder names, `B4S_AUDIO_FEED_MS`.
- `tools/bench/ngs2_lean_test.c`, `.sh`: the bit-exact test and timing.
- Build: rn4qsla, agent `threads` (`~/ag/threads`; base 8f9b75d; merge script
  `C:/Users/user/b4sps4_merge_build_threads.sh`, the template with the name `threads`).
  - libmain sha256 `b6542e7dd7efaebe90fee48abc3a353e243c6bd178074214c31b9bbccd35f18f`, md5
    `740133591b7cf4799cf9bbb3b80862a1`, 0 warnings.
  - Copied to `build/threads/libmain.so`. It is built from the shared tree, so it includes the other agents' applied
    changes as of 23:12.

## 9. Core classes by `cpu_capacity`, and few fast cores (2026-12-07, agent CORECLASS, offline)

**The problem (verified in a tester's `game.log`, Infinix X6837, Helio G99 / MT6789: 2x Cortex-A76 at 2.2 GHz, 6x A55
at 2.0 GHz).** The log said `8 cores: fast 8 (cpus 0-7, 2200 MHz), slow 0` and `fast cores: 8 (cpus 0-7, ...)`. The
fast-core rule takes `cpuinfo_max_freq` within 85 % of the fastest, and 2.0/2.2 GHz is 91 %. So the in-order A55s
counted as fast, and the kept threads could run anywhere: nothing was placed. The Helio G85/G88/G96/G100, the
Dimensity 700 and the Snapdragon 4 Gen 2 have the same shape. The Snapdragon 732G (1.8/2.3 GHz = 78 %) and the X6
(1.96/2.4 GHz = 82 %) pass the rule only by their clocks.

**Core classes (`runtime/b4s/cpu_cores.c`, one helper for every caller).**
- The measure is `/sys/devices/system/cpu/cpuN/cpu_capacity`: the scheduler's per-core performance, work per clock
  times the top clock, 1024 for the largest core.
- It is used when it can be read for every CPU and the values are not all equal. Otherwise the code falls back to
  `cpuinfo_max_freq`, as before.
- Fast cores are those within 85 % of the largest. Slow cores are the slowest cluster.
- `B4S_CORE_CLASS=freq` uses the clock only, as before 2026-12-07. The default is `capacity`.
- The callers are the placement and the budget (`thread_placement.c`), the cluster whose clock the perf monitor logs
  (`perf_android.c`), and the `CPUs busy` big/little split and the headroom helper's cores (`mem_pressure.c`). Their
  logs now agree.
- One line at start gives the source, the capacities and the clocks per run of CPUs, and the sets:
  `cores: 8, classified by cpu_capacity: cpu_capacity cpus 0-5 448, 6-7 1024; top clock cpus 0-5 2000, 6-7 2200 MHz;
  fast (within 85 % of the largest) 2: cpus 6-7; slow (the slowest cluster) 6: cpus 0-5`.
- Other files that read `cpuinfo_max_freq` already pick the right sets on these phones, because they look for the
  highest or the lowest clock rather than the 85 % rule. They are left as they are: `pkgfs.c core_set`, the warm-up
  workers, and nDraw's `PlaceHelper`.

**The Poco X6 places exactly as before (reasoned, and checked on fake trees).**
- Without `cpu_capacity`, or with all values equal: the clock decides, so cpus 4-7, as before.
- With `cpu_capacity`: an A55's work per clock is below an A78's, so its capacity is at most 1958/2400 = 82 % of the
  largest, and cpus 4-7 again.
- It has 4 fast cores, so the few-fast-cores plan below does not apply and no pool size is set.

**Few fast cores (`thread_placement.c`, `narrow_init`).** This applies with at most 2 fast cores when the slowest
cluster is efficiency-class (at most `B4S_BUDGET_SLOW_MHZ`, default 2200, MHz).
- The kept list stays as it is (`B4S_BIG_THREADS`, default `shadPS4:GpuComm,bb:VkRecorder,main,rendering`) on the two
  fast cores. `main` is the loader's thread that runs the game's main (Linux name `SDLThread`, 46 %). `rendering` is
  the game's render thread, matched by its exact name (~0.7 %); `renderingSub` is not matched.
- The helpers in `B4S_NARROW_OTHER` (default `bb:Copy*,bb:DrawPrep*,bb:DrawScan,JobThread,AudioOutThread,renderingSub`)
  are kept on the cores that are not fast (cpus 0-5 on the G99). They are placed the same way as the kept threads:
  within the cpuset, again every second, with a log line per change.
- With `B4S_THREAD_BUDGET=1`, only the kept list goes onto the fast cores, not the budget's whole GPU path.
- Either way, `BB_COPY_THREADS` and `BB_PREP_WORKERS` are set to the sizes the pools get from all CPUs (2 and 4 on 8
  cores), unless they are already set or the budget sizes them. Each pool sizes itself from the affinity of the thread
  that creates it, and a kept thread now has only 2 CPUs: that would give 1 copy thread and 1 worker.
- `B4S_NARROW_PLACE=0` turns off the helpers' placement but keeps the pool sizes, so an A/B compares the placement
  only.
- Phones with 3 or more fast cores are unchanged. So is the 8 Elite: it has 2 fast cores, but the other 6 run at
  3.5 GHz.

**Why this split (from the X6 battle's `threads.txt`, % of one A78).**
- The three heavy render-path threads (GpuComm 74, SDLThread 46, VkRecorder 46) need 1.66 X6 big cores.
- On the G99's A76s (lower IPC, 2.2 instead of 2.4 GHz) that is roughly 2 cores at the X6's frame rate. They fill
  both A76s, and none of them can run on an A55: in order at 2.0 GHz, an A55 is ~2.5-3x slower, so GpuComm alone
  would need about two of them.
- The helpers add ~1.7 X6 cores: copies 2x 16, jobs 4x 13, sound 22, draw preparation 4x 11-12, render workers
  2x 7-8. On the A55s that is ~4.5-5 of the 6 cores. Left free, they queue in front of the heavy threads on the two
  A76s.
- The scheduler's own placement goes by utilisation. A heavy thread that slept on a label wakes with a decayed
  utilisation and can run on an A55 until it ramps up again. Keeping it on the A76s removes that.

**Expected effect (inferred; nothing has run on a G99).**
- The kept threads stop running on the A55s after a sleep, and the helpers stop taking A76 time. Frame pacing in
  CPU-bound phases should improve, and so might a few % of fps.
- **This is not the main cause of the tester's stutter.** The dev27 log (native on) shows ~545 major page faults/s
  in battle (the X6: 0.5/s), ~6 GB of 7.7 GB swap used, and ~750 MB available.
  - Each major fault blocks the faulting thread for a storage or zram read, on whatever core it runs.
  - With native code on, `librecomp.so` (~111 MB of code) adds pages that reclaim evicts and that fault back in.
    This fits "more stutter with native on" better than placement does (inferred). The `Memory split` and `Reclaim`
    lines should tell whether the faults are file pages (code, game data) or swap.
- **Risks:**
  - The job threads on the A55s lengthen main's waits for its jobs (fork-join). The arm without them checks that.
  - The copies on the A55s may hold GpuComm's fences longer (`blocked: copy threads` in `Frame stats`).
  - The vendor may refuse `sched_setaffinity` (HyperOS does). The log then says `not kept on ...: Operation not
    permitted` and nothing changes.
- If the G99's kernel gives no `cpu_capacity`, or gives all 1024, the `cores:` line says so and the behaviour is as
  before. A follow-up would classify by MIDR (`CPU part` 0xd05 = A55).
- **Known gap:** phones with 1 fast core next to a middle cluster (Snapdragon 870 and 8 Gen 1, Tensor G3) keep all
  kept threads on that one core, as before. The helpers do move off it.

**A/B through `env.txt` (the defaults need no line):**
```
B4S_CORE_CLASS=freq            # as before: on the G99 all 8 cores fast, nothing placed
B4S_NARROW_PLACE=0             # capacity classes, kept threads on the A76s, helpers left to the scheduler
B4S_NARROW_OTHER=bb:Copy*,bb:DrawPrep*,bb:DrawScan,AudioOutThread,renderingSub   # job threads left free
```
Read in `game.log`:
- the `cores:`, `fast cores:` and `few fast cores` lines, and per thread `kept on the big/other cores` or
  `not kept`;
- `CPU contention ... by role`, and `CPUs busy: big x of 2, little y of 6`;
- `Frame stats`;
- the memory lines alongside.

**Host test (measured on rn4qsla, x86-64):** `tools/bench/core_class_test.sh` builds `cpu_cores.c` and
`thread_placement.c` against fake sysfs trees. Threads named like the game's register and report their CPUs. 13
cases cover the X6 (with and without capacities, both switches), the G99 (capacity, placement on/off, freq, no
capacity), the 732G (both sources), an all-equal 8-core phone and the 8 Elite. Result: `PASSED: 0 of 13 cases
failed`, 16 checks each. `tools/bench/game_speed_test.sh` now links `cpu_cores.c` and still passes.

**Build:** rn4qsla, the shared tree under the build lock (HEAD 035c010's runtime plus this change; every swapped file
restored and the added ones removed). libmain md5 `8af63c28852e45a6065d1a645d064d23`, sha256
`91a883a1df8eb4302de461546b2c3e87398f9ce812acd75e239e911bf20f38fd`, 0 warnings. It is copied to
`build/coreclass/libmain.so` and is in the dev28 APK.

## 10. Cutscene sound on throttled phones, ATRAC9 decoder setup (2026-12-07, agent AUDIOFIX, offline)

**Report:** a tester's Redmi Note 13 Pro 5G (Snapdragon 7s Gen 2, the X6's SoC, big cores throttled to 1.19 GHz)
plays the cutscenes with crackling, broken-up sound ("brebet"). The cutscenes are `nativePS4/movie/evm*_50.mp4`:
H.264 High 1920x1080 at 29.97 fps and AAC LC 5.1 at 48 kHz, ~10.8 Mbit/s (ffprobe on evm009_50 and evm101_50). No
log from that phone yet.

**The movie's sound path (defaults: `B4S_NGS2=graph`, so `B4S_MOVIE_SOUND=off`):** MediaCodec on the `AvDecoder`
host thread → the host audio queue → the game's 16 audio buffers (`PromoteAudio`) → `sceAvPlayerGetAudioData` on
the game's `uMovie soundDecodeThread` → the game's PCM16 streaming voice in the Ngs2 graph → `AudioOutThread`'s
render → `sceAudioOutOutput` → the port ring (50 ms prefill) → the feeder → SDL/AAudio.

**Causes found (code reading, most likely first):**
1. **The sound was decoded only as fast as the game took pictures.** `avplayer_android.cpp` feeds both decoders
   from one extractor in file order, and a sample waited until its decoder had an input buffer free. The event
   movies interleave 10 pictures (333 ms) with 16 AAC frames (341 ms). The video decoder's input is full whenever
   the decoded pictures wait for the game (16 host + 8 game frames), and uMovie takes one picture per game update
   (phone-test-plan §7f: the menu background ran at the menu's ~15 fps, lag growing 1.6 → 2.8 s). Below 29.97
   updates a second the demuxer stood on the next video sample and the sound behind it came at the game's update
   rate. The game's movie voice plays in real time, and a PCM streaming voice with nothing queued writes silence
   (`ngs2_run_sampler`), so once the ~1 s lead was used up the sound ran dry again and again. The PC port's FFmpeg
   demuxer never waits on one stream for the other (phone-test-plan §7a).
   **Fix (default on):** while the video decoder's input is full and less than ~1 s (48 chunks) of decoded sound
   waits on the host, video samples are read into host memory and fed to the video decoder in order as it takes
   input. `B4S_AVPLAYER_HOLD_MB=<MB>` caps it (default 32, ~24 s of picture lag at 10.8 Mbit/s; `0` = the old
   way). The pictures are the same samples in the same order. The picture still lags on a slow phone (unchanged);
   the sound no longer waits for it.
2. **A long stall of the game's sound thread lost the AudioOut cushion for good.** `output_port` restarted the
   cadence at "now" when a call came more than 8 periods (42.7 ms) late, so the frames the device played meanwhile
   were never rendered back. The ring stayed that much under its prefill, and the next small delay ran it dry. An
   underrun plays a fade, silence and a new 50 ms prefill. On a throttled phone that stalls often, that is
   crackling across all sound, not only in cutscenes.
   **Fix (default on):** after such a stall the cadence restarts as many whole periods in the past as the ring is
   short of its prefill, and that many calls return at once. The game renders the cushion back, never more than
   the prefill, so the latency does not grow. `B4S_AUDIO_REFILL=0` = the old restart. `BB_AUDIO_STATS` adds
   `cushion refilled N (x ms)`.
3. **`uMovie soundDecodeThread` ran at the app's nice -4**, as an equal of the movie's busiest threads (main,
   AvDecoder, the GPU path). A late refill of the game's movie voice is a gap.
   **Fix:** it joins the sound threads (`B4S_AUDIO_THREADS` default `AudioOutThread,sSound::Update*,uMovie sound*`,
   nice -10 as `B4S_AUDIO_NICE`). It needs little CPU.
4. **Found on the way (not crackle): the cutscenes lost their dialogue.** Android's AAC decoder outputs all six
   channels of a 5.1 stream unless told otherwise, and the conversion kept front left and right only. In evm009_50
   the centre channel (the voices) is the loudest: -25.7 dB RMS, against -33 for the fronts.
   **Fix:** 5.1 and 7.1 are mixed down as the PC port's FFmpeg resampler does: its default matrix, scaled for 16-bit
   output so it cannot clip, with LFE left out. The channel order comes from Android's channel masks. Stereo and mono
   are unchanged. The `[AvPlayer] ...: audio N ch (mask 0x..)` line shows what the decoder gives.

**Looked at, not changed:**
- **`kAudioLeadMs` (200 ms gate in GetAudioData).** The 2026-12-01 stats have the game pulling 24-62 ms ahead of
  the player's clock, under the gate. The player's clock also runs ahead of uMovie's own clock (started at Resume)
  by the time from Start to the prefill pause.
- **`kSoundLateMs`.** Used only with `B4S_MOVIE_SOUND=clock` (legacy).
- **Thread placement.** On the 7s Gen 2 all four A78s count as fast, so the narrow placement (≤ 2 fast cores,
  `AudioOutThread` on the slow ones) does not apply. HyperOS refuses affinity after the start anyway. Nice values
  are the lever left.
- **A deeper prefill only during movies.** It would add the same delay to the movie's sound against its picture,
  which is already ~100 ms behind (ring + device queue). `BB_AUDIO_PREFILL_MS=100` exists as an arm if the stats
  still show underruns.

**ATRAC9 decoder setup.** LibAtrac9 lives in krixsan's clone (`$PCPORT_REPO/third_party/LibAtrac9`, built by
`runtime/CMakeLists.txt`), not in this repository. Its `InitDecoder` rebuilds every global table (1,022 sin/cos for
the IMDCT, the shuffle tables, the windows, every Huffman lookup, the gradient curves) for each decoder. Here a
decoder is made per ATRAC9 voice start, per stream block, per retry of a starved stream, per waveform probe
(`ParseWaveform*`, `CalcWaveformBlock` on the game's threads), and per AJM instance reset. The upstream clone stays
untouched, and so do the CMake files. Instead, `b4s_atrac9_init` in `runtime_ngs2_graph.c` calls `InitDecoder` the
first time each frame size is seen, which builds the tables. After that it does only the per-handle part, copied from
`decinit.c` (MIT, credited there). Configs the library would refuse or read out of bounds still go to the library.
`runtime_ajm.c` uses it too. `B4S_AT9_INIT=full` = the library every time. This also ends the rewriting of tables
other threads are decoding with.

**Tests (local WSL Ubuntu 24.04, clang 18, x86-64; rn4qsla was offline):**
- `tools/bench/atrac9_init_test.sh` (new):
  - `SAME: 33792 configs (8448 set up without InitDecoder, 25344 refused by both), handle bytes equal`.
  - `SAME: global tables as first built 6d3d77b2468b9f41, after 33792 rebuilds 6d3d77b2468b9f41`.
  - Decoder setup, calloc and free included: **25.4 µs → 1.34 µs**.
- `tools/bench/ngs2_lean_test.sh`: `SAME: the lean render is bit-exact (2b71259cdf5049c6)`, the same hash as in §5.
  64.1 → 36.3 µs per render (−43 %).
- AvPlayer has no host test (NDK MediaCodec). It compiles cleanly with the app's flags.

**Phone checks (env.txt):**
```
BB_AUDIO_STATS=1               # per port every 5 s: underruns, queue below a device pull, cushion refilled
BB_AVPLAYER_STATS=1            # per second in a movie: audio queued host/game, "game's sound polls empty",
                               # "video held N samples", codec input full, picture lag (drift)
B4S_NGS2_STATS=1               # every 10 s: render ms/s, ATRAC9 decode ms/s, "ATRAC9 decoders set up N/s
                               # (M/s by InitDecoder)" (M stays ~0 after the first seconds; B4S_AT9_INIT=full: M = N)
```
- Arms on a throttled X6 (play a cutscene, e.g. the first story stage's, warm phone):
  - default;
  - `B4S_AVPLAYER_HOLD_MB=0` (cause 1 back);
  - `B4S_AUDIO_REFILL=0` (cause 2 back);
  - `B4S_AUDIO_THREADS=AudioOutThread,sSound::Update*` (cause 3 back);
  - `B4S_AT9_INIT=full`.
- **Cause 1 confirmed** if, with HOLD_MB=0, `game's sound polls empty` climbs and `audio ... queued host 0 game 0`
  shows while `codec input full: video` is high and the drift grows. With the default, `video held` should be
  non-zero there and the empty polls near 0.
- **Cause 2:** `underruns` and `cushion refilled` per 5 s, and `buffers/5s` against `expected`.
- `B4S_AUDIO_LEAN=1` belongs in this A/B too (§5): it cuts the render that stalls.

**Picture with the sound (2026-12-07, `B4S_AVPLAYER_SYNC`, default 1).** After the fix above a tester (Redmi
Note 13 Pro 5G, dev38) still heard the cutscenes out of sync: in evm042_50 the game took 22 pictures in the first
second (a load hitch) and then exactly 30 a second, all ~0.8 s behind the player's clock, then -1.2 and -1.6 s after
later hitches. What uMovie does (eboot v1.02): its clock is the time since its `sceAvPlayerResume`, which also starts
its movie voice (0xb3c660); per draw it moves on to the first frame not older than that clock once the shown one is
33 ms late, else to its newest (0xb3c800); and its sound thread takes sound only up to **165 ms past the last
picture it fetched** (0xb3da40; the picture's time is stored by 0xb3b160 and the prefill 0xb3d6b0). So when the
pictures fall behind (one fetch per update below 29.97 updates, or after a hitch) they are shown late one by one, and
the voice, held back by them, runs dry again and again (crackle) and goes on later than the game's clock.
`avplayer_android.cpp` now drops, when the game fetches, every picture the clock has passed while the one behind it is
due too (and, before the copy, the same in the host queue), so the game gets the newest picture not later than the
clock (at most 34 ms late), its sound thread takes sound again, and both run in real time. The clock: in a movie with
sound, where the game's voice is (from the game's first Resume, in real time, never past the end of the sound the
game took through GetAudioData; this needs no latency guess, and the voice's own output delay roughly matches the
picture's draw and present); without sound (menu backgrounds), the game's clock. Never ahead of the game's clock: a
picture ahead of it waits in uMovie's 20-slot ring, and dropping against the player's own clock (it runs ahead of the
game's by the prefill: 17 fetches, 0.33 s at 30 updates, 1.1 s at 15) is what gave `B4S_AVPLAYER_VIDEO=clock` its half
rate (docs/phone-test-plan.md §7b).
Nothing changes before the game's clock runs (the 17-frame prefill) or, with sound, before the game took any; a phone
that keeps 30 updates has its pictures ahead of the clock (uMovie's cushion) and drops nothing. `B4S_AVPLAYER_SYNC=0`
= every picture in order, as before. A host run of the real file against a fake MediaCodec and a model of these uMovie
functions (not in the tree) gave: 30 updates/s, 0 drops, picture -34..+34 ms from the voice; 20 updates/s, before
-163 ms and the voice dry 330 ms of every second, after -9..-23 ms, 10 drops/s, never dry; a 0.9 s hitch at 30/s,
before -130 ms for good, after back within a frame in a second.
- **In the tester's log** (`BB_AVPLAYER_STATS=1`), the end of each stats line: `sync on, following the sound:
  dropped N late pictures (M before the copy), picture X ms from it (worst W), voice V ms behind the game's clock
  (ours - B ms)`. On a phone below 30 updates: N about 30 minus the updates per second, X and W between 0 and -34
  (a W far below -34 for seconds = the queues could not catch up: look at `queued host/game` and `empty`). A positive X
  is uMovie's cushion (pictures ahead, nothing to drop). V grows only across hitches (the game's voice ran dry while
  its updates stood) and the pictures follow it. B is the prefill: `drift` above counts it in, so drift no longer
  measures the sync (X does). `following the game's clock` for a movie without sound (cs-bg_00, fr-bg_00).
- Model only, not changed: with integer-ms timestamps uMovie's 33 ms rule shows about every other picture at 30 draws
  a second (the same with SYNC=0); worth a look if cutscenes look choppy at a full 30 fps.
