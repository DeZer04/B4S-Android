# Input latency, part 3: why the read timing never waited on a phone (2026-12-11)

Base: static-recomp `891aead` (1.1.1-dev17 has `B4S_INPUT_JIT` on by default,
[input-latency-2026-12-11.md](input-latency-2026-12-11.md)), worktree `wt-inputlat3`, branch `input-latency-3`. Nothing
here ran on a phone: two dev17 tester logs, the code and the host model are the evidence.

Marks: **[M]** measured (tester logs), **[V]** verified here (code, host model, host test, syntax check), **[I]**
inferred.

## Short answer

- **On the phones it never waited** [M]. POCO F4 (Adreno 650, TurnipZ, Tinggi 720p + wide, 30 cap at 121 Hz,
  `b4s-log-1.1.1-dev17-20261211-154857.zip`): `B4S_INPUT_JIT on: waited 0.0 ms a read` in 212 of 212 windows, lead
  96-114 ms, margin at its ceiling 16.5 ms, "152 frames late (cap slot or GPU)" of 152 in a window, 2.0 frames queued at
  every read; read -> shown 143.7 ms in its 211 windows at the cap (dev14 in the same zip: 145). POCO X3 NFC (Adreno 618,
  `...-154921.zip`): mostly under its cap (24 fps), lead 99-119 ms, no wait (as intended there).
- **Cause** [V]: the GPU watch was handed each frame at its **present**, which runs after the cap has released the
  frame. It then noted the frame's GPU work "done" at that moment, not when the GPU finished. So:
  1. the lead (read -> SubmitAndFlip, then -> the frame queued and its GPU work done) held the hold and the whole cap
     wait: ~30 (read -> SubmitAndFlip) + 11 (GPU path) + 20 (hold) + 30 (cap) + present ≈ 96-114 ms, against a slot
     ~66-100 ms away: `slot - lead - margin < 0` on every read;
  2. every frame looked late on the GPU (its "done" after its release), so the margin climbed to half a period.
  The lead also held two smaller queue waits: the game's own wait for the frame before to retire, inside its pass
  (gnmdriver.cpp `WaitPreviousFrameAtSubmit`, ~25 of the ~30 ms between the read and the SubmitAndFlip), and the flip
  hold (the frame's queued time rather than its ready time). Those shrink as the reads wait, so alone they only slow the
  start; the watch's hand-off made the lead hold the cap wait whatever the reads did.
- **Fix** [V]: the watch gets the frame at PrepareFrame (`driver.cpp` SubmitFlipInternal, before the hold), the frame's
  ready time is noted there too, and the lead is the work alone (`input_jit.h` `b4s_jit_lead`): the main thread's part
  less the guest's waits for the GPU queue between its read and its SubmitAndFlip (`b4s_lat_note_guest_wait` from
  `WaitPreviousFrame`, `WaitGpuIdle` and the GPU label waits), plus the GPU path from its turn to the frame ready or its
  GPU work done. The guard and every other rule stay.
- **Expected on the POCO F4** [I]: the host model fitted to that log (139 ms without the JIT, 2.0 frames queued, the
  dev17 code waiting 0 ms with a lead of 93 ms, as the phone) gives **139 -> 91 ms read -> shown** with the fix (reads
  wait 26 ms, 1.0 frame queued, the hold 0.6 ms, the same 30.3 fps, 0.3 hitches a minute). On the phone: ~95-105 ms
  read -> shown, ~115-125 ms press -> shown (from ~145 / ~166).
