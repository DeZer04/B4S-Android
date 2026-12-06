# "Slow motion" on fast phones: the speed reading, not the game (2026-12-06)

Code: `runtime/b4s/perf_android.c` (the perf line's game speed, rewritten), `tools/bench/game_speed_test.{c,sh}`
(a host test of it). Nothing in the game's pacing changed. Background: phase3-renderer.md "Slow motion below
30 fps" and "30 fps", launcher-pkg.md §(m).

## Summary

- **The report.** A tester with a Snapdragon 8 Elite (Adreno 830) said battle plays in slow motion on 0.1.3,
  although it shows a steady 30 fps. The perf lines agree: for stretches of 5–35 s they read "game speed"
  5–55 % with "step 0.03–0.5" at 30 presented frames per second.
- **The game loop does not run several times per presented frame.** Flips, presents and GPU frames are all
  30 per second in those stretches. The frame cap queues flips; it does not drop or merge them.
- **The game's clock is not slow.** It is the TSC (`cntvct_el0`), with its frequency calibrated against
  `CLOCK_MONOTONIC`. The frame timer hands out exactly the real time that passed: a variable step, with the
  excess carried over.
- **The low numbers are a measuring error, verified in the game's code.** The perf line sampled the game's
  mDeltaTime once per present. While the game waits in its own frame limiter, that field holds the limiter's
  running count, which is below one frame. A phone fast enough to wait there presents the previous frame
  during that wait. So the old line read the fraction of the frame the game spent working (0.2–0.35 = 7–12 ms
  of 33.4 ms), not the time the game moved.
  - The Poco X6 shows the same readings whenever it is fast enough, e.g. owner-2037 at 117–120 s: 30 fps,
    step 0.34–0.42, "44–56 %".
  - A host model of the timer reproduces the effect: the old reading 24 %, the game clock 100 %.
- **The perf line now reads the game's own running total of handed-out time** (sMain +0x48). That counts
  every update between two presents. The line also shows:
  - the game's own update rate;
  - the frames per update;
  - its frame-rate mode;
  - how often a present found the game waiting in its frame limiter.
- **`B4S_SPEED_SAMPLED=1`** (off by default) adds the old reading to the line, for comparison.
- **What the tester actually sees is not settled by these logs.** A recording against a clock settles it; the
  checklist below says what to ask for.

## The sessions

| Log | Phone, driver | Frame rate setting | Perf lines with frames | Below 80 % | Of those at >= 25 fps | ...with the sampled step < 1 |
|---|---|---|---|---|---|---|
| tester-2116/game.log | 8 Elite, Mainline Turnip v32 | cap 30 (variable step) | 1064 | 64 | 62 | 56 |
| tester-2116/game-prev.log | 8 Elite, bundled Turnip | cap 30 | 1097 | 87 | 83 | 73 |
| tester-013/game.log | 8 Elite, Qualcomm (system) | B4S_FPS30 + cap 30 | 124 | 66 | 62 | 55 |
| phone-logs/20261206-owner-2037 | Poco X6, Turnip | cap 30 | 320 | 14 | 10 | 6 |

All three drivers on the 8 Elite show the same pattern, so it is not a driver effect.

**When the low readings appear.** Most of a session reads ~100 %:
- Battles read 100 % with step ~2.0 at 30 fps, i.e. the game's 60 fps mode held at 30 by the cap.
- The low readings come in short scenes with 150–1000 draws per frame: the stage intro after the briefing, the
  post-battle sequence, and fades. These run in the game's 30 fps mode (mFps 29.97).
- With B4S_FPS30 (tester-013), every scene uses the 30 fps mode, so most of that session reads low.

## Question 1: loop passes, flips, presents, decode load

**Counts.** The VideoOut driver logs every 300th flip (`Flip(count=N)`). The perf lines come once a second.

| Window (tester-2116/game.log) | Flips/s | Presents/s (perf) | GPU frames/s (GPU stats) | Old "game speed" |
|---|---|---|---|---|
| 1500→1800 (stage intro, lines 729–884) | 30.0 | 29.5 | 29.9–30.0 | 75 % (seconds at 22–36 %) |
| 1800→2100 (lines 884–1066) | 27.3 | 28.5 | 29.9 | 43 % |
| every other 300-flip window of the session | 27.3–33.3 (1 s rounding) | 30.0–30.7 | 30.0 | ~100 % |

- **Flips = presents = GPU frames, and one flip is submitted per pass of the main loop.**
  - The main loop is at image 0x13f0. Each pass calls the frame-rate setter 0x56060, the mode setter 0x560c0 and
    the frame timer update 0xdabe40 once, then the subsystems, then presents.
  - `SubmitFlip` and `Flip` carry the same counts. The cap (videoout/driver.cpp PresentThread) keeps flips in its
    queue until their slot. `SubmitFlip` refuses a flip only beyond 16 pending.
  - So no flip is dropped or merged, and the game does not run extra passes between presents.
- **The game never waits for the GPU in those stretches.** For example:
  - `GPU label waits: 149 in 5.0 s (149 already written, 0 slept)`;
  - `Gnm: ... guest waited for the previous frame 0.0x`.
- **Decode load in the slow stretches.** "GPU thread 7.95 us/draw, 619 draws/frame, idle 83.5 %": 4.9 ms per frame,
  15 % of real time at 30 fps. The GPU command thread is mostly idle. In another window it was 6.18 µs × 551 draws
  = 3.4 ms, with idle 88.9 %.
- **Decode load in the heavy battle (60 fps mode).** 5.3–5.7 µs × 1640–1880 draws = 9–10 ms per frame, 28–30 % of
  real time, but idle only 3–5 %.
  - `idle` counts only the wait for new submissions (liverpool.cpp). The `us/draw` is CPU time.
  - So ~65 % of the time the GPU thread waits inside command processing: it is neither idle nor on the CPU.
    Meanwhile the game waits on its frame label (`label waits ... 46 % of the time, mean 15 ms`). That fits the
    renderer holding the loop at the cap's 30 fps (back-pressure; inferred, the wait site was not traced). It does
    not fit lost frames, since flips = presents.
  - The GPU command thread has about 3× headroom over its work in battle.

So the answer to question 1 is neither of the two suggested causes:
- **Not judder from extra loops.** The game does not run extra loop passes per presented frame.
- **Not a slow timer.** Game time does not run slow from its timer source or from a wait that hides real time.

## How the game keeps time (v1.02, verified in the image)

**sMain update 0xdabe40.** It is called once per main-loop pass. It reads `sceKernelReadTsc` (0xefe360) and the
frequency (0xefe370, `sceKernelGetTscFrequency`, cached) into +0x579a8. Then:
1. **Accumulate.** `accum(+0x40) += (now - prev) × mFps` (ticks × mFps; 0xdac03e). +0x50 = now.
2. **Fixed step?** If +0x38 is set: the fixed-step path at 0xdac2ab (below).
3. **The step so far.** `step = (accum - used(+0x48)) / hz`. It is stored to mDeltaTime +0x60 at **0xdac08e**.
4. **The frame limiter.**
   - least = mFps / mMaxFps: 1.0 when both are 60 or both are 29.97.
   - If the remaining time `1000/mFps × (least - step)` is at least 2 ms: `sceKernelUsleep((ms - 1) × 1000)` at
     0xdac0cc.
   - Then the spin 0xdac0f0..0xdac19e reads the TSC again and **stores the step to +0x60 on every pass** until
     `step >= least`.
5. **Border.** If `step > mDeltaTimeBorder` (+0x64, 100), at 0xdac1bd: `+0x70 += step - 1`, `used = accum`,
   step = 1. The backlog is dropped.
6. **Clamp.** `step = min(step, mDeltaTimeLimite +0x68)` at 0xdac1ed. Then `used += step × hz` at 0xdac20e. The rest
   of the measured time stays in `accum - used` and is handed out by the next updates.
7. **Final value.** `mDeltaTime = step × [+0x6c]` at 0xdac2d3.

The same update also maintains +0x3c, the game's measured updates per second over 1 s windows (0xdabef2..0xdabf41).

**Fixed-step path.** It yields until `accum >= used`, then hands out exactly one frame. If it is behind by more
than a frame, the excess is dropped, so a slow phone gets real slow motion there. The flag +0x38 is set through
0x560c0 → 0xdabd10, which also resets `used = accum` and +0x70.

**Frame-rate requests are constants per scene** (0x56100 callers: 60.0 at 0x15facf, 30.0 at 0x160eea, ...). They do
not depend on how fast the phone is.

**Consequences:**
- In the variable path, game time is the TSC's time, at any number of loop passes, as long as the step stays
  below the clamp. This is the same property the PC port relies on to run at 144 fps without speeding up.
- An update never hands out less than mFps/mMaxFps (× its factor). **A reading of mDeltaTime below 1.0 is
  therefore never a finished step.** It is the limiter's count while it sleeps or spins.
- `sceKernelReadTsc` is `cntvct_el0`. `sceKernelGetTscFrequency` measures it against `CLOCK_MONOTONIC` over 20 ms
  (pcport/runtime_kernel.c `tsc_frequency`). The kernel's monotonic clock runs on the same counter, so the game
  clock cannot drift from real time beyond that calibration (well under 0.1 %).

## Why the old line read 5–55 %

1. On the 8 Elite, a 30 fps scene's frame takes the main thread 7–12 ms.
2. It submits the frame and flips. The next pass's update finds `step ≈ 0.2–0.35` and stores it to +0x60. Then it
   sleeps ~20 ms in `sceKernelUsleep` and spins the last ~1 ms.
3. The renderer presents the submitted frame a few ms after the flip, i.e. during that sleep.
4. `b4s_perf_frame` (on the presenter's thread) read +0x60 at that moment and summed `step/mFps` as the frame's game
   time: 0.25 × 30 frames ≈ 25 % per second.
5. The game itself handed out 1.0 per update at 29.97 updates per second: 100 %.

On the Poco the frame takes 33 ms or more, the limiter has nothing to wait for, and the reading is the finished
step. That is why the old line looked right there, except where the Poco is fast too (owner-2037 at 117–120 s;
bat-C line 6725: 30 fps, step 0.42).

The `Guest waits per frame` lines cannot show the limiter's sleep: they list only sites whose mean wait is
under 5 ms (runtime_kernel.c `runtime_wait_report`).

## Verified and inferred

**Verified:**
- Every point in the code section above, from the disassembly of the v1.02 image (build/out/boot-linked.bin,
  capstone).
- The counts in question 1, from the logs.
- That readings under 1.0 can only come from the limiter (the code).
- The host model reproduces the 8 Elite's pattern: old reading 24 %, game clock 100 %, in the limiter at 100 % of
  presents (below).

**Inferred, not yet measured on the 8 Elite:**
- That its game clock ran at 100 % in those stretches. The new line measures exactly this; the 8 Elite has not run
  it yet.
- What the tester perceives as slow motion. The logs offer no mechanism for real slow motion at 30 presented fps.
  Candidates:
  1. **The perf numbers themselves**, if someone looked at them.
  2. **Judder.**
     - The cap paces presents at exactly 33.33 ms, but the panel runs at 121.38 Hz (`display refresh 121.38 Hz`).
     - A 33.33 ms present lands on 4 refresh periods (32.95 ms) most of the time and on 5 (41.2 ms) about every
       22nd frame. The game's 29.97 fps scenes (33.37 ms) drift the same way.
     - That is a visible hitch about 1.4 times a second, not a slower game.
  3. **Something outside the frame timer**, such as audio or movie playback.
- In battle the 8 Elite is in the 60 fps mode, held at 30 fps by the cap (step 2.0). Motion there is correct but
  only 30 frames per second, against the PS4's 60.

## The change: the game speed in the perf line

`b4s_perf_frame` (at every present) now reads sMain's running total +0x48 and its frequency +0x579a8. The total's
growth since the previous present, divided by `hz × mFps`, is the game time of every update in between.
- It subtracts what the border dropped (+0x70).
- It skips intervals after a gap of over 1 s, as the frame count does.
- The monitor divides the sum by the real time between those presents.

The fields are read while the main thread writes them (aligned loads). A torn or reset value is skipped.

The line now ends like this (from the host test):

```
game speed 100% (game clock: 29.9 updates/s of 1.00 frames at 30 fps, limit 4; in its frame limiter at 100% of presents)
game speed 100% (game clock: 30.0 updates/s of 2.00 frames at 60 fps, limit 4; in its frame limiter at 0% of presents)
game speed 42% (game clock: 6.2 updates/s of 4.00 frames at 60 fps, limit 4, 1.7 s dropped after a stall; in its frame limiter at 0% of presents)
```

What each part means:

| Part of the line | What it is |
|---|---|
| `game speed N%` | Game clock against real time. Below ~97 % for more than a moment is real slow motion. |
| `updates/s` | The game's own count (+0x3c). It should equal the presented fps, because one flip is made per update. |
| `frames` | Frames handed out per update: 1.00 at full speed in the 30 fps mode, 2.00 in the 60 fps mode at 30 fps. |
| `at N fps` | The game's mode: 60, or 30 (29.97). |
| `limit` | mDeltaTimeLimite (B4S_DELTA_LIMIT). |
| `fixed step` | Shown when +0x38 is set. |
| `step factor` | Shown when +0x6c is not 1. |
| `s dropped after a stall` | Game time the border threw away. |
| `in its frame limiter at N%` | Share of presents during which the main thread was waiting in the game's own limiter. A high share means the phone has spare time. |

With `B4S_SPEED_SAMPLED=1`, the line also ends with `; sampled per present N%, step S`, the 0.1.3 reading.

**No flag changes the game's pacing, because nothing there is wrong.** The options weighed:
- **Hold the game at the flip:** it already is held. The cap queues flips and the game waits on its frame label.
- **Pace the loop:** the game's own limiter already paces it to its mode.
- **Fix the timer:** the timer is the correct clock.

If the recording shows judder rather than slow motion, a follow-up would pace the cap on whole refresh periods. At
121.38 Hz that means 4 periods = 30.35 fps, with the game's variable step absorbing the difference. That change
belongs in videoout/driver.cpp and vk_swapchain.cpp (DECODE's renderer files), not here.

**Corrections to older notes:**
- **phase3-renderer.md ("battle runs in the game's own 30 fps mode") depends on the scene.**
  - The 8 Elite's battles (1400–1800 draws) read step ~2.0 at 30 fps and 100 %: the 60 fps mode.
  - The owner's Poco battle (owner-2037, 42–84 s) reads step 1.6–2.4 at 14–17 fps and ~100 %: the 30 fps mode.
  - The new line prints the mode.
- **launcher-pkg.md §(m) ("the game's own 30 fps mode steps a fixed 1/29.97 s") is not what the code does.**
  - The 30 fps mode is the same variable step, with its limiter at 29.97 fps. tester-013, with B4S_FPS30 at 21 fps,
    reads 96 %.
  - A fixed step is the separate +0x38 switch. The 0.1.2 reading (step 1.00 at 24.7 fps, 83 %) may have come from a
    scene with that switch on. The new line shows "fixed step" when it is.

## Tests

### Host (done)

`bash tools/bench/game_speed_test.sh` (Linux or WSL, ~20 s). It compiles perf_android.c against a model of the
update above: the limiter with its partial stores, the clamp with carry-over, the border, and a 30 fps cap that
holds the loop. It checks four cases. Run on 2026-12-06, all four passed:

| Case | Setup | Game speed | In limiter | Old reading |
|---|---|---|---|---|
| fast30 | 30 fps mode, work 8 ms | 99.9 % | 100 % of presents | 24.2 % |
| slow30 | 30 fps mode, work 45 ms (22 fps) | 100.0 % | 0 % | 100 % |
| cap60 | 60 fps mode held at 30 by the cap | 100.0 % | 0 % | 100 %, 2.00 frames/update |
| tooslow | 60 fps mode at 6 fps, limit 4 | 40.5 % | 0 % | 39.9 %, with "1.7 s dropped after a stall" |

### Poco X6 (owner)

**1. Install.** Package `build/speed/libmain.so` (below) as `build/app-native/jniLibs/arm64-v8a/libmain.so`, then
`powershell -File tools\app\build_apk.ps1 -Mode apk -Version 0.1.3-devN -Code N`. In env.txt:
`BB_FRAME_STATS=1`, `B4S_GPU_STATS=1`, `B4S_SPEED_SAMPLED=1`.

**2. Make the Poco fast in the 30 fps mode.**
- Preset Ringan, "Kunci 30 FPS".
- Either Lanjutan › "Mode 30 fps bawaan game" (B4S_FPS30), and stay ~30 s in the title and main menus;
- or, without it, go through a stage's briefing into the intro: owner-2037 at 117–120 s read 44–56 % there.

Expected:
- `game speed 97–103% (game clock: ~29.9 updates/s of ~1.00 frames at 30 fps ...; in its frame limiter at` a high
  share`)`;
- with `; sampled per present` well below 100 %.

That confirms on a phone that the old reading was the artifact.

**3. Real-time check against a stopwatch.** In the same setting, compare a stretch of game time with a stopwatch,
or with a screen recording that shows the status-bar clock. Use a stage's battle timer if it has one, else a
scripted intro or a known animation. They should match within a second per minute.

**4. Negative control.** Use `B4S_DELTA_LIMIT=2` (the game's own clamp) on a 60 fps mode screen where the Poco
runs below 30 fps: the screens before a battle, where owner-2037 at 18–35 s read 15–22 fps with step 2.7–4.0.
Expected:
- the new line drops to about 2 × fps / 60, i.e. 50–73 %;
- `frames` sits at 2.00;
- a stopwatch shows the game lagging by the same factor.

That shows the new line does catch real slow motion.

### What to ask the 8 Elite tester

1. Install the APK with this libmain. Keep "Kunci 30 FPS". env.txt: `BB_FRAME_STATS=1`, `B4S_GPU_STATS=1`,
   `B4S_SPEED_SAMPLED=1`.
2. Make two screen recordings of 60–90 s each, with something that keeps real time visible (the status-bar clock,
   or a stopwatch on another screen):
   - one in battle, with the stage's timer on screen if there is one;
   - one of the stage intro after the briefing, the scene where 0.1.3 read 20–30 %.
3. Send `game.log`, `game-prev.log` and `device.txt` from the same run.
4. Describe in words what looks slow: everything (movement, timer and voices), or that the motion is not smooth
   (hitches).
5. If possible, one more battle recording with the phone's refresh rate set to 60 Hz in Settings › Display. That
   tests the 121 Hz judder candidate: 30 fps divides 60 Hz evenly.

A message for the tester (Indonesian):

> Tolong pasang versi uji ini, tetap pakai "Kunci 30 FPS". Rekam layar 1–1,5 menit saat battle (usahakan timer
> stage atau jam di status bar terlihat) dan satu lagi saat intro stage setelah briefing. Kirim game.log,
> game-prev.log dan device.txt dari sesi itu. Jelaskan juga: yang terasa lambat itu semuanya (gerakan, timer,
> suara) atau gerakannya tidak mulus/patah-patah? Kalau bisa, rekam sekali lagi dengan refresh rate layar diset
> 60 Hz di Pengaturan › Layar.

**How to read their log:**

| What the log shows | What it means |
|---|---|
| New `game speed` ~100 % and the recording's in-game timer matching real time | No slow motion. The old numbers were the artifact. Whatever looks wrong is pacing: look at the 60 Hz recording. |
| New `game speed` well below 100 % | Real slow motion. Check: `updates/s` against the presented fps, `fixed step`, `step factor`, `s dropped after a stall`. |

## Build

**libmain:** built on rn4qsla (merge agent `speed`, base HEAD f1b78b0, in the shared tree with the other agents'
applied changes of 2026-12-06 evening). Clean build, 0 warnings.
- Path: `build/speed/libmain.so` (on the host: `~/ag/speed/out/libmain.so`).
- sha256 `11ee8874ecd229ec8768facd6616ed278c80016d663d476e31cd0856e534ce1e`
- md5 `4dd2568f12da5a3bdd0b6ac744894cbf`
