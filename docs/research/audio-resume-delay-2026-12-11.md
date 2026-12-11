# Sound late after an app switch (2026-12-11)

The owner and testers: after leaving the game for another app and coming back, the sound stays late for the rest of
the session. Dialogue voices and hit sounds play after the picture, "every time" after an app switch.

## 1. Short answer

- **Cause (high confidence): a backlog in the audio port's ring, not the device.** `sceAudioOutOutput` is paced by the
  clock, not by the device. While the app is in the background (and while ≡ MENU is open), the game's main thread waits
  at its flip but its sound threads keep handing over a 256-frame period every 5.33 ms. `b4s_audio_background` pauses
  the SDL device, so the feeder keeps the SDL stream at its target (2176 frames) and everything else piles up in the
  port's ring until its cap, `AUDIO_MAX_QUEUE_FRAMES` = 24000 frames (500 ms; the oldest frames are dropped beyond it).
  After the resume, production (48 kHz by the clock) and playback (48 kHz by the device) run at the same rate. Nothing
  drains the extra frames, so about **450 ms more delay stays for the rest of the session** after any pause longer than
  about half a second. Normal is SDL target + ring prefill: 2176 + 2400 = 4576 frames (95 ms). After a pause it is
  2176 + 24000 = 26176 frames (545 ms). The in-game menu's pause (`b4s_audio_background(2)`) does the same.
- **Not (b), the device:** SDL does not reopen AAudio on a pause or a resume (`requestPause`/`requestStart` on the
  same stream). The testers' stats show the device pulling the same 960 frames before and after a resume.
- **Not (c), a game clock:** NGS2 renders only when the game's audio thread calls it. It has no timeline that runs on
  its own.
- **Fix:** at the resume, before the device is resumed, each port drops what was queued during the pause. It keeps the
  newest 4576 frames (the normal level), clears the SDL stream (audio from before the pause) and ramps the kept audio in.
  `B4S_AUDIO_RESUME_FLUSH=0` keeps the backlog (the old behaviour). A new log line at every resume gives each port
  group's queued frames at the pause, at the return and after the drop, plus the device's pull size against the one at
  the start.
- **Host test** (`tools/bench/audio_resume_test.{c,sh}`, WSL): with the switch off, the latency goes from 106 ms to
  539 ms after a 1.5 s menu pause or 2 s in the background, and stays there. With the fix it is 110-115 ms, with no
  underrun.

## 2. Evidence

### 2.1 The code (verified)

- `output_port` (`runtime/pcport/runtime_audio.c`) waits for its own deadline (`sleep_until`, `CLOCK_MONOTONIC`,
  `next_deadline_ns += period`). It never waits for the device and never sees whether the device is paused. A stall
  longer than 8 periods restarts the cadence. It writes each period into the port's ring, whose only cap is the drop of
  the oldest frames above `AUDIO_MAX_QUEUE_FRAMES` (24000).
- The feeder caps only the SDL stream: `need = target - SDL_GetAudioStreamQueued`, with target = 2 × device pull +
  period = 2 × 960 + 256 = 2176. While the device is paused the stream stays at the target, `need` is 0 and the ring is
  not read.
- `SDL_PauseAudioStreamDevice` pauses the stream's logical device. The physical AAudio stream (one, shared by every
  port) keeps running and skips the paused logical devices.
- After the resume nothing pulls the ring back to its normal level. The ring is in balance at any level, because the
  producer and the device both run at 48 kHz. It shrinks only through a producer stall longer than 8 periods (the
  cadence restart refills only when the ring is under its prefill) or through clock drift. The old comment's "a few tens
  of ms" counted the SDL stream only, not the ring.

### 2.2 The testers' logs (verified, `F:\log sumeragi\tester`, read in memory)

The folder holds 583 different sessions (game.log / game-prev.log, duplicates removed). 160 of them, on 40 phones,
have at least one `Runtime: audio resumed`. Across all sessions there are 347 background pauses and 277 menu pauses.

`BB_AUDIO_STATS` was on in two sessions with resumes, both on a Galaxy S26 (Xclipse 960). The one with four resumes is
`Xclipse 960 - Samsung SM-S942B (m1s, Exynos 2600)\b4s-log-1.1.1-dev8-20261210-135208.zip`, game-prev.log (ports 0, 1
and 8 open; the same three numbers on each port):

