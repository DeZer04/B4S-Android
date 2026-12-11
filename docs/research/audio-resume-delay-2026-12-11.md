# Sound late after an app switch (2026-12-11)

The owner and testers: after leaving the game for another app and coming back, the sound stays late for the rest of
the session. Dialogue voices and hit sounds play after the picture, "every time" after an app switch.

Follow-up the same day (section 5): a tester's video shows the same ~0.65 s delay in a session with no pause at all.
The port's queue can also grow without a pause. An always-on latency guard now steers it back: it paces the
game's sound periods by up to ±3 % for slips and clock drift, and drops audio only for jumps over 250 ms.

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

## 5. Late without a pause: the latency guard (follow-up, 2026-12-11)

### 5.1 The report

A dev16 tester recorded a battle on a Xiaomi 15 (24129PN74G "dada", Adreno 830, Android API 37, Turnip Gen8 V37,
frame generation on): in the video, 7 of 8 big hit flashes have their sound 0.5-0.77 s later (about 0.65 s; the
coordinator's cross-check of picture flashes against audio onsets). Its log
(`Adreno 830 - Xiaomi 24129PN74G (dada)\b4s-log-1.1.1-dev16-20261211-151015.zip`, game.log, 12889 lines) has no pause
before the recording: the only `audio paused in the background` is at the end (line 12874, the log collection), no
in-game menu pause, no AAudio error or rebuild (`Low latency audio enabled` once). It has eight `window focus false/true`
pairs before that (overlays, the longest about 5-10 s; the game kept rendering at 30 fps through each) and five movies
(op_01 and evp038_20 with sound). No
`BB_AUDIO_STATS`, so the queue's level itself is not in the log.

### 5.2 How the queue grows without a pause (from the code)

The frames queued for a port (SDL stream + ring) change by what the game writes, minus what the device takes, minus
what is dropped. The game writes 48,000 frames a second by `CLOCK_MONOTONIC` (`output_port`). It makes up any lag of up
to 8 periods, and after a longer stall it restarts its cadence: the stalled time is lost, and the refill only goes back
to the prefill. The device takes at its own clock. So the queue grows, and nothing gives the growth back, whenever the
device takes less than the time that passed:

1. **A pull that finds the SDL stream short.** SDL3 mixes silence for the rest of the buffer. This happens when the
   feeder wakes more than ~25 ms after a top-up, or when SDL's device thread, being late, pulls two buffers back to
   back. The stats count the feeder finding less than one pull queued ("queue below a device pull").
2. **An AAudio underflow.** When SDL's device thread is late, `AAUDIO_dataCallback` plays silence and advances
   `callback_bytes` only by what was there, so everything after it plays later (`SDL_aaudio.c`). The port cannot see
   this.
3. **A device that starts late.** AAudio's `requestStart` returns before the first callback (an output leaving
   standby). This adds its delay at the start of the session.
4. **A device stall:** an error callback's rebuild (`RecoverAAudioDevice`, 20 in the testers' logs, none in this
   session), or a stall without an error.
5. **A device clock slower than `CLOCK_MONOTONIC`.** Nothing corrected drift before the guard: the file header's
   "±3 % cadence corrections" were not in the code, here or in the PC port it comes from. 100 ppm is 17,280 frames
   (360 ms) an hour.

The queue shrinks only through a game audio stall longer than 8 periods, a device clock faster than the game's (until an
underrun re-primes the port), the 24000-frame cap, the resume flush (section 3), and now the guard. So a session drifts
toward the cap. 545 ms (cap + SDL target) plus a device path of ~45-100 ms (5.5) is the video's 0.65 s.

Not a source (from the code):

- **Window focus changes** (overlays, the notification shade). `SDLActivity.mHasMultiWindow` is true from API 24, so
  `onWindowFocusChanged(false)` does not call `nativePause`. SDL pauses AAudio (`Android_OnPause` →
  `AAUDIO_PauseDevices`) only from `onStop`, the background, which `b4s_audio_background` already covers. The dada log
  also shows frames at 30 fps through every focus loss.
