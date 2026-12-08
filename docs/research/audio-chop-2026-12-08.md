# Squeaky, choppy voices in cutscenes and stage intros (2026-12-08)

Three testers reported broken voices on dev45 and earlier: "suaranya berdecit" (POCO F4, Adreno 650), "cutscene
suaranya masih putus-putus terutama di Story Mode" (Infinix GT 20 Pro, Mali-G610), and "tek tek" in a battle
dialogue (POCO F4 GT, Adreno 730). The first two are one bug in our AvPlayer, fixed here. The third is a different
signature and stays open (section 6).

## 1. Summary

- **Root cause:** `sceAvPlayerGetStreamInfo` reported the movie file's channel count (6 for the 5.1 movies) while
  `sceAvPlayerGetAudioData` hands out S16 **stereo** (5.1 mixed down since dev37, before that front left/right
  only). The game sets its movie voice up with the stream's count and never reads the per-chunk count, so a 5.1
  movie got a 6-channel PCM voice reading stereo data: every voice frame took three stereo frames. The movie's
  sound played at 3x speed (3x pitch: the "squeak"), and each 49,152-byte block the game submits every 256 ms
  (12,288 stereo frames) lasted 4,096 voice frames = 85 ms, then the voice was dry until the next block (the
  "choppy" part: 85 ms on, 171 ms off).
- **Which scenes:** every movie with 5.1 audio, i.e. all `evp*_20.mp4` (a character's intro at a stage start in
  戦国創世), `evm*.mp4` and `evs*.mp4` (story cutscenes, pre-rendered in the engine, 29.97 fps). The stereo movies
  (`op_01`/`op_02` opening, `cs-bg`/`fr-bg`/`gl-bg` menu backgrounds, `end_02`) were never affected. Not GPU or
  device specific: reproduced on the Poco X6 (section 4).
- **Fix:** `runtime/gpu/compat/avplayer_android.cpp`, `AddSource`: the audio stream reports 2 channels, the format
  GetAudioData delivers. `B4S_AVPLAYER_STREAM_CHANNELS=source` restores the old report for A/B listening.
  Verified on the Poco X6 with `evp037_20` (section 4): channels=6 -> 2, the voice played 1,877 -> 5,632 ms of the
  5,717 ms movie, the dump's envelope matches the movie's own sound at 1x with correlation 1.00. Not committed.

## 2. Evidence

### 2.1 The recordings

