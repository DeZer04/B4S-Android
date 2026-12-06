# Input path: touch and gamepad to the game's pad read (2026-12-06, agent INPUT)

Base: HEAD 4092196 (static-recomp; the later commits 9fb5ff0 and 0804e35 do not touch these files). Phone: Poco X6
logs in `build/phone-logs/20261206-t23-*` and `stuck-now.*`.
Nothing here was run on a phone; the host test and the libmain build are the only runs.

## Summary

- **The "missed 0.7 s presses" on 出陣 were never sent (verified from the logs).**
  - 進軍 on the battle preparation screen opens a second screen (出陣 / 合戦準備に戻る), and 出陣 needs one more Circle.
  - The bench checked "in battle" with the newest GPU stats line at ≥ 1000 draws. In the dev23 builds the preparation
    screen itself draws ~1,640 a frame, so the check often passed on it right after the 進軍 press.
  - In those runs the bench never pressed 出陣 and measured the 出陣 screen (~790 draws, 30 fps).
  - Every Circle press that reached the 出陣 screen was taken at once, whether 0.7 s or 1.5 s long.
  - The 1.5 s change in 4092196 does not fix the check (20261206-t23-sb-gp still measured the 出陣 screen). The
    bench now checks each press on the lines written after it.
- **The real input-side risk is short taps (verified on the host, inferred for the phone).**
  - The game reads the pad once a frame (`scePadReadState`) and takes its trigger bits from two reads in a row.
  - A press that starts and ends between two reads never reaches it: 55 ms between reads on the preparation
    screen, 70–100 ms in heavy battles.
  - The fix keeps every press and release for at least one read (`B4S_PAD_BUFFERED`, on by default).
- **Latency on our side is about half a frame and stays so.**
  - On average a press waits half a frame for the game's next read (17 ms at 30 fps). The fix removes the lost taps
    and a haptic call that ran before the state was sent.
  - The rest of the delay the tester feels is after the read: the game frame, the GPU thread, the present queue
    and the compositor. That part is agent PRESENT's.

## 1. The path, end to end

**On-screen controls (Java, UI thread):**
- `TouchControlsView.onTouchEvent` → `send()` → `GameActivity.onTouchState` → JNI `nativeSetTouchState`
  (`runtime/b4s/app_android.c`) → `runtime_pad_set_touch` (`runtime/pcport/runtime_pad.c`).
- The state goes into atomics: the button bits, and each stick 0..255 or −1 when not touched.
- ACTION_DOWN and ACTION_UP reach the view at once. ACTION_MOVE (the sticks) is batched to the next vsync
  (≤ 8.3 ms at 120 Hz, ≤ 16.7 ms at 60 Hz).
- Before this change, `send()` made a haptic call (`performHapticFeedback`, a call into the system) before passing
  the state to the game.

**Gamepad (Java, UI thread):**
- `GameActivity.dispatchKeyEvent` / `dispatchGenericMotionEvent` → `SDLActivity` → `SDLControllerManager` → JNI
  `onNativePadDown` / `onNativeJoy`.
- In SDL these are `Android_OnPadDown` → `SDL_SendJoystickButton`, under SDL's joystick lock. They update the
  joystick state at once and push the joystick event. SDL's own event watch turns it into
  `SDL_EVENT_GAMEPAD_BUTTON_DOWN` (SDL 3.4.4 `SDL_gamepad.c`).
- The first gamepad event hides the on-screen controls (`gamepadUsed`).
- The `bb:window` thread pumps SDL events every 2 ms (`gpu/shim/bbgpu.cpp`: `PollEvents` + `SDL_Delay(2)`). This
  matters only for HIDAPI pads, whose state SDL reads while it pumps.

**Keyboard:** SDL keyboard state, from the same Java callbacks.

**Scripted input:**
- `BB_PAD_FILE`: before this change it was read at the game's reads, with `stat()` at most every 20 ms and mtime
  only.
- `BB_PAD_REPLAY`: a recording played back by time at each read.