- **Movies.** AvPlayer's sound has its own ring (`s_movie_ring`, emptied by `runtime_audio_stop_movie`), mixed after
  the port's ring. The game's ports run on, muted, at the same rate.
- **A GPU or game stall by itself.** A stalled game thread makes the queue smaller. A late feeder matters only
  through case 1.

Which case built the dada session's delay cannot be read from its log (inferred: 1, 2, 3 or 5). The screen recorder's
own audio offset is unknown too. The new lines (5.4) tell them apart. When `audio queue` shows ~75-95 ms while a
recording still shows 0.65 s, the rest is outside the port. When `latency guard` says "the device took N ms less than
the time it ran", it is cases 1-5. Its feeder counts point at case 1.

### 5.3 The testers' stats

The seven `BB_AUDIO_STATS` sessions (Redmi Note 13 Pro 5G ×3, Galaxy S26 ×4):

- "queue below a device pull" was 15, 17 and 4 on the Redmi and 1-3 on the S26. "min queued" was 2048 B (256 frames)
  4-6 times on the Redmi: the SDL stream nearly ran dry before a top-up, the moment a pull can come up short (case 1).
- "underruns" stays at 1 (the start) in every session. The ring never ran dry, so no session had a device clock
  faster than the game's.
- The ring's level was not in that line; it now is (`ring N frames`).

### 5.4 The guard: pace for drift, drop for jumps

In `runtime/pcport/runtime_audio.c` (`latency_guard`, called by each feeder on every wake, under the port lock). Each
1.5 s window takes the lowest SDL + ring level. That is one device pull under the top, so the pulls' sawtooth does not
count. The guard compares it with the port's normal lowest level (SDL target + prefill − one pull: 3616 frames, 75 ms,
with 960-frame pulls and 256-frame periods). The difference is the error.

- **Pace (always on):** the error steers the period `sceAudioOutOutput` waits (`output_port`).
  - The rate is error / 2 s, at most ±3 % (`PACE_MAX_PPM`), and nothing within ±10 ms.
  - Above the level, the game's sound threads hand over their periods a little slower and the device drains the extra.
    Below it, they come a little faster.
  - No sample is dropped, and pitch and tempo do not change: the device still plays every frame at 48 kHz. Only the
    game's own sound clock runs up to 3 % slow or fast while it corrects.
  - Each window takes ~75 % of the error away, so there is no overshoot.
  - A port fed in the same `sceAudioOutOutputs` call as the first one follows the first port's pace (only that call
    waits).
- **Drop (large jumps only):** an error over `B4S_AUDIO_LATENCY_GUARD_MS` (default 250 ms) would take the pace more
  than 8 s, for example a device that started or stalled 0.3-1 s late, or the 500 ms cap. In that case:
  - the oldest ring frames go at once, back to the level and never under it;
  - the 256 frames that would have played next fade into the kept ones (a 5.3 ms splice), and the pace resets;
  - the SDL stream is not touched.
- **When it waits:** while the device is paused (the resume handles that backlog), while the port primes, and for a
  port without a feeder.
- **The drop's log line**, at most one per port per 10 s, with the drops in between summed (host test, device started
  1 s late):
  `Runtime: audio latency guard: port 0 (main) held at least 517 ms for 1.5 s (normal level 95), dropped 442 ms
  (256-frame crossfade); before it, in the 3 s the device ran: it fell +995 ms behind the clock, the game +1 ms ahead;
  1 feeder wakes with less than a device pull queued, 1 with none, longest feeder wake gap 4 ms, 0 game audio stalls
  (cadence restarts), 0 device pauses, movie no, 3 s after the port opened`.
  - The device and game figures come from new counters: frames put into SDL minus still queued (cleared frames
    subtracted), frames the game wrote, and the time the device was not paused.
  - "Fell N ms behind the clock" sums cases 1-5. The feeder counts point at case 1. "The game ahead" is negative while
    the pace slows it.
