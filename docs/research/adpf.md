# ADPF hint sessions and the thermal governor's headroom (2026-12-07, agent ADPF, offline)

**Question:** commercial games use the Android Dynamic Performance Framework (ADPF) to keep frame times steady on
phones that throttle. Apps cannot pin threads (HyperOS refuses `sched_setaffinity` ~8 s after start) or set uclamp
(EPERM without `CAP_SYS_NICE`). Testers' phones throttle hard: a Snapdragon 8 Gen 1 sat at 1.0-1.4 GHz and a 7s Gen 2
phone at 1.34 GHz. What should the runtime tell the system, and when should the thermal governor lower the frame cap?

**Status:** built (`build/adpf/libmain.so`, md5 f5c8d297be9168ab45e26ae490f7a252; HEAD a074a9f + the files in §8).
Nothing has run on a phone yet. `B4S_ADPF` stays on by default; the thermal governor stays off by default (launcher
toggle "Turunkan FPS saat HP panas").

"Verified" = read in our code, a log or the NDK headers; "inferred" = reasoned, not measured.

## 1. What the runtime already had, and what was wrong with it (verified)

`runtime/b4s/perf_android.c` (since 2026-12-01) already opened one hint session and read the thermal headroom:

- **The reported "work" was the present-to-present interval.** At a frame cap that interval is the cap's period, so
  the session reported "exactly on target" whatever the threads did. Without a cap the target was 33.3 ms while the
  game presented at 60: every report was half the target. The one phone that accepted a session (a tester's Xiaomi
  24129PN74G, Snapdragon 8 Elite, HyperOS, API 36: `build/tester-logs/20261202-205418`) ran menus at 60 fps with its
  prime cores at 1017 MHz and battles at 17-46 fps with them at 1.0-2.0 GHz. That fits a session told "under target,
  lower the clocks" (inferred; the cores' limit was also 1.2-2.6 GHz, so the OEM caps play a part).
- **The session's threads were the ones `thread_placement.c` keeps on the big cores**, so a phone with one class of
  cores got no session. Threads that ended were never removed. A failed `setThreads` fell through to a new
  `createSession` with the dead tid, and a refusal disabled ADPF for the rest of the run.
