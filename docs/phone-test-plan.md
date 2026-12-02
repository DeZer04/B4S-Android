# Phone test plan (written 2026-11-30, phone tests on hold)

Everything below was built offline on 2026-11-30 and **has not run on a phone**. Order: cheapest and
most informative first. Poco X6 on USB (`6018c441`), Git Bash, `export MSYS_NO_PATHCONV=1`,
`ADB=F:/android-sdk/platform-tools/adb.exe`. Let the phone cool between benchmark runs
(`bench_battle.sh` waits for the board to drop below 40 °C).

The adb tests' own binaries (`build/runtime-android/b4s_gpu.stripped`, pushed to
`/data/local/tmp/b4s/gate/b4s_gpu`) were not rebuilt; the new A/B binary has its own name.

## 1. Shadow map size patch (game patch, no rebuild)

`tools/bbprobe/make_patches.py --shadow-size 1024|512` (found 2026-11-30: the shadow class's `mMapSize`,
constructor default 2048 at image offset 0xb48a0a and its setter at 0xb4a14e). Files made:
`build/out/patches-540p-views-shadow1024.bin`, `...-shadow512.bin` (540p + scene views + shadows).

```
PATCHES=F:/basara_work/B4S-Android/build/out/patches-540p-views.bin           bash tools/phone/bench_battle.sh base-views 30
PATCHES=F:/basara_work/B4S-Android/build/out/patches-540p-views-shadow1024.bin bash tools/phone/bench_battle.sh shadow1024 30
PATCHES=F:/basara_work/B4S-Android/build/out/patches-540p-views-shadow512.bin  bash tools/phone/bench_battle.sh shadow512 30
```
Check: FPS and GPU busy; `EXTRA_ENV="BB_GPU_PROFILE=1"` once to see the shadow passes at 1024²/512²
instead of 2048²; a frame dump in battle (`bash tools/phone/shot.sh shadow1024`) for shadow quality
(blockier edges are expected; shadows missing or shifted would mean the patch hit the wrong field).
Watch for shadows that change size after a scene change (the setter is forced to the patched size).

## 2. Guest copy without load-acquires (env flag, A/B binary)

`B4S_FAST_COPY=1` (gpu/shim/bbgpu.cpp). The binary with it: `build/runtime-android/b4s_gpu_ab.stripped`
(built from the app tree, current sources; same code as `b4s_gpu` plus this session's changes, which are
all off by default). Both arms use the same binary:
```
PATCHES=F:/basara_work/B4S-Android/build/out/patches-540p-views.bin bash tools/phone/bench_ab.sh ab-off 30
PATCHES=F:/basara_work/B4S-Android/build/out/patches-540p-views.bin EXTRA_ENV="B4S_FAST_COPY=1" bash tools/phone/bench_ab.sh ab-fastcopy 30
```
(`bench_ab.sh` runs a copy of `bench_battle.sh` with the binary pushed as `b4s_gpu_ab`, so the
tester's `b4s_gpu` on the phone is not replaced.) Repeat each arm twice (run-to-run noise ~±1 FPS). With
`PROFILE=1` the recorder thread's `Core::CopySparseSerial` share should drop (it was ~24 % of
`bb:VkRecorder` on 2026-11-25). If it helps, the next step is the `B4S_RCPC=ON` build option
(acquire loads as LDAPR everywhere; needs its own build tree).

## 3. The app (APK)

`build/apk/b4s-0.1.0-android-arm64.apk` (debug-signed). Driver: the bundled Vauzi Turnip v4.6 through
libadrenotools. Helper: `tools/phone/app_test.sh`.

1. **Install and prepare** (pushes `build/out` boot files to `/sdcard/B4S/boot`, grants All files
   access through appops, writes `/sdcard/B4S/env.txt` with `BB_PAD_FILE` and `B4S_GPU_STATS=1`):
   `bash tools/phone/app_test.sh setup`
