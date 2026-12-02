# Phase 3 — the renderer on Android (2026-11-25)

The PC port's renderer (`gpu/`: shadPS4's video core and shader recompiler, Gnm/VideoOut drivers,
the port's shims) runs on the Poco X6 under FEX, with Turnip (Vauzi-17 v4.6, Mesa 27.0-devel) on the
Adreno 710. The game reaches its title screen and main menu and every screen seen so far renders
correctly.

## Build

- `runtime/gpu/android.cmake` (included by `runtime/CMakeLists.txt`) builds `libbbgpu.a`; the adb
  test binary is `b4s_gpu` (loader + runtime + renderer, null SDL audio/input).
- Dependencies: Vulkan-Headers 1.4.367, VMA 3.5.0, robin-map 1.4.1, Boost 1.88 headers
  (`third_party/deps`), fmt and xxhash from FEX, miniz/sirit/fsr-vulkan/imgui from the PC tree.
  Host shaders: the NDK's `glslc` (`compat/wrap_spirv_header.cmake` writes the `--vn` header form).
- libc++ 19 needs `-fexperimental-library` for `std::jthread`/`stop_token`.

## Porting changes (all marked `B4S` in the sources)

| Area | Change |
|---|---|
| SRT walker (x86 code from xbyak) | `compat/srt_vm.h`: the Xbyak subset the pass uses records bytecode; `srt_vm.cpp` interprets it with x86 semantics; guest loads that fault return 0 (`srt_vm_loads.S` + signal handler). arm64 caches: `ShaderMetaVersion` 0x109; PC recipes still accepted. |
| x86 intrinsics | `compat/x86intrin.h`, `compat/b4s_gpu_compat.h` (force-included). |
| Signals | `signal_context.cpp` arm64; the loader calls `bbgpu_handle_fault` first (GPU page tracking). |
| Missing upstream files | `vk_low_latency.h`, `vk_checkpoints.h`, `host_passes/aa_pass.h` (krixsan's `.gitignore` dropped them): stand-ins in `compat/video_core/`. |
| bionic | `region_manager.h`/`page_manager.cpp` include `spin_lock.h` (no adaptive mutex); `Imm64(ULL)` overload (LP64). |
| Window/surface | `WindowSystemType::Android` (ANativeWindow); `B4S_HEADLESS=1`: no SDL window, offscreen swapchain images, swapchain extension optional, overlay off. |
| Driver | `B4S_VK_DRIVER=<HAL .so>`: `b4s/vk_driver.c` opens it through `HMI` (no loader, no WSI). |
| AvPlayer | `compat/avplayer_android.cpp`: MediaExtractor + MediaCodec (see below). |

## Movies are not optional

`op_01.mp4` is the **title screen's background**. With no frames (the PC port's bypass
`BB_ENABLE_AVPLAYER=0`, or a stub) the game draws nothing after the Capcom logo — checked on the PC
release too (black window there as well). The Android AvPlayer:
- MediaExtractor on the host file (`runtime_file_translate`), MediaCodec `c2.qti.avc.decoder`
  (hardware, 1080p30 decodes at 72 fps from an adb shell, `tools/mctest`), AAC to S16;
- the PC player's output contract: NV12 in `allocate_texture` memory, pitch aligned to 64, height
  to 16; audio in 32 KiB `allocate` buffers, also sent to `runtime_audio_play_movie_pcm16`;
- events StateReady / StatePlay / StateStop through the game's callback (guest code via FEX).

The title asks for the **touchpad button** (タッチパッドボタンを押してください), not Cross.

## Performance (Poco X6, Turnip, GPU-bound)

`B4S_GPU_STATS=1` (fps, draws per frame), `BB_GPU_PROFILE=1` (GPU ms per pass), KGSL `gpubusy`
82-92 % in the slow scenes.

| Scene | 1920x1080 internal | `BB_RENDER_RES=960x540` |
|---|---|---|
| Title (movie + logo, ~12 draws) | 25-35 fps (~27 ms GPU) | ~31 fps |
| Main menu (~85 draws) | ~10 fps | 14-26 fps |
| 3D transition | 7-8 fps (124 ms GPU: 4 shadow cascades 2048² 17 ms, many 1080p passes) | 10-11 fps |

Resolution alone is not enough; next: shadow map size/count, the full-screen post passes, pass
count (Turnip GMEM loads/stores per pass), and frame pacing. Fake-GPU CPU-side rate was ~60 fps
(Phase 1), so the CPU (FEX) is not the limit in these scenes.

## How to run

