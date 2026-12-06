# Present path: Snapdragon GSR, vsync pacing, low latency (2026-12-06, agent PRESENT)

Code: `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp` (the display pass, its GPU time, refresh
reads), `host_passes/gsr_pass.{h,cpp}` (new), `host_shaders/sgsr1.vert` (new), `runtime/gpu/compat/sgsr_vulkan.cmake`
(new), `runtime/gpu/android.cmake`, `runtime/gpu/shim/b4s_pacing.{h,cpp}` (new), `core/libraries/videoout/driver.cpp`
(the cap), a few one-line calls in `vk_swapchain.cpp` (below), the launcher (`AppFiles`, `GameActivity`,
`SettingsPage`, `AboutPage`), `NOTICE.md`, `tools/deps/fetch_deps.sh`, `tools/phone/battle_bench.sh` (SFLAT=1, new
summary lines), `tools/phone/sf_latency.py` (new). Background: phase3-renderer.md "Present path", slow-motion.md.

Nothing here has run on a phone yet. Every cost and latency figure below is an estimate unless it is marked as
measured, and the phone tests at the end say how to measure it.

## Summary

| Flag (default) | What it does |
|---|---|
| `B4S_UPSCALE=gsr` (off) | The fast present path's last step draws the frame into the swapchain image through **Snapdragon GSR 1** (edge direction variant) instead of the linear blit. It upscales and sharpens to a larger surface, and sharpens only at the same size. `gsr-plain`: without edge direction. `gsr2`/`sgsr2` are accepted and log why GSR 1 is used. Launcher: "Penajam gambar (Snapdragon GSR)", right under "Resolusi layar" (Pengaturan → Grafis; in LAYOUT's grouped settings: Grafis → Gambar). |
| `B4S_DISPLAY=720\|540\|1080\|screen\|game` (env.txt, phone tests) | The surface size without the launcher screen, as `B4S_PRESET` does for the preset. |
| `B4S_PACE_VSYNC=1` (off) | The frame cap paces on whole display refresh periods: 30 fps → 4 × 8.24 ms = 32.95 ms on 121.38 Hz, 2 periods at 60 Hz. Releases are phase-locked to the Choreographer's vsync, and the panel's rate is re-read when it switches. The swapchain holds no frame to a display time. Prints the `Pacing:` line. |
| `B4S_PACE_VSYNC_PHASE_US=500` | Where in a refresh the cap releases a flip (µs after the Choreographer's vsync). |
| `B4S_LOW_LATENCY` (**on** since 2026-12-07; `=0` off) | At most one frame between the game's flip and the display. The next flip waits for the previous present, `BB_FRAMES_AHEAD` defaults to 1, the swapchain gets its minimum image count and MAILBOX (else FIFO_RELAXED), and no display-time hold. Launcher: "Mode latensi rendah" (in this APK under the GSR row in Grafis; LAYOUT's grouped settings in the working tree put it in Performa → Frame rate, after "Mode 30 fps bawaan game"). |
| `BB_GPU_PROFILE=1` | Adds `GPU profile, display pass: X ms/frame ... presenter: GSR 1 with edge direction 960x540 -> 2169x1220` (or `linear blit`) every 5 s. |
| `BB_FRAME_STATS=1` (the bench and "Statistik performa" set it), `B4S_LOW_LATENCY=1` or `B4S_PACE_VSYNC=1` | Adds the `Latency:` line every 5 s. |

## 1. Snapdragon GSR

### Which GSR

github.com/SnapdragonStudios/snapdragon-gsr (BSD-3-Clause, Qualcomm Innovation Center) has two upscalers:

- **SGSR 1** (`sgsr/v1`): spatial. One fragment pass with a 12-tap Lanczos-like filter and adaptive sharpening.
- **SGSR 2** (`sgsr/v2`): temporal (2-pass/3-pass, fragment or compute). It needs the frame's **depth**, **motion
  vectors**, the camera **jitter** and the view-projection matrices of two frames. It also keeps a history at
  display size.