2. **Launcher**: open "B4S Sumeragi" by hand once; every status line should be green
   (game CUSA01159 01.02, boot files, content profile, resolution patch, bundled Turnip).
3. **First start**: `bash tools/phone/app_test.sh start`, then after ~20 s
   `bash tools/phone/app_test.sh log 120`. Look for, in order:
   - `libmain loaded: reserving the guest window` (logcat) — no `STOP: cannot reserve` (exit 21);
   - `driver ... through libadrenotools` — not "the phone's own driver is used";
   - `Window ... on android`, the swapchain present mode, `Runtime: audio backend aaudio`;
   - `Entering the game's x86-64 code under FEX`, then the Capcom logo on screen.
   A crash: `adb logcat -d | grep -A30 "FATAL\|DEBUG"`, and `/sdcard/B4S/logs/game.log`.
4. **Title and menu by touch**: `bash tools/phone/app_test.sh tap touchpad` (twice at the title),
   `tap circle` to confirm in menus; `shot` after each. Check the touch layout on the 2712x1220 screen.
5. **Movie and audio**: the title background movie plays (MediaCodec), BGM is audible, no crackle.
6. **Pause/resume**: `bash tools/phone/app_test.sh pause 10`. Expect in the log:
   `Android surface gone`, `in the background, the game waits at its flip`, `Android surface ready
   (..., generation 2)`, `back in the foreground`, `New Android surface (generation 2)`; the game
   continues where it was, with sound. Repeat 3 times; also lock/unlock the screen once.
7. **Gamepad**: connect a pad (Bluetooth or USB); the on-screen controls hide at its first input and
   come back on a screen touch.
8. **Battle in the app**: drive the bench route by hand (Free Battle, Osaka) or with
   `app_test.sh pad <names>`; compare the `GPU stats` FPS in `game.log` with the adb benchmark
   (the app presents to a real 1600x720 surface instead of offscreen images).
9. **Back**: Back → "Leave the game?" → Leave: the `:game` process ends (`adb shell pidof
   io.github.dezer04.b4s:game` empty); Start again works.

Variants (in `/sdcard/B4S/env.txt`, no rebuild): `B4S_BACKGROUND_PAUSE=0` (game keeps running in the
background), `B4S_GPU_TURBO=1` (KGSL top clocks), `B4S_FAST_COPY=1`, any `BB_*` renderer switch. A
different resolution patch: the launcher's "Game resolution" setting, or
`app_test.sh start build/out/patches-540p-views-shadow1024.bin` (copies it over the 540p-views file).

## 4. Still to measure from earlier sessions

- `B4S_FEX_TSO=0`, `B4S_FEX_HALFBARRIER`, `B4S_FEX_X87REDUCED`, `B4S_FEX_MULTIBLOCK` (built 2026-11-25,
  never measured; `EXTRA_ENV=... bench_battle.sh`).

## 5. Phase 6: present path, 30 fps pacing, sustained clocks (built 2026-12-01, not run)

Goal: battle at a steady 30 fps, menus 20-30 (`docs/research/android-heavy-games-techniques.md` §5.1).
Same game patch for every arm (launcher: 540p + scene views + 512 shadows). Before each timed arm:
`bash tools/phone/app_test.sh cool` (board < 40 °C), Game Turbo off, brightness fixed, and remove any
`B4S_PRESENT_MODE` line from `/sdcard/B4S/env.txt` (FIFO is the default and what pacing needs).
After each run: `bash tools/phone/app_test.sh perf 200 > build/perf-<arm>.txt` and copy `game.log`.

New launcher settings and their defaults: Display resolution **Game's own (fastest)**, Frame rate **Game's
own** (the other choice: 30 fps everywhere), Menu background at the game's resolution **on**, Thermal
governor **off**. A/B switches go in env.txt (`app_test.sh env KEY=VALUE ...`; it wins over the launcher).