- **The "truncated" line** [M]: in both zips every `Input latency:` line is whole (711-717 bytes, all 212 + 90 of
  them end with "after a read that waited"; checked byte by byte). The cut seen was a viewer's. The JIT's numbers now
  have a line of their own (`Input JIT:`), each line built in a buffer and written with one call (stdout is unbuffered:
  one write, never interleaved with another thread's output), both well under 1 KiB.

## 1. The two logs [M]

Stage means over each log's 5 s windows (the cap held: frames >= 93 % of the cap):

| Log | Windows | fps | read -> submit | GPU path | hold | cap release | present | shown | read -> shown | queued at a read | JIT |
|---|---|---|---|---|---|---|---|---|---|---|---|
| POCO F4 dev17, at the cap | 211 | 30.4 | 61.3 | 11.3 | 20.0 | 30.1 | 2.7 | 17.8 | 143.7 | 2.0 | waited 0.0; lead 96-114; margin 16.5 |
| POCO F4 dev14 (its 1.1.1-dev14 log) | | 30.4 | 61.6 | 16.3 | 14.6 | 29.6 | 3.0 | 20.3 | 145.1 | 2.0 | off |
| POCO X3 NFC dev17, below the cap | 67 | 23.8 | 79.5 | 20.7 | 0.0 | 0.1 | 2.7 | 38.1 | 143.4 | 1.0 | waited 0.0; lead 99-119 |
| POCO X3 NFC dev17, at the cap | 23 | 29.4 | 65.9 | 13.7 | 0.2 | 4.3 | 2.6 | 32.8 | 144.0 | 1.5 | waited 0.0 |

The F4's line on a typical window: `... lead 96.1 ms, margin 16.5 ms, 152 frames late (cap slot or GPU), 0 after a read
that waited`. "152 of 152 late" with the cap waiting ~30 ms per flip is only possible if the GPU work is noted done
after the release: the frames reach the cap early (flip -> cap release 28-30 ms in the `Latency:` line), so they are not
late at the cap.

## 2. The code path [V]

- `vk_presenter.cpp` `Presenter::Present` called `B4sPacing::WatchGpu(device, frame->ready_semaphore,
  frame->ready_tick, ...)` with the seq of the frame being presented (`SetPresenting`, `driver.cpp` `Flip`, on the swap
  thread after `PresentThread` released the request at its slot).
- `b4s_pacing.cpp` `GpuWatch::Run` waits on that semaphore and calls `b4s_lat_note_gpu_done(seq, NowNs())`: when the GPU
  had finished long before (the usual case: ready at PrepareFrame, then ~20 ms held, then ~30 ms at the cap), "done" is
  the moment the watch woke after the present began.
- `input_latency.c` `b4s_lat_note_gpu_done`: lead = `(submit - pass_read) + (max(queued, gpu_done) - max(submit,
  prev.queued))`; `jit_note_late`: late when `gpu_done > release + 0.5 ms`: every frame.
- `gnmdriver.cpp`: with honest labels (the default) a pass's third submission and later ones
  (`BB_SUBMIT_AHEAD` 2) wait in `WaitPreviousFrameAtSubmit` for the frame submitted in the pass before to retire (its flip
  past the hold, its GPU work done). That wait falls between the pad read and the SubmitAndFlip: the 30 ms "read -> its
  pass's SubmitAndFlip" on the F4 (61.3 - one 33 ms period), while the GPU label waits are ~0 there.

## 3. The fix [V]

| File | Change |
|---|---|
| `runtime/gpu/shadps4/core/libraries/videoout/driver.cpp` | `SubmitFlipInternal`: after PrepareFrame, `b4s_lat_note_ready(seq, ready)` and `B4sPacing::WatchGpu(seq, semaphore, tick)`; `Flip` no longer names the presented frame for the watch |
| `runtime/gpu/shim/b4s_pacing.{h,cpp}` | `WatchGpu(seq, semaphore, tick)` with the device from `SetWatchDevice` (the presenter, at each game frame's PrepareFrame); `SetPresenting` gone |
| `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp` | `SetWatchDevice` after the game frame's flush; no hand-off at the present |
| `runtime/b4s/input_jit.h` | `b4s_jit_lead`: the work alone (shared with the host model) |
| `runtime/b4s/input_latency.{h,c}` | `b4s_lat_note_ready`, `b4s_lat_note_guest_wait`; per frame the guest's queue waits between its pass's read and its submit (`blocked`); the lead from `b4s_jit_lead` with the ready time; the `Input JIT:` line (the wait, the lead as the pass + the GPU path, the blocked time, the margin, late frames, the guard); one write per line |
| `runtime/gpu/shadps4/core/libraries/gnmdriver/gnmdriver.cpp` | `WaitPreviousFrame` and `WaitGpuIdle` report their wait (`B4S_ANDROID` only) |
| `runtime/b4s/label_wait.c` | a GPU label wait reports its wait |

The new line:

```
Input JIT (5.0 s): waited 25.6 ms a read (max 31.0, 151 reads); lead 37.1 ms (the work alone: the pass 5.0 + the GPU path 22.0, mean; the game blocked on the GPU queue 0.1 ms a pass); margin 3.3 ms; 0 frames late (cap slot or GPU), 0 after a read that waited
```

(illustrative values). The `Input latency:` line ends with `B4S_INPUT_JIT on: waited X ms a read (the "Input JIT:"
line)`.

## 4. The host model as a regression test [V]

`tools/bench/input_jit_sim.cpp` now models what the phones showed:

- `BB_SUBMIT_LOCK=frame` as the runtime has it: the pass's later submissions wait, after the pad read, for the frame
  submitted in the pass before to retire (`gate_after_read_ms`);
- the GPU watch seeing a frame's work done when it waits for it: from the present on (1.1.1-dev17, `legacy`) or from
  PrepareFrame on (now), plus 0.2 ms of wake-up;
- the lead of 1.1.1-dev17 (`legacy`) or the runtime's own `b4s_jit_lead`.

Two scenarios are fitted to the logs, each run without the JIT, with dev17's JIT and with today's:

| Trace | Log | Model: off | dev17 code | now |
|---|---|---|---|---|
| POCO F4, 30 cap @ 121 Hz | read -> shown 143.7, 2.0 queued, lead 96-114, waited 0 | 139.1 ms, 2.0 queued, blocked 25.7 ms in the pass | 139.1 ms, **waited 0.0, lead 92.8** | **90.9 ms**, waited 25.6, lead 37.1, 1.0 queued, hold 0.6, 30.3 fps, 0.3 hitches/min |
| POCO X3 NFC, under its 30 cap @ 60 Hz | 143.4 ms at 23.8 fps, waited 0 | 138.5 ms at 24.7 fps | waited 0 | waited 0, same |

Checks (17 per trace set): the model within 12 % of the log's read -> shown; the dev17 code waits less than 0.5 ms and
its lead is the log's within 15 ms (F4); two frames queued without the JIT; with today's code the reads wait 10 ms or
more, at most one frame stays queued, read -> shown drops by 25 ms or more, the same fps within 2 %, at most 6 hitches a
minute more, the guard stays quiet; under the cap (X3) no wait and no latency added. All 117 checks of the model pass;
`input_latency_test.sh` 23 + 9 (new: the guest's queue wait taken out of the lead's pass, a frame's GPU work seen done
during the hold counted, the `Input JIT:` line).

Which part mattered (model variants, not kept): the watch's hand-off alone decides. With the watch at PrepareFrame and
dev17's lead formula (queue waits in), the model ends at the same 91 ms (the in-pass wait and the hold shrink as the
reads wait); with the new formula but the watch at the present it waits 21 ms but keeps 2 frames
queued (118 ms) and 8 checks fail. The exclusions stay: the lead is then right from the first frames instead of after
a few lead windows.

## 5. Risks [I]

- The fix lets the JIT do what it was designed to do on phones for the first time: everything in the 2026-12-11 note's
  risks applies now for real (a heavy moment after a quiet one shows a refresh late; the guard rests or stops it).
- `b4s_lat_note_guest_wait` counts waits from every guest thread; one that ends between a read and its submit on another
  thread is taken out too. The lead can then be short by that much; the margin (+2 ms per late frame) and the guard
  answer that.

## 6. Poco X6 / POCO F4 check

dev18 (or a build with this branch), env.txt `BB_FRAME_STATS=1`, Batas FPS 30, a battle and the main menu:

- `Input JIT:` lines: `waited` 15-30 ms a read where the cap holds, `the game blocked on the GPU queue` ~0-2 ms a pass,
  `0 after a read that waited` (a few at most), margin near 3.3 ms;
- `Input latency:`: `at a read` ~1.0 frames (was 2.0), `low-latency hold` ~0-2 ms (was 20-30), `read -> shown` ~95-105
  ms on the F4 (was 144), the fps unchanged;
- A/B `B4S_INPUT_JIT=0` gives the old numbers.

## 7. Files for the libmain rebuild

`runtime/b4s/input_jit.h`, `runtime/b4s/input_latency.c`, `runtime/b4s/input_latency.h`, `runtime/b4s/label_wait.c`,
`runtime/gpu/shadps4/core/libraries/gnmdriver/gnmdriver.cpp`, `runtime/gpu/shadps4/core/libraries/videoout/driver.cpp`,
`runtime/gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp`, `runtime/gpu/shim/b4s_pacing.cpp`,
`runtime/gpu/shim/b4s_pacing.h`. Syntax-checked with the NDK r28c clang for aarch64 (the C files with `-Wall -Wextra`,
0 warnings; the C++ ones with the Android build's forced includes, 0 errors). No Java change.