**HLE (`runtime_pad.c`):**
- Everything is sampled inside the game's `scePadReadState` call, under the pad lock:
  - `current_gamepad()`: its scans run every 1–2 s only;
  - `SDL_GetGamepadButton` / `SDL_GetGamepadAxis` per binding, and the keyboard state;
  - the pad file, the replay, and the touch atomics.
- Fields of the state:
  - `connected` is always 1, and `connected_count` ≥ 1;
  - `timestamp` is `now_us()`;
  - touches get DS4-style ids.
- `scePadRead` returns one state (the same as ReadState).
- No input is cached between reads. The sample is already as late as it can be: it is taken in the game's call.

**The game (verified in the v1.02 eboot, `build/out/boot.bin` → `link.json` import slots):**
- **Imports:** `scePadReadState`, but not `scePadRead`. The pad imports are Init, Open, Close, ReadState,
  GetControllerInformation and SetVibration.
- **One call site** of ReadState: `0xdb3ad3`, in the pad object's update `0xdb3a70`.
  - `0xdb35e0` calls it for two pad objects per port, four ports. Only user 1's first object has a handle.
    The open routine `0xdb1cd0` opens the first object as the standard port (type 0). It opens the second as the
    special port (type 2, `0xdb1e2c`), and the HLE refuses that with ERR_ALREADY_OPENED. Only one "scePadOpen
    called" line appears in the logs.
  - `0xdb35e0` is the `move` slot of the pad system's vtable (slot `0x13e9908`).
  - The game's derived system (`0x24ea0`, slot `0x12e8628`) calls it first in its own `move`.
  - So user 1's pad is read **once per game frame**.
- **The update keeps:**
  - `on` (+0x170) and `old` (+0x174);
  - `trg = on & ~old` (+0x178), the release bits (+0x17c) and the change bits (+0x180);
  - `rep` (+0x184): `trg` plus an auto-repeat from per-button hold counters (+0x2e). Their threshold is at +0x2a
    and their rate at +0x2c, counted in the frame counter's ticks.
- **The checks:**
  - It checks `connected` (PadData+0x4c). For pad type 0 it also calls `scePadGetControllerInformation` every
    update (`0xdb3dde`).
  - The error `0x803b0101` makes it use a neutral state.
- **Thread:** the read runs on the game's main loop. The new stats line names the thread: SDLThread is expected
  (inferred).

## 2. Why the 出陣 presses "were not taken" (verified)

The route after the stage select:
1. Osaka (stage select, ~1,700 draws);
2. preparation screen with 進軍 (~1,640 draws in dev23, ~700 in dev20/21);
3. **the 出陣 screen** (~790 draws in dev23, ~430 before; screenshot `stuck-now.png`);
4. 出陣;
5. loading (12 draws);
6. battle (Ringan ~1,200, Kualitas ~1,600).

Each run's Circle presses with the draws of the first GPU stats line after them. c5 is 進軍 and c6 is 出陣.

| Run | Bench | c5 → first line | c6 | Result |
|---|---|---|---|---|
| t23-base | 0.7 s, old check | 924 (< 1000: waits 40 s) | 0.7 s, taken | battle, 1,208 draws |
| t23-reuse | edited during the run | 1,562 | taken | battle, 1,212 |
| t23-early | 0.7 s, old check | **1,439 (≥ 1000: "in battle")** | never sent | **measured the 出陣 screen: 791 draws, 29.8 fps** |
| t23-both | 0.7 s, old check | **1,407** | never sent | **出陣 screen: 791, 29.9 fps** |
| t23-base2 | 0.7 s, old check | **1,110** | 1.5 s by hand at the end, taken | **出陣 screen: 779, 29.4 fps** |
| t23-both2 | 1.5 s | 1,584 (newer lines < 1000 by the time of the check) | 1.5 s, taken | battle, 1,209 |
| t23-ringan | 1.5 s (4092196) | 1,644 | 1.5 s, taken | battle, 1,208 |
| t23-kq-gp | 1.5 s | 1,639 | taken | battle, 1,597 |
| t23-sb-gp | 1.5 s | **1,066** (a line mid-transition) | never sent | **出陣 screen: 814, 29.3 fps** |

