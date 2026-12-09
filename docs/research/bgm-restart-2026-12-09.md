# Background music silent after a track change (2026-12-09)

A tester on 1.1.0 (Infinix GT 20 Pro, Mali-G610, Dimensity 8200) loses the background music, repeatedly: it goes silent
and only sound effects remain, through every menu until the game is closed. On dev40 it was mostly the Takeda stage; on
1.1.0 it is after a battle, back at the main menu and the start menu. Our POCO X7 Pro never showed it. The tester ran
with `B4S_NGS2_LOG=1` and the log caught it within the first minute
(`F:\log sumeragi\tester\Mali-G610 - Infinix X6871 (Dimensity 8200, GT 20 Pro)\b4s-log-1.1.0-20261209-191406-ngs2.zip`).

## 1. Summary

- **Cause:** a sampler setup (`VoiceControl` param `0x10000000`) left a voice's played counters as they were. GetState
  then reported, between the setup and the first new chunk, the *previous* track's `decodedDataSize` (~319,000 bytes)
  on a voice that had played before, and 0 on a new voice. The game's BGM streamer frees ring space by how much
  `decodedDataSize` grew since its last read. Its audio-thread update can run between its own setup and the end of its
  first file read (the stream thread does both, 4-7 ms apart in this log; the update runs every 5.33 ms). When it did,
  on a reused voice, it took the old track's 319,000 bytes as played. Its fill level and pending count wrapped below zero
  (unsigned), so its loader never reads again and its submit loop sends one 61,440-byte chunk and then nothing. Its
  "last read" is now 319,000, which the new track never reaches, because the voice only ever gets those 61,440 bytes. The
  music stops 3.4 s after the restart, for good.
- **Fix:** `runtime/pcport/runtime_ngs2_graph.c`, `ngs2_param` case `0x10000000`. A setup now zeroes `consumed`
  (GetState `numDecodedSamples`) and `consumed_bytes` (`decodedDataSize`), so a reused voice reads like a new one. Every
  other path already zeroed them: Play (event 0), and new blocks that replace the waveform.
- **A/B switch:** `B4S_NGS2_SETUP_RESET=off` keeps the counters across a setup (1.1.0's behaviour).
- **Host test:** `tools/bench/ngs2_restart_test.{c,sh}` models the game's stream object field by field against the
  graph. With the fix, all three restart orders play. With `=off`, the order seen on the phone reproduces the log's
  pattern exactly: one 61,440-byte chunk, then starved.

## 2. Evidence

### 2.1 The log (ngs2.log, times in seconds)

| Time | Line | Meaning |
|---|---|---|
| 18.405 / 18.409 | `parse_file … offset=248936869`, `blocks rack=0x1000/23 voice=0 append=0 … size=61440` | track A, voice 0 (new), first chunk 4 ms after the parse |
| 20.166 … 35.006 | `blocks … voice=0 append=1 flags=0x3` (4096, 29312, 28800, 7424, 29056 …) | refills: the 64 KiB ring in halves |
| 34.044 / 34.049 | `parse_file … offset=203032041`, `blocks … voice=1 append=0 … size=61440` | track B, voice 1 (new), 5 ms |
| 36.096 | `state voice=0 call=3300 … bytes=315648` | A's count just before its stop |
| 36.308, 36.362 | `event id=1 … voice=0 … played_ms=17728` (twice) | Stop, then the request's release (Stop again, then the stream object's clear) |
| 45.619 / 45.626 | `parse_file … offset=248936869`, `blocks … voice=0 append=0 … data=0x101adc60e0 … size=61440` | A again on voice 0 (reused), 7 ms |
| 45.734 | `event id=5` + `ngs2.resume`, `event id=0`, `start` | Play: as for the first start (the `resume` line is logging only, see 2.4) |
| 49.141 | `starved rack=0x1000/23 voice=0 played_ms=3408 queued=0` | 61,440 bytes of ATRAC9 at 18 KB/s = 3.4 s |
| 49.202 → | `state voice=0 … consumed=163584 bytes=61440 block=0/0`, the call count rising | the game keeps polling; no chunk follows |

