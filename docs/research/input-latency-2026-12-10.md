# Input latency: from the press to the screen (2026-12-10, agent INPUTLAT)

> Update 2026-12-11: `B4S_INPUT_JIT` is on by default with low latency mode, behind a guard, and gamepad moves are
> unbuffered: [input-latency-2026-12-11.md](input-latency-2026-12-11.md) (with the measured table of the dev13-dev16 logs).

Base: static-recomp `306d590`, worktree `wt-inputlat`, branch `inputlat`. The owner's report: "controllnya delay semua
user mengeluhkannya" (every user says the controls lag). Nothing here ran on a phone: the tester logs of today, the
v1.02 eboot (disassembly), a host model of the frame path and host tests are the evidence.

Marks: **[M]** measured (tester logs), **[V]** verified here (disassembly, code, host test, build), **[I]** inferred
(the model, estimates).

## Summary

- **Most of the delay is a queue of whole frames after the pad read, not the input side.** On a phone that holds the
  30 fps cap with room to spare (Adreno 6xx/7xx/8xx in menus and light battles), the frame that carries a pad read is
  shown about **4 cap periods** later: ~147 ms at 120 Hz, ~164 ms at 60 Hz, plus ~17 ms from the touch to the read
  [I: the model, which reproduces the measured waits: hold 30 ms, SubmitDone wait 29 ms, flip to cap 20-32 ms]. One
  period is the engine's own (its rendering thread builds a frame one pass after the update); **two periods are idle
  queueing** in three places that each looked small in the logs: the game's sceGnmSubmitDone (waits ~29 ms a frame),
  the B4S_LOW_LATENCY flip hold (~30 ms a flip) and the cap slot (~20-32 ms).
- **New: `B4S_INPUT_JIT=1`** moves that waiting in front of the game's pad read, so the read happens as late as the
  cap slot allows. Model: read -> shown 164 -> 82 ms at 60 Hz, 147 -> 65 ms at 120 Hz, 81 -> 47 ms at a 60 fps cap,
  the same fps, no added hitches; nothing changes on a phone slower than the cap [V: host model with the runtime's
  own decision code]. Off by default in this build; proposed on after one phone A/B (section 4.5).
- **New: the `Input latency:` line** (every 5 s, on by default) measures the whole chain per frame from the game's
  own read (and from the touch's or key's event time for presses): read -> the game's submit -> GPU path -> hold ->
  cap -> present -> shown.
- **LOW_LATENCY coverage (a):** it was off for every Mali older than the G720 MC6 by the launcher's own gate
  (`GameActivity.lowLatencyInForce`), which explains every Infinix X6853 / realme / itel G57, G52, G76 and G615 session
  [V]; the one Adreno 830 session with it off had `B4S_LOW_LATENCY=0` in env.txt (a Mali test arm of 0.1.3-dev36) [M].
  The mode is now **in parts**; those Malis get the hold, `BB_FRAMES_AHEAD` 1 and no display-time hold, without the
  swapchain part (minimum images, MAILBOX) that the hangs came with.
- **The flip hold is not what holds frame generation at 20-23 fps on a 60 Hz panel** (Adreno 830, dev11): the real
  frame rate follows how long frame generation's present call takes (26 ms: 30 fps; 39-44 ms: 22-25 fps; its x3
  mode: 20.8 fps), and the swap thread runs those presents back to back with or without the hold [M]. The hold is
  unchanged; `B4S_LOW_LATENCY_OFF=hold` gives the A/B.
- **The "20 fps lock" on the Poco X3 NFC and realme RMX3363 is the thermal governor's cap (30 -> 20), not the hold**:
  the `Pacing:` lines say "cap 20 fps paced at 3 refresh periods" and the governor printed "frame cap 30 -> 20 fps" [M].
- **GPU-bound Malis (Infinix G57):** flip -> shown 129-226 ms, of it 101-177 ms between the release and the present
  returning, with 1.0-2.0 flips queued [M]: the GPU path ran two frames ahead of the GPU (`BB_FRAMES_AHEAD` 2) and one
  flip waited behind the presenting one. The hold and frames-ahead 1 now apply there (estimate: -1 to -2 frames).