| Lines | When | buffers/5 s | max gap | min queued (SDL stream) |
|---|---|---|---|---|
| 4165-4213 | playing | 938 (expected 937) | 6-8 ms | 9728 B = 1216 frames (one pull + one period) |
| 4272 | menu open (4240 paused, 4287 resumed) | 938 | 7 ms | 9728 B (paused mid-window) |
| 4425-4467 | background (4376 paused) | **938** | 7-9 ms | **17408 B = 2176 frames = the feeder's target** |
| 4986-5002, 7836-7849 | background, later | 754-889 | 267-276 ms | 17408 B |
| 5069-5315, 7962-8063, 8897-9089 | after each resume | 938 | 6-13 ms | 9728 B, no new starve or underrun |

- During the pause the game's sound threads keep producing at full rate (938 buffers in 5 s). Later in the background
  Android throttles them (gaps of 270 ms), but they still deliver 80-95 % of the rate, so 0.5 s of backlog builds up in
  well under a second.
- During the pause the SDL stream sits exactly at the target: the device takes nothing and the feeder adds nothing, so
  every period goes into the ring.
- After the resume the stream's minimum is the same as before the pause (1216 frames). The device still takes 960
  frames a pull, so nothing changed on the device side.
- The stats line has no ring level, so the 24000-frame ring is inferred from the code and these rates. The host test
  (2.4) reproduces it, and the new resume line logs it (section 3).

### 2.3 The device side (b): ruled out as the cause

- SDL 3.4.4 (`U3Wii-Android/third_party/deps/SDL`, `src/audio/aaudio/SDL_aaudio.c`, `src/video/android/SDL_androidevents.c`).
  On the activity's pause, with `SDL_HINT_ANDROID_BLOCK_ON_PAUSE` at its default (on; the project sets no SDL hint),
  `Android_PauseAudio` calls `AAudioStream_requestPause`, and the resume calls `requestStart` on the same stream. There
  is no reopen and the buffer size does not change.
- SDL rebuilds the AAudio stream only after AAudio's error callback (`RecoverAAudioDevice` → `BuildAAudioStream`). The
  rebuild uses the same builder: low latency (`SDL_HINT_ANDROID_LOW_LATENCY_AUDIO`, default on), capacity 2 × 960, 960
  frames a callback. The logs hold 18 `aaudio: Audio device triggered error -899 (AAUDIO_ERROR_DISCONNECTED)` and 2
  `-885 (AAUDIO_ERROR_TIMEOUT)` in 9 sessions (POCO X3 NFC, Xiaomi 2511FPC34G, Infinix X6882, Galaxy S26 on 1.0,
  Galaxy S10+). Most come right after `B4S UI: window focus false/true`. Each is followed by a second
  `Low latency audio enabled`, which is the rebuild with the same request. That is 20 rebuilds against 347 background
  pauses, so they are not tied to app switches. The size AAudio grants and its performance mode are not visible from
  outside SDL (its `LOGI` is compiled out, and the `AAudioStream` is private to SDL). The capacity request caps a
  rebuild's own buffer at about 40 ms, so it cannot explain a delay of half a second.
- Not done: reopening the device stream after a resume. All ports are logical devices on one physical AAudio stream.
  Reopening one port's stream does not reopen the device. Reopening the device would mean closing every port's stream
  under running feeders, and SDL already reopens with the start's parameters. Instead, the resume line logs the
  device's pull size (`SDL_GetAudioDeviceFormat`) against the size at the start. When it differs, the feeder takes the
  new size for its target.

### 2.4 A game clock (c): ruled out (from the code)

NGS2 (`runtime_ngs2.inc`) renders a quantum only when the game's audio thread calls `sceNgs2SystemRender`, and voice
positions advance by the frames rendered. There is no wall clock in the mix. The game's main thread, which starts
sounds, is held at the flip. AvPlayer audio has its own ring (`s_movie_ring`), and this fix does not touch it. A movie
playing through an app switch was not looked at.

### 2.5 Host test (verified, WSL Ubuntu 24.04, clang)

`tools/bench/audio_resume_test.sh` compiles `runtime_audio.c` against a fake SDL device. The device pulls 960 frames
from every stream that is not paused, every 20 ms. Main and BGM ports produce paced by the clock, like the game. A
four-frame marker on the main port measures the time from `sceAudioOutOutput` to the device.

| Marker | Old (`B4S_AUDIO_RESUME_FLUSH=0`) | New |
|---|---|---|
| baseline | 106 ms | 107 ms |
| after a 1.5 s in-game menu pause | 540 ms | 110 ms |
| after 2 s in the background | 540 ms | 115 ms |
| after a 15 ms menu pause (nothing dropped) | 538 ms | 115 ms |
| main port underruns after the baseline | 0 | 0 |