```
tools/phone/run_gpu.sh [serial] [seconds] [vauzi|k11]
tools/phone/drive_gpu.sh [seconds] [button] [press from s] [press every s] [dump every s]
python tools/phone/raw2png.py build/dumps-*/f003_final_1920x1080_bgra.raw
```
`EXTRA_ENV="B4S_GPU_STATS=1 BB_GPU_PROFILE=1 BB_RENDER_RES=960x540"` passes switches through;
`B4S_HLE_STATS=1` prints the busiest HLE imports every 10 s.

## Known issues

- Colour banding in the title movie's clouds looks stronger than on PC.
- The adb test has no input besides `BB_PAD_FILE` and no audio device (null SDL).
- `JumpToTime` (movie seeking) is not implemented.

## Battle reached, first optimisation round (2026-11-25, afternoon)

Free Battle (自由合戦 → first character → 普通 → Osaka) runs on the phone and renders correctly
(HUD, minimap, dialogue, shadows). Route and benchmark: `tools/phone/bench_battle.sh` (pad presses
through `pad.sh`, screens told apart by draw counts; `step.sh` + `shot.sh` for driving by hand). The
Japanese release confirms with Circle and goes back with Cross; title and tips want the touchpad.

Battle at the game's 540p (patch below), RCAS off, 1280x720 output: **~8 fps, ~1600 draws/frame,
GPU 55-60 % busy** — not GPU-bound alone: CPU and GPU do not overlap well.

Changes this round:
- **Game patches on Android:** `loader --patches` (G3PATCH2, as `probe.c`), generated by
  `tools/bbprobe/make_patches.py` with krixsan's `launcher/basara4_patches.py`: font-canary fix and the
  game's own render resolution (MT Framework constants). 540p: title 25-35 → 45-58 fps; menus and
  battle gain less (several 3D passes stay at 1920x1080).
- **Event flags:** one global condition variable broadcast to every waiter made each
  `sceKernelSetEventFlag` cost ~1 ms on the phone (thundering herd); per-waiter condition variables
  (`runtime_eventflag.c`) cut the time in SetEventFlag 3-4x.
- **Presenter:** `B4S_OUTPUT=WxH` (presented size) and `BB_RCAS=0`: presenter 8.9 → 4.3 ms per frame.
- **Diagnostics:** `B4S_HLE_STATS=1` now also prints time per import (blocking calls = where guest
  threads wait); `BB_GPU_PROFILE=1` works without the upscaler and labels the presenter's work.

GPU per frame in a 3D menu scene (540p patch): 4 shadow cascades 2048² ~17-21 ms, two 1920x1080 passes
~15 + ~11 ms, presenter ~4-5 ms, many small passes. `simpleperf` is not usable on this phone (all
events "not supported" for the shell user).

Next (needs the phone):
- `build/out/patches-540p-views.bin` (`make_patches.py --scene-views`): also four scene view sizes
  still at 1920x1080 — check that it shrinks those passes without breaking the image.
- Shadow cascades: find the game's 2048 shadow size, or render them smaller on the host.
- CPU/GPU overlap: frame pacing (`BB_FRAMES_AHEAD`, `BB_SUBMIT_AHEAD`) and where guest threads wait.

## Battle benchmark results (2026-11-25, evening)

`tools/phone/bench_battle.sh` (Free Battle, Osaka, 30 s in battle; game patch 540p, `BB_RCAS=0`,
`B4S_OUTPUT=1280x720`). Run-to-run noise ~±1 FPS.

| Configuration | FPS | GPU busy |
|---|---|---|
| Before the event-flag fix (with HLE timing on) | ~8 | 55-60 % |
| Event-flag fix | 13.9 / 14.9 / 15.6 | 55-60 % |
| + fused SRT walker copies (walker share 10 → 5 % of the command thread) | ~15 | |
| + `BB_FRAMES_AHEAD=2` (now the Android default) | **18.9** | ~74 % |
| `BB_FRAMES_AHEAD=3` | 17.8 | |
| + `--scene-views` patch (all battle passes at 960x540; image correct) | 19.1 | ~79 % |
| Game at 480p + scene views | 17-20 (dips to 7-9 for ~13 s) | |

Profiling: `simpleperf record -e cpu-clock:u` works (HyperOS denies the shell the perf_event
`kernel` permission, so only user mode); `PROFILE=1 bench_battle.sh` records the battle. CPU (user)
in battle: renderer threads dominate (command processor 22 %, Vulkan recorder 21 % of which half is
copying guest memory, draw preparation 14 %); the game's own code under FEX ~24 % (half a core).