The GetState values the game polls after the restart look like those of the first start (46.306
`consumed=27393 bytes=10752`). What differs is a single read that the 1-in-60 sampling does not show. Voice 0's
call count: 3302 at 36.108, about 3350 at the release (0.25 s × 188/s), 3360 at 45.678. That is about ten reads in
the 52 ms after the restart's first chunk, none in the 9 s before: the update read voice 0 again from ~45.62, as soon
as the start marked the stream active, inside the start's 7 ms.

### 2.2 The game's streamer (v1.02 eboot `build/out/boot-linked.bin`, capstone)

Import stubs: `sceNgs2VoiceControl` 0x1062660, `sceNgs2VoiceGetState` 0x1062710 (callers 0xe02c0f, 0xe0338f).

The stream manager (built in 0xe039a0) has 5 ATRAC9 stream objects (0x288 bytes, vtable 0x13ec530). Object *i*
streams through rack voice *i* (+0x1f4); voice 0's ring at 0x101adc60e0 is the same in both starts. Each object has a
64 KiB ring (+0x218, size +0x208 = 0x10000), a load threshold of 32 KiB (+0x20c) and 4 KiB kept free (+0x214).
Fields: +0x228/+0x230 loader block and offset, +0x23c loader write position, +0x248 fill (loaded, not played);
+0x22c/+0x234 submit block and offset, +0x238 read position, +0x240 pending (submitted, not played), **+0x244 the last
`decodedDataSize` read**, +0x264 active.

- **clear** `0xe01dc0` (vtable +0x10): zeroes the qwords at +0x228, +0x230, +0x238 and +0x240 (so +0x244 too), the
  dword at +0x248, and +0x264. It runs at creation and in the request's release (`0xde8a80` / `0xde9e10`: Stop,
  routing release, clear). Nothing else writes +0x244.
- **start** `0xe02040` (+0x30): ParseWaveformFile, `RackGetVoiceHandle`, **setup** (`VoiceControl` 0x10000000 at
  0xe02265), routing, user FX, then **+0x264 = 1** (0xe025fc), then vtable +0x90/+0x98 (matrix and pitch
  `VoiceControl`s).
- **load** `0xe02790` (+0xd0): while fill < 32 KiB, read min(ring end, 64 KiB − fill − 4 KiB, block left) bytes of the
  file into the ring (0xd774c0 seek, 0xd77530 read), then fill += them under the object's mutex.
- The stream thread's tick `0xdffc60` sleeps 50 ms (`sceKernelUsleep(50000)`). For each of the 5 requests it takes the
  request lock and calls `0xde9ec0`, which runs start and then load back to back (0xde9fdb, 0xde9fe8).
- **update** `0xe02980` (+0xd8), from `0xdeaaf0` on the audio thread, every grain (5.33 ms; the log's GetState counts
  rise ~188 a second), without the request lock:
  1. return unless +0x264;
  2. submit loop: n = min(fill − pending, block left, ring end); stop at n ≤ 0. Each chunk is sent as waveform blocks
     at ring + (pending + read) mod 64 Ki, flags bit 0 = more follows, bit 1 = not the block's first chunk. Then
     pending += n;
  3. `GetState` (48 bytes): `d = decodedDataSize − last`; **if `decodedDataSize <= last` (unsigned) nothing**; else
     last = decodedDataSize, read += d, pending −= d, fill −= d.

So the only thing that makes the streamer read and submit more is `decodedDataSize` growing past +0x244.

### 2.3 The race, worked through with the log's numbers