In every run each c1–c5 press did what the route expects: the stage select, the preparation screen and the 出陣
screen came at the right steps. Every c6 that was sent was taken. A 0.7 s press lasts 13 of the game's reads at
18 fps, so plain sampling cannot lose it.

The "earlier runs took the same 0.7 s press" were the Kualitas runs of dev20/21 (20261206-d20-base,
-pr-kualitas). There the preparation screen had < 1000 draws, so the bench waited 40 s and its retry pressed
出陣.

**Consequence:** the "battle" fps of t23-early, t23-both, t23-base2 and t23-sb-gp is the 出陣 screen. These four
results must not be used for the B4S_PM4_PREP_EARLY / STREAM_REUSE comparison.

**Open (not input):** why the menus draw ~2.3× more in dev23 than in dev20/21 for every preset. Battle draws did
not change.

**Bench fix (`tools/phone/battle_bench.sh`):**
- Each press is checked on the GPU stats lines written after it:
  - 進軍: a line below 4/5 of the preparation screen's draws;
  - 出陣: a line below 40 draws (the loading screen).
- Each is pressed again (4 times at most, 10 s each) if the screen did not change. The battle is then ≥ 500 draws.
- `TAP=<s>` (default 0.7) sets the length of these two presses.
- The output says which press worked: `進軍 -> 出陣 screen: taken on press N of TAP s`.
- The output ends with the "Pad input" lines.

## 3. Short taps between reads (the real input risk)

The game reads once a frame, and it detects a press only when one read shows the button up and the next shows it
down. A tap shorter than the read interval *T* is lost when no read falls inside it. That happens with probability
`max(0, 1 − d/T)` for a tap of *d* ms (inferred from the game's code, verified on the host):

| Screen (X6 logs) | fps | *T* | 40 ms tap lost | 80 ms tap lost |
|---|---|---|---|---|
| 出陣 screen, menus at the cap | 30 | 33 ms | 0 % | 0 % |
| Preparation screen | 15–18 | 55–66 ms | 27–39 % | 0 % |
| Heavy battle dips | 10–14 | 70–100 ms | 43–60 % | 0–20 % |

Quick thumb taps on a touch screen last ~40–100 ms. So at low frame rates a part of them never reached the game,
and the player had to tap again, which feels like "delay".

The same holds for a gamepad, the keyboard, a scripted pad file press shorter than a frame, and a fast
release-and-press of a held button.

## 4. The fix: `B4S_PAD_BUFFERED` (default 1)

`runtime/pcport/runtime_pad.c`; comments marked `B4S, 2026-12-06`.

**Sources:** every source reports its button changes when they happen, under one leaf lock (`edge_lock`):
- the on-screen controls: `runtime_pad_set_touch`, on the UI thread;
- port 1's gamepad buttons and triggers, and the keyboard: an SDL event watch (`pad_event_watch`, on SDL's pushing
  thread, inside its joystick lock). It follows port 1's gamepad by instance id, and a pad switch lets go of the
  old pad's buttons;
- the pad file: a poller thread `bb:padfile`, every `B4S_PAD_FILE_POLL_MS` (default 10). It compares mtime, ctime,
  size and inode;
- the replay: every recorded change at its recorded time.

**At the game's read** (`pad_latch`, the last step of the sample), with `cur` the state sampled now and `rep` the
state the last read reported:
- `lone_press = pressed_since_last_read & ~cur & ~rep`: these are reported **down** for this read. The release is
  the next read's state.
- `lone_release = released_since_last_read & cur & rep`: these are reported **up** for this read. The new press
  is the next read's state.
- Anything else reads exactly as before. `cur` stays authoritative, so a missed event can never leave a button
  stuck: the latch only adds one read.
- A latched L2/R2 press sets the analog value to 255. A latched touchpad press gets its touch point (the game
  ignores touchpad presses without one).