GPU in battle (scene views, ahead 2): ~38.5 ms of work and ~13 ms idle between submissions per frame
(shadows 2048² ×2 7 ms, presenter 4 ms). 480p is no faster than 540p: at ~1600 draws a frame the
limit is per-draw cost and CPU-GPU synchronisation, not pixels. Phone not throttled (CPU/GPU ~44 C),
but the big core runs at most 1.9 of 2.4 GHz (power policy).

Not working yet: the PC "in place" memory model (`BB_GUEST_GPU_MEMORY=1 BB_GUEST_IN_PLACE=1
BB_PC_MODEL_ANY_GPU=1`): dma-buf chunks come from Turnip now (unified-memory types accepted), but a
GPU command write to an address past the 40-bit arenas crashed it (guard added; address unknown yet).

## Offline round (2026-11-30, phone tests on hold; nothing below measured yet)

**Shadow map size.** The 2048² shadow maps (2 cascades in battle, ~7 ms of GPU) come from the shadow
class's `mMapSize` property: its property list registers `mShadowMapType` (+0x98) and `mMapSize` (+0xac,
getter `mov eax,[rdi+0xac]`); the constructor sets 2048 (v1.02 image offset 0xb48a0a), and the setter
(0xb4a14e) rounds a new value up to 32 and recreates the maps. `make_patches.py --shadow-size 1024|512`
writes the default and makes the setter store that size whatever it is given (idempotent).
`build/out/patches-540p-views-shadow1024.bin`, `...-shadow512.bin` (540p + scene views + shadows; the
540p-views part is byte-identical to the measured file). Patched bytes checked with capstone.

**Guest copies.** The 2026-11-25 battle profile (`build/perf-prof2.data`, symbols in `build/symfs`):
`Core::CopySparseSerial` was 23.6 % of the Vulkan recorder thread plus 16 % in `memcpy`, and 96 % of
its own samples sat on the instruction after `ldarb` of a function-local static's guard — the
load-acquire apparently waiting for the previous copy's stores into staging memory to drain.
`B4S_FAST_COPY=1` (gpu/shim/bbgpu.cpp) reads the setting and the mapping generation from plain
globals set in `bbgpu_init` (generation relaxed). Off by default; A/B with
`tools/phone/bench_ab.sh` and `build/runtime-android/b4s_gpu_ab.stripped`. A broader version is the
`B4S_RCPC` CMake option (`-march=armv8.2-a+rcpc`: every acquire load as LDAPR), off. The same profile
shows the recorder spinning ~20 % of its samples in its wait loop (`yield`), so its share overstates
its work.

**Slow motion below 30 fps (app test, 2026-11-30).** The game's frame timer is MT Framework's sMain
(singleton at v1.02 0x1521c10; update at 0xdabe40; properties mFps +0x30, mMaxFps +0x34, mDeltaTime
+0x60, mDeltaTimeBorder +0x64, mDeltaTimeLimite +0x68). Each frame's step is real time in frames of
mFps, clamped to mDeltaTimeLimite; time over the clamp carries into the next frames until it passes
the border (100 frames) and is dropped. When the game picks its frame rate (0x56060: 60, or 29.97 when
30 is asked) it also sets the clamp to 2.0 (0x560a1). So in 60 fps scenes anything under 30 fps plays
slower than real time (21 fps: 70 %, 13 fps: 43 %). The loader now raises the clamp
(`B4S_DELTA_LIMIT`, Android default 4: real speed down to 15 fps; 2 = the game's value;
b4s/loader.c `raise_delta_limit`). The engine's own default is 16, so larger steps are not new to it.

**Choppy sound (app test).** (1) "ATRAC9 initialized" was printed and flushed on every NGS2 voice
setup (1774 lines in 5 minutes) while holding the NGS2 lock; on Android stderr is an unbuffered file
on /sdcard (FUSE), so each line held up `sceNgs2SystemRender` on the game's audio thread. Now behind
`BB_NGS2_TRACE=1` like the other per-voice lines. (2) SDL's AAudio device takes 960 frames per pull
(20 ms), and the feeder kept only 1024 queued: a late feeder left the next pull short and SDL played
silence for the rest, which the underrun count did not see. The feeder now keeps two pulls plus a
period queued (2176 frames) and treats an empty ring as an underrun only below one pull plus a
period. (3) `sceAudioOutOutput` slept out its period holding the port lock the feeder needs; it now
sleeps unlocked. `BB_AUDIO_STATS=1` adds "queue below a device pull" per port. Latency ~71 -> ~95 ms.