1. **Install, capability run (10 min).** `app_test.sh setup`, open the launcher once (defaults above),
   `app_test.sh start`; title → main menu 30 s → Free Battle (Osaka) 2 min. In `perf`:
   - `B4S: device: ...` (game mode, sustained performance mode, exclusive cores, refresh rates);
   - `ADPF: hint session on N threads, target 33.3 ms` or why not (needs Android 13 + vendor support);
   - `monitor: big cores from cpu4, thermal API yes`, then once a second `big cores: limit .. MHz, now ..`
     and every 10 s `thermal headroom ..`;
   - `present path fast`, `frame step limit 4 frames`, `Mods: open .../RenderTargetTexture_ps4.rtex`
     (with `BB_MOD_TRACE=1`).
   Also during battle: `adb shell dumpsys display | grep -iE "activeSfDisplayMode|renderFrameRate"`.
2. **Present path A/B** (main menu 60 s and battle 60 s each; two runs per arm, alternated):
   - A: defaults; B: `app_test.sh env B4S_PRESENT=legacy` and Display resolution 720p (the old default).
   - Once per arm with `BB_GPU_PROFILE=1`: the presenter labels (`presenter: display image`, `FSR 1/RCAS`,
     `FXAA/SMAA`, `post process`) should total under ~1 ms in A against ~4 ms in B.
   - Look: no stretching, black bars at the sides only, HUD text acceptable without FSR.
3. **Menu render target A/B**: main menu 60 s with the launcher's "Menu background" on and off
   (`BB_GPU_PROFILE=1 BB_MOD_TRACE=1`): the two heavy 1920x1080 passes with depth (9.8 + 6.9 ms on
   2026-11-25) at 960x540 or gone, GPU stats fps up; the background movie still fills the screen.
4. **30 fps option**: Frame rate "30 fps everywhere"; title, menu, 5 min of battle. In `perf`:
   `the game's 30 fps mode everywhere`, `frame limit 30 FPS`, `surface frame rate 30 fps`,
   `display refresh 60.00 Hz (or 120), frames paced at 30 fps`. Add `BB_FRAME_STATS=1` for the frame-time
   spread every 5 s; A/B `B4S_PACE=0` (no present timestamps) for evenness. Check game speed with a
   stopwatch against the battle clock, and that menus feel right at 30.
5. **Sustained clocks** (battle, 10 min per arm from a cool start; fps at minutes 1, 5, 10, the big-core
   limit and the headroom trajectory from `perf`):
   a. `B4S_ADPF=0` (baseline); b. defaults (ADPF on); c. b + `adb shell cmd game mode performance
   io.github.dezer04.b4s`; d. b + `B4S_SUSTAINED=1`; e. b + launcher "Thermal governor" on (watch
   `governor: headroom .., frame cap 0 -> 30 fps` lines; tune `B4S_GOV_HOT`/`B4S_GOV_COOL`).
6. **Per-draw and sync A/B** (battle 60 s, two runs each): `B4S_FAST_COPY=1`; `TU_AUTOTUNE_ALGO=profiled`,
   `profiled_imm`, `prefer_gmem`, `prefer_sysmem` (Turnip reads them in the game process; the bundled
   Vauzi v4.6 has them); `TU_AUTOTUNE_FLAGS=big_gmem`; `B4S_RECORDER_SPIN_US=0`. With the bundled driver
   `GPU progress read took` must never appear; with a custom older Turnip (e.g. K11MCH1 v26) it marks the
   zero-timeout KGSL wait that cost ARMSX3 26 %.
7. **Audio** (from the 2026-11-30 fixes): `BB_AUDIO_STATS=1`, 2 min of battle: `underruns 0` and
   `queue below a device pull 0` in most 5 s windows; no `ATRAC9 initialized` lines.

## 6. Razz ports (built 2026-12-01, not run; docs/research/razz-port-comparison.md)

Push the regenerated patch files first (`app_test.sh setup` pushes `build/out/patches-*.bin`; every
resolution file now carries the 2D effect position fix, and 480p renders at 860x480).