**Debounce:** a change shorter than `B4S_PAD_MIN_TAP_MS` (default 20) is not latched. This covers a thumb on the
edge of an on-screen button, and a gap of less than 20 ms in a hold. Physical presses and deliberate taps last
≥ 30–40 ms.

**Modes:**
- `B4S_PAD_BUFFERED=0`: no latch. The changes are still tracked, and the lost ones are counted as "missed" (the
  A/B arm).
- `B4S_PAD_BUFFERED=none`: no event watch and no poller, exactly the code before.

**Why it is the default:** it changes nothing for held buttons or for presses longer than a frame. It only adds a
read for presses that were lost before.

**Risks:**
- The new event-watch code runs inside SDL's input path. It is small, never takes the pad lock and never calls SDL.
- A double tap of one button within a single read interval still counts as one press. The second press merges
  with the hold, as on a PS4 reading at 30 Hz.

**`scePadRead`** still returns one state: the game does not import it.

**Stats line** in game.log, every `B4S_PAD_STATS_S` (default 10) while presses come in; `B4S_PAD_STATS=0` silences
it. Example from the host test:

```
Pad input (1.8 s, B4S_PAD_BUFFERED=1): presses received 12 (on-screen 8, gamepad 2, keyboard 1, pad file 2, replay 0),
seen by the game 12; kept by the latch: 7 released before the game's read, 1 released and pressed again; missed 0;
1 changes under 20 ms ignored; press age at the game's read mean 48.2 ms, max 100.2 ms (11); game reads 15.4/s on
pad_latch_test, gap mean 67.3 ms, max 1100.1 ms
```

The fields:
- **presses received**: down edges from all sources together, with each source's count;
- **seen by the game**: up→down changes between the reported states;
- **kept by the latch**: presses that the old sampling would have lost (with the latch on);
- **missed**: the same presses, lost (with the latch off);
- **press age at the game's read**: how old a press is when the game first sees it, from when the press reached
  our code;
- **game reads**: the reads per second, the reading thread's name, and the gaps between reads.

The exit report adds totals: `Runtime: pad reads=…; presses received …, seen by the game …, kept …, missed …`.

**Host test:** `tools/bench/pad_latch_test.sh` (Linux/WSL, ~3 s). It builds runtime_pad.c with the headless SDL and
plays the game's part. It feeds taps between reads from the on-screen controls, the gamepad (button and trigger),
the keyboard and the pad file; a re-press of a held button; a 3 ms blip; two buttons in a row; and a touchpad tap.
- Results on rn4qsla, 2026-12-06: `latch: 27 checks, 0 failed; presses received 12, seen 12, kept 8, missed 0`.
- The same test with `plain` (B4S_PAD_BUFFERED=0): `presses received 12, seen 4, kept 0, missed 8`. These are the
  same eight taps, lost without the latch.

**Java (`TouchControlsView.send`):** the state goes to the game first, and the haptic call comes after it.

**Pad file log line:** it now ends with `(at <CLOCK_MONOTONIC s>)`, so a press can be lined up with the other log
lines. The start of the line is unchanged for the tools that grep it.

## 5. Latency, touch event → the game's read (estimates)

| Step | Before | After |
|---|---|---|
| Touch panel, kernel, InputDispatcher | device, not ours (not measured) | same |
| DOWN/UP to `onTouchEvent` | immediate (not batched) | same |
| Overlay sticks (MOVE) | ≤ 1 vsync (8.3 ms at 120 Hz) | same (unbuffered dispatch not worth the extra UI-thread wake-ups at a 30 Hz read) |
| Haptic call before the state is sent | ~0.1–2 ms (a call into the system; more when it is busy; inferred) | 0: after the send |
| JNI + atomics, or SDL's joystick state | < 0.01 ms | same, plus the edge note (< 0.01 ms) |
| Wait for the game's read | uniform over one frame: mean T/2, max T (30 fps: 17/33 ms; 18 fps: 28/55; 10 fps: 50/100) | same mean and max |
| Taps shorter than T | lost with probability 1 − d/T, so a re-tap (+200–400 ms by hand) | delivered at the next read (age ≤ T) |
| Pad file (scripts) | ≤ 20 ms throttle, only at the reads | ≤ 10 ms poll, latched |
| HIDAPI gamepads | + ≤ 2 ms (the window thread pumps every 2 ms) | same |