Audio extracted with ffmpeg (48 kHz mono) and analysed with numpy (scripts in the agent's scratchpad, not in git):

| Recording | Bursts | Period | Burst length |
|---|---|---|---|
| munch (Adreno 650), `Screenrecorder-2026-12-08-14-19-14-333.mp4`, 6.0-13.4 s | ~28 | 255.6 ms mean (6.455 -> 13.355 s = 27 periods) | 60-100 ms |
| Infinix GT 20 Pro (Mali-G610), `Screen_Recording_20261208_143943.mp4`, 0.4-6.7 s | ~20 | 255-280 ms | 35-90 ms |

Inside a burst the dominant peak sits at 2.1-3.1 kHz with its 2nd harmonic (e.g. 3011 + 6029 Hz, 2396 + 4798 Hz),
gliding in pitch; below 1 kHz there is almost nothing. A female voice (F0 ~270-350 Hz, F1 700-1000 Hz) at 3x
lands exactly there.

### 2.2 The bursts are the movie's own sound at 3x

- **Which movies.** The video frame of munch at 8 s (Kasuga's polka-dot outfit) matches `evp021_20.mp4` (contact
  sheet of all 40 `evp*_20` at 2.5 s). The Mali tester's `game.log` lists `evp000_20`, `evm040_50`, `evm017_50`
  and `evm041_51` (all "audio 6 ch (mask 0xfc)").
- **Blind burst search.** Each movie's audio was decoded (ffmpeg, 5.1 s16), mixed down with our dev37 matrix, and
  read the way the game's 6-channel voice reads it (3 stereo frames per output frame). For every burst in a
  recording, 70 ms of it (16 log bands, 700-7000 Hz, 5 ms hops) was searched over the whole 3x stream:
  - munch vs `evp021_20`: mean best correlation 0.88; the movie times found advance 0.255 s per burst
    (rec 9.765/10.035/10.280 s -> movie 4.350/4.605/4.860 s, correlations 0.98/0.99/0.93).
  - Mali vs `evm017_50`: mean 0.92 (other candidates 0.53-0.64); movie times advance 0.255 s per burst
    (rec 4.335/4.590 s -> movie 12.030/12.285 s, correlations 1.00/0.99).
- **Pitch at the predicted times** (munch, burst start + 20/50 ms vs the movie at block start + 3x that):
  rec 7.493 s peaks 3120/3190/6246 Hz, movie 2.108 s peaks x3 = 3120/3198/6249 Hz; rec 8.005 s 2282/2402/4801 Hz,
  movie x3 2283/2388/4797 Hz; rec 6.981 s 2422/4842 Hz, movie x3 2424/4770-4860 Hz.
- A 1x chop (the first 85 ms of each block at normal speed) fits worse than 3x (spectral correlation 0.54 vs 0.59
  at the same offset), and the movie at normal speed does not fit at all (0.15).

### 2.3 What the game does (v1.02 eboot, `build/out/boot-linked.bin`, capstone)

- `0xb3d4e0` (uMovie's AvPlayer event handler, state ready): for each stream it calls GetStreamInfo
  (`call 0x1062360` at `0xb3d579`); for the audio stream (type 1) it stores `details.audio.channel_count` at
  movie+0x1d4 and the rate at movie+0x1d8 and calls `0xdf9830(mgr, movie, channel_count)`, which stores the
  count at mgr+0x2eb04 and calls the movie sound object's vtable +0x130 with it.
- `0xb3da40` (one step of the `uMovie soundDecodeThread`, entry `0xb3d970`): GetAudioData (`call 0x10623a0` at
  `0xb3dac1`), then `0xdf9b20(mgr, handle, info.p_data, info.details.audio.size)`. The chunk's own
  `channel_count` is never read.
- Our `GetAudioData` sets `channel_count = 2` and S16 stereo data (`avplayer_android.cpp`); `GetStreamInfo` copied
  `AMEDIAFORMAT_KEY_CHANNEL_COUNT` of the track (6). shadPS4/PC port: GetStreamInfo also reports the stream's
  count while its ConvertAudioFrame outputs stereo; the PC port plays movie sound on the host, so the game's own
  voice did not matter there. Our graph (default since 2026-12-01) plays the game's voice.
- In `runtime_ngs2_graph.c` the voice is a PCM16 sampler with `wave_channels = 6`: `ngs2_block_frames` =
  49,152 / (2 x 6) = 4,096 frames per block; a streaming voice with no next block writes silence
  (`ngs2_run_sampler`, `if (!v->block_count) { length=0; ... }`).

### 2.4 History

- Before dev37 the 5.1 mix kept front left/right only: the same 3x chopping, without the dialogue (it is in the
  centre channel), so testers heard music fragments and "no voices".
- dev37 (`ce51929`) mixed the centre into left/right: the dialogue came back, at 3x, which is what testers now
  call squeaky. The Redmi Note 13 Pro crackle analysed then ("35-47 chunks a second against 47") and the
  uncommitted SyncOn work on the movie clock are about the game's intake; the 85/171 ms gating itself comes
  from the channel count.

## 3. Fix

`runtime/gpu/compat/avplayer_android.cpp`, `AddSource`, audio tracks: `channel_count` = 2 (the S16 stereo
GetAudioData returns; mono is doubled, 5.1/7.1 mixed down as before). A file with another count prints one line:
`[AvPlayer] <movie>: audio 6 ch in the file, the stream reports 2 (S16 stereo out)`.
`B4S_AVPLAYER_STREAM_CHANNELS=source` reports the file's count (the old behaviour).

The game then sets up the same 2-channel voice as for the opening movie (`op_01`, whose blocks were already
`size=49152 samples=12288` in the 2026-12-07 ngs2 log) and plays the mix at 1x.

Not chosen: handing the game 6-channel S16 (what a PS4 does) and letting our Ngs2 graph mix the voice down. The
graph's matrix handling for a 6-channel PCM voice is unverified (the dialogue is in the centre channel), and the
host movie-sound modes (`B4S_MOVIE_SOUND=clock|pull`) expect stereo.

## 4. Verification (Poco X6, 2026-12-08 15:20-15:30)

One test APK (section 5), A/B by env, the same scene: main menu -> 戦国創世・極 -> 井伊直虎 (the cursor's
character) -> はじめから -> 普通 -> `evp037_20.mp4` (her stage intro, 5.7 s, AAC 5.1). env.txt was the default
settings plus `BB_PAD_FILE`, `B4S_NGS2_LOG=/sdcard/B4S/logs/ngs2.log` and `BB_AUDIO_DUMP=/sdcard/B4S/logs/adump`
(runtime_audio.c's existing dump of every port, stereo float 48 kHz). Port 0 carries the movie. Logs, dumps and WAV
excerpts are in `build/phone-logs/20261208-audio46-{A,B,B2}/` (game data: not in git).

| | Arm A, `B4S_AVPLAYER_STREAM_CHANNELS=source` (dev45's behaviour) | Arm B2, default (the fix) |
|---|---|---|
| game.log | `audio 6 ch in the file, the stream reports 6` | `... the stream reports 2 (S16 stereo out)` |
| Movie voice (ngs2.log, rack 0x1000/24) | `type=0x12(pcm16) channels=6` | `type=0x12(pcm16) channels=2` (as op_01) |
| Blocks the game submits | `size=49152 samples=4096`; played_ms +85 per block | `size=49152 samples=12288`; played_ms +256 per block |
| Voice played when the game stopped it | 1,877 ms of the 5,717 ms movie | 5,632 ms |
| Silent gaps (< -80 dBFS, >= 100 ms) in the movie | 19, median 170 ms | none inside the sound |
| Dump vs the movie's own sound (evp037 mixed down, 10 ms envelopes) | 0.32 at 1x | **1.00** at 1x |
| Dump bursts vs the movie read as 6 channels (3x) | 16 bursts, each the next 0.24-0.27 s of the movie at 3x, mean correlation 0.98 | - |

In arm A the bursts are ~85 ms long and their spacing follows the game's block submissions exactly (ngs2.log
140.476 -> 140.875 -> 141.133 -> 141.493 -> 141.908 s; dump gaps 495, 255, 360, 415, 305 ms): the Poco reproduces
the testers' signature. Arm B2 plays the whole movie sound continuously at the right speed. Excerpts to listen to:
`20261208-audio46-A/evp037-A-source.wav` and `20261208-audio46-B2/evp037-B2-fixed.wav` (8 s each from the dumps).
No screen recording: the game's sound is not in `screenrecord`; the dump is the recording.

A first try of arm B (`20261208-audio46-B`) went through 続きから (arm A had left a suspend save) and is not used:
there the evp played before the stage music started, the game never fed its movie voice (no rack-24 event or
block), and the movie closed without "over". In arms A and B2 (はじめから) the stage music starts ~3 s before the
movie and the movie voice is fed. Whether 続きから plays this intro without sound by itself, or there is another
problem on that path, was not checked (no source-arm run through 続きから). The suspend save made by arm A was
deleted in arm B2 (はじめから -> 中断データが削除されます -> はい); arm B2 was stopped at the same point, so the Poco
probably has a 井伊直虎 "第一戦目" suspend save again.

Phone state afterwards: dev45 reinstalled (base.apk md5 `39d0bf96...` = `build/release/b4s-0.1.3-dev45.apk`),
env.txt `# default settings` (same as before), dumps and ngs2.log deleted from `/sdcard/B4S/logs`, the original
game.log put back, lock released.

## 5. Test APK

`build/apk-test/b4s-0.1.3-dev45-audio46.apk` (md5 `0f2f5d5144ef9c966b07475c91c5b717`): the dev45 release APK
with only `lib/arm64-v8a/libmain.so` replaced, zipaligned, signed with the debug key. libmain md5
`a287f21fbbcdc5bf17ae6e7070d7d3c5` (20,639,704 bytes), built on rn4qsla in `~/ag/audio46` from dev45's sources
(`b4s_dev45_runtime.tar`) plus this `avplayer_android.cpp` (610/610 steps, 177 s). versionName stays
0.1.3-dev45.

## 6. Open

- **ingres (Adreno 730), "tek tek"** (`Screenrecorder-2026-12-07-19-53-27-274.mp4`): a battle dialogue (Sen no
  Rikyu fight, portrait and text box on screen), not a movie. One broadband click every 330-332 ms from 0.43 to
  3.41 s (10 clicks), then gone. Not explained by this bug: in battle the voices are ATRAC9 (`sound/voice*`),
  and nothing there is a 6-channel AvPlayer stream. 330.7 ms = 15,872 samples (62 grains of 256). Needs a
  `B4S_NGS2_LOG=1` log of such a dialogue.
- The Mali tester's earlier report of a stage (Takeda) without BGM on dev40: not looked at.