- **Once a minute per port**, while the port plays (not while it primes), with the guard off too. Host test, one
  missed pull a second, guard on:
  `Runtime: audio queue port 0 (main): 115-157 ms over the last 5 s (normal level 95; SDL stream + ring, not the
  device's own buffer); in the 5 s the device ran it fell +100 ms behind the clock, the game -104 ms ahead; the game's
  pace slower for 5.0 s (up to 2.2 %), faster for 0.0 s (up to 0.0 %); 0 latency guard drops (0 ms)`.
  - In normal play the range is about 75-120 ms (one pull of sawtooth plus a period).
  - A tester log now shows where a delay is, without `BB_AUDIO_STATS`.
- **Switches:** `B4S_AUDIO_LATENCY_GUARD=0` turns both halves off (the lines stay). `=pace` or `=drop` keeps one.
  `B4S_AUDIO_LATENCY_GUARD_MS` (30-450, default 250) sets the drop's threshold.
- `BB_AUDIO_STATS` lines now end with `ring N frames`.

### 5.5 Pace or drop (the other port's idea, compared)

The other Android port of this game (Quina's, on the gow3_android runtime) keeps `sceAudioOutOutput` paced by the clock
but nudges its deadline by the queue level measured over a window. The concept was studied there; the code here is our
own. Both halves were run alone on the host test (`B4S_AUDIO_LATENCY_GUARD=pace` / `=drop`, with the drop's default
250 ms threshold):

| Scenario | pace alone | drop alone | both (default) | neither |
|---|---|---|---|---|
| device 1 s late at the start, marker 3 s later | 494 ms (draining at 3 %: ~15 s) | 97 ms (one 442 ms splice) | 96 ms | 539 ms |
| device stall 1 s, marker 3.5 s later | 441 ms | 97 ms | 96 ms | 539 ms |
| one missed pull a second, 20 s (2 % loss) | 144 ms (+37), nothing dropped | 231 ms, saw-tooth 110-407 ms, 273 ms splices | 145 ms (+38), nothing dropped | 507 ms |
| device clock 1 % slow, 20 s | 118 ms (+11), nothing dropped | 306 ms (no drop yet) | 117 ms | 307 ms |
| device clock 1 % fast, 20 s | 76 ms, 0 underruns | 89 ms, 3 underruns | 76 ms, 0 underruns | 87 ms, 3 underruns |

| | pace | drop |
|---|---|---|
| drain time | error / (3 % of real time): 100 ms in ~3.5 s, 450 ms in ~15 s | 1.5 s (one window) |
| artefact | none heard: every frame plays, same pitch and tempo; the game's sound clock runs ≤ 3 % slow or fast meanwhile (a 5 s voice line takes ≤ 5.15 s, cues tied to it shift as much) | a jump of the dropped length in music and voices: 70-450 ms skipped behind a 5 ms crossfade; a word can be cut |
| underruns | fewer: it also speeds the game up against a fast device (3 → 0 in the test) | none added, none removed (a fast device still runs the ring dry) |
| BGM | continuous | a skip at each drop |
| movies | untouched: AvPlayer's sound has its own ring, not paced; the game's ports are muted meanwhile | untouched |
| needs | the port to pace its own calls (the first port of a `sceAudioOutOutputs` call) | nothing |

Chosen: both. The pace takes slips and drift, which are small and steady and made the dada session's delay, without
losing a sample. That includes a device faster than the clock, which no drop can fix. The drop stays only for jumps over
250 ms (a device starting or stalling late), where 8-15 s of late sound would be worse than one splice. With both on, the
slips and drift scenarios drop nothing at all, and the two stall scenarios are back at normal within one window.

### 5.6 Normal latency (not lowered by default)

| Part | Now (960-frame pulls) | `SDL_AUDIO_DEVICE_SAMPLE_FRAMES=480` |
|---|---|---|
| port ring (prefill `BB_AUDIO_PREFILL_MS`) | 2400 frames, 50 ms | 50 ms |
| SDL stream (feeder target 2 pulls + period) | 2176, 45 ms (sawtooth 25-45) | 1216, 25 ms |
| SDL device buffers (1-2 callbacks ahead) | 20-40 ms | 10-20 ms |
| AAudio buffer (capacity 2 callbacks) | ≤ 40 ms | ≤ 20 ms |
| HAL and DAC | ~5-20 ms (not measured) | same |
| **end to end, normal** | **~130-185 ms** | **~90-135 ms** |
| with the queue at its cap (the video) | ~0.6-0.65 s | — |
| with the guard: slips and drift (pace) | normal + 10-40 ms while it corrects | same |
| with the guard: a jump (drop) | ≤ normal + 250 ms for at most 1.5 s, then normal | same |

The device-side rows are inferred from SDL's code (`SDL_aaudio.c`: 960-frame callbacks, capacity 1920, a 3-buffer
mixbuf with 2 filled ahead), not measured on a phone.