**Main menu (fr-bg_00 behind the menu, ~13-15 fps).** The 2026-11-25 adb profile of this screen
(`build/gpu-20261125-131737.log`, 540p patch only): ~66 ms of GPU a frame: 2048² shadows x4 14.5 ms,
then ~36 ms of 1920x1080 passes (two single draws with depth, 9.8 and 6.9 ms; three fullscreen
passes 4.4 ms; ...). Every 1920x1080 constant in the game's code is already patched (540p +
scene views), so the 1080p targets left come from data. One is
`nativePS4/movie/RenderTargetTexture_ps4.rtex` (1920x1080), which uMovie plays the background movies
into. `tools/bbprobe/make_rtex_mod.py` writes a 960x540 copy for the new read-only `BB_MODS_DIR`
overlay of /app0 (pcport/runtime_file.c); whether the heavy depth passes use it is the next phone
test (`BB_GPU_PROFILE=1` on this screen with and without it).

## Phase 6 offline round (2026-12-01; nothing measured yet, test plan: docs/phone-test-plan.md §5)

**Present path.** The presenter's ~4.3 ms (BB_GPU_PROFILE, 2026-11-25) was FSR 1 EASU + RCAS (on by default:
the presenter reads basara.ini's `fsr_mode`, not `BB_RCAS`) + the post process pass, all at the surface's
size, then a clear and a blit. `B4S_PRESENT=fast` (default on Android): no FSR/RCAS/FXAA, the frame at the
game's size (post process only), no clear when the blit covers the surface. The launcher's new display
choice "Game's own" gives the surface the game's render size in a centred 16:9 view, so the blit is 1:1
and the compositor scales. The presenter's profile label is now split (display image, FSR 1/RCAS,
FXAA/SMAA, post process). `B4S_PRESENT=legacy` is the old path.

**30 fps.** The battle benchmark never went above ~30.3 fps (`build/bench-shadow512.out`) although the GPU
had headroom in light moments: battle runs in the game's own 30 fps mode. The setter at image 0x56060 picks
60 for mode 5 and some screens, else 30 (as mFps = mMaxFps = 29.97). `B4S_FPS30=1` (b4s/loader.c) NOPs its
branch at 0x56083, so every screen uses the 30 mode. `B4S_FRAME_CAP` caps flips in the VideoOut present
thread (dynamic: the thermal governor changes it); with a cap the swapchain sends
`VK_GOOGLE_display_timing` present times one period apart (`B4S_PACE=0` off), and `B4S_FRAME_RATE`
calls `ANativeWindow_setFrameRate`. The launcher's "30 fps everywhere" sets all three.

**Clocks.** `b4s/perf_android.c`: an ADPF hint session (NDK, looked up at run time) over the four
big-core threads with the frame time reported per presented frame; a monitor thread logging the big
cores' cpufreq limit and clock every second and the thermal headroom every 10 s; an optional governor
(`B4S_THERMAL_GOV=1`) stepping the frame cap down to 30, then 25 fps. Shadow quality is not stepped at run
time: the size is fixed by the patch at boot, and resizing live shadow maps means calling the game's setter
(0xb4a14e) on its objects. The manifest already declares a game (`appCategory`, `isGame`) with
`game_mode_config`; the app now logs the game mode, sustained-performance support, exclusive cores and
refresh rates at start (`B4S: device:`), and `B4S_SUSTAINED=1` requests sustained performance mode.

**Fence/semaphore polls.** The renderer's zero-timeout polls are `getSemaphoreCounterValue` (shadPS4's
timeline Semaphore::Refresh, called from IsFree on every resource check). Turnip on KGSL emulates timeline
semaphores (vk_sync_timeline), whose garbage collection waits on each pending point with a 0 timeout.
Mesa at the bundled Vauzi v4.6's commit (6384fd6037, 2026-11-08) turns a 0 timeout into
`kgsl_poll_timestamp` (a READTIMESTAMP ioctl); Mesa at K11MCH1 v26's commit (5ac41be677, 2026-01-08)
passes 0 ms to `IOCTL_KGSL_DEVICE_WAITTIMESTAMP_CTXTID`, which waits until the GPU is done (ARMSX3 #281,
+26 % once fixed). So the bundled driver is fine, and a custom older Turnip would serialise CPU and GPU.
Reads over 2 ms are now reported (`GPU progress read took ...`). The other waits are real waits
(UINT64_MAX or 5 ms). `B4S_RECORDER_SPIN_US` sets the recorder's spin before sleeping (20 us on 8 cores).