- **Touch:** presses already went out at ACTION_DOWN with no slop and the buzz after the send. Moves (sticks, d-pad,
  a thumb sliding to another button) were batched to the next display frame: now unbuffered (up to 8-17 ms sooner).
  Gamepads: SDL's events reach the runtime on the UI thread at once [V].

## 1. The frame path (verified)

### 1.1 The game's main loop and its threads [V]

From the v1.02 eboot (`build/out/boot.bin`, BBPROBE2; relocations applied for the vtables; capstone):

| What | Where | Thread |
|---|---|---|
| Main loop body, one pass per frame | `0x13f0` | SDLThread (the game's main thread) |
| sMain update, the frame timer and the game's own frame limiter (the 30 fps mode) | `0xdabe40`, called at `0x1428`, first in the pass | main |
| Kick the rendering thread for the previous pass's draw lists (`[+0x6789c]++`, `[+0x67898]` toggles, `sceKernelSignalSema([+0xd8])`) | `0xdbfb90`, called at `0x14a8` | main |
| The systems' moves (vtable slot `+0x38`), among them the pad system's move -> `scePadReadState` | `0x24ea0` -> `0xdb35e0` -> `0xdb3a70` (call `0xdb3ad3`) | main |
| sRender's move (`+0x38` = `0xdc2590`), the draw | called at `0x16c7` | main |
| Wait for the rendering thread (`sceKernelWaitSema([+0xe0])`, then the frame label spin, patched to sleep) | `0xdbec30` | main |
| `sceGnmSubmitAndFlipCommandBuffers` of context `([+0x6789c] - 1) mod 3`, then `sceGnmSubmitDone` | `0xdbfdf0` (`0xdbff3a` -> `0xdbce00` -> `0xdbcf71`; `0xdbff59`), called at `0x170d` | main |
| The rendering thread: `WaitSema([+0xd8])`, build the command buffers, `SignalSema([+0xe0])` | entry `0xdbe020` | "rendering" (+4 "renderingSub") |

So the pad is read once per pass, on the same thread that submits (the logs: "game reads 30.0/s on SDLThread"
[M]), and a read's update is drawn in that pass, turned into command buffers by the rendering thread during the next
pass, and submitted at the end of the next pass. **The frame that can show a read is the second SubmitAndFlip after
it** (the one in the same pass carries the previous pass's read). That one pass is the engine's own latency (one
frame, ~33 ms at 30 fps): as on the PS4.

### 1.2 What paces the pass (the gates) [V]

- **sceGnmSubmitDone** of pass i waits until the frame submitted in pass i-1 is *retired* (`gnmdriver.cpp`
  WaitPreviousFrame; `liverpool.cpp` SignalDecodedFrames: retired = recorded past its flip, then its GPU work done).
- **The B4S_LOW_LATENCY hold**: the thread that runs the flip interrupt (the recorder, in stream order) holds the next
  flip until the previous flip's present returned (`driver.cpp` SubmitFlipInternal). A frame retires only after its
  flip got past the hold.
- **BB_FRAMES_AHEAD** (1 with the mode, else 2): PrepareFrame waits for the GPU to finish the frame 1 (2) flips back.
- **The display buffers**: the game draws into buffer `n mod 3`, freed when flip n-2 is released.
- **The cap** (`PresentThread`): one flip per slot; a late flip goes out on arrival.

With a cap that binds and a fast GPU, these settle into a steady state where every pass waits ~one frame in
sceGnmSubmitDone, every flip waits ~one frame in the hold, and every released flip waited most of a frame for its slot.
At a read, three frames are ahead of the read's own: one at the cap, one at the hold, one in the rendering thread.

### 1.3 The model against the logs [V/M]

`tools/bench/input_jit_sim.cpp` models exactly these gates (main loop, rendering thread, SubmitDone, GPU path,
frames-ahead, hold, display buffers, cap with the vsync grid, present, display). With a fast phone in menus (pass 4 ms,
GPU path 3 ms, GPU 4 ms) it gives:

| | Model | Adreno 830 menus, dev11 (`up-...-173752`) [M] |
|---|---|---|
| Hold per flip | 30.3 ms | 29.7-29.9 ms |
| sceGnmSubmitDone wait per frame | 29.3 ms | 28.6-29.4 ms |
| Flip -> cap release | 32.3 ms | 18-20 ms (its present took 12 ms: frame generation) |
| Read -> shown | 147 ms (120 Hz), 164 ms (60 Hz) | not measured before this change |

Three independent waits agree, so the queue depth (three frames ahead of a read) is the code's steady state, not a
guess. The new line measures the total directly.

## 2. Measured per phone class (tester logs of 2026-12-10; mean of the last 30 `Latency:` lines) [M]

| Class (sessions) | fps | LL | held | flip -> cap | release -> present | present -> shown | flip -> shown | SubmitDone wait | press -> read |
|---|---|---|---|---|---|---|---|---|---|
| Adreno 618/650/720/730/830 at the 30 cap (101141, 120440, 121616, 68974852, bd19d4b1, 163449, lite-130020, dev11-180428) | 29-30 | on | 14-31 | 18-32 | 1.6-7 | 18-31 | 41-62 | 10-19 (menus 29) | 14-20 |
| Adreno 830 + frame generation, 60 Hz panel (dev11-172803) | 22.2 | on | 9.2 | 0.8 | 44.3 | n/a | 45 | 28 | 21 |
| Adreno 610/618/642L/650 in battle under the cap (093508, 121708, dev8-1234xx, dev8-141743) | 17-25 | on | 2-33 | 4-38 | 2-172 | 30-45 | 58-242 | 5-59 | 21-40 |
| Mali-G57 MC2 Infinix X6853, PanVK faux123 / malisx2 (082536, 085721, 102324, 104347, 105844, dev8-095052, dev8-100651) | 14-25 | **off** | - | 0.2-8.9 | **81-177** | 26-68 | **129-226** | 3.5-38 | 25-58 |
| Mali-G720 MC7/MC8 (120931 malisx2, dev8-133101 and 141620 PanVK r10) | 29-41 | on | 0-8 | 0.2-19 | 2.4-4.1 | 30-49 | 34-70 | 4 | 13-18 |
| PowerVR BXM-8-256 (Bs4Logs, lite-180353) | 8-16 | on | 0.6-2.3 | 1.5-3.2 | 15-93 | 57-78 | 74-174 | - | 69+ |
| Xclipse (Samsung SM-S942B) at its 60 fps (nd-135208, -145126, -145857) | 55-60 | on | 0 | 0.6-1.4 | 1.1-1.5 | 24-26 | 27-28 | 0 | 9 |

"Held", "flip -> cap" and the SubmitDone wait add up to how long a frame was ready before it was needed: 45-65 ms on
the fast Adrenos at 30 fps. That idle time is what the JIT takes (section 4).

## 3. LOW_LATENCY coverage (a) and the parts

### 3.1 Why it was off [V/M]

| Sessions | Why |
|---|---|
| Every Mali older than the G720 MC6 (Infinix X6853 G57 on faux123 and malisx2, realme G57/G52, itel G57, G76, G615) | `GameActivity.lowLatencyInForce()`: `!mali() \|\| DeviceInfo.bigNewMali(gpu)`; the device line says "low latency mode: off" |
| Adreno 830 (Xiaomi 15, `up-2da2e527`, 0.1.3-dev36) | env.txt `B4S_LOW_LATENCY=0`, `B4S_PRESENT_MODE=fifo`, `B4S_FRAG_SUBGROUP=off`: the Mali test arm of that day, left in env.txt. env.txt wins over the launcher; the device line (written before env.txt is applied) still said "on" |
| Every other session in the table | on |

No version default and no preset turns it off; a player can, with the switch (saved `low_latency`).

### 3.2 The parts and their evidence

`B4S_LOW_LATENCY_OFF=<comma list>` switches parts off (`shim/b4s_pacing.cpp` Parts):

| Part | What | Touches the driver? | Hang evidence (gpu-stall-transition-2026-12-08.md, permanent-freeze-2026-12-08.md, GameActivity's dev38 note) | Default |
|---|---|---|---|---|
| `hold` | the next flip waits for the previous present (100 ms at most) | no | none: "not the flip path and not low latency" | on |
| `ahead` | `BB_FRAMES_AHEAD` 1 | no (a wait on our own timeline) | ruled out: freezes with 1 and with 2 | on |
| `timing` | no desired present time (the present's own time) | a VK_GOOGLE_display_timing value | none | on |
| `swapchain` | minimum images, MAILBOX (else FIFO_RELAXED) | yes | "Malis with PanVK hung entering battles with MAILBOX and the low-latency image count (a G52 with faux123, a G615 with JimVulkan r10)" | on, **off on a Mali older than the G720 MC6** (any driver) |

The launcher (`AppFiles.lowLatencyPartsOff`, `GameActivity`) sets `B4S_LOW_LATENCY_OFF=swapchain` for those Malis and
the mode on for everyone; the Malis keep `B4S_PRESENT_MODE=fifo` and PanVK's present thread as before. On the vendor
drivers (malisx2, the phone's own) the swapchain part has no evidence either way; it stays off there until an A/B
(env.txt `B4S_LOW_LATENCY_OFF=` with nothing after `=` gives every part).

### 3.3 Cost on GPU-bound phones [M/I]

- The hold never stalls the bottleneck: a flip waits only after its frame's GPU work and its present preparation
  were submitted (PrepareFrame before the hold), so the busiest stage always has the next frame queued [V by code].
  The Adreno 610/618/650/642L and PowerVR sessions ran with the whole mode on at 8-25 fps, held 0.6-33 ms a flip [M].
- `BB_FRAMES_AHEAD` 1 is the part that can cost fps where the GPU is the limit: an early note in `vk_presenter.cpp`
  says 2 gave 15 -> 19 fps in an X6 battle at 540p; the owner's later dev24 test found the same fps with the mode
  [M, older builds]. The G57 sessions are GPU-bound: their A/B is in the test plan (`B4S_LOW_LATENCY_OFF=swapchain,ahead`
  against the default).

## 4. B4S_INPUT_JIT (`runtime/b4s/input_jit.h`, `input_latency.c`)

### 4.1 What it does

In the game's `scePadReadState` of user 1, on the thread that also submits the frames (the main loop), before the
pad is sampled and outside every lock, the read may sleep:

- **slot** = the cap's next release (exported by `PresentThread` after each release: `b4s_lat_note_slot`) + one
  period per frame submitted and not yet released;
- **lead** = the maximum over the last 64 frames of: the pass's read -> its SubmitAndFlip, plus SubmitAndFlip (or the
  GPU path becoming free) -> the frame queued and its GPU work done. The GPU work is timed by a watch thread
  (`b4s:gpuwatch`) that waits on each presented game frame's timeline tick (only with the JIT);
- **margin** = 2 ms or a tenth of the period, +2 ms whenever a frame reached the cap after its slot or its GPU work
  ended after its release, -0.25 ms after 64 frames in a row on time, at most half a period;
- **wait** = slot - lead - margin - now, never making the gap between two reads longer than 1.06 periods (the queue
  drains over many frames: the variable time step sees steps at most 6 % long), at most 2 periods / 50 ms.
- **No wait** when there is no cap, the slot is in the past, more than 4 of the last 32 releases were late (the phone
  is slower than the cap), no frame was measured yet, with frame generation, or on any other thread.

The game's speed: the pass period stays the cap's, only the read moves inside it; `B4S_DELTA_LIMIT` (6 frames) is far
above the 6 % stretch. The 24/30/40/60 caps and 60/90/120 Hz panels: the slot is the cap's own (with
`B4S_PACE_VSYNC` on the vsync grid).

### 4.2 Model results (`tools/bench/input_jit_sim.sh`) [V]

| Scenario | read -> shown off | on | fps off / on | hitches/min off / on | read waits |
|---|---|---|---|---|---|
| fast phone, menus, cap 30 @ 60 Hz | 164 ms | **82 ms** | 30.0 / 30.0 | 0 / 0 | 29 ms |
| fast phone, menus, cap 30 @ 120 Hz | 148 ms | **65 ms** | 30.0 / 30.0 | 0 / 0 | 29 ms |
| mid phone, battle, cap 30 @ 120 Hz, 5 % slow passes | 145 ms | 116 ms | 30.0 / 30.0 | 0 / 0.6 | 15 ms |
| mid phone, battle, cap 30 @ 60 Hz, spikes | 162 ms | 134 ms | 30.0 / 30.0 | 0 / 0 | 15 ms |
| near the cap (27 fps) | 121 ms | 121 ms | 27.2 / 27.2 | same | 0 |
| GPU-bound (17 fps) | 199 ms | 199 ms | 17.0 / 17.0 | same | 0 |
| fast phone, cap 60 @ 120 Hz | 81 ms | **47 ms** | 60 / 60 | 0 / 0 | 13 ms |
| mid phone, cap 40 @ 120 Hz | 114 ms | 82 ms | 40 / 40 | 0 / 0 | 13 ms |
| no cap | 53 ms | 53 ms | 71 / 71 | same | 0 |

46 checks pass (same fps within 2 %, read gap within 6 %, latency down where the cap binds, unchanged where it does
not, at most 6 hitches a minute more, the decision function's edge cases).

### 4.3 Expected savings from the logs [M/I]

What a frame waited after it was ready (hold + flip -> cap + SubmitDone wait) less ~8 ms of margin and variance:

| Session | GPU | fps | ready early | JIT could take |
|---|---|---|---|---|
| bd19d4b1 | Adreno 650 | 29.9 | 65 ms | ~57 ms |
| lite-130020 | Adreno 618 | 30.0 | 61+ | ~53 |
| 120440 / 101141 | Adreno 720 | 30.2-30.4 | 60-61+ | ~52-53 |
| 121616 | Adreno 650 (Lite) | 28.6 | 57+ | ~49 |
| 68974852 | Adreno 730 | 29.9 | 48 | ~40 |
| 163449 | Adreno 830 | 29.9 | 46+ | ~38 |
| dev11-180428 | Adreno 610 | 29.3 | 45 | ~37 |
| dev8-133101 / 120931 | Mali-G720 MC7 | 29-30 | 27-32 | ~19-24 |
| 102030, 074801 (Poco X6 battle) | Adreno 710/730 | 24-29 | 11-12 | ~4 |
| GPU-bound sessions, Xclipse at 60 | | | ~0 | 0 |

("+": the session had no `Gnm:` line, so its SubmitDone wait is missing from the sum.) So: ~40-55 ms less on the
fast Adrenos at a 30 cap, ~20 ms on the G720s, little in heavy battles on the X6 class, nothing where the GPU is the
limit.

### 4.4 Risks

- **A slow frame after a quiet stretch** now shows one refresh late instead of being absorbed by the queue (the old
  queue hid it by being late all the time). The 64-frame lead window and the growing margin keep that rare (model: 0.6
  hitches a minute with 5 % slow passes); the `Input latency:` line counts "frames late".
- **The drain**: for up to ~1.5 s after the JIT engages (a new scene, a cap change) the game's steps are up to 6 %
  longer: motion ~6 % faster for that while.
- **The model is a model**: the stage times are from the logs, the code paths from the source; the GPU watch's timing
  and the recorder's real ordering are what the phone test checks.

### 4.5 Default

`B4S_INPUT_JIT` is off in this build (env.txt `B4S_INPUT_JIT=1`). Proposed: on by default (with "Mode latensi
rendah") once the X6 and one Adreno 8xx A/B show the same fps, at most 1-2 % "late" frames, and read -> shown down by a
frame or more.

## 5. The hold, frame generation and the "20 fps lock"

- **Frame generation (Adreno 830, dev11-172803, panel at 60 Hz)** [M]: the 5 s windows pair up as

  | Frame generation line | `Latency:` present returned | real fps | flips (refreshes per frame) |
  |---|---|---|---|
  | x2, 2.0 presents per real frame | 26.2 ms | 29.8 | `4/143/2/2` (2) |
  | x2 | 38.8 ms | 25.6 | `0/55/74` (2 and 3) |
  | x2 | 43.7 ms | 22.9 | `1/5/107` (3) |
  | x3, 2.4-2.9 presents per real frame | 45.7-47.8 ms | 20.8-21.9 | `1/1/102` (3) |

  In every window the flips reach the cap after their slot (flip -> cap 0.1 ms) and the hold waits 6-10 ms for the
  previous present. Without the hold the next flip would be queued those 6-10 ms earlier, but its present still
  starts only when the swap thread is done with the previous one: frame generation's FIFO presents (two or three
  refreshes a real frame at 60 Hz) set the rate, not the hold. So the hold stays as it was (an earlier version of
  this change turned it off with frame generation; withdrawn). A phone A/B would settle it: frame generation at 60 Hz
  with and without `B4S_LOW_LATENCY_OFF=hold`, same scene, the real fps.
- **Poco X3 NFC (Adreno 618, TurnipZ) and realme RMX3363 at 20 fps** [M]: the cap was 20, set by the thermal governor:
  `governor: big cores capped, frame cap 30 -> 20 fps` (X3 NFC: six times in 7 minutes, flipping back and forth) and
  `governor: headroom forecast 1.03 (hot from 0.85), thermal status 3, frame cap 30 -> 20 fps` (RMX3363); the `Pacing:`
  lines say `cap 20 fps paced at 3 refresh periods = 50.00 ms`. With a 20 cap and a frame ready in ~30 ms, flip -> cap
  48 ms and the hold's ~20-30 ms are just the wait for the 50 ms slot. Not the hold, not the JIT; the governor's
  30 -> 20 at 60 Hz is the cap controller's business (agent FPSRATA).
- **Its cost where frames miss the cap** [M/V]: a flip waits only after its frame's GPU work and its present
  preparation were submitted (PrepareFrame comes before the hold), so the next frame's work is already queued for the
  GPU; the GPU-bound sessions with the mode on held 0.6-15 ms a flip at 8-25 fps (one Adreno 642L session 33 ms at
  19 fps, under the governor's 20 cap). The model gives the same fps with and without it below the cap. No change.

## 6. GPU-bound queueing (Mali-G57, PowerVR)

- **Infinix G57 (mode off)** [M]: flip -> cap ~0 (late flips go out at once), but release -> present returned
  101-177 ms and 1.0-2.0 flips not yet presented at each flip. The present thread first waits for the previous
  present's GPU work (`BB_PRESENT_UNLOCKED=2`) and the frame's own submission (`WaitSubmitted`); with
  `BB_FRAMES_AHEAD` 2 the GPU path ran two frames ahead of the GPU, so those waits were a frame or two of GPU queue;
  and one flip sat behind the presenting one. `vkQueueSubmit` takes 6-52 ms a frame there with PanVK faux123 (1.6 ms with malisx2; the `Submit:`
  line), one reason the queue builds.
- **With the parts now on there** [I]: the hold removes the flip queued behind the present (~1 frame, 50-70 ms at
  15-20 fps), frames-ahead 1 removes a frame of GPU queue: flip -> shown 129-226 -> roughly 60-110 ms. The fps check
  is in the test plan (3.3).
- **PowerVR BXM (mode on)** [M]: release -> present 15-93 ms at 8-16 fps is the GPU itself; the mode is already on.
  Nothing more without a faster GPU path.
- No new frames-in-flight cap was added: the existing ones (hold, frames-ahead 1) now reach the phones that lacked
  them.

## 7. Touch and gamepad (review)

| Point | Finding | Change |
|---|---|---|
| ACTION_DOWN of every overlay button | `claim()` sets the button at DOWN and `send()` goes out in the same call; no slop or delay (slop only in the layout editor) [V] | none |
| Moves (sticks, d-pad, a thumb sliding onto another button, the camera slide) | batched by Android to the next display frame (up to 8.3 ms at 120 Hz, 16.7 ms at 60 Hz) | `requestUnbufferedDispatch` at each finger's DOWN: every move at once. Redraws stay once a frame (invalidate coalesces), the per-move cost is a JNI call and the edge note. env.txt `B4S_TOUCH_UNBUFFERED=0` turns it off |
| The buzz | already after the send (input-path.md); the MENU button's buzz is not a game input [V] | none |
| Redraws | only when the drawn state changes (24 knob steps); HWUI renders on its own thread; nothing blocks the next event [V] | none |
| Gamepad keys and axes | `dispatchKeyEvent` -> SDLActivity -> `onNativePadDown` -> `SDL_SendJoystickButton` -> the runtime's event watch, all on the UI thread at once; the 2 ms window-thread pump only matters for HIDAPI pads [V] | none |
| Event times | none were passed | `nativeNoteInputTime(eventNs)` before each touch state and gamepad key/axis event (MotionEvent ns on API 34+, else ms); the runtime counts a press from it |

## 8. The `Input latency:` line

Every 5 s from the VideoOut present thread (`B4S_INPUT_STATS=0` silences it), when frames with a read went through:

```
Input latency (5.0 s, 150 frames): read -> game's submit 36.1 ms (max 41.0) -> GPU path 31.9 (max 35.0) ->
low-latency hold 29.8 (max 33.0) -> cap release 20.1 (max 26.0) -> present returned 1.2 (max 3.0) -> shown 18.0
(max 25.0; display timing, 150 frames); read -> shown 137.1 ms (max 150.0) = 4.11 frames of 33.3 ms; at a read 2.0
frames submitted and not presented (max 3); a read's frame is the 2nd SubmitAndFlip after it; reads 30.0/s on
SDLThread, submits on SDLThread; presses 3: event -> read 18.3 ms (max 31.0), event -> shown 152.0 ms (max 170.2);
B4S_INPUT_JIT off
```

(illustrative values). The stages add up to the total. "GPU path" is from the game's SubmitAndFlip to the flip
prepared (it includes the frame waiting behind the held flip); "shown" needs `VK_GOOGLE_display_timing` and a cap
(without it the total ends at the present, "+ the display"). With the JIT: `B4S_INPUT_JIT on: waited X ms a read
(max), lead, margin, N frames late (cap slot or GPU)`. The exit report adds `Runtime: input latency over N frames:
read -> present, read -> shown`.

Cost: one record per frame in a ring of 64 (relaxed atomics), a sum and a maximum per stage, the line every 5 s. The
reading thread takes no new lock; the GPU path and the present thread take none either.

## 9. Flags and defaults

| Flag | Default | What |
|---|---|---|
| `B4S_LOW_LATENCY` | on (launcher "Mode latensi rendah", on); now on for every GPU | `0` turns every part off |
| `B4S_LOW_LATENCY_OFF` | launcher: `swapchain` on a Mali older than the G720 MC6, else unset | parts to leave out: `hold`, `ahead`, `swapchain`, `timing` |
| `B4S_INPUT_JIT` | off (proposed on after the A/B) | the read waits for its frame's cap slot; not with frame generation |
| `B4S_INPUT_STATS` | on | `0` silences the `Input latency:` line |
| `B4S_TOUCH_UNBUFFERED` (env.txt, launcher) | on | `0`: touch moves batched to the display frame as before |

## 10. Before -> expected after

press -> shown, per class. "Before" = this morning's builds; "after" = this change with the JIT on where it applies.

| Class | Before | After, JIT off (default) | After, JIT on |
|---|---|---|---|
| Adreno 7xx/8xx/650 holding a 30 cap with room (menus, light battles) | ~165-180 ms [I] | same (moves -4..8 ms) | **~80-100 ms** [I] |
| Same at a 60 cap, 120 Hz | ~95 ms [I] | same | ~60 ms [I] |
| X6-class battle near its 30 cap | ~145-165 ms [I] | same | ~115-135 ms [I] |
| Adreno 6xx/PowerVR below the cap (GPU-bound) | 75-250 ms flip -> shown + ~100 ms before [M/I] | same | same (no wait) |
| Mali-G57/G52/G76/G615 (mode was off) | flip -> shown 129-226 ms + ~100 ms before [M] | **~1-2 frames less** (hold, frames-ahead 1, timing) [I] | as JIT off unless the cap binds |
| Mali-G720 MC7/MC8 at 30 | flip -> shown 34-70 ms [M] | same | ~20 ms less [I] |
| Adreno 830 + frame generation, 60 Hz panel | 20.8-29.8 real fps, set by its presents [M] | same | (JIT off with frame generation) |

## 11. Phone test plan

### Poco X6 (Adreno 710, 120 Hz), the owner

All runs: `BB_FRAME_STATS=1`, the same preset, `B4S_FRAME_CAP=30`; read `Input latency:`, `Latency:`, `Pacing:`,
`Frame stats`.

1. **Menus, JIT off vs on** (main menu idle, then tapping the d-pad): `menu-base` (nothing) and `menu-jit`
   (`B4S_INPUT_JIT=1`). Expect: read -> shown ~4 frames -> ~2 frames; "waited ~25-30 ms a read"; "frames late" ~0;
   30.0 fps in both; `Latency:` held ~30 -> ~0, flip -> cap ~30 -> ~5-10.
2. **Battle (Ringan, Osaka)**: `battle_bench.sh lat-base 120 B4S_FRAME_CAP=30` and
   `... lat-jit 120 B4S_FRAME_CAP=30 B4S_INPUT_JIT=1`. Expect the same fps (within 2 %), read -> shown down where the
   battle holds 30, "late" under 2 %, no new hitches in `Frame pacing` (frames over 1.5x median).
3. **A 60 cap** (`B4S_FRAME_CAP=60`, menus): read -> shown ~81 -> ~47 ms in the model.
4. **Camera check (the real number)**: 240 fps video, main menu, d-pad right 10 times a second apart, count the
   frames from the touch to the cursor moving, base vs JIT. Expected ~170 -> ~90 ms.
5. **Touch moves**: env.txt `B4S_TOUCH_UNBUFFERED=0` vs default, sticks in battle: no fps change, UI thread CPU (the
   `CPU contention` line) about the same.

### Tester logs to look for

- Malis older than the G720 MC6: the device line "low latency mode: on (without its swapchain part)"; `B4S:
  B4S_LOW_LATENCY ... parts: hold ... ahead ... timing`; `Latency:` "earlier flips not yet presented" 1.0 -> 0.0, flip
  -> shown down; fps the same as before (the G57: an A/B with env.txt `B4S_LOW_LATENCY_OFF=swapchain,ahead`); no "GPU
  macet" entering battles.
- Frame generation at 60 Hz (an A/B if a tester has it): `B4S_LOW_LATENCY_OFF=hold` against the default, the real fps
  and the `Latency:` present returned.
- Everyone: the `Input latency:` line's total, its "at a read N frames submitted and not presented", and presses'
  event -> shown.
- With the JIT (testers who opt in): "frames late" and `Frame pacing` spikes against a session without it.

## 12. Files, tests, builds

- `runtime/b4s/input_jit.h` (new): the decision core (header only, shared with the host model).
- `runtime/b4s/input_latency.{h,c}` (new): the frame records, the line, the JIT, the event times.
- `runtime/pcport/runtime_pad.c`: the read hooks (weak), event times on press edges, the exit report.
- `runtime/gpu/shadps4/core/libraries/videoout/video_out.cpp`: a game frame's number at its EOP flip.
- `runtime/gpu/shadps4/core/libraries/videoout/driver.cpp`: the number through SubmitFlipInternal, the request queue,
  the release (slot, late) and the present; the hold as a part (`LowLatencyHold`).
- `runtime/gpu/shim/b4s_pacing.{h,cpp}`: the parts, the line's 5 s hook, display timing to the line, the GPU watch.
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp`: one call handing the frame's GPU work to the
  watch.
- `runtime/b4s/app_android.c`: JNI `nativeNoteInputTime`. `runtime/CMakeLists.txt`: the new source.
- App: `GameActivity` (event times, the parts per GPU, unbuffered touch), `TouchControlsView`, `AppFiles`
  (`lowLatencyPartsOff`), `LiteEdition`, the two strings.xml (the setting's text; an unused Lite line removed).
- Host tests (rn4qsla, clang 18): `tools/bench/input_latency_test.sh` (15 checks + the model), `input_jit_sim.sh`
  (46 checks), `pad_latch_test.sh` (27 + 27 checks) [V].
- Java: `tools/app/check_res_presets.py` compiles both editions (OK), `tools/app/check_strings.py` OK [V].
- libmain, built on rn4qsla (`~/ag/inputlat`, under the build lock, `tools/app/build_native_linux.sh` with FEX, SDL,
  adrenotools and pcport from `~/ag/b4s-ps4` as every build) from `c1834cb` = this branch rebased on `1d48f17`
  (FPSRATA's Otomatis and the steady governor included: `nativeSetFpsAuto`, `b4s_perf_set_fps_auto` and the
  `governor: %s` / `steady (B4S_GOV_STEADY=1): ...` start line are in both, next to `Input latency (` and the
  `B4S_LOW_LATENCY ... parts` line); copies with `SHA256SUMS` and the build script in `build/out-inputlat2/` of this
  worktree (not in git):

  | File | Size | sha256 |
  |---|---:|---|
  | `arm64/libmain.so` (ARMv8.2) | 21,253,440 | `bb778cd9268759faa611c43dfe90e80592c8842bd75f51a82967c9dfea130395` |
  | `armv80/libmain.so` (ARMv8.0) | 21,283,520 | `a1530b697a011970de00343389a75fdb14ecd4007c9296f3342e72bc1a8d6e05` |

  The hook libraries were rebuilt with unchanged sources. librecomp is untouched.