Kept as it is:
- The SDL target was raised from 1024 frames to 2 pulls + a period because the lower one crackled (`feeder_target`'s
  comment).
- 480-frame pulls halve the time the feeder has to wake after a top-up (25 → 15 ms). The Redmi's stats already show
  the queue below a pull 4-17 times a session at 960.
- The prefill covers the game audio thread's gaps (max gap 38-55 ms on the Redmi, with no underrun).
- No weak phone (Helio G85, Adreno 610) has a log with the stats.

The guard changes the trade: a short pull now costs a few seconds of +20 ms that the pace takes back, not the rest of
the session. So `SDL_AUDIO_DEVICE_SAMPLE_FRAMES=480` in env.txt is the A/B to try. SDL reads its hints from the
environment, and the app exports env.txt's lines. Try it with `BB_AUDIO_STATS=1`, and check underruns, "queue below a
device pull", the pace in the `audio queue` lines and crackle by ear. No code change is needed for it.

### 5.7 Host test (WSL, `tools/bench/audio_resume_test.sh`, five scenarios, ~3.5 min)

| Scenario | Guard off (`B4S_AUDIO_LATENCY_GUARD=0`) | Default (pace + drop) |
|---|---|---|
| pause (with the resume flush) | — | 106 ms → 115 ms after each pause, 0 guard drops, 0 underruns |
| pause, flush and guard off | 107 → 539 ms | — |
| device starts 1 s late, marker 3 s after | 539 ms | 96 ms (one drop of 427-442 ms) |
| device stalls 1 s, marker 3.5 s after | 539 ms | 96 ms |
| one missed pull a second for 20 s | 107 → 507 ms | 107 → 145 ms, nothing dropped |
| device clock 1 % slow for 20 s | 106 → 307 ms | 107 → 117 ms, nothing dropped |
| device clock 1 % fast for 20 s | 3 underruns | 0 underruns, 106 → 76 ms |

### 5.8 Phone test (Poco X6)

1. `bash tools/phone/app_test.sh env BB_AUDIO_STATS=1`. Play 10 minutes or more without leaving the game.
   `adb shell grep -E "audio (queue port|latency guard)" /sdcard/B4S/logs/game.log`. Expect `audio queue` ranges of
   about 75-120 ms. The pace in those lines (slower/faster for N s, up to x %) shows how much the device drifts and
   slips on this phone. Any `latency guard` line names a jump and what came before it.
2. A/B: `app_test.sh env BB_AUDIO_STATS=1 B4S_AUDIO_LATENCY_GUARD=0`, same play. Check whether the `audio queue` range
   climbs over the minutes, and whether "fell N ms behind the clock" adds up: that is cases 1-5.
3. Screen-record a battle with the system recorder (as the tester did), then compare the recording's flash-to-sound
   gap with the `audio queue` line of that minute. The difference is the device path and the recorder.
4. By ear, while the pace works (right after a long overlay, or with `B4S_AUDIO_LATENCY_GUARD=pace` after a start):
   music and voices should play on without a skip or pitch change.
5. Lower latency, optional: `app_test.sh env BB_AUDIO_STATS=1 SDL_AUDIO_DEVICE_SAMPLE_FRAMES=480`. Expect
   `device 480 frames a pull` in the resume line and the `audio queue` range around 55-100 ms. Listen for crackle; check
   underruns and the pace. Repeat on a weak phone before making it a default.