- **The headroom was read every 11 s** "or the API answers NaN". The NDK header says only that calls "significantly
  more frequently than about once per second" may return NaN. AOSP's `ThermalManagerService.TemperatureWatcher`
  samples the skin sensors once a second only while calls come less than 10 s apart
  (`INACTIVITY_THRESHOLD_MILLIS = 10000`; after that it clears its samples), and it forecasts only from 3 samples
  (`MINIMUM_SAMPLE_COUNT = 3`; fewer: "Don't try to forecast, just use the latest one we have"). With 11 s between
  calls every call started a fresh sample set: the logged "10 s forecast" was always the current headroom.
  ([ThermalManagerService.java, main](https://android.googlesource.com/platform/frameworks/base/+/refs/heads/main/services/core/java/com/android/server/power/ThermalManagerService.java))

What the phones did so far (verified, `build/phone-logs/*/game.log`, `build/tester-logs`): the Poco X6 (all 176 logs
under `build/phone-logs` are the owner's 23122PCD1G, API 36) refused `createSession` in every run that asked (172;
"no vendor support"), and all 4,586 headroom readings were NaN. The 8 Elite tester phone accepted a session (preferred
update rate 16.7 ms) and gave headroom 0.63-0.90 with thermal status 0 throughout.

## 2. Design (`runtime/b4s/perf_android.c`, `runtime/b4s/thread_placement.c`)

**Threads.** Every thread that names itself goes through `b4s_thread_placed()` (renderer threads via
`Common::SetCurrentThreadName`, guest threads via `set_host_name`, the game's main thread from `b4s/loader.c`). That
function now also calls `b4s_perf_named_thread(name)`, before and independent of the big-core placement. The hint
code takes the threads whose names are in its lists:

| Session | Threads (default) | Env |
|---|---|---|
| frame | `shadPS4:GpuComm`, `bb:VkRecorder*` (all recorders), `main` (the game's main thread, Linux `SDLThread`), `rendering` (the game's render thread, ~1 % of a core: cheap to include) | `B4S_ADPF_THREADS=<names>` (`name*` = prefix), `none` = no session |
| helper (API 35+) | `bb:DrawPrep*`, `bb:DrawScan` (speculative draw preparation, already `SCHED_IDLE`) | `B4S_ADPF_HELPERS=<names>`, `none` = off |

One session holds all frame threads: `APerformanceHint_createSession` takes a tid list, so one session per thread
(Unreal's template, the research report's suggestion) is not needed. A session's threads share one target and one
reported duration. On Pixel's power HAL that means one uclamp.min for all of them
([thread_placement.md §2](../../build/research/research_notes/Optimasi%20HP%20lemah%20tanpa%20stutter/thread_placement.md)).
Per-thread sessions are a possible follow-up arm (§7).

**Work per frame, per thread.** At each presented game frame (`b4s_perf_frame`, presenter thread, the call site in
`vk_presenter.cpp` is unchanged) the code reads each frame thread's `/proc/self/task/<tid>/schedstat` through a file
descriptor kept open (`pread` at offset 0). The value is the time on a CPU plus the time runnable in a run queue. It
then takes the difference since the previous frame. Only blocked time is left out: waits for the GPU, for a label,
for another thread. The run-queue wait is in on purpose. In a Poco battle at 28 fps the GPU thread is on a CPU 25.3 ms
a frame and runnable but waiting for a big core another ~8-9 ms (inferred from its accounting,
[gpu-thread-cost.md §1](gpu-thread-cost.md)); the 8 Gen 1 tester's main thread waited for a CPU 72-74 % of its busy
time (the `B4S_KEEP_MIDDLE` note in `runtime/b4s/thread_placement.c`). A thread starved of a core is late, and ADPF can act on that: it can raise
uclamp.min, and the scheduler then moves the thread to a bigger core. `B4S_ADPF_WORK=cpu` counts running time only.
Without schedstat (no `CONFIG_SCHED_INFO`) the code falls back to the thread's CPU clock
(`MAKE_THREAD_CPUCLOCK(tid, CPUCLOCK_SCHED)`, running time only) and says so in the log.

**What is reported.** The busiest frame thread's work in that frame: in a pipeline (main → GPU command thread →
recorder → GPU) the slowest stage sets the frame rate. One exception: a late frame (over 1.2 targets) where that
thread was busy for at least `B4S_ADPF_LATE` percent of the frame (default 60; 0 = off) reports the frame's length,
at most 2 targets. The stages wait on each other (the main thread waits for GPU labels), so a frame can be late
while no single thread is over the target. When the CPU threads were mostly blocked, the late frame is the GPU's,
and boosting the CPU would only add heat. Then the busy time is reported, under target, and the HAL may lower the CPU
clocks, which leaves more of the shared thermal budget to the GPU ([thermal-hyperos.md §4](thermal-hyperos.md)).

**Target.** The frame period: the frame cap's (`bbgpu_frame_cap`, always 30 or 60 from the launcher's "Batas FPS"),
or the game's own rate when that is slower (sMain `mMaxFps`: 60, or 29.97 in its 30 fps scenes, read like the perf
line's game clock). 33.3 ms at the 30 cap; 33.4 ms in a 29.97 scene under the 60 cap, where the old code's 16.7 ms
would have asked for clocks the game's own limiter throws away. `B4S_ADPF_TARGET_MS` overrides it. The monitor
compares the target once a second and calls `APerformanceHint_updateTargetWorkDuration` when it moved by more than
1 %: the thermal governor's cap steps, the game's scene changes.

**Thread changes.** Once a second the monitor drops threads whose `/proc/self/task/<tid>` is gone. When the set
changed it calls `APerformanceHint_setThreads` (API 34). On API 33, or when that fails, it closes the session and
creates a new one. A `createSession` refusal counts against 3 tries. A report or target update answered EPIPE
(system service gone) makes a new session at the next tick. Sessions are only (re)configured in seconds with
presented frames, so a paused app spends no tries.

**Helper session (API 35+).** Same machinery, then `APerformanceHint_setPreferPowerEfficiency(session, true)`. It is
reported once a second from the monitor: the busiest helper's mean work per frame. It is the sanctioned form of what
`B4S_NARROW_OTHER` tries with affinity on two-big-core phones: these threads may go to the efficient cores. Whether a
HAL acts on it is unknown ([thread_placement.md §2, Inferences](../../build/research/research_notes/Optimasi%20HP%20lemah%20tanpa%20stutter/thread_placement.md)).
None of our test phones would use it today: the Poco X6 (API 36) refuses sessions and the others are API 33 or 34.

**Lock.** The presenter only `trylock`s. If the monitor holds the lock (a binder call in `createSession`), that
frame is counted and the next report spreads the time over both frames. A pause or load (no present for over 1 s)
starts the counts again instead of reporting the gap.

**Log.** One line every 5 s while frames are presented:
```
ADPF (Android API 36): frame session on 4 threads, target 33.3 ms, mean reported 31.2 ms over 150 reports (150 frames,
late 6); busy per frame (running + waiting for a CPU): shadPS4:GpuComm 30.1, bb:VkRecorder 19.0, main 17.5, rendering
0.4 ms; helper threads: need Android 15 (setPreferPowerEfficiency)
```
or, without a session, `no frame session (createSession refused, 1 of 3 tries; no HAL update rate: no vendor support;
150 frames); busy per frame (...)`, `(the performance hint API needs Android 13 (API 33); ...)`, `(no performance hint
manager; ...)`. The per-thread busy times are logged with or without a session: on the Poco they are the measurement.
Events get their own lines: session created (threads, target, HAL update rate), refused, `setThreads`, target
changes. `B4S_ADPF=0` logs `ADPF (Android API n): off (B4S_ADPF=0)` once and measures nothing. `B4S_PERF_LOG=0`
silences the periodic lines.

**Switch.** `B4S_ADPF=1` (default) or `0`. On by default is safe: every NDK call is `dlsym`'d from `libandroid.so`.
On API 30-32 the symbols are absent and the line says so. A null manager, a refused session or an EPIPE leave the
game as it was without ADPF. The only cost left is the measurement: ~5 `pread`s per frame on the presenter thread
(inferred ~20 µs a frame). No launcher toggle: `env.txt` already carries `B4S_ADPF=0` for testers, and
`battle_bench.sh` takes it as an argument.

## 3. API levels (verified in NDK r28c's `performance_hint.h` / `thermal.h`)

| API | Calls | Our phones |
|---|---|---|
| 30 | `AThermal_acquireManager`, `AThermal_getCurrentThermalStatus` | minSdk |
| 31 | `AThermal_getThermalHeadroom` | Snapdragon 732G phone (Android 12): headroom, no hint sessions |
| 33 | `APerformanceHint_getManager`, `createSession`, `getPreferredUpdateRateNanos`, `updateTargetWorkDuration`, `reportActualWorkDuration`, `closeSession` | Helio G99 Infinix (Android 13): MediaTek HAL support unknown |
| 34 | `APerformanceHint_setThreads` | Snapdragon 8 Gen 1 (Android 14): Qualcomm maps ADPF onto QAPE ([thermal-hyperos.md §3](thermal-hyperos.md)); support on that build unknown |
| 35 | `APerformanceHint_setPreferPowerEfficiency`, `reportActualWorkDuration2`/`AWorkDuration` (CPU and GPU times), `AThermal_getThermalHeadroomThresholds` | |
| 36 | (Android 16) | Poco X6 (HyperOS 3): sessions refused, headroom NaN so far; 8 Elite tester phone: session accepted |

## 4. Expected effect (inferred; cites the research notes)

- **What ADPF does with the reports:** "ramp up more aggressively (improving performance) and lower the clocks quickly
  when the workload is complete"; "The system will attempt to adjust the core placement of the threads ... and/or the
  frequency of the core on which they are run to bring the actual duration close to the target duration". On Pixel a
  PID controller on (actual − target) sets the session threads' uclamp.min. It is the only sanctioned way for an app
  to get "keep on a big core and clock up" (research notes `thread_placement.md` §2, citing the Performance Hint API
  page and Pixel's `PowerHintSession.cpp`).
- **Published gains are thermal scaling, not hint sessions:** Arm SteelArms "up to 57 %" frame rate with ADPF (the
  Thermal API lowering quality), Netmarble 40-56 → ~50-60 fps, Lineage W 60 fps held for 15 min. No published A/B
  isolates the hint session itself (`thread_placement.md` §3, "Measured results"). Expect the hint session to help
  steadiness (fewer drops after load spikes, a thread starved of a big core gets one), not average fps on a phone
  already capped by temperature.
- **Poco X6:** no session expected (refused in all 172 runs, a 7s Gen 2 without QAPE: `thermal-hyperos.md` §3). The
  A/B below should show no fps difference. Its value is the check that the measurement costs nothing, the first log
  of the HAL update rate (-1 would confirm "no vendor support"), and the per-thread busy times per frame.
- **Phones that accept (8 Elite tester, maybe the 8 Gen 1):** the old reporting told the HAL "on target" or "half the
  target" every frame. The new one reports over target exactly when the busiest thread needs more than a frame (a
  battle under the cap) and under target when there is slack, so the clocks should follow the battle instead of
  sitting low. Risk: more boost = more heat sooner on phones whose limit is thermal. The governor (§5) and
  `B4S_ADPF_LATE=0` (no late-frame boost) are the brakes; the A/B on such a phone must watch the clock limit over 10
  minutes, not only the first 2.
- **Helper session:** unknown until a phone with API 35+ accepts sessions; `B4S_ADPF_HELPERS=none` is its off arm.

## 5. The thermal governor (`B4S_THERMAL_GOV=1`, launcher "Turunkan FPS saat HP panas")

**Changes:**
- The headroom is read every 5 s (10 s forecast), so the system keeps sampling and the value is a forecast (§1). It is
  logged every 10 s with the governor's marks.
- The governor decides on each fresh reading. A forecast at or above *hot* steps the cap down (none or above 30 → 30
  → `B4S_GOV_MIN_FPS`), at most once in 10 s so the first step shows before the second. A forecast at or below *cool*
  for `B4S_GOV_COOL_S` seconds (default 30, the old "three cool readings") steps it back up, at least 30 s after the
  last change. Without a headroom (NaN: the Poco) it uses the big cores' clock limit as before (10 s windows,
  `B4S_GOV_CAP_HOT_MHZ` 1600, `B4S_GOV_CAP_COOL_MHZ` 2000).
