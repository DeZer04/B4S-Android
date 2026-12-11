# Input latency, part 2: measured, then cut (2026-12-11)

Base: static-recomp `0125093`, worktree `wt-inputlat2`, branch `input-latency-2`. Follows
[input-latency-2026-12-10.md](input-latency-2026-12-10.md) (the frame path, the `Input latency:` line, B4S_INPUT_JIT,
low latency mode in parts). Nothing here ran on a phone: tester logs, code reading, host models and host tests are the
evidence.

Marks: **[M]** measured (tester logs), **[V]** verified here (code, host test, build), **[I]** inferred (models,
estimates).

## Short answer

- **At a 30 fps cap a press takes 156-195 ms to reach the screen on every phone that holds the cap** (140-176 ms from
  the game's pad read, plus 18-23 ms from the touch or button to that read) [M]. At a 60 cap (Xclipse 960, Mali-G610)
  it is 75-89 ms [M]. Touch and gamepad are the same within a few ms [M].
- **The biggest part is frames waiting in a queue, not input handling.** At a 30 cap with room to spare, a read's frame
  waits behind about two other frames: the game's `sceGnmSubmitDone` (in "read -> game's submit", 61-66 ms, of which one
  frame, ~33 ms, is the engine's own pipeline), the low-latency flip hold (2-30 ms) and the cap slot (5-31 ms). That idle
  queue is 45-90 ms of the total [M]. The display adds 26-44 ms at 60 Hz and 18-20 ms at 120 Hz after the present [M].
- **Changed:** `B4S_INPUT_JIT` (the read waits until its frame can just make the cap slot, so the queue drains) is now
  **on by default as a part of low latency mode**, behind a new guard that rests it, then turns it off for the session,
  if it ever makes frames late. Model: 164 -> 82 ms read -> shown at a 30 cap with room (60 Hz), 229 -> 149 ms at the
  thermal governor's 20 cap, 81 -> 47 ms at a 60 cap, 157 -> 138 ms in an X6-class battle, no change where the GPU is the
  limit, same fps everywhere [V: host model, 100 checks]. Not yet run on a phone: the Poco X6 A/B below is the gate.
- **Changed:** a gamepad's sticks, analog triggers and hat (the D-pad of most pads) now reach SDL as they arrive instead
  of at the next display frame (Android batches joystick MotionEvents like touch moves): up to 16.7 ms sooner at 60 Hz,
  8.3 ms on average [I]. Buttons were never batched. `B4S_PAD_UNBUFFERED=0` gives the old path.
- **No polling point:** our gamepad path has none to remove. Android's input thread hands the event to the UI thread,
  SDL's Android joystick driver writes the state and runs our event watch (the press latch) in the same call, and the
  game's read samples that state [V]. A Java bridge that writes a state file for the runtime to poll (every 20 ms, + 8 ms
  axis coalescing) would wait longer.
- **Frame generation** adds about a frame (~30 ms at 30 fps) and keeps the JIT off; the setting's text now says so [I].

## 1. Measured: every 1.1.1-dev8+ tester log [M]