1. **Menu highlights at 540p** (patch file `patches-540p-views-shadow512.bin`, the default): the pause
   menu's cursor glow, the restart sub-menu and confirmation popup highlights, gallery tabs, game over and
   setup menus. The glow must sit on the selected item, not at half its position (up-left). Screenshot each
   (GameActivity in front only) and compare with the previous file (`build/out/prev-20261130/`, pushed as
   `patches-540p-views-shadow512.bin`) for the A/B. Also 480p: no blurred band along the right edge in motion.
2. **Cutscene double picture** (texture cache overlap fix): story cutscenes with camera cuts, and the boss
   stage m018 cutscene that showed it on PC. Look for a second, smaller copy of the picture in a corner or a
   frame drawn into the wrong mip level. Several runs: the bug was random (it depended on cache order).
3. **Ngs2 graph vs legacy** (`app_test.sh env B4S_NGS2=graph BB_AUDIO_STATS=1 B4S_HLE_STATS=1` against
   `B4S_NGS2=legacy BB_AUDIO_STATS=1 B4S_HLE_STATS=1`; add `B4S_NGS2_LOG=1` once for the graph, its log comes
   back as `/sdcard/B4S/logs/ngs2-prev.log` at the next start):
   - quality: title BGM loops past its first pass; story dialogue without repeated words and without stalls
     at transitions; battle SFX panning and distance; the BGM change at a stage event; nothing missing
     (the graph mutes the reverb send and pans twin mono voices);
   - underruns: `Audio stats` lines (`underruns`, `queue below a device pull`) in 5 s windows;
   - CPU: `B4S_HLE_STATS` ms in `sceNgs2SystemRender` and battle fps against legacy (the graph runs the
     game's effect callbacks under FEX);
   - stability: no `Ngs2: SystemRender with unreadable buffers` lines, no crash in the audio thread.

## 7. Intro movie and audio (built 2026-12-01, not run)

Findings from the user's run of APK 8d0263df (15:53-16:00): ADPF refused (no vendor support), thermal headroom
NaN every time, the 60 Hz panel paced at 30; battle at 15-19 fps with the big cores capped at 1497 MHz.

1. **Intro movie** (`op_01.mp4`, 29.97 fps, ~10 Mbit/s, peaks 20 Mbit/s around 43-51 s, the meteor):
   `app_test.sh env BB_AVPLAYER_STATS=1`, watch the whole intro once. Per second in game.log:
   `[AvPlayer] stats ...`: decoded frames, slowest output gap, file read max (the movie is on /sdcard),
   copy ms, delivered/dropped/late, host and game queue depths, drift (picture vs clock) and audio lead.
   Expect drift near 0 and no `late` at the meteor; a stall there shows as a large `slowest gap` or
   `read max`, `queued host 0`, and `dropped` right after (the picture catching up instead of lagging).
   A/B the decode-ahead: `B4S_AVPLAYER_AHEAD=2` (about the old depth) against the default 16.
2. **Audio, legacy vs graph** (2 min of battle each, cool start, same route, `BB_AUDIO_STATS=1` in both):
   - A: `app_test.sh env BB_AUDIO_STATS=1 B4S_NGS2=legacy`
   - B: `app_test.sh env BB_AUDIO_STATS=1 B4S_NGS2=graph`
   Compare `underruns` and `queue below a device pull` per 5 s window, `buffers/5s` against `expected`
   (fewer means the game's sound thread fell behind), and by ear: BGM continuity, dialogue, effects.
   The sound threads now run at nice -10 (`'AudioOutThread' at nice -10 (sound)` in the log); A/B once with
   `B4S_AUDIO_NICE=0` in the arm that sounds better.
3. **Governor without headroom** (optional): launcher "Thermal governor" on, 10 min battle: lines
   `governor: big cores capped, frame cap ...` when the big-core limit sits at 1.5 GHz.

### 7a. Results 2026-12-01 18:05-18:35 (APK F2384E70, logs in build/phone-logs/20261201-{A,B})

- The meteor is op_01's first 3 s (frames: 0-3 s meteor and flash, ~6 s the map of Japan), not 43-51 s.
- Both runs (default, and `B4S_AUDIO_THREADS=none`): the game's `uMovie soundDecodeThread` took exactly 84
  audio chunks (1.79 s of AAC frames) and never asked again; the sound stopped there. The decoder then filled
  its 192-chunk host queue, stopped taking the audio codec's output, the demuxer stuck on an audio sample, and
  the picture froze at ~6 s (with APK 8d0263df, which waited on the game's 16 buffers, right after the meteor).
  Audio priority is not the cause. The PC port's FFmpeg demuxer never waits on audio, so its picture runs on.
- Video: 17 of 30 frames a second delivered, 13 skipped (the game's 30 fps polls sit on the movie's frame
  times and jitter; skipping started as soon as the next frame was due).
- Fix (avplayer_android.cpp): `B4S_MOVIE_SOUND=clock` (default) plays each decoded chunk on the playback clock
  from the decoder thread (`pull`: the old way, on GetAudioData; `off`: none); the host audio queue drops its
  oldest chunk instead of waiting; a frame goes out up to 16 ms early and is skipped only when the next is more
  than 34 ms late; the movie ends without the game taking the last sound. Stats add `overflow` and
  `sound played/skipped`.
- Next: `B4S_NGS2=graph` with `B4S_MOVIE_SOUND=pull` and `off` (does Razz's graph drain the game's movie
  voice, so the game keeps pulling? then `off` with graph avoids double sound).
- 18:45 APK (clock sound, legacy): the intro plays to the end with sound. 18:57 APK with `B4S_NGS2=graph`: battle
  sound no longer garbled (user), and the game keeps pulling the movie's sound (47 chunks/s, the graph drains its
  voice), so graph + clock played it twice. Battle audio output was on time in both (938/937 buffers per 5 s):
  legacy's garbling was the mix itself.
- Intro picture: the game polls GetVideoData only ~16 times a second (none refused: `early 0, empty 0`), with one
  ~235 ms gap every second, while presenting a steady 30 fps; so ~14 of 30 movie frames a second are never shown.
- 19:08 APK: graph is the default (`B4S_NGS2=legacy` for the old mixer); `B4S_MOVIE_SOUND` defaults to `off` with
  graph and `clock` with legacy; the stats name the polling thread (`[AvPlayer] polled by ...`: nice, CPU, CPU time).

### 7b. Next phone session (prepared 2026-12-01 21:30, without the phone)

Findings from the eboot (RE, v1.02):
- uMovie paces movies itself: a 20-slot ring of copied frames (0xb3d830), 17 prefilled then
  sceAvPlayerPause (0xb3d6b0), its own clock from Resume (0xb3c660), one GetVideoDataEx per update while
  the ring has room (0xb3b160), and per draw (0xb3c800) the first frame not older than its clock. A frame
  our player skipped left 66 ms gaps in the ring, so it freed a slot every other frame: ~16 polls/s, each
  finding the next frame late again (half rate for good). Now frames go out in order, one per call, no
  gate and no skipping (`B4S_AVPLAYER_VIDEO=clock` for the old behaviour).
- The `--scene-views` writes (0x40cbe9, 0x40da92, 0x475a07, 0x49e5f2) are uBasaraGUI layout sizes: cGUI
  (0xaea780) scales by screen rect / that size, so with 960x540 the world markers (1920x1080 design
  space from 0x1d8bc0) land at twice their offset. The launcher's choices now use
  `patches-540p-shadow512.bin` / `patches-540p-shadow1024.bin` / `patches-480p.bin` (same indexes).

To run (one session):
1. `app_test.sh setup` (new APK, pushes the new patch files); env: stats + `B4S_HLE_STATS=1` only for the
   profile arm; remove `BB_MODS_DIR` unless testing the 960x540 movies.
2. Intro and title background: ~30 polls/s, `dropped 0`, no 233 ms gap; smooth; sound in sync.
   A/B `B4S_AVPLAYER_VIDEO=clock`.
3. Battle: enemy names, commander helmets and HP bars over their enemies; minimap/portraits unchanged.
4. Battle 2 min (same route) graph vs `B4S_NGS2=legacy`; then `simpleperf record -p <pid> -f 2000
   --duration 20` while in battle (the app is profileable; /system/bin/simpleperf).
5. APK 21:35 (sha256 4E7CF3FF…, libmain 66151339…) has both fixes plus the Ngs2 graph optimisation
   (voices' buffers per rack, one playing-voice list per render, sampler loop; bit-identical on the
   rn4qsla benchmark, ~30 % less mixing time; tools/bench/ngs2_bench.*). In battle add `B4S_NGS2_STATS=1`:
   every 10 s renders/s, playing voices, and render time split into the game's effect callbacks (guest code
   under FEX), ATRAC9 decoding and our mixing. If ATRAC9 dominates, LibAtrac9's double-precision IMDCT is next.

### 7c. Base-engine round (2026-12-01 22:20, offline): APK sha256 4491AB2E…, libmain b97553f8…

Not run on the phone. Contents on top of §7b (switches to A/B, defaults first):
- Runtime/FEX: inline guest stubs for memcpy/memset (rep movsb/stosb in the translated block) and
  sceGnmIsUserPaEnabled (`B4S_INLINE_STUBS=0` = the HLE path; ~100k HLE transitions/s in battle); per-thread
  HLE/mutex/memory counters; event flags looked up by table; FPCR written only when it differs; audio
  output_port gains per period (bit-identical); FEXCore's own C++ at ARMv8.2 (LSE inline).
  **Check first:** big-core placement now logs failures (`not kept on the big cores: sched_setaffinity: ...`):
  runs D-F logged no "kept on the big cores" line at all, so GpuComm/VkRecorder/main/rendering may be on
  the A55s in the app (adb runs placed them). Look for `B4S: inline import stubs on`.
- Renderer CPU: SRT walkers translated once into a compact op list (`B4S_SRT_FAST=0` = interpreter;
  differential test tools/bench/srt_vm_test.*: identical, 676 -> 330 ns); register-packet checksum in two
  lanes; guest-copy guards without function-local statics; prep workers try their last permutation first.
- GPU: forced 16x anisotropic filtering (PC default) off on Android (`BB_ANISO=16` = PC look;
  `B4S_MAX_ANISO=<n>` caps the game's own 16x samplers too). A/B `BB_VK_SEGMENT_KB=256` vs 64 with
  `BB_PASS_BREAK_TRACE=1` (fewer pass splits = fewer tile loads/stores vs less parallel recording).
  With the no-views patch, check `BB_GPU_PROFILE=1` for 1920x1080 passes coming back in battle.
- Order: battle fps default vs each switch off (`B4S_INLINE_STUBS=0`, `B4S_SRT_FAST=0`, `BB_ANISO=16`), cool
  start, same route; simpleperf `-e cpu-clock:u` on the default; look for rendering errors and crashes on
  character swaps/stage changes.

### 7d. Which game functions the guest CPU goes to (B4S_JIT_PROFILE; built 2026-12-02, not run)

simpleperf shows FEX's translated code only as `unknown[+addr]`, and FEX's own perf map (BlockJITNaming)
goes to /tmp, which Android lacks (FEX itself is left unmodified). Instead the runtime samples itself
(b4s/cpu_fex.cpp): each guest thread gets a CPU-time timer (CLOCK_THREAD_CPUTIME_ID, SIGPROF to that
thread); the handler turns a PC inside FEX's code buffer into the guest RIP with
`Context::RestoreRIPFromHostPC` (the block's RIP entries), else records the HLE import the thread is in,
else the host PC. A reporter thread rewrites `jitprof-<pid>.txt` next to game.log every 5 s
(`B4S_JIT_PROFILE_DIR=<dir>` to choose). Unset = nothing runs (one branch at guest thread creation).

1. `app_test.sh env B4S_JIT_PROFILE=1000` (with the usual stats lines), start the game, play the battle
   route for 2-3 minutes (counts accumulate from the start; for battle only, note the time and compare two
   pulls, or start in battle via the save).
2. `adb shell ls /sdcard/B4S/logs/` → `adb pull /sdcard/B4S/logs/jitprof-<pid>.txt`.
3. `python -I tools/phone/jit_profile.py jitprof-<pid>.txt [--thread SDLThread] [--top 40]`
   (eboot default F:/PS4/CUSA01159/uroot/eboot.bin; functions print as image offsets, the same as the RE
   notes; `--names file` adds names). Self-test: `python -I tools/phone/jit_profile.py --self-test`.
4. Per thread: % of its samples in guest code / HLE imports / other host code, the top guest functions,
   and over all guest threads. A few functions holding most of the main or rendering thread's guest time
   are the candidates for native replacements (docs/research/native-arm-port-feasibility.md option 3).
   Compare fps with and without the switch once (1000 Hz should cost ~1-2 %); a crash only with it on
   points at the sampler (signal during a code-buffer switch), not the game.

### 7e. Overnight round (2026-12-01 night): APK sha256 3941A5E4…, libmain 357f0e50… (everything in 7b-7d)

- Big-core placement (docs/research/big-core-placement.md): each listed thread asks only for the big cores its
  cpuset allows, re-placed every second by the perf monitor (`B4S_PLACE_RECHECK=0` = once); logs the cpuset and
  any error. Check `grep "\[threads \]" game.log`; then switch apps and back (`placed again`).
- JIT profile (§7d): `B4S_JIT_PROFILE=1000`, report `jitprof-<pid>.txt` next to game.log, `tools/phone/jit_profile.py`.
- Mobile preset (docs/research/mobile-preset.md), opt-in patch files: `build/out/patches-540p-shadow512-mobile.bin`
  (no water reflection, simple motion blur) and `...-mobile-max.bin` (+ motion blur off, DOF/bokeh/bloom/god rays
  skipped). Not in the launcher: `app_test.sh start <file>` copies it over the "540p + scene views" slot.
- Thermal (docs/research/thermal-hyperos.md): in battle read `/sys/class/thermal/thermal_message/sconfig`,
  `dumpsys thermalservice`, `dumpsys game`, `dumpsys power`; compare `cmd game mode performance` and the app added
  to Game Turbo against neither.

### 7f. Phone session 2026-12-02 morning (APK 3941A5E4, then 480E07CA, then 39DCD23D)

- Intro movie fixed: op_01 30 polls/s, delivered 30/s, dropped 0. The menu background (fr-bg_00) still plays at
  the menu's frame rate (~15 frames/s of 30, lag growing 1.6 -> 2.8 s): uMovie takes one frame per game update.
  Next: skip frames only when the polls come slower than the movie's rate.
- Big-core placement: HyperOS refuses sched_setaffinity to apps after the start (EPERM, not EINVAL), but it does
  not matter: in battle 87-95 % of the game's CPU time is on cpu4-7 without it (tools/phone/app_bench.sh table).
- GpuComm was ~95 % of a core, 59 % of it in the kernel: sched_yield loops waiting for host copies
  (Scheduler::WaitHostCopies from Rasterizer::RunInOrder, DWARF call graph). Now atomic waits / a condition
  variable (vk_scheduler.*, shim/bbport_copy.cpp; APK 480E07CA): GpuComm 56 %, automated Osaka run 20.0 fps.
  BB_FRAME_STATS: GpuComm blocked on host copies 24-56 % in battle (84-89 % in menus): it waits for the recording
  thread at each frame's end, so decoding and recording are largely serial. Next lead.
- Touch overlay redrew on every move event (HWUI RenderThread + UI thread ~1/4 core while a thumb rests): now only
  when held buttons or knob positions (1/24 radius) change.
- Profiling the app: `simpleperf record --app io.github.dezer04.b4s -e cpu-clock:u` (`-p` is refused);
  `--call-graph dwarf` works, fp chains do not.
- User report: "slow motion" in battle (17-20 fps). APK 39DCD23D logs the game speed every second
  (`[perf] ... game speed N% (step, limit)`: sMain mDeltaTime/mFps summed per presented frame vs real time).
- User report: black ground in a flooded story stage (Hanbei dialogue, 残り水位わずか). Characters lit, ground
  near black: suspect the 512 shadow patch; A/B with the launcher's "540p" (no shadow patch). The log's
  "no usable Vulkan format" textures are descriptors with data format 0 (hardware reads zeros too).
- Background: the Ngs2 mixer keeps running (~0.65 core at low clocks) while the game waits at its flip.
- **Where the frame goes (2026-12-02, Osaka automated runs, 540p without the shadow patch, ~16 fps):**
  - BB_GPU_PROFILE: GPU busy ~37 ms of a frame, 16.5 ms idle between submissions; 2048² shadows 13.3 ms.
  - Gnm stats: the guest waits for the previous frame only ~0.35 ms/frame.
  - JIT profile (signal-free sampler, APK 9452E39F): 67 % of the main thread (SDLThread) in guest 0xdbec30:
    `mov edx,[rax]; cmp edx,ecx; jne` on [obj+0x11008c8] == [obj+0x11008d0], a GPU label spin; 15 % in
    sceKernelWaitEventFlag. The game's own work is ~15 ms a frame; it waits for the label, which (no
    BB_HONEST_LABELS) is written once the recording thread has done the host copies before it.
  - So the critical path is the GPU command thread's decode (~27 us/draw x ~1150 draws, ~31 ms) and its
    end-of-frame wait for the recorder. simpleperf (--children): DrawRecord 60 % (BindResources 27 %,
    BindBuffers 15 %, ObtainBuffer 14 %, BindTextures 10 %), GetGraphicsPipeline 13 %, WaitHostCopies 19 %
    (libc++ atomic wait woken for every host copy: clock_gettime 8.4 %), @plt 3.8 %.
  - APK DA8C89A1 (libmain 298cf4fa): WaitHostCopies woken only at its target; BbCopy idle waiters only when
    idle; libmain linked with -Bsymbolic-functions (PLT slots 5873 -> 513). Not measured yet.
  - The first JIT sampler (SIGPROF per thread) hung the game before the eboot loaded; replaced.

### 7g. Parallel round (2026-12-02 midday): APK sha256 E126F234…, libmain eeb434b6… (not run yet)

Contents: SPIN (docs/research/label-wait-sleep.md: the game's 4 GPU-label spins sleep on a futex, B4S_LABEL_SLEEP=0
= old), PM4 (docs/research/pm4-cpu-path.md: BB_PM4_TLS_GATE/SPIN_LOCK/REGION_CACHE/STREAM_UNTRACKED/FASTPATH, default
on; BB_DECODE_COPIES=1 [+_LAG] off), GPU (docs/research/shadow-512-black-ground.md, adreno-tbr-audit.md: patch files
-shadow512/1024-biasfix and -nocache in build/out). Order (tools/phone/app_bench.sh, env BB_FRAME_STATS=1, cool start):
1. Default vs B4S_LABEL_SLEEP=0: log "4 sites patched", "GPU label waits ... late ~0"; SDLThread % in threads.txt.
2. Default vs all five BB_PM4_*=0: "GPU thread us/draw", fps.
3. If "blocked: host copies" > ~10 %: BB_DECODE_COPIES=1 (then _LAG=2 if "blocked: recorder" grows).
4. GPU (BB_GPU_PROFILE=1): default, TU_DEBUG=sysmem, gmem, nolrz, BB_VK_SEGMENT_KB=1024.
5. Shadows (user, flooded story stage + Osaka): PATCH=build/out/patches-540p-shadow512-biasfix.bin (launcher on the
   "540p + scene views" slot), then -shadow1024, -shadow1024-biasfix, -shadow512-nocache.