The presenter only gets the flipped display buffer: the game's finished picture with the HUD drawn in. It has no
depth, no motion vectors, no jitter and no camera. SGSR 2 run on that would be a TAA without jitter: no new detail,
only ghosting on everything that moves, the HUD included. Getting MT Framework's depth and velocity at the right
point of the frame would be engine work (like the PC port's FSR 3 path), not a present-path option. So the option
is **SGSR 1**, which is what "Penajam gambar" (image sharpener) describes anyway. The launcher calls it "Snapdragon
GSR", and `B4S_UPSCALE=gsr2` still works, logging the reason.

**License.** BSD-3-Clause. The APK carries the compiled shader, so `NOTICE.md` now reproduces the license text, and
the About page lists "Snapdragon GSR (Qualcomm, BSD-3)". Clause 3 (no endorsement) is respected: NOTICE says B4S
is not endorsed by Qualcomm, and the launcher only names the technique.

**Fetch.** `tools/deps/fetch_deps.sh deps` downloads two files from the pinned commit `d926f074bcb9d714e179f1ce0fcb9ee2eeb5074e`
(raw.githubusercontent.com), each checked by SHA-256:
- `sgsr/v1/include/glsl/sgsr1_shader_mobile_edge_direction.frag` 0863ca68…934d
- `LICENSE` bc496633…fb3ef

They land in `third_party/deps/snapdragon-gsr`. The whole repository is 213 MB of media, so it is not cloned. The
build checks the shader's SHA-256 again.

**Build** (`compat/sgsr_vulkan.cmake`, `android.cmake`). The upstream file is GLSL ES 3.00 for GL. The build makes a
copy in the build tree that differs in three places:
1. `#version 310 es`;
2. its uniform block becomes a push constant block (16 bytes: 1/w, 1/h, w, h of the input);
3. `highp vec2(` becomes `vec2(` (a precision qualifier on a constructor is not GLSL; glslc refuses it).

glslc then compiles two variants with `-DUseUniformBlock`: `sgsr1_edge_frag` (`-DUseEdgeDirection`, the default)
and `sgsr1_frag`. The original v1 file cannot be used: its `textureGather` component is not a constant. The vertex
shader `sgsr1.vert` is fs_tri.vert with GSR's vec4 texcoord. The shaders are RelaxedPrecision (mediump), i.e. FP16
on Adreno. If `third_party/deps/snapdragon-gsr` is missing, CMake warns and the pass is left out, and
`B4S_UPSCALE=gsr` logs that it is not in the build.

### Where it runs

- It runs in `Presenter::Present` on the present submission, into the acquired swapchain image (`gsr_pass.cpp`:
  dynamic rendering, push descriptor, viewport = the letterboxed rect).
- It replaces the blit, so the surface is written once, as before, and no display-size intermediate is made (one
  would be ~10 MB of extra traffic per frame on the Poco X6).
- The black bars are the render pass clear, only when there are bars.

| Launcher "Resolusi layar" | Surface (Poco X6, 2712x1220 panel) | GSR does |
|---|---|---|
| Sama dengan game (default) | the game's size, 960x540 (Ringan 860x480); the compositor scales | **sharpen only**, 1:1 (the edge-adaptive kernel at the pixel centres) |
| 540p / 720p / 1080p | 1200x540 / 1600x720 / 2400x1080 | upscale + sharpen into the 16:9 rect (960x540 → 1280x720, → 1920x1080) |
| Resolusi layar HP | 2712x1220 | upscale + sharpen 960x540 → 2169x1220 |

- **Not used** on the legacy path (`B4S_PRESENT=legacy`, where FSR 1 scales), for HDR frames, when the frame would
  shrink, or on frames from the engine's own FSR 3 frame generation (`PresentGenerated` still blits).
- **The game-only screenshot** still saves the frame before GSR, at the game's size.

### Cost (estimated; measured on the phone with `BB_GPU_PROFILE=1`, "GPU profile, display pass")

**Upstream's numbers.**
- SD888 (Adreno 660): 0.475 ms at 1240x576 → 2340x1080, i.e. 2.53 Mpx of output (0.19 ms/Mpx).
- 8 Gen 2: 0.29 ms at 3.84 Mpx.
- The cost scales with output pixels.

**The scaling assumed here.**
- Adreno 710 (Poco X6): taken as ~2x slower per pixel than the 660 (about half its ALU rate, LPDDR4X), i.e. ~0.4
  ms/Mpx.
- Adreno 830 (8 Elite): ~3x faster than the 660, ~0.06 ms/Mpx.
- The blit it replaces: ~0.15 ms/Mpx written on the X6 (a guess).

| Case | Output | GSR, Poco X6 (est.) | Blit it replaces (est.) | Net on X6 | 8 Elite (est.) |
|---|---|---|---|---|---|
| Sama dengan game, Kualitas/Seimbang | 960x540 (0.52 Mpx) | ~0.2 ms | ~0.05 ms | **+0.15 ms** | ~0.03 ms |
| Sama dengan game, Ringan | 860x480 (0.41 Mpx) | ~0.16 ms | ~0.05 ms | **+0.1 ms** | ~0.03 ms |
| 1080p | 1920x1080 (2.07 Mpx) | ~0.85 ms | ~0.3 ms | +0.55 ms | ~0.12 ms |
| Resolusi layar HP | 2169x1220 (2.65 Mpx) | ~1.1 ms | ~0.4 ms | +0.7 ms | ~0.16 ms |

- **Edge direction** adds a few ALU ops per edge pixel. Upstream calls it a "minimal cost increase", and only
  pixels over the edge threshold pay it. `gsr-plain` measures the difference.
- **The X6's battle is CPU-bound** on PM4 decode in its fast intervals (graphics-presets runs). So +0.1–0.2 ms of GPU
  at the game's size should not show in fps. The screen-size rows add GPU time and memory traffic on a GPU-bound
  phone, so compare fps there.
- **Pairing with Ringan.** Ringan is 480p, which the compositor stretches 2.5x, so it gains the most sharpness for
  the least cost (1:1). Ringan's preset text now suggests the sharpener. Whether it looks better is the owner's call
  from the screenshots below.

## 2. Judder-free pacing (`B4S_PACE_VSYNC=1`)

**The problem** (slow-motion.md):
- 0.1.3's cap releases flips every 33.33 ms (`1e9/fps`, driver.cpp PresentThread).
- The swapchain gives each present a desired time on its own 33.33 ms rhythm (vk_swapchain.cpp
  `PacedPresentTime`).
- On a 121.38 Hz panel a frame spans 4 refreshes (32.95 ms), and about every 22nd spans 5.

**The change** (`shim/b4s_pacing.cpp`, `driver.cpp`):
- **Period.** The nearest whole number of refresh periods to 1/cap (`B4sPacing::PeriodNs`).
  - 30 fps on 121.38 Hz → 4 × 8.239 = 32.95 ms (30.35 fps); 60.70 Hz → 2 periods (30.35 fps).
  - On 90 Hz → 3 periods (30.0); on 144 Hz → 5 periods (28.8 fps, the nearest).
  - A 60 fps limit gets 2 periods at 120 Hz. The thermal governor's 25 → 5 periods (24.3).
  - The game's variable time step absorbs the rate difference (speed stays 100 %, slow-motion.md).
- **Refresh period sources.**
  - VK_GOOGLE_display_timing, read by the presenter every 0.5 s (`vkGetRefreshCycleDurationGOOGLE`, a SurfaceFlinger
    query; the swapchain's own read is every 240 presents).
  - The Choreographer's refresh-rate callback (`AChoreographer_registerRefreshRateCallback`, libandroid looked up at
    run time).
  - A mode change (over 0.5 %) is logged: `B4S: display refresh 60.70 Hz (Choreographer), changed: a 30 fps cap paces
    at 2 x 16.47 ms ...`. The old vsync phase is dropped at once.
- **Phase.**
  - A thread `b4s:vsync` (ALooper + AChoreographer) samples a vsync time every 250 ms (`postFrameCallbackDelayed64`),
    and at once after a rate change.
  - The cap's slots are snapped to that grid + `B4S_PACE_VSYNC_PHASE_US` (500 µs).
  - So every frame leaves at the same point of a refresh and meets the same latch. Without the phase, the slot's
    position in the refresh drifts and the 3/5 pattern comes back whenever it crosses the latch.
- **No display-time hold.** In this mode the swapchain's desired present time is the present itself (`NoDisplayHold`).
  - Its own 1/fps rhythm, started from an arbitrary present, held frames past their release.
  - It also kept frames queued: the 8 Elite showed frames **68 ms after their present returned** (tester-2116,
    measured; see §3).
  - The presentID stays, so display timing still reports what was shown.
- **The game's own limiter is unchanged.**
  - The 60 fps mode (battle) held by the cap is paced exactly.
  - In the game's 30 fps mode (29.97 fps, its own limiter, also everywhere with B4S_FPS30), the game is the slower
    one: 33.37 ms per frame against 32.95 ms slots. Every ~20th frame still spans 5 refreshes there. Only a
    29.97-friendly panel rate (59.94/119.88 Hz) or patching the limiter's mMaxFps would change that; neither is done.

**The `Pacing:` line** (every 5 s):
```
Pacing: display 121.38 Hz (Choreographer); cap 30 fps paced at 4 refresh periods = 32.95 ms (30.35 fps);
flips 0.50 ms after a vsync (Choreographer, sampled 0.12 s ago); refresh periods per frame (<=1/2/3/4/5/6+)
over 5.0 s: flips 0/0/0/151/0/0, presents 0/0/1/149/1/0, shown 0/0/0/151/0/0 (display timing)
```
- `flips`: the cap's releases (CPU). `presents`: vkQueuePresentKHR returns.
- `shown`: what VK_GOOGLE_display_timing reports the panel showed (needs a frame cap; the swapchain feeds it,
  §5).
- Evenness means one bucket holds ≥ 98 %.

**Independent check:** `SFLAT=1` in battle_bench.sh samples `dumpsys SurfaceFlinger --latency <the game's layer>`
every 3 s. `tools/phone/sf_latency.py` then prints the refreshes each frame SurfaceFlinger put on the panel lasted.
If the phone's dumpsys does not offer `--latency`, it says so.

## 3. Input latency

### The chain, from the code and the 8 Elite tester's log (tester-2116/game.log; 0.1.3, Ringan, 30 fps cap, 121 Hz)

| Step | Where | What holds a frame | 8 Elite (measured or inferred) |
|---|---|---|---|
| Pad read | the game's main loop, once per update (scePadRead), then its update | a press waits up to one update for the next read | 0–33 ms, ~17 on average at 30 updates/s |
| Game update → submit | guest CPU | — | 7–12 ms (slow-motion.md) |
| GpuComm decode → recorder → vkQueueSubmit | GPU command thread, recording threads | `BB_FRAMES_AHEAD=2`: the GPU thread may run 2 game frames ahead of the GPU | recorder waits for work 32–39 ms/frame: idle, so ~1–3 ms |
| Flip → cap release | VideoOut PresentThread (`requests`) | the 30 fps cap holds the flip for its slot; the game renders the next frame meanwhile | `SubmitFlip pending=2` in 103 of 112 samples: one earlier flip still queued, ≈ **one frame (33 ms)** |
| Release → vkQueuePresentKHR | present thread: acquire, display pass, submit | a full swapchain blocks acquire | acquire 0.06–1.8 ms, present 0.34 ms |
| Present → shown | BufferQueue (FIFO, minImageCount+1 images), SurfaceFlinger | desired present time (`B4S_PACE`), FIFO queue, SF latch/compose | **67.8–69.3 ms** ("shown after their present returned"); shown 4.5–5.9 ms after their desired time |

From the pad read to the photon that is about 10 + 2 + 33 + 2 + 68 ≈ **115 ms**. That is ~130 ms from the press on
average, plus the touch panel's own delay. The PS4 game at 30 fps is typically ~100 ms.

Two queues make up most of it, ~100 ms:
- the flip queue at the cap (the game runs one frame ahead behind it);
- ~2 frames between vkQueuePresentKHR and the display.

The second one comes from the display-time hold:
- The swapchain's own 33.33 ms rhythm drifts relative to the cap's releases. Whenever a late present reset it,
  later presents arrived before their desired time and waited.
- At a steady 30 fps such a queue never drains.

### Low-latency mode (`B4S_LOW_LATENCY=1`)

| Part | Change | Expected saving (30 fps) |
|---|---|---|
| Present → shown | no desired-time hold (`NoDisplayHold`), MAILBOX when offered (the X6 offers FIFO and MAILBOX), minimum swapchain images | 68 → ~12–20 ms (one SF latch + compose at 120 Hz): **~50 ms** on the 8 Elite |
| Flip queue | the GPU command thread holds the next flip (`SubmitFlipInternal`) until the previous one's vkQueuePresentKHR returned, at most 100 ms; the game cannot render a frame ahead behind the cap | ~1 frame: **up to ~33 ms**; the game's pad read moves that much closer to the display |
| GPU thread lead | `BB_FRAMES_AHEAD` 2 → 1 (env still wins) | 0 on the 8 Elite (GPU idle); up to a frame on a GPU-bound phone |

**Expected total on the 8 Elite:** ~115 → **~45–55 ms** from the pad read to the photon (2+ frames saved).
- **Cost on a slow phone.** Less CPU/GPU overlap: the GPU thread waits at each flip. On the Poco X6 (GPU-bound in
  heavy battle, CPU-bound in light parts) fps may drop by a few, so the mode is off by default.
- **Vsync pacing needs no hold either.** `B4S_PACE_VSYNC=1` alone also drops the display-time hold, so it should save
  the ~50 ms of the swapchain queue too, without the flip throttle.
- **Combining both** gives even pacing plus the lowest latency: `B4S_LOW_LATENCY=1 B4S_PACE_VSYNC=1`.

**The `Latency:` line** (every 5 s; the example values are the 8 Elite's expected default):
```
Latency: 30.0 presents/s; at each flip 1.00 earlier flips not yet presented (max 2); flip -> cap release 33.1 ms
(max 40.2) -> present returned 1.2 ms (max 3.0; acquire 0.10 ms, max 1.8) -> shown 68.0 ms (max 75.0; 150 frames,
VK_GOOGLE_display_timing); flip -> shown 102.3 ms = 3.07 frames; B4S_LOW_LATENCY off
```
- **"Flip"** is when the flip reached the VideoOut driver. For the game's SubmitAndFlip that is after the GPU
  thread decoded the frame. The game's update and decode before it are not in the line (the table above estimates
  them).
- **Present → shown** needs display timing records, i.e. a frame cap (`B4S_FRAME_CAP` / "Kunci 30 FPS"). Without a
  cap the line says n/a and totals to the present.

## 4. Phone tests (none run: no phone for this agent)

Bench: `SERIAL=<ip:port> COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh <label> 120 KEY=VALUE...` (the KEY=VALUE
pairs become env.txt). The summary now ends with the last `Pacing:`/`Latency:`/`GPU profile, display pass` lines,
and with `SFLAT=1` the SurfaceFlinger summary (`<label>/sflat-summary.txt`). Screenshots: `prep.png` (the battle
preparation screen, static: the best one to compare sharpness) and `battle.png`. Both are `screencap`, i.e. what the
panel shows, 2712x1220 on the X6.

### GSR: sharpness and cost (Poco X6)

1. `gsr-off-game 120 B4S_PRESET=ringan BB_GPU_PROFILE=1`
2. `gsr-on-game 120 B4S_PRESET=ringan BB_GPU_PROFILE=1 B4S_UPSCALE=gsr`
3. `gsr-off-screen 120 B4S_PRESET=ringan BB_GPU_PROFILE=1 B4S_DISPLAY=screen`
4. `gsr-on-screen 120 B4S_PRESET=ringan BB_GPU_PROFILE=1 B4S_DISPLAY=screen B4S_UPSCALE=gsr`
5. Optional: `gsr-plain-screen ... B4S_DISPLAY=screen B4S_UPSCALE=gsr-plain` (the edge direction's share).

What to read:
- The log: `B4S: present upscale: Snapdragon GSR 1 with edge direction ...` once.
- `GPU profile, display pass: X ms/frame ... presenter: GSR 1 with edge direction 860x480 -> 860x480` (1, 2) or
  `... -> 2169x1220` (3, 4), against the `linear blit` rows of 1 and 3. Expected: the table in §1.
- Sharpness: give the owner `prep.png`/`battle.png` of 1 vs 2 and 3 vs 4 (same preset and scene), cropped at the
  same spot (a character's outline, the HUD text).
- fps: BB_GPU_PROFILE serializes the GPU a little. Repeat 2 and 4 without it against 1 and 3 without it if fps
  matters.
- Repeat 1–2 with `B4S_PRESET=kualitas` (960x540) if Ringan looks good.

### Pacing evenness (Poco X6 has a 120 Hz panel; the 8 Elite tester for 121 Hz)

The cap must bind, so use Ringan (battle near 30 on the X6) or the menus (`menu_bench.sh`). The bench does not set
`B4S_FRAME_RATE`, so the panel stays at its own rate.

6. `SFLAT=1 ... pace-base 120 B4S_PRESET=ringan B4S_FRAME_CAP=30`
7. `SFLAT=1 ... pace-vsync 120 B4S_PRESET=ringan B4S_FRAME_CAP=30 B4S_PACE_VSYNC=1`

Expected:
- 6: sflat-summary shows 4s and 5s (about 1 in 22 frames is a 5) at 120 Hz. The game's 29.97 fps scenes show this
  in both runs.
- 7: ≥ 98 % of frames in the 4 bucket in battle (the 60 fps mode).
- The `Pacing:` line shows the same in its `flips`/`shown` buckets, and the refresh (`display 120.xx Hz`).
- During the run, change the panel rate (Settings → Display → 60 Hz) once: the log should print
  `display refresh 60.xx Hz ... changed: a 30 fps cap paces at 2 x ...` within a second, and the buckets move to 2.
- The tester (8 Elite): the same flags in env.txt plus a screen recording, and the question whether battle still
  "feels slow".

### Latency (both phones)

8. `lat-base 120 B4S_PRESET=ringan B4S_FRAME_CAP=30`
9. `lat-low 120 B4S_PRESET=ringan B4S_FRAME_CAP=30 B4S_LOW_LATENCY=1`
10. `lat-low-vsync 120 B4S_PRESET=ringan B4S_FRAME_CAP=30 B4S_LOW_LATENCY=1 B4S_PACE_VSYNC=1`

What to read:
- **The log.** The `Latency:` line: flips queued 1 → 0, `flip -> shown` 100+ → ~40–55 ms on the 8 Elite. The
  `[VULKAN] B4S_PRESENT_MODE=mailbox: using it` line in 9 and 10.
- **fps.** The bench's fps against 8: the cost of the mode on the X6.
- **A camera** (the real figure, press to photon). Record a 240 fps slow-motion video of the phone in the main menu
  (cap 30). Press the on-screen d-pad right (or a gamepad button) 10 times, a second apart. For each press count the
  video frames from the finger's contact (or the button bottoming out) to the first frame where the menu cursor
  moves. At 240 fps one video frame is 4.17 ms. Report the median per mode. Expected on the 8 Elite: default
  ~120–140 ms, low latency ~60–75 ms (the touch digitizer's own ~10–20 ms is in both).

## 5. Changes in vk_swapchain.cpp (FRAMEGEN's file, minimal, with the coordinator's leave)

All are calls into `shim/b4s_pacing.h`, so the behaviour lives in PRESENT's files. They are applied in the shared
tree on rn4qsla on top of FRAMEGEN's applied version (md5 db46b6e6…). The result has md5
`24e053d85c6571cd40a9456b3af5303d`, the same as the working tree here, which also holds FRAMEGEN's edits. FRAMEGEN's
next delta of this file must start from that md5. The edit script is reproducible: it takes the file and applies
these six anchored edits.

1. `#include "b4s_pacing.h"` next to `bbport_toggles.h`.
2. `PacedPresentTime`, after `now`: `if (B4sPacing::NoDisplayHold()) { pace_target_ns = 0; return now; }`. With
   B4S_LOW_LATENCY or B4S_PACE_VSYNC there is no hold, but the presentID stays.
3. `NoteDisplayTiming`, in the loop: `bbgpu_pace_note_shown(t.actualPresentTime, id == t.presentID ? returned : 0);`.
4. The call of NoteDisplayTiming: `(BbStats::enabled || B4sPacing::LatencyStats()) && present_time.desiredPresentTime && ...`.
5. `SetSurfaceProperties`: `image_count = minImageCount + (framegen ? 2 : B4sPacing::ExtraSwapchainImages())` (0
   extra with B4S_LOW_LATENCY), Android only.
6. `FindPresentMode`: the `B4S_PRESENT_MODE` read becomes `B4sPacing::PresentModeRequest(mailbox offered, fifo_relaxed
   offered)`: the env var when set, else MAILBOX/FIFO_RELAXED with B4S_LOW_LATENCY. FRAMEGEN's own FIFO choice
   comes before it and still wins.

Not changed there: the swapchain's own 1/fps rhythm without either flag (0.1.3 behaviour), and `bbgpu_pace_period_ns`
is exported but unused (the no-hold path made it unnecessary).

## 6. Build

- **libmain.so:** built on rn4qsla (merge agent `present`, base 8f9b75d, the shared tree with the other agents'
  applied changes, FRAMEGEN's included).
  - Path: `build/present/libmain.so`.
  - sha256 `becb2103dadf60c0c7f917c5b3dabb7938bd6e27c699b91f9f5c7278bd26a27f`, md5 `eb5ecdd2ea80e48c6cba74ab31e86e81`.
  - 0 warnings.
- **APK:** `build/apk/b4s-0.1.3-present-android-arm64.apk`, version 0.1.3-present, code 41, debug key, 53.7 MB.
  - sha256 `ad23f7fdd4be3bbcf294decc0be1fb1202df0e2b1f0acf7971c4f1aa714b1778`.
  - Packaged from a clean copy of the launcher: HEAD 8f9b75d plus this change's Java and NOTICE.md only. Other
    agents' unfinished launcher work in the shared working tree did not compile at the time, and is not in this
    APK.
  - `build/app-native` here was not touched.
