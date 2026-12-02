# Phase 5 — the Android app (2026-11-30)

A real app in place of the adb test binaries: `app/` (Gradle) packages `libmain.so`, which holds the
loader, FEXCore, the PC port's runtime, the shadPS4-based renderer, SDL3 and libadrenotools. Built on
this PC while phone tests were on hold: **nothing here has run on a phone yet** (see "Untested" and
`docs/phone-test-plan.md`).

## Build

```
powershell -File tools\app\build_apk.ps1 -Mode all -Jobs 2 [-Version 0.1.0] [-Code 1]
```

| Step | What |
|---|---|
| `configure` | `runtime/` with `-DB4S_APP=ON` into `build/app-android` (its own tree: `build/runtime-android`, whose `b4s_gpu` the phone scripts push, is not touched) |
| `build` | target `b4s_main` (`libmain.so`) and libadrenotools' four hook libraries; -j2 at most on this PC (the script drops to 1 job under 1.2 GB free) |
| `stage` | stripped `libmain.so` + hooks to `build/app-native/jniLibs/arm64-v8a`, the Turnip build (`third_party/drivers/vauzi-710-v4.6`) to `build/app-native/assets/gpu_driver` |
| `apk` | Gradle 9.1 offline, AGP 8.13.1, JDK `E:\Installers\andr\jbr` (as the sibling ports); debug-signed unless `-Signing <properties>`; output `build/apk/b4s-<version>-android-arm64.apk` |

Sources: SDL3 3.4.4 and libadrenotools are the sibling port's trees (`F:\basara_work\U3Wii-Android\third_party\deps\SDL`,
`third_party\src\libadrenotools`), used read-only; SDL's Java glue is copied into `app/src/main/java/org/libsdl/app`
with three B4S changes (below).

## What the app does

| Part | How |
|---|---|
| Activities | `LauncherActivity` (status, settings, Start, the last log's tail) in the main process; `GameActivity` (SDL's `SDLActivity`) in `:game`, killed when the game is left (the runtime starts once per process) |
| Game data | read in place from `/sdcard/B4S/CUSA01159` ("All files access"); `param.sfo` checked for CUSA01159 / 01.02 |
| Boot files | `/sdcard/B4S/boot/`: `boot-linked.bin`, `import_names.txt`, `content-nodlc.bin`, `patches-*.bin` from the PC (`build/out`, `tools/bbprobe`). Game-derived: pushed, never in the APK |
| Native start | `b4s/app_android.c`: a constructor reserves the guest window [32, 128) GiB as `libmain.so` loads; `SDL_main` redirects stdout/stderr to `/sdcard/B4S/logs/game.log` (`B4S_LOG_FILE`; the previous run is `game-prev.log`), changes to `/sdcard/B4S` (`B4S_WORKDIR`: `basara.ini` and relative paths) and runs the loader (`b4s/loader.c`, `main` renamed `b4s_loader_main` under `B4S_APP`) with `--timeout 0` |
| GPU driver | the bundled Turnip is copied to the app's files; `B4S_GPU_DRIVER` + `B4S_GPU_HOOK_DIR` (nativeLibraryDir) make `b4s/vk_driver.c` open a second copy of the system Vulkan loader through libadrenotools with that driver, so the loader's WSI (android surface, swapchain) works. Alternatives: a `.so` in `/sdcard/B4S/driver/`, or the phone's own driver. `B4S_GPU_TURBO=1` asks KGSL for top GPU clocks (experiment) |
| Presenter | SDL3's Android window; `gpu/shim/window.cpp` takes the `ANativeWindow` from SDLSurface's hook. `GameActivity` gives the surface a fixed size (Display resolution, default 720 lines: the compositor scales it for free) |
| Lifecycle | SDLSurface calls `b4sNativeSurface(null)` first thing in `surfaceDestroyed` and `b4sNativeSurface(surface)` when a surface is ready. While there is none the window reports 0x0: the presenter skips frames (the minimised-window path) and then **waits at the flip**, so the game pauses (`B4S_BACKGROUND_PAUSE=0`: keeps running unseen). A new surface bumps a generation; `Swapchain::Create` then destroys the old swapchain and `VkSurfaceKHR` (after `waitIdle`) and makes new ones. `VK_ERROR_SURFACE_LOST_KHR` from present and failed surface queries no longer assert. SDL pauses its audio devices while paused (block-on-pause) |
| Input | SDL3 gamepads (as on PC, `runtime_pad.c`). On-screen DualShock 4 (`TouchControlsView`): sticks, d-pad, face buttons, L1/L2/R1/R2, L3/R3, Options, **Touchpad**; sent as one state (`nativeSetTouchState` → `runtime_pad_set_touch`, merged in `sample()`: buttons OR'd, a touched stick replaces the pad's). Hidden while a gamepad is used, back on a screen touch. "Confirm with ×" swaps ○/× on screen (the Japanese release confirms with ○). Back asks before leaving |
| Audio | SDL3's AAudio backend under the PC runtime's `runtime_audio.c` (unchanged) |
| Movies | the existing MediaCodec AvPlayer (`compat/avplayer_android.cpp`), unchanged |
| Settings | game resolution patch (default `patches-540p-views.bin`, the fastest measured), display lines, driver, touch controls, ○/× swap, `B4S_GPU_STATS`; `/sdcard/B4S/env.txt` adds `KEY=VALUE` lines to the environment (A/B switches without a rebuild) |
| Defaults set by the app | `BB_UPSCALER=none` (the FSR libraries call the system loader's prototypes, not the driver copy), `BB_RCAS=0` — as the phone benchmarks ran |

SDL Java changes (`B4S:` comments): the SDL thread gets a 64 MB stack (as U3Wii); `SDLSurface` calls the
surface hook and always fills its parent (so a fixed-size surface is scaled, not shrunk); touch
coordinates are normalised by the view's size.

## Untested (needs the phone)

- Everything at run time: the app has only been compiled and packaged.
- libadrenotools with the Vauzi Turnip build on the Poco X6, and the WSI path through the loader copy
  (the adb tests used the HAL entry without WSI).
- The real `VkSurfaceKHR`/swapchain on Turnip (present modes, `preTransform` identity in landscape:
  the compositor rotates; pre-rotation could save GPU time later).
- Guest window reservation inside an app process (ART and the zygote's mappings; a failure exits with
  code 21 and a logcat line).
- Pause/resume: surface loss, the flip wait, swapchain + surface recreation, audio pause.
- Touch controls layout on the X6's 2712x1220 screen, the gamepad hide/show, Back.
- AAudio output latency/crackle with the PC runtime's pacing.

## Known gaps

- No in-app pre-link: the boot files come from the PC (`tools/bbprobe`). Porting `link_modules.py` and
  `prepare.py` to the app is the next Phase 5 step.
- FSR 1/RCAS are off (see above); the presenter scales with its own pass.
- No crash reporter, updater or layout editor yet (the sibling ports have them).