- On Android 15+ `AThermal_getThermalHeadroomThresholds` gives the phone's headroom per thermal status; they are
  logged once in the `monitor:` line. If the *moderate* threshold is below 0.85 (and above 0.5) it becomes *hot*, unless
  `B4S_GOV_HOT` is set: the cap then steps down before moderate throttling, not after. *Cool* defaults to hot − 0.15.
- Stepping back up from the floor returns to 30 only when the start cap was above 30 or none. A start cap under 30
  no longer gets raised to 30.

**Are 0.85 / 0.70 / 25 fps sensible?**
- AOSP normalises the headroom linearly over the 30 °C under the severe threshold
  (`DEGREES_BETWEEN_ZERO_AND_ONE = 30.0f`; 1.0 = severe, verified in the source above). So 0.85 is ~4.5 °C and 0.70
  ~9 °C under severe skin temperature, on a 10 s forecast. On Pixel 6-like tables (skin light 39, moderate 43, severe
  45 °C) light is 0.80 and moderate 0.93 (inferred from that example), so 0.85 acts between light and moderate:
  before severe, as intended. Keep the defaults; the Android 15 thresholds refine *hot* per phone.
- The tester's 8 Elite (HyperOS) shows the limit of any headroom rule on Xiaomi phones: its prime cores were capped at
  1.4 GHz (of 4.32) at headroom 0.82-0.90 and at 1.2-2.6 GHz at 0.63-0.75, with thermal status 0 the whole time. The
  OEM caps clocks far below "severe". 0.85 would have stepped that 30 fps run to 25 at 0.86-0.90, a fair point to act.
  A lower mark (0.75) would have capped most of the later run (0.70-0.75) where the cores were limited by policy,
  not heat. Those readings were not forecasts (11 s cadence), so with real forecasts the rule acts a few seconds
  earlier on a rising trend.