With the switch off, the resume line reads `main x1 4224/26176/26176 frames (88/545/545 ms)`. With the fix it reads
`main x1 4224/26176/4576 frames (88/545/95 ms)`.

## 3. The fix

- `b4s_audio_background(0)` (`runtime/pcport/runtime_audio.c`) runs `port_drop_backlog` for each port, under the port
  lock, before `SDL_ResumeAudioStreamDevice`:
  - keep = the feeder's target + the ring's prefill (4576 frames, 95 ms, with 960-frame pulls and 256-frame periods);
  - when the SDL stream plus the ring hold more than keep + one device pull, the port clears the SDL stream (audio from
    before the pause) and moves the ring's read point so that the newest `keep` frames remain;
  - the feeder ramps those frames in over `FADE_FRAMES` (64) on its next wake, within 4-8 ms. Part of one 20 ms pull
    may play as silence first;
  - a shorter pause is left as it was;
  - a port without a feeder (direct path) only has its SDL stream cleared.
- Race: the feeder puts its data outside the port lock. While the device is paused, the SDL stream stays at the
  target, so the feeder has nothing to put. Its only top-up after the pause comes within one wake (≤ 8 ms) of the pause.
- The feeder's device pull size is kept in the port (`device_frames`, plus `device_frames_open` from the start). The
  resume reads it again, so after an SDL rebuild with another callback size the target follows the new size.
- Background music: during the pause the game's mixer went on in its own timeline. The old resume picked up the music
  0.5 s before "now", because the capped ring kept the newest 500 ms. The new resume picks it up 95 ms before "now".
  Both are a jump. The new one fades in over 1.3 ms, and part of one pull may be silent first. The in-game menu's pause
  (2) goes through the same path.
- Log, at every resume (and the old `Runtime: audio resumed (N ports)` line unchanged before it):
  `Runtime: audio queued at the pause / at the return / kept (backlog dropped): main x2 4320/26176/4576 frames
  (90/545/95 ms); bgm x1 ...; device 960 frames a pull (960 at the start), 48000 Hz 2 ch`. Per group (main 0-7, bgm 8,
  voice 9-12, other) it gives the largest value among the group's ports. With `B4S_AUDIO_RESUME_FLUSH=0` it says
  `(B4S_AUDIO_RESUME_FLUSH=0, kept)` and kept equals the return value, so an A/B run shows the backlog either way.
- `B4S_AUDIO_RESUME_FLUSH`: default 1, and `0` keeps the old behaviour. `B4S_BACKGROUND_PAUSE=0` still skips the pause
  entirely, so there is no backlog either.
- Changed files: `runtime/pcport/runtime_audio.c` (libmain), `tools/bench/audio_resume_test.{c,sh}`, and
  `tools/phone/app_test.sh` (its `pause` also prints the audio lines).

## 4. Phone test (Poco X6 over adb)

1. Install the build. `bash tools/phone/app_test.sh env BB_AUDIO_STATS=1` (optional: the 5-second stats). Start the
   game and enter a battle or the main menu, with BGM playing.
2. App switch: `bash tools/phone/app_test.sh pause 10` (Home, 10 s, back through the launcher intent). The output ends
   with the audio lines. Expect `at the return` ≈ 26176 frames (545 ms) and `kept` ≈ 4576 (95 ms) per group, and the
   device at `960 frames a pull (960 at the start)`.
3. In-game menu: open ≡ MENU for 2-3 s and close it. The same line appears after `audio resumed`.
4. By ear: hit a soldier or move a menu cursor right after the return. The sound should land with the picture, as
   before the switch. Repeat 3 times.
5. A/B: `bash tools/phone/app_test.sh env B4S_AUDIO_RESUME_FLUSH=0`, restart, repeat 2-4. The line says `kept` =
   `at the return` (545 ms) and the sound is about half a second late.
6. Device side, optional: before and after a switch, `adb shell dumpsys media.aaudio` (MMAP streams) and
   `adb shell dumpsys media.audio_flinger` (the track of the game's pid, `adb shell pidof io.github.dezer04.b4s:game`)
   show whether the stream is MMAP/fast and its buffer frames. They should be the same before and after.
7. Pull the log (`app_test.sh log 200`, or the launcher's log zip) and file it under `F:\log sumeragi\tester\Adreno
   710 - Poco X6 ...`.