All 387 zips under `F:/log sumeragi/tester/*/` were read in memory (Python `-I`, `zipfile`, read-only); 668 game logs,
of which the 1.1.1-dev13/dev14/dev16 ones carry the `Input latency:` line (28 logs; duplicates of a `game-prev.log`
dropped). Per log, its 5 s windows are split into "cap held" (frames >= 93 % of the cap) and "below the cap"; each cell
is the range of the logs' medians. The cap is the `Pacing:` line's (Malis without one: the line's own period).

| GPU family | cap | FG | cap held? | logs (phones) | windows | fps | read -> submit | GPU path | hold | cap release | present | shown | read -> shown | frames | event -> read | event -> shown | panel Hz |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Adreno 6xx | 30 | off | yes | 5 (OPPO CPH2631 A610, POCO F4 A650, POCO X3 NFC A618) | 398 | 30 | 62-66 | 4-21 | 4-29 | 9-31 | 2-6 | 18-31 | 141-162 | 4-5 | 18-23 | 156-171 | 60-121 |
| Adreno 6xx | 30 | off | below | 4 (same) | 314 | 21-25 | 75-89 | 18-33 | 0 | 0 | 2-8 | 33-47 | 134-172 | 4-5 | 27-32 | 167-200 | 60 |
| Adreno 6xx | 20 (governor) | off | yes | 3 (POCO F4, POCO X3 NFC) | 239 | 20 | 94-96 | 14-30 | 10-34 | 32-45 | 2-4 | 19-34 | 201-218 | 4 | 28-33 | 216-247 | 60-121 |
| Adreno 7xx | 30 | off | yes | 3 (Poco X6 A710) | 208 | 30 | 61-66 | 5-20 | 2-28 | 5-29 | 3 | 34-44 | 138-176 | 4-5 | 13-23 | 165-186 | 60 |
| Adreno 7xx | 30 | off | below | 3 (Poco X6) | 212 | 20-26 | 74-100 | 23-46 | 0-3 | 0-9 | 3-4 | 39-80 | 156-195 | 5-6 | 18-34 | 168-238 | 60 |
| Adreno 8xx | 30 | **on** | yes | 1 (Xiaomi 15 A830, dev16) | 204 | 30 | 63 | 6 | 22 | 16 | **16** | n/a | 128 to the present | 4 | 18 | 139 to the present | 61 |
| Mali G52-G77 | 30 | off | yes | 4 (Infinix X6882 G57, Galaxy S10+ G76, Redmi G52 x2) | 81 | 30 | 65-66 | 2-26 | 2-30 | 7-29 | 2-4 | 26-40 | 154-168 | 5 | 18-22 | 176-195 | - |
| Mali G52-G77 | 30 | off | below | 4 (same) | 185 | 8-23 | 84-220 | 42-117 | 0-22 | 0-17 | 3-105 | 43-112 | 181-538 | 5-16 | 27+ | 219+ | - |
| Mali G610 | 60 | off | yes | 1 (Infinix GT 20 Pro, dev14) | 173 | 59 | 29 | 8 | 0 | 0 | 3 | 35 | 74 | 4 | 10 | 88 | - |
| Mali G610 | 60 | off | below | 1 (same) | 704 | 44 | 43 | 19 | 0 | 0 | 3 | 36 | 102 | 6 | 14 | 116 | - |
| PowerVR BXM | 25 | off | yes | 2 (Redmi citrine) | 48 | 25 | 78-80 | 5-22 | 18-34 | 27-33 | 6-9 | 18-19 | 174-177 | 4 | 22-24 | 196-212 | 120 |
| PowerVR BXM | 25 | off | below | 2 (same) | 875 | 11-15 | 126-173 | 66-87 | 0 | 0 | 12-25 | 53-60 | 268-355 | 7-9 | 80 | 326-501 | 120 |
| Xclipse 960 | 60 | off | yes | 4 (Galaxy S26) | 291 | 58-60 | 23-29 | 2-13 | 0 | 0 | 1-2 | 23-27 | 62-70 | 4 | 13-15 | 75-89 | 240 |
| Xclipse 960 | 60 | off | below | 4 (same) | 814 | 30-47 | 40-47 | 7-20 | 0 | 0 | 2 | 28-33 | 82-98 | 5-6 | 17-37 | 109-119 | 240 |

(ms; "frames" = read -> shown in cap periods. No 60-cap log of an Adreno or a Mali-G720 with the line yet; the
1.1.1-dev8..dev11 logs have only the `Latency:` line, summarised in the 2026-12-10 note §2: flip -> shown 41-62 ms on
the Adrenos at 30, 129-226 ms on the Infinix G57 with low latency mode off, 34-70 ms on the G720.)

Readings:

- **Dominant component at a held 30 cap: the queue.** "read -> game's submit" is two cap periods (61-66 ms): one is the
  engine (the rendering thread builds a pass's frame during the next pass), the other is `sceGnmSubmitDone` waiting for
  the frame in front to retire. Add the flip hold and the cap release wait: on the Poco X6 dev14 log ~25 [I: 64 ms
  minus a 33 ms period minus the pass's own work] + 13 + 29 = ~67 ms of idle waiting in a 166 ms total; on the POCO F4 at
  121 Hz ~28 + 15 + 30. This is what the JIT takes.
- **Below the cap** (the phone is the limit) there is no queue to take: the hold and the cap release are ~0 and the time
  is work (GPU path 18-117 ms). Nothing in the pacing can shorten that; only a lighter preset.
- **The display**: present -> shown 26-44 ms at 60 Hz (X6, Mali), 18-20 ms at 120-121 Hz (POCO F4, PowerVR), 23-27 ms on
  the S26: about two refresh periods after the present (Android's compositor latches at its next wake-up and shows a
  refresh later). Not changed (section 6).
- **Event -> read** is half the frame period plus 1-7 ms, touch (OPPO A610 20.5-22.6 ms at 30) and gamepad (POCO F4
  17.7-22.7, X6 22.4, S26 12.6-14.8 at 60) alike: the game reads once a pass; what is left is Android's own delivery.
- **Frame generation (A830, dev16)**: read -> present 128 ms like the other phones at 30, but the present call itself
  takes 16 ms (3 elsewhere) and the real frame is shown after the generated one (not measurable: no display timing with
  FG); the JIT is off with it.

## 2. The input side: our path, a file-polling bridge, and Android's batching

### 2.1 Where a press waits [V]

| Step | Ours (SDL) | A Java bridge polling a state file |
|---|---|---|
| Kernel event -> app (UI thread) | Android's input dispatcher; buttons at once, **joystick MotionEvents (sticks, triggers, hat) batched to the next display frame** (ViewRootImpl consumes batched input at the Choreographer input callback) | the same (their `dispatchGenericMotionEvent` gets the same batches) |
| App -> state the game reads | `SDLActivity.handleKeyEvent` / `SDLControllerManager.handleJoystickMotionEvent` -> JNI `onNativePadDown`/`onNativeJoy` -> `Android_OnPadDown`/`Android_OnJoy` (SDL 3.4.4 `src/joystick/android/SDL_sysjoystick.c`) -> `SDL_SendJoystickButton`/`Axis` under SDL's joystick lock: the joystick state changes and the event watch (`pad_event_watch`, the press latch) runs, all in the same call on the UI thread. `ANDROID_JoystickUpdate` is empty: **no pump is involved** (the window thread's 2 ms pump only matters for HIDAPI pads, off on Android) | Java writes a text state file (buttons at once, axes coalesced to 8 ms) by an atomic rename; the runtime's pad-file reader polls it every 20 ms (stat + read); no latch |
| State -> the game's read | `scePadReadState` samples `SDL_GetGamepadButton/Axis` and applies the latch: what changed since the last read, at the read | the last file contents |
| Added wait before the read | 0 ms (buttons); up to 1 refresh (sticks/hat/triggers, now removed, 2.2) | 0-20 ms poll (mean 10) + I/O; axes + up to 8 ms; plus the same batching |

So our SDL "polling point" adds nothing: SDL's state is written by the event itself. A direct, event-driven state update
is what we already have; there is no pump to move closer to the read. The one wait on our side is Android's batching of
joystick moves, which a direct Java bridge has as well.

### 2.2 Unbuffered gamepad moves (new, `B4S_PAD_UNBUFFERED`)

`View.requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_JOYSTICK)` (API 30; the app's minimum) makes ViewRootImpl hand
joystick moves over as they arrive (its `onBatchedInputEventPending(source)` consumes at once when the source class was
requested). For a non-pointer class Android takes the request from the focused chain, so `GameActivity` asks on SDL's
surface (where the moves go), on whatever view has the focus, and on the window's root, at start, at every focus change
and when the window gets the focus back. Buttons are key events and were never batched.

- Saving [I]: a hat press (the D-pad of Xbox, PlayStation and most generic pads), a stick or an analog trigger reaches
  the state up to one refresh sooner: 0-16.7 ms (mean 8.3) at 60 Hz, 0-8.3 (mean 4.2) at 120 Hz. Whether it then makes
  the same game read depends on the read's timing: on average the same amount off "press -> shown".
- Cost [I]: each move is one UI-thread dispatch and a few JNI calls (SDL's axes); a pad sending 250 reports a second is
  ~1 % of a core. The on-screen controls already do this since dev14 (`B4S_TOUCH_UNBUFFERED`).
- game.log: `B4S UI: gamepad moves: unbuffered (...)` at the start.

### 2.3 The press latch (`B4S_PAD_BUFFERED`) adds no delay [V]

`pad_latch` runs at the game's read: a button pressed since the last read is reported down at that read even if it was
released already; a held one is reported as before. The 20 ms blip filter only drops changes shorter than 20 ms (a
thumb on an edge). Nothing is held back: a press is seen at the first read after it, as without the latch. No change.

### 2.4 Touch [V]

Already at once since dev14: a press goes out at `ACTION_DOWN` (`claim` -> `send` -> `nativeSetTouchState`), moves are
unbuffered, the buzz comes after, redraws are gated (FrameGate) but input is not. Event -> read 18-23 ms at 30 fps is
half the read period plus delivery [M]. Nothing more to take on the Java side.

## 3. B4S_INPUT_JIT on by default (with a guard)

### 3.1 What changed [V]

- `jit_init` (`input_latency.c`): unset `B4S_INPUT_JIT` now means **on with low latency mode** (the launcher always
  passes `B4S_LOW_LATENCY=1`/`0` from "Mode latensi rendah", on by default; old Malis keep it, they only leave out the
  swapchain part). Off with `B4S_LOW_LATENCY=0`, `B4S_LOW_LATENCY_OFF=...jit...`, `B4S_INPUT_JIT=0` or frame
  generation. `B4S_INPUT_JIT=1` still forces it on (not with frame generation). One start line says which and why.
- **The guard** (`input_jit.h` `B4sJitGuard`, shared with the host model): every 5 s report window in which the reads
  waited (1 ms a read or more on average) and over 5 % of the frames (4 at least) were late **after a read that
  waited** (the frame's own pass read waited; `FrameRec.pass_waited`) is a trip: the waits rest 30 s (the queue refills:
  the old latency, the old smoothness). The third trip within 10 minutes of the previous one turns the JIT off for the
  session. A frame late after a read that did not wait is the work's own (a burst the phone cannot hold is late with or
  without the JIT) and does not count. `B4S_INPUT_JIT_GUARD=0` removes the guard (A/B only).
- **The GPU watch runs only while the cap binds** (`b4s_lat_jit_watch_gpu`; `b4s_pacing.cpp` `WatchGpu`): a phone
  slower than its cap (most Malis in battle) never starts the `b4s:gpuwatch` thread or waits. Each time the cap starts
  to bind again the leads are measured afresh, and no read waits before 16 of them: a light scene's leads are never used
  in a heavy one.
- Lines: `B4S: B4S_INPUT_JIT on (a part of low latency mode; ...)`, `B4S: B4S_INPUT_JIT guard: N of M frames late after a
  read that waited in 5.0 s: the waits rest for 30 s (trip k ...)`, `... off for this session ...`; the `Input latency:`
  line ends with `B4S_INPUT_JIT on: waited X ms a read (...), N frames late (cap slot or GPU), M after a read that waited`
  and `; guard: resting S s more` / `; guard: off for the session`; the exit report says whether it stayed on.

### 3.2 Host model (`tools/bench/input_jit_sim.sh`, WSL clang 18) [V]

The 2026-12-10 model (the eboot's main loop, SubmitDone, the GPU path, frames-ahead, the hold, display buffers, the cap
on the vsync grid, present, display) with the runtime's own decision code, now with the guard, the watch only while
binding, bursts, rare long passes and a broken lead. Same random work in the off and on runs; 6000 frames each.

| Scenario | read -> shown off | on | fps off / on | hitches/min off / on | guard |
|---|---|---|---|---|---|
| fast phone, menus, cap 30 @ 60 Hz | 164 | **82** | 30 / 30 | 0 / 0 | 0 trips |
| fast phone, menus, cap 30 @ 120 Hz | 148 | **65** | 30 / 30 | 0 / 0 | 0 |
| Poco X6 class battle (dev14 stage times), cap 30 @ 60 Hz | 158 | 138 | 30 / 30 | 0 / 0 | 0 |
| mid phone battle, 5 % spikes, cap 30 @ 60 Hz | 162 | 133 | 30 / 30 | 0 / 0 | 0 |
| governor's cap 20 @ 60 Hz (X3 NFC, F4) | 229 | **149** | 20 / 20 | 0 / 0 | 0 |
| fast phone, cap 60 @ 120 Hz | 81 | **47** | 60 / 60 | 0 / 0 | 0 |
| mid phone, cap 40 @ 120 Hz | 114 | 82 | 40 / 40 | 0 / 0 | 0 |
| bursts of 1.6x work for 3 s every 20 s | 158 | 138 | 29.4 / 29.4 | 87.5 / 91.4 | 0 |
| a 40 ms pass every 2 s | 161 | 158 | 30 / 30 | 0 / 0 | 0 |
| a 60 cap at its limit (S26-like) | 77 | 75 | 60 / 60 | 3.2 / 1.9 | 0 |
| near the cap (27 fps), GPU-bound (17 fps), no cap | 121 / 199 / 53 | same | same | same | 0 |
| lead 25 ms short (a GPU watch that misreads) | 164 | 160 | 30 / 30 | 0 / 0 | **3 trips: off** |

100 checks pass (same fps within 2 %, read gaps within 6 %, latency down where the cap binds and not up elsewhere, at
most 6 hitches a minute more, the guard off only in the broken case, no trip without the JIT, the decision function's
edge cases). `tools/bench/input_latency_test.sh`: 19 checks of the runtime file itself (the stages, the press time,
the wait, no wait past or without a slot, no wait once releases are late, **the guard tripping on frames late after
waiting reads and the next read not waiting**) and 9 of the default (on by default; off with `B4S_LOW_LATENCY=0`,
`B4S_LOW_LATENCY_OFF=jit`, `B4S_INPUT_JIT=0`, frame generation; `=1` wins over low latency off).

Why the X6-class battle gains only ~20 ms: the read waits for the **largest** lead of the last 64 frames plus the margin,
so a pipeline whose frames vary by 20-30 ms keeps that much at the cap (flip -> cap 30 ms on and off). Taking it would
make the slow frames late; the JIT keeps the smoothness.

### 3.3 Expected, per class [I]

| Class | Measured now (read -> shown) | Expected with the JIT |
|---|---|---|
| Adreno 6xx/7xx/8xx, Mali G76/G52 in menus and light scenes at a held 30 cap | 138-176 ms (+18-23 from the press) | ~80-100 ms |
| Poco X6 class in battle near its 30 cap | 138-176 ms | ~120-140 ms |
| Thermal governor's 20 (X3 NFC, POCO F4) | 201-218 ms | ~150 ms |
| A held 60 cap with room | 74 (G610) - 70 (S26) | S26/G610 run at their limit: ~unchanged; faster phones ~-30 ms |
| Below the cap (GPU-bound Malis, PowerVR, X6 heavy battles) | 134-538 ms | unchanged (no wait; the watch does not run) |
| Frame generation | 128 ms to the present + the display | unchanged (JIT off) |

### 3.4 Risks

- **Never run on a phone.** The model reproduces the logs' three waits (hold, SubmitDone, cap) but not, say, a
  scheduler that oversleeps or a driver whose timeline signals early. That is what the guard is for: such a phone pays
  at most three 5 s windows of hitches, then runs as dev14.
- A sudden heavy moment after a quiet stretch shows one refresh late instead of being absorbed by the queue (bursts:
  +4 hitches a minute in the model, the same fps). A frame late after a waiting read also grows the margin (+2 ms).
- The queue drains over ~1.5 s when the JIT starts or a scene begins: game steps up to 6 % long meanwhile.

## 4. Frames ahead, the hold, the swapchain at a 30 cap

With the JIT draining the queue at the source, the hold waits ~0 and SubmitDone ~0 in the model (held 30 -> 0.3 ms,
SubmitDone 29 -> 0.2 ms); fewer frames ahead or fewer swapchain images would take nothing more and add a stall risk on
the drivers that hung with them (2026-12-10 note §3). No change.

## 5. Frame generation

Measured on the only FG log with the line (A830, dev16, 30 cap, 60 Hz panel): the present call takes 16.3 ms (2-6 ms
without FG) and the real frame is shown after the generated one, about half a real frame (~17 ms) later, plus the
generation's own GPU work [M for the present, I for the rest]: about one frame (~30 ms) more than without FG, and the
JIT stays off (FG's presents pace the frames). The setting's text (ID/EN) now says "input lag bertambah (sekitar satu
frame, ±30 ms di 30 FPS) dan Mode latensi rendah tidak bisa mengatur waktu baca kontrol" instead of "sedikit"; the low
latency setting's text mentions the read timing.

## 6. Not changed, for later

- **120 Hz for a 30 cap** would halve the display's part (shown 18-20 ms at 120 Hz vs 26-44 at 60 Hz, -15 to -20 ms)
  [M], but the panel then refreshes twice as often; fps-rata-2026-12-10.md §5 decided against it as an option. A phone
  A/B with the battery could revisit it as a part of low latency mode.
- **Present phase**: flips leave 0.5 ms after a vsync (`B4S_PACE_VSYNC`) and the compositor latches about a refresh
  later. Presenting just before its latch (Choreographer FrameTimeline deadline, API 33) could take up to ~10 ms at
  60 Hz, but a miss costs a whole refresh of judder; needs a phone to tune.
- **Read more than once a pass**: the game reads its pad once per main-loop pass; half a frame of event -> read is the
  game's.

## 7. Poco X6 test plan (adb, the owner)

Same preset (Ringan), Batas FPS 30, `BB_FRAME_STATS=1` in env.txt for all runs; read the `Input latency:`, `Latency:`,
`Pacing:` and `Frame pacing` lines of game.log (`adb pull /sdcard/B4S/user/game.log` or Kirim Log).

1. **Default (JIT on)**: env.txt as above. Start line `B4S: B4S_INPUT_JIT on (a part of low latency mode; ...)`. In the
   main menu idle and while pressing the D-pad: `Input latency: ... read -> shown` ~160 -> ~80-100 ms, `= N frames` ~4.8
   -> ~2.5-3, `at a read 2.0 frames submitted` -> ~0-1, `B4S_INPUT_JIT on: waited 20-30 ms a read`, `0 after a read that
   waited`; `Latency: ... held` ~30 -> ~0 ms.
2. **A/B**: the same with `B4S_INPUT_JIT=0` (exactly dev14's path). Compare `read -> shown`, `presses N: event -> shown`
   and fps; the fps must match within 2 %.
3. **Battle** (Osaka, `battle_bench.sh lat-jit 120 B4S_FRAME_CAP=30` vs `... lat-base 120 B4S_FRAME_CAP=30
   B4S_INPUT_JIT=0`): same fps, `Frame pacing` spikes (over 1.5x median) not more than base, no `B4S_INPUT_JIT guard:`
   line (one or two in a 2-minute battle are tolerable; three = it turned itself off, report the log).
4. **Gamepad D-pad/sticks**: a Bluetooth pad, `B4S_PAD_UNBUFFERED=0` vs default; game.log `B4S UI: gamepad moves:
   unbuffered`; event -> shown of the D-pad (hat) presses ~8 ms lower on average at 60 Hz; the `CPU contention` line's UI
   thread about the same.
5. **Camera check** (the real number): 240 fps video, main menu, a D-pad press every second, frames from the press to the
   cursor moving, `B4S_INPUT_JIT=0` vs default. Model plus the measured press -> read: ~185 -> ~100 ms.

## 8. Switches

| Switch | Default | What |
|---|---|---|
| `B4S_INPUT_JIT` | on with low latency mode (its part `jit`) | `0` off; `1` on even with low latency off (never with frame generation) |
| `B4S_INPUT_JIT_GUARD` | 1 | `0`: no guard (A/B only) |
| `B4S_LOW_LATENCY_OFF` | launcher: `swapchain` on old Malis | now also takes `jit` |
| `B4S_PAD_UNBUFFERED` (env.txt, launcher) | on | `0`: gamepad moves batched to the display frame as before |

## 9. Files and builds

- Native (in the next libmain, built by the owner on rn4qsla): `runtime/b4s/input_jit.h` (the guard),
  `runtime/b4s/input_latency.c` (default, guard, watch only while binding, 16 leads), `runtime/b4s/input_latency.h`
  (`b4s_lat_jit_watch_gpu`), `runtime/gpu/shim/b4s_pacing.cpp` and `.h` (WatchGpu's condition). Syntax-checked with the
  NDK r28c clang for aarch64 (0 warnings, `-Wall -Wextra` on the C file). The same libmain carries the FPS Otomatis fix
  of this branch (`runtime/b4s/perf_android.c`, fps-rata-2026-12-10.md §14).
- Java: `GameActivity` (unbuffered gamepad moves), both strings.xml (two texts). `:app:compileNormalReleaseJavaWithJavac
  :app:compileLiteReleaseJavaWithJavac` OK; `tools/app/check_strings.py --aapt2 none` OK.
- Host tests: `tools/bench/input_jit_sim.{cpp,sh}` (100 checks), `tools/bench/input_latency_test.{c,sh}` (19 + 9 checks),
  `tools/bench/pad_latch_test.sh` (27 + 27, unchanged); the log tables come from a read-only scan of the tester zips.