- 25 fps floor: one step of ~17 % less CPU and GPU work. On a 60 Hz panel 25 does not divide the refresh: frames
  alternate 2 and 3 refreshes (33/50 ms). Smooth enough in battle and better than a throttled 15-19 fps, but 20 (3
  refreshes each) is the even step below it. Keep 25; `B4S_GOV_MIN_FPS=20` is the arm if the judder shows.

## 6. Poco X6 A/B (battle_bench.sh, 120 s, alternating)

Build an APK with this libmain (`copy build\adpf\libmain.so build\app-native\jniLibs\arm64-v8a\libmain.so`,
`powershell -File tools\app\build_apk.ps1 -Mode apk`, `tools/phone/app_test.sh setup`). Leave the launcher as the
owner has it (preset, 30 fps limit, thermal governor off). Each run waits until the board is under 40 °C (`COOL`
default) and measures 120 s of the Osaka battle:

```bash
tools/phone/battle_bench.sh adpf-off-1 120 B4S_ADPF=0
tools/phone/battle_bench.sh adpf-on-1  120 B4S_ADPF=1
tools/phone/battle_bench.sh adpf-off-2 120 B4S_ADPF=0
tools/phone/battle_bench.sh adpf-on-2  120 B4S_ADPF=1
tools/phone/battle_bench.sh adpf-off-3 120 B4S_ADPF=0
tools/phone/battle_bench.sh adpf-on-3  120 B4S_ADPF=1
```

