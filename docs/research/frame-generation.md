# Frame generation (optional, experimental)

Status 2026-12-06: built, **not run on a phone yet**. `build/apk/b4s-0.1.3-fg-android-arm64.apk` (code 40, debug
key, sha256 3CC542DE…) = libmain.so `83208fde…` (rn4qsla shared tree at 8f9b75d + the framegen files, agent
`framegen`) + libbloodframe.so `057f69f1…` (this PC, NDK r28c). Off by default; only for phones whose GPU has headroom at the game's 30 fps (the Snapdragon
8 Elite tester). On the Poco X6 it is expected to cost real frames (its GPU is already the limit).

## What it does

Battle runs in the game's own 30 fps mode. With frame generation on, a frame is interpolated between each pair of
real frames and shown between them: 30 real frames become ~60 on screen. The game's 30 fps cap and its time step
stay as they are; only presentation changes. The interpolation is **Lossless Scaling Frame Generation (LSFG) 3.1**,
the same model the Windows app Lossless Scaling uses, run on Vulkan by **Bloodframe** (a library), with the
shaders read at run time from the player's own `Lossless.dll`.

## Bloodframe (the library)

| | |
|---|---|
| Source | https://github.com/ducvd89/bloodframe, pinned at `c29027555cfa8c9fc73c20f03816230becb9f469` (the commit another Android port's licence notice names; HEAD has moved on since) |
| Lineage | lsfg-vk 1.0 by PancakeTAS (MIT) → GameNative's Android fork lsfg-vk-android by Ragnarok93 (MIT, commits up to `0802cd3`) → Bloodframe (MIT, android/ and patches) |
| Licence | MIT (`LICENSE.md`: "Copyright (c) 2025 lsfg-vk", "(c) 2026 Cid (ducvd89)"). Linked in: dxbc (zlib, DXVK's DXBC code), pe-parse (MIT, Trail of Bits), volk (MIT). Their licences must ship with the library: NOTICE.md has them, the About tab names them. |
| dxbc | PancakeTAS/dxbc no longer exists on GitHub; GameNative/dxbc has the pinned commit `78ab59a` (zlib). `fetch_deps.sh framegen` points the submodule there. |
| Fetch | `bash tools/deps/fetch_deps.sh framegen` → `third_party/ext/bloodframe` (commit-pinned; the checked-out files, submodules included, checked against SHA-256 `014f8dee4d13…`) |
| Build | `bash tools/framegen/build_bloodframe.sh` → `build/bloodframe/libbloodframe.so` (1.5 MB, stripped) + `licenses/`. Bloodframe's own CMake target with `ANDROID_STL=c++_static` instead of its script's `c++_shared` (no libc++_shared.so in the APK); exports only `bb_lsfg_*`; needs only libnativewindow, liblog, libdl, libm, libc. No Linux tooling needed: it builds with the Windows NDK too (this PC, ~1 min). |
| Shaders | none in the source or the build; `Lossless.dll` is read at run time |

**Model.** Not a Vulkan layer: a C API (`android/bb_lsfg.h`) the host calls. The library makes its own `VkInstance`
and `VkDevice` through the host's `vkGetInstanceProcAddr` (so the same driver: our libadrenotools Turnip or the
phone's own), on the physical device whose device/driver UUIDs the host gives. Frames cross between the two
devices as `AHardwareBuffer`s; GPU ordering is by sync files (SYNC_FD semaphores) both ways.

**API** (all serialized inside the library; nothing throws):
- `bb_lsfg_init(config, info)`: host GIPA, dll path, device/driver UUID, flow scale (0.25–1), model (quality 3.1 or
  performance 3.1P), generation count (1–3 = multiplier 2–4), shared format (RGBA8 / RGBA16F), HDR, FP16 wish.
  Returns the AHardwareBuffer usage flags inputs and outputs must have, and whether sync files work.
- `bb_lsfg_create_context(in0, in1, outs[n], w, h, format)`: two input buffers (frame n goes to `in[n % 2]`), one
  output per generated frame. The shaders compile here (a driver that refuses a set falls back to the next).
- `bb_lsfg_present(ctx, in_sync_fd, count)`: hands over the next real frame; `count` ≤ n frames between the last
  and this one (0: history only). Returns a sync file per generated frame and one for "done with the inputs".
- `bb_lsfg_wait`, `bb_lsfg_destroy_context`, `bb_lsfg_shutdown`, `bb_lsfg_shader_set` / `_precision` /
  `_diagnostics` (one log line each).

**Lossless.dll.** pe-parse walks the dll's Win32 resources; the 48 shaders are `RT_RCDATA` ids 255–302 (mipmaps 255,
generate 256, gamma/delta 257–266, alpha 267–270, delta 271–274, beta 275–279, the performance model's 280–302).
Newer dlls also carry two SPIR-V sets: half precision at id + 49, full precision at id + 98. Bloodframe runs, in
order: the FP16 SPIR-V (when asked and the GPU has `shaderFloat16`), the FP32 SPIR-V, and only as a last resort the
DXBC translated by dxbc (the translation ghosted on Adreno 830; FP16 fixed it, per Bloodframe's README). The dll
is only read as data, never loaded or run.

## How B4S hooks it in

Files: `runtime/gpu/shim/b4s_framegen.{h,cpp}` (new), `vk_swapchain.cpp` (the present hook, FIFO, extra images),
`vk_instance.cpp` (three device extensions, only when on), the launcher (`FrameGenSetting.java`, Pengaturan, the
environment in `GameActivity.java`), `tools/app/build_apk.ps1` (stages the library).

1. **Load.** `B4S_FRAMEGEN=1` and a dll at `B4S_FRAMEGEN_DLL` (≥ 1 MB): `dlopen("libbloodframe.so")` from the
   APK. Otherwise nothing of this runs and the library is never loaded.
2. **Device.** `VK_ANDROID_external_memory_android_hardware_buffer` (+ `VK_EXT_queue_family_foreign`) and
   `VK_KHR_external_semaphore_fd` are enabled. Without SYNC_FD support it falls back to host waits.
3. **Context** (on a thread of its own when the swapchain gets a new size: the shaders compile there; frames go out
   as usual meanwhile): `bb_lsfg_init` once (flow scale 1.0 up to 720 lines, 0.5 above; performance model; FP16),
   AHardwareBuffers R8G8B8A8 at the swapchain's size (2 in + 3 out), `bb_lsfg_create_context`, and the same
   buffers imported on our device as transfer-only images (dedicated allocation).
4. **Each present** (`Swapchain::Present`, under the presenter's queue lock):
   - copy the frame's swapchain image into `in[n % 2]` (waits for the frame's rendering and for the last batch's
     "done with inputs" sync file; ownership released to `VK_QUEUE_FAMILY_EXTERNAL`, layout GENERAL, exactly as
     the fork's own layer does), export a sync file;
   - `bb_lsfg_present(..., count)`;
   - per generated frame: acquire swapchain image(s) of our own (no wait: none free means the queue is full),
     copy the output into them (waiting on its sync file), present them;
   - the caller then presents the real frame (it waits for our copy).
   3 frames of history are fed (count 0) after the start, a size change or a gap over 250 ms.
5. **Pacing (display refresh aware).** FIFO is forced while frame generation is on (MAILBOX would replace a queued
   generated frame by the real one). Our presents carry **no desiredPresentTime**: Android's BufferQueue drops a
   queued frame whose successor is already due, and Android's WSI only sets a buffer timestamp when one is given
   (it then stays on the window), so the presenter's own display-timing pacing is skipped while frame generation
   may run. FIFO shows one queued image per refresh, in order, dropping none; to keep every frame on screen the
   same time, each is presented `repeat` times when the real period is a whole number of refreshes:

   | real fps | panel | shown as | output |
   |---|---|---|---|
   | 30 | 60 Hz | real + 1 generated, 1 refresh each | 60 fps |
   | 30 | 120 Hz | real + 1 generated, 2 refreshes each | 60 fps |
   | 30 | 90 Hz | real + 2 generated, 1 refresh each | 90 fps |
   | 20 (thermal cap) | 60 Hz | real + 2 generated | 60 fps |
   | 30 | 144 Hz | real + 1 generated (not a whole number: uneven) | 60 fps |
   | ~60 (menus) | 60 Hz | nothing generated (frames pass untouched) | 60 fps |

   `B4S_FRAMEGEN_FPS` (default 60) picks among the even choices (120 on a 120 Hz panel: real + 3 generated);
   `B4S_FRAMEGEN_MULT=2|3|4` fixes the multiplier. The launcher asks the surface for 60 Hz
   (`B4S_FRAME_RATE=60`) so an LTPO panel does not drop to 30 Hz. The real period is the cap's (`B4S_FRAME_CAP`)
   or, without a cap or when the game falls below it, the measured one.
   **Queue depth:** if the game runs slightly faster than the panel shows frames, FIFO's queue (and the latency)
   would grow. VK_GOOGLE_display_timing's past-presentation reports say which of our presents were shown; when
   more than ~2 real frames' worth still wait, repeats (then generated frames) are left out until it is short.
6. **Failures** turn it off for the session with one log line and the game goes on presenting normally: no
   library/dll, missing extensions, `bb_lsfg_init` error (old dll, unsupported driver), context or import errors,
   three present failures in a row.
7. **Log.** `B4S framegen:` lines: on/off and why, the library's diagnostics (driver, AHB transport mode, sync path,
   shader set), the context build time, and every 5 s:
   `30.0 real + 30.0 generated fps (x2, each shown 1 refresh at 60.0 Hz, 2.0 presents per real frame; 30.0 real
   fps taken, 0 generated not shown, 0 queue drains); generation 3.10 ms avg, 4.20 max (GPU: input copied ->
   generated frame in the swapchain); hook 0.40 ms CPU per real frame`.
   "generation" is GPU time from our copy of the real frame to the generated frame copied into its swapchain image
   (timestamps on our queue): it includes waiting behind the game's own GPU work, so it is an upper bound of the
   LSFG cost.

## Costs

- **GPU per real frame**: Bloodframe's own Adreno 650 notes (flow scale 0.5, 2x): ~10.5 ms for the whole pass
  chain, of which mipmaps 5.2 ms and beta 3.1 ms. Mipmaps/alpha/beta run once per real frame; gamma/delta/generate
  once per generated frame (~20 % of the chain), so 3x/4x cost far less than 2x/3x times.
  Scaling by GPU throughput (Adreno 830 ≈ 3–4× an Adreno 650) and by pixels (the game's default surface is
  960x540, flow scale 1.0 there ≈ 1080p at 0.5): **~2.5–4 ms per real frame on an 8 Elite**, i.e. ~8–12 % of a
  33 ms frame. On the Poco X6's Adreno 710 (≈ an Adreno 650, already GPU-bound in battle) ~8–10 ms: real fps drops.
  Bloodframe's README: Snapdragon 8 Gen 2 (Adreno 740, Turnip) ran 2x at ~34 real + 34 generated fps in Bloodborne.
- **CPU**: one copy, the library's recording and submits (its own device), 1–5 acquires/presents per real frame:
  a fraction of a ms on the presenting thread (the "hook" figure).
- **Memory**: 5 RGBA8 AHardwareBuffers at the surface size (960x540: ~10 MB), the library's flow pyramids, 3 more
  swapchain images; tens of MB at 540p.
- **Latency**: the real frame waits until the frame generated before it is queued: about half a real frame
  (16.7 ms at 30→60) plus the generation time, plus FIFO's queue (one refresh at 60 Hz). Expect ~+20–35 ms
  against frame generation off, the usual price of interpolation.

## Licence situation

- Bloodframe, lsfg-vk, the GameNative fork, pe-parse and volk are MIT, dxbc zlib: shipping libbloodframe.so in the
  APK is fine with their notices (NOTICE.md, About tab). MIT/zlib are GPL-compatible; libmain.so (GPL-2.0-or-later)
  only dlopen()s the library through a C API.
- **Lossless Scaling and `Lossless.dll` are THS's** (Steam app 993090). They are not in the repository, the
  build, the APK or any download; the app never fetches them and needs no Steam sign-in. The player imports the
  dll from their own copy; it stays in the app's private storage and is only read as data, the same model as
  lsfg-vk on Linux and the Bloodborne port's Bloodframe.
- B4S-Android is not affiliated with Lossless Scaling or lsfg-vk; "Lossless Scaling" names the product the feature
  works with.

## What the player does

1. Own Lossless Scaling (Steam). On the PC: `Steam\steamapps\common\Lossless Scaling\Lossless.dll` (a recent
   version: 3.x, with the SPIR-V shader sets).
2. Copy that file to the phone (USB, cloud, Telegram's "saved messages", anything that lands in Download).
3. B4S launcher → **Pengaturan → Grafis → Impor Lossless.dll**: the system file picker; the file is copied into the
   app and checked without being run (size 1–256 MB, Windows PE DLL headers, the 48 shader resources 255–302; the
   sheet shows the shader sets found and the SHA-256). A wrong file is refused with the reason.
4. Turn on **Frame generation (eksperimen)** (the switch asks for the dll first when it is missing). It applies at
   the next game start (a running game is offered a restart).
5. Optional, through env.txt: `B4S_FRAMEGEN_FPS=120`, `B4S_FRAMEGEN_MULT=3`, `B4S_FRAMEGEN_QUALITY=1`,
   `B4S_FRAMEGEN_FLOW=0.5`, `B4S_FRAMEGEN_FP16=0`.

## Phone tests (not run yet)

Before each: battle route from the owner (title → touchpad → right once → circle ×5), `gpu_stats` on, the phone
cool, other apps closed. Read `game.log` for the `B4S framegen:` lines.

### Poco X6 (Adreno 710, Turnip, 120 Hz panel): correctness, not speed

1. Without a dll: switch on → the launcher asks for the dll; env.txt `B4S_FRAMEGEN=1` alone → log "no Lossless.dll
   … off", the game runs as before.
2. Import a real Lossless.dll; also try a wrong file (any .zip/.dll) → refused with the reason.
3. Start with frame generation on: log shows "on", the device extensions, "library started" (driver, `ahb_transport`,
   `sync_fd=1`, shaders FP16 SPIR-V), "context 960x540 ready in N ms". Title/menu: frames pass untouched
   (~60 fps menus) or generate; no black screen, no crash, no stuck frame.
4. Battle (Osaka) 2 min: the 5 s line should read ~x2 with "each shown 2 refreshes" at 120 Hz or 1 at 60 Hz;
   note real fps vs the same run with frame generation off (expected lower on the X6), "generation" ms, drains.
5. Pause/resume (home button and back), rotate the phone: the game continues, a new context only on a size change.
6. Turn it off again: the run is as before (no FIFO forcing, the presenter's own pacing back).

### Snapdragon 8 Elite tester (Adreno 830, the phone's own driver by default)

1. Same steps 1–3; send the log lines "library started" and "context … ready" (which driver, which shader set).
2. Battle 5 min with frame generation on and 5 min off (same preset Kualitas): real fps, generated fps, the
   "generation" figure, drains; the feel (smoothness, input lag), artefacts (ghosting/doubled edges like Bloodframe's
   old Adreno 830 bug, HUD/text shimmer).
3. If the panel stays at 120 Hz: the line should say "each shown 2 refreshes". Try `B4S_FRAMEGEN_FPS=120`
   (x4, smoother, more GPU) and, if ghosting shows, `B4S_FRAMEGEN_FP16=0`.
4. With the bundled/downloaded Turnip instead of the system driver: same checks (the library uses whichever driver
   the game uses).
5. 10 min battle for heat: real fps over time with frame generation on.

## Notes for the other agents

- PRESENT (vk_presenter.cpp, VideoOut pacing): nothing needs changing there. While frame generation may run
  (`B4sFramegen::Wanted()`), `vk_swapchain.cpp` skips its display-timing pacing (explicit times would make Android
  drop the queued generated frames) and forces FIFO. `B4S_PACE_VSYNC` (whole refresh periods for the cap) fits
  frame generation well: production then matches the panel exactly and the queue-drain rarely acts.
- The engine's own FSR 3 frame generation (`basara.ini framegen`) and this one exclude each other (this one steps
  aside when the engine's is on).

## Open points

- The past-presentation reports must include presents made with desiredPresentTime 0 (Android records them when
  a presentID is given); if a driver does not report, the queue-drain stays inactive (logged as 0 drains).
- The interpolation also runs over the HUD (as Lossless Scaling does on PC); text may shimmer while moving.
- Thermal governor caps (e.g. 25 fps) are not a whole number of refreshes at 60 Hz: uneven but smoother than 25.