The stream thread runs start and then load. Between +0x264 = 1 and fill += 61,440 lie the two `VoiceControl`s after
the flag (each can wait for the graph's lock while SystemRender holds it) and the 61,440-byte file read. An audio-thread
update in that window finds the stream active, nothing to submit, and calls GetState:

- **New voice** (18.4, 34.0): `decodedDataSize` 0, d = 0, nothing happens.
- **Reused voice, 1.1.0** (45.6): the setup left `decodedDataSize` at A's old ~319,000. Last read = 0 (cleared), so
  d ≈ 319,000: last = 319,000, pending = −319,000, and fill = −319,000 once the loader adds its 61,440 (still huge as
  unsigned).
  - Next update: fill − pending = 61,440, written at (pending + read) mod 64 Ki = 0. This is the logged
    `data=0x101adc60e0 … size=61440 flags=0x1`. Our append=0 then zeroes the counters, but `decodedDataSize` now
    climbs only to 61,440, never past 319,000: no more chunks.
  - The loader's `fill < 32768` test is unsigned and fails forever: no more reads.
  - Starved at 3.4 s, and the update keeps polling (`bytes=61440 block=0/0`), as logged.
- If the update falls before the loader's fill test instead (during the `VoiceControl`s), the fill wraps first and
  the loader reads nothing at all. The voice then gets Play with no chunk, and there is no `blocks` line after the
  `parse_file`. That is the same bug with another log signature.

It depends on timing: start to first chunk took 4-7 ms on the Infinix against a 5.33 ms grain. It needs a voice that
played before, and BGM changes reuse the stream objects' voices: a track ends, another plays, then the first comes back.
A faster phone has a shorter window (an uncontended lock, the file in the page cache), which fits "never on the POCO X7
Pro". The dev40 Takeda reports are probably the same mechanism (a stage's music started on a used stream voice). That
was not checked: there is no log from then.

### 2.4 Not causes

- **Event 1 and `ngs2.resume`.** A reused voice printed `ngs2.resume` at event 5 and a new one did not. That is the
  logging only: `log_major` stays 1 from the voice's previous track, and `ngs2_event` names non-reset events only for
  major voices. Event 5 sets `paused=0, playing=1` on both alike. Event 1 (Stop, wrapper +0x20 / stream +0x40) stops
  the voice in both cases (`B4S_NGS2_EVENT1_PAUSES` unset).
- **GetStateFlags / `flag_calls`.** The request tick (`0xde9360`) asks the stream whether it stopped (+0xb8 →
  `0xe01500`: GetStateFlags through the voice wrapper +0x48, stopped = 0). The flags are the same for a new and a
  reused voice after setup (0 until Play, 0x01 after); the streamer's refill does not read them.
- **Callbacks.** The streamer has no waveform-block-end callback; it is pure polling of `decodedDataSize`
  (+ `numDecodedSamples` for its position, +0x26c, cleared by clear as well).
- The PCM movie streamer (`0xe03060`) reads `decodedDataSize` the same way (+0x23c), but sends its setup and first
  blocks in the same call on one thread, so it has no such window. The reset makes it no different.

## 3. Fix

`ngs2_param`, case `0x10000000` (sampler setup): after `block_count=0` and `ngs2_at9_restart`, `consumed=0` and
`consumed_bytes=0`. Nothing else changes: the setup already dropped the queued blocks and reset the decoder, and
Play / new blocks reset these counters anyway. Only what GetState reports between a setup and the next Play or blocks
changes: 0, as for a new voice. Real NGS2 presumably does the same: the game zeroes its own last reads (+0x244,
+0x26c) when it releases a stream, and its audio thread may read GetState right after the next setup. A counter that
survived a setup would silence the music on a PS4 too, whenever that timing lines up.

`B4S_NGS2_SETUP_RESET=off` (exact string) keeps the old counters.

Logging (only with `B4S_NGS2_LOG`):
- `ngs2.setup rack=… voice=… type=… channels=… old_played_ms=… old_bytes=… reset=0|1`: a setup of a voice whose last
  waveform was a stream (the reuse case; a new voice is not logged);
- `ngs2.state_after_setup rack=… voice=… call=… playing=… consumed=… bytes=… queued=…`: the first GetState after such a
  setup and before new blocks, which is the read that used to go wrong. With the fix it shows `bytes=0`.

## 4. Tests

`tools/bench/ngs2_restart_test.c` (run by `ngs2_restart_test.sh` on rn4qsla, `~/ag/bgm`) models the stream object as
in 2.2. The functions are clear, start (setup, then active), load (50 ms, 64 KiB ring, 32 KiB threshold, 4 KiB free),
update (every grain: submit loop, then GetState accounting) and Stop/release. They run against the graph with a PCM16
stereo 6 kHz stream: 24,000 B/s, near the BGM's 18,000 B/s ATRAC9; the streamer only counts bytes. The sequence follows
the log: A on voice 0 (new) for ~16 s, B on voice 1 crossfades in, A stops and is released 54 ms later, 9.2 s later A
starts again on voice 0, and B stops 2 s after that. A must play 10 s after its restart. Three restart orders:
no_race (start, load, update), during_read (the phone's case), before_read.

```
== default
no_race      A after its restart: played 241280 bytes of 240000 (10.1 s), 12 chunks submitted, streamer's last read 241152: plays
during_read  A after its restart: played 241280 bytes of 240000 (10.1 s), 12 chunks submitted, streamer's last read 241152: plays
before_read  A after its restart: played 241280 bytes of 240000 (10.1 s), 12 chunks submitted, streamer's last read 241152: plays
after setup: reused voice samples=0 bytes=0 flags=0, new voice samples=0 bytes=0 flags=0: same
PASS: every order keeps playing, a reused voice reads like a new one
== B4S_NGS2_SETUP_RESET=off
no_race      A after its restart: played 241280 bytes of 240000 (10.1 s), 12 chunks submitted, streamer's last read 241152: plays
during_read  A after its restart: played 61440 bytes of 240000 (2.6 s), 1 chunks submitted, streamer's last read 386048: STARVED
before_read  A after its restart: played 0 bytes of 240000 (0.0 s), 0 chunks submitted, streamer's last read 386048: STARVED
after setup: reused voice samples=12800 bytes=51200 flags=0, new voice samples=0 bytes=0 flags=0: DIFFERENT
REPRODUCED: the old behaviour starves both racing orders
```

With `B4S_NGS2_LOG`, during_read logs `ngs2.state_after_setup … bytes=0` by default and `… bytes=386048` with `=off`.
`tools/bench/ngs2_lean_test.sh` (lean render bit-exact against the default) still passes (`a2ce0bae8fe01f42` both).

## 5. Build

libmain from `~/ag/cheattrig/src` (the tree that built 1.1.0's libmain, sha256 `1ca6b7ce…`; its 1,728 runtime files
match b22df11 by md5), with only `runtime_ngs2_graph.c` replaced, built in `~/ag/bgm` with the same cmake options
(CMakeCache compared) under the shared build lock: **sha256 `3e42cd319e0648235d5ebc8cbac269b65f3c1cbfef768164d29b4586885689bb`**,
21,162,624 bytes (1.1.0: 21,161,792). The same 12,577 exported symbols. The unstripped symbol tables differ only in
the graph's own statics (`ngs2_setup_resets.on`, renumbered `reported` counters) and the linker's Cortex-A53 erratum
stubs. No new warnings. Kept as `out/libmain.so` in the worktree (not in git).

## 6. Phone test (Infinix GT 20 Pro, the tester)

Keep `B4S_NGS2_LOG=1` in env.txt, nothing else new. Play until the BGM changes several times: a battle, back to the
main menu and the start menu, the same sequence that lost it before. Then send the log zip.

- Music must keep playing after every change.
- ngs2.log: every `ngs2.setup … reset=1` (a BGM track started on a used voice) followed by `ngs2.state_after_setup …
  bytes=0` when the race happened. After each restart the same voice gets `blocks … append=1 flags=0x3` within ~2 s,
  and there is no `ngs2.starved` on a BGM voice (rack `0x1000/23` in this log) without a `ngs2.refilled`.
- A/B, optional: `B4S_NGS2_SETUP_RESET=off` should bring the silence back. Its log shows `state_after_setup … bytes=`
  the old count (hundreds of thousands), then one 61,440-byte chunk and `starved`.

## 7. Open

- The dev40 Takeda-stage reports are not checked against a log (probably the same: any BGM on a reused stream voice).
- Real NGS2 may also zero the counters on Stop or Kill; only the setup is needed for this game, so only the setup does.