Compare per arm: the script's `fps .. (lowest .., .. under 18 fps)` line, `thermal.txt` (cpu4 limit and board
temperature every 5 s), and in `build/phone-logs/<label>/game.log`:
`grep -E "ADPF|thermal headroom|monitor:" game.log`. Expected on the Poco: ADPF arms log `no frame session
(createSession refused ...)` with the HAL update rate (first time logged), and the per-thread `busy per frame` (GpuComm
should be ~33-35 ms at 28 fps: 25.3 ms on a CPU plus ~8-9 ms waiting for one, `gpu-thread-cost.md` §1). Fps equal
within the run-to-run spread = no cost.

Optional arms where a session is accepted (8 Elite / 8 Gen 1 testers, `env.txt` lines): `B4S_ADPF=0` vs default, then
`B4S_ADPF_LATE=0` (busy time only), `B4S_ADPF_WORK=cpu` (no run-queue wait), each for 10 minutes from a cool start
with the clock limit over time; and the governor on (`B4S_THERMAL_GOV=1`) to see `governor: headroom forecast ..`
lines.

## 7. Not done / next

- One session per frame thread (Unreal's layout; each thread its own work against the frame): an arm worth having
  once a phone accepts sessions.
- `reportActualWorkDuration2` (API 35) with separate CPU and GPU durations: needs a GPU time per frame from the
  renderer (gpu-time.md); then the HAL can boost the GPU too.
- `GameManager.setGameState(isLoading)` around loads (thermal-hyperos.md §6.6), Java side.
- The Poco keeps no headroom: its governor still runs on the clock limit, which reacts after the cap has dropped.
  Battery temperature (`ACTION_BATTERY_CHANGED`) as a forecast is still the open item from thermal-hyperos.md §6.3.

## 8. Files and build

- `runtime/b4s/perf_android.c`: the hint sessions (groups, measurement, reports, thread changes, targets, the 5 s
  line), the headroom cadence, the thresholds, the governor's decisions.
- `runtime/b4s/thread_placement.c`: `b4s_thread_placed` calls `b4s_perf_named_thread(name)` for every named thread
  (instead of `b4s_perf_thread(tid)` for the threads kept on the big cores).
- Built on rn4qsla (WSL, NDK r28c) under `/home/worklabs/ag/b4s-ps4.buildlock` from `git archive HEAD runtime` (a074a9f)
  plus these two files, the shared tree restored after. `build/adpf/libmain.so` (stripped, 20,359,696 bytes), md5
  f5c8d297be9168ab45e26ae490f7a252 (`build/adpf/libmain.so.md5`). The two files also pass
  `clang --target=aarch64-linux-android30 -Wall -Wextra -fsyntax-only` with no warnings.