- **Our side:** at 30 fps about 17 ms on average and 33 ms at worst from the touch reaching the app to the game
  reading it, now with no lost taps.
- **After the read** (the display side, inferred): the game's frame (~33 ms), the GPU thread's decode and recording,
  the GPU, the present queue (BB_FRAMES_AHEAD and the swapchain) and the compositor (1–2 refreshes). That is about
  3–4 frames, roughly 100–130 ms at 30 fps.
- **Measuring it:** this needs PRESENT's present timestamps next to the read times. The stats line gives the read
  side: the press age at the game's read and the gaps between reads.

## 6. Phone checks (not run: phone tests are paused)

Run with the APK carrying the libmain from this round. `SERIAL` is the X6's ip:port; check the focused app first.

1. **Route with the default presses:**
   `SERIAL=<ip:port> COOL=40 bash tools/phone/battle_bench.sh in-default 120`
   - Expect `進軍 -> 出陣 screen: taken on press 1 of 0.7 s` and `出陣 -> loading: taken on press 1 of 0.7 s`.
   - The battle should be at ~1,000–1,600 draws/frame, not ~790.
   - The "Pad input" lines should show `missed 0`.
2. **The 0.1 s tap on 出陣 through BB_PAD_FILE:**
   `TAP=0.1 SERIAL=<ip:port> COOL=40 bash tools/phone/battle_bench.sh in-tap100 120`
   - Expect both taken on press 1, and "presses received" = "seen by the game" in the line covering the route.
3. **A/B with taps shorter than a frame**, at 18 fps on the preparation screen:
   - Without the latch: `TAP=0.04 SERIAL=<ip:port> COOL=40 bash tools/phone/battle_bench.sh in-tap40-plain 60 B4S_PAD_BUFFERED=0`
   - With the latch: `TAP=0.04 SERIAL=<ip:port> COOL=40 bash tools/phone/battle_bench.sh in-tap40-latch 60`
   - Without: expect retries on 進軍 (`taken on press 2..4`) and `missed` > 0.
   - With: expect press 1, and `kept by the latch: k released before the game's read` with k ≥ 1 when a tap fell
     between two reads.
   - `adb shell sleep 0.04` holds the file for ~40–50 ms.
4. **By hand (the tester's case)**, on the on-screen controls and then a gamepad:
   - Tap Circle and Cross quickly in the menus and in a heavy battle.
   - Then `grep -E "^Pad input|^Runtime: pad" game.log`.
   - Expect "presses received (on-screen n / gamepad n)" = "seen by the game", and the press age at the read about
     half the gap between reads.
   - The reading thread should be the game's main thread, at ~fps reads per second.
   - If the reads per second were about twice the fps, a second read per frame would take the latched state.
     Report that: the code says one read per frame (section 1).
5. **Regression:** hold buttons through a menu's auto-repeat. Cursor movement by holding must be unchanged.
   `B4S_PAD_BUFFERED=none` gives the old path for a comparison.

## 7. Files

- `runtime/pcport/runtime_pad.c`: the latch, the event watch, the pad file poller, the stats line and the report
  totals.
- `runtime/b4s/sdl_headless.c`: the `SDL_AddEventWatch` stub for the adb test binaries.
- `app/src/main/java/io/github/dezer04/b4s/TouchControlsView.java`: the state is sent before the haptic call.
- `tools/phone/battle_bench.sh`: the 進軍/出陣 presses are checked on the lines after them; `TAP`; the "Pad input"
  lines are printed.
- `tools/bench/pad_latch_test.c`, `tools/bench/pad_latch_test.sh`: the host test.
