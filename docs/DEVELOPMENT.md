# Development guide

How to build B4S-Android, prepare the game from your own copy, test on a phone and contribute.
Updated 2026-12-06 (branch `static-recomp`, the default branch).

B4S-Android runs Sengoku Basara 4 Sumeragi (PS4, Japan, CUSA01159, update 01.02) on Android arm64. The
repository holds no game data: every developer and player uses a dump of their own copy.

## 1. Architecture

```
Launcher (Java, app process)                         Game (:game process, libmain.so)
  picks the player's .pkg files or a pushed folder     SDL3 activity -> SDL_main (b4s/app_android.c)
  prepares the game: boot/boot-linked.bin from the      loader (b4s/loader.c): maps boot-linked.bin, applies the
    player's eboot.bin (BootLinker), the .pkg index       patches-*.bin, links imports to the HLE functions
  settings -> environment of the game process          guest CPU: the game's functions run as arm64 code from
  /sdcard/B4S/env.txt is applied last                    librecomp.so (B4S_RECOMP); FEXCore JIT runs what the
                                                         module leaves out (b4s/cpu_fex.cpp, recomp_bridge.cpp)
                                                       HLE runtime (pcport/): PS4 system libraries per function
                                                         (kernel, files and .pkg reading, pad, Ngs2/Ajm audio,
                                                         AvPlayer through MediaCodec, ...)
                                                       GPU (gpu/): the game's PM4 command buffers -> shadPS4's
                                                         video core (PM4 decode, GCN -> SPIR-V shaders, Vulkan)
                                                         -> Turnip (Mesa) through libadrenotools
                                                       nDraw (in progress, B4S_NDRAW_NATIVE): draws built from
                                                         the game's own render objects instead of PM4
```

- **Base:** krixsan's PC port, Basara-4-Sumeragi-Native-PC @ `9fa72fd` (v2.1.2): its runtime is `runtime/pcport`,
  its renderer `runtime/gpu`. Changes are marked `B4S:` in the files. Credits and licenses: [NOTICE.md](../NOTICE.md).
- **Guest CPU:** the PC port runs the game's x86-64 code directly; a phone cannot. The game's code was
  recompiled ahead of time to arm64 (`tools/recomp`: lifter to C, compiled with the NDK) into `librecomp.so`
  (module all6c: nearly every function of the eboot and its linked modules). FEXCore (FEX-2611.1, patched)
  stays as the fallback for the functions the module leaves out and for `B4S_RECOMP=none`.
- **Renderer:** shadPS4-derived (Vulkan 1.3). Phones need Turnip: the APK bundles a Turnip build for Adreno
  7xx and loads it with libadrenotools; other drivers can be picked in the launcher.
- **Where the time goes (Poco X6, battle):** the GPU command thread (PM4 decode and per-draw binding, ~15 µs per
  draw at ~1,500 draws per frame) and the Adreno 710's own work (~37 ms per frame). The game's code is not
  the limit. See [static-recomp-progress.md](research/static-recomp-progress.md) and
  [ndraw-native-design.md](research/ndraw-native-design.md) §18-19.

## 2. Repository layout

| Path | What |
|---|---|
| `app/` | the Android app (Java, no AndroidX): launcher, game activity, .pkg reader and boot linker (`app/src/main/java/io/github/dezer04/b4s/`), bundled boot files (`app/src/main/assets/boot`) |
| `runtime/b4s/` | Android glue: loader, FEX guest CPU, recomp bridge, .pkg file system (`pkgfs.c`), thread placement, perf/thermal, nDraw stats |
| `runtime/pcport/` | the PC port's HLE runtime, adapted to Android |
| `runtime/gpu/` | the renderer: `shadps4/` (video core, shader recompiler), `shim/` (the port's GPU glue, nDraw), `compat/` (Android stand-ins), `third_party/` (vendored: sirit, imgui, miniz, fsr-vulkan, ...) |
| `runtime/recomp/include/` | the contract between recompiled code and the runtime (`b4s_recomp.h`, `b4s_x86_ops.h`) |
| `tools/app/` | `build_apk.ps1` (Windows), `build_native_linux.sh` (Linux/WSL), launcher test harnesses |
| `tools/deps/` | `fetch_deps.sh`: everything gitignored that the build needs |
| `tools/fex/` | `build_fexcore.sh` (FEXCore for Android, Windows/Git Bash) |
| `tools/phone/` | adb scripts: benchmarks, app tests, pad input, screenshots |
| `tools/recomp/` | the static recompiler: census, lifter, difftest, module build |
| `tools/bbprobe/` | boot image and patch tools (`build_boot.py`, `make_patches.py`, `gen_import_names.py`) |
| `tools/ndraw/` | nDraw offline tests and decoders |
| `tools/remote/` | templates of the owner's remote build scripts |
| `tools/{shader,bench,vkprobe,fexprobe,ps4imports,mctest}` | offline shader translation, micro-benchmarks, probes |
| `patches/fex/` | the B4S patches to FEX (applied by `fetch_deps.sh` and `build_fexcore.sh`) |
| `docs/` | plans, research and measurements (index in section 10) |
| `third_party/` | fetched, not in git: `FEX`, `deps`, `ext`, `drivers` (section 4) |
| `build/` | all outputs and anything game-derived; gitignored |

## 3. Prerequisites

| Tool | Version the owner builds with | Where the scripts look (override) |
|---|---|---|
| Git with Bash | Git for Windows 2.45 (Git Bash) or any Linux | the shell scripts are bash |
| Android NDK | r28c (28.2.13676358) | Windows `E:\Installers\andr_1\ndk\28.2.13676358` (`-Ndk`, `NDK=`); Linux `~/android-ndk-r28c` (`NDK=`) |
| CMake | 4.3.3 (Windows), 3.28 (Ubuntu 24.04); 3.22 or newer | Windows `F:\basara_work\U3Wii-Android\third_party\cmake`, else PATH (`-Cmake`, `CMAKE=`) |
| Ninja | 1.13.2 (Windows), 1.11 (Ubuntu) | Windows `F:\basara_work\U3Wii-Android\third_party\ninja`, else PATH (`-Ninja`, `NINJA=`) |
| JDK | 17 or newer (the owner: Android Studio's JBR 21.0.10) | `E:\Installers\andr\jbr`, else `JAVA_HOME` (`-JavaHome`) |
| Gradle | 9.1.0 (AGP 8.13.1 is fetched by Gradle); no wrapper in the repo | the 9.1.0-all wrapper distribution in `%USERPROFILE%\.gradle\wrapper\dists`, else PATH (`-Gradle`) |
| Android SDK | platform 35, build-tools 35 | `local.properties` (`sdk.dir=...`, gitignored) or `ANDROID_HOME` |
| adb | platform-tools | phone scripts: `ADB=` (default `F:/android-sdk/platform-tools/adb.exe`) |
| Python 3 | 3.12/3.13 with numpy and Pillow (`menu_check.py`), capstone (recompiler tools) | `python` |
| gh | GitHub CLI, logged in | only for `fetch_deps.sh recomp` |

Memory: each renderer object takes up to ~1 GB to compile; `build_apk.ps1` defaults to 2 jobs. On Windows,
clone to a short path and enable long paths (`git config --global core.longpaths true`): some vendored trees
have paths near the 260-character limit.

## 4. Getting the sources

```
git clone https://github.com/PotatoRecomp/B4S-Android.git
cd B4S-Android
bash tools/deps/fetch_deps.sh            # FEX + patches, deps, ext, the bundled Turnip
bash tools/deps/fetch_deps.sh recomp     # librecomp.so from the release recomp-all6c (gh auth login first)
```

`fetch_deps.sh` fetches the exact versions the owner builds with and checks every download's SHA-256. Run it
again any time: parts already present at the right version are left alone.

| Path | What | Version | From | License |
|---|---|---|---|---|
| `third_party/FEX` | FEX-Emu, FEXCore; submodules drm-headers, fmt, range-v3, rpmalloc, unordered_dense, vixl, xxhash, cpp-optparse | tag `FEX-2611.1` (`4f9c1f1`), `patches/fex/*.patch` applied | github.com/FEX-Emu/FEX | MIT |
| `third_party/deps/Vulkan-Headers` | | `v1.4.367` (`9fbc2a7`) | KhronosGroup | Apache-2.0 / MIT |
| `third_party/deps/VulkanMemoryAllocator` | | `v3.5.0` (`0f1a757`) | GPUOpen | MIT |
| `third_party/deps/robin-map` | | `v1.4.1` (`bd14e68`) | Tessil | MIT |
| `third_party/deps/boost` | headers only (`boost/`, `LICENSE_1_0.txt`) | 1.88.0 release tarball | archives.boost.io | BSL-1.0 |
| `third_party/ext/Basara-4-Sumeragi-Native-PC` | krixsan's PC port: LibAtrac9 for the build, `launcher/basara4_patches.py` and `scripts/link_modules.py` for `tools/bbprobe` | `9fa72fd` | github.com/krixsan | GPL-2.0-or-later (LibAtrac9 MIT) |
| `third_party/ext/SDL` | SDL3 | 3.4.4 release tarball | libsdl-org | zlib |
| `third_party/ext/libadrenotools` | with `lib/linkernsbypass` | `8fae8ce` | github.com/bylaws | BSD-2-Clause |
| `third_party/drivers/vauzi-710-v4.6` | Turnip for Adreno 710/720/722, bundled in the APK | release 4.6, `Turnip-710-720-722-v4.6.zip` | github.com/Vauzi-17/710 | Mesa: MIT |
| `third_party/drivers/k11mch1-turnip-v26-r8` | optional (`fetch_deps.sh k11`): the adb tests' fallback driver | v26.0.0 R8 | github.com/K11MCH1/AdrenoToolsDrivers | Mesa: MIT |
| `build/librecomp/librecomp.so` | optional (`fetch_deps.sh recomp`): the recompiled game code | all6c, SHA-256 `0a2bf574…64cd` | this repository's release `recomp-all6c` | derived from the game; distributed with the APK by the owner's decision |

On the owner's PC the build takes the PC port, SDL and libadrenotools from sibling folders
(`F:\basara_work\Basara-4-Sumeragi-Native-PC`, `F:\basara_work\U3Wii-Android\third_party\...`; the CMake defaults
in `runtime/CMakeLists.txt`). `build_apk.ps1` uses `third_party/ext` instead when it exists. The owner's SDL copy
also carries a Wii remote change in `SDL_hidapi_wii.c` from U3Wii-Android; B4S does not use it.

## 5. Building

### Windows (the owner's setup)

1. FEXCore, once (and after FEX patches change), from Git Bash:
   `bash tools/fex/build_fexcore.sh` → `build/fex-android` (`NDK=`, `CMAKE=`, `NINJA=` to override).
2. libmain.so and the APK, from PowerShell:
   ```
   powershell -File tools\app\build_apk.ps1 -Mode all -Version 0.1.3-dev19 -Code 19 [-Online]
   ```
   - Modes: `configure`, `build` (libmain.so in `build\app-android`), `stage` (stripped libraries, the Turnip
     driver and `librecomp.so` into `build\app-native`), `apk` (Gradle), `all`.
   - `-Online` the first time on a new PC, so Gradle can download AGP; later builds run offline.
   - `librecomp.so` comes from `build\librecomp\librecomp.so` (`fetch_deps.sh recomp`) or `-Recomp <file>`.
     Without it the APK still works, with all of the game's code under FEX (much slower).
   - Output: `build\apk\b4s-<version>-android-arm64.apk`, signed with the debug key unless `-Signing <file>`
     names a properties file (`b4s.keystore`, `b4s.keystorePassword`, `b4s.keyAlias`).
   - Each PC has its own debug key: an APK from another PC does not install over yours. Uninstalling removes
     the app's private files (shader cache, .pkg index, settings); `/sdcard/B4S` stays.

### Linux or WSL

```
WS=~/b4s-ws B4S=$PWD EXT=$PWD/third_party/ext NDK=~/android-ndk-r28c JOBS=8 bash tools/app/build_native_linux.sh
```

This builds FEXCore and libmain.so into `$WS/build` and writes the stripped libraries to
`$WS/out/jniLibs/arm64-v8a`. To package:

1. Copy them into `build/app-native/jniLibs/arm64-v8a/`, with `librecomp.so`, and the Turnip driver
   (`third_party/drivers/vauzi-710-v4.6/libvulkan_freedreno.so`) into `build/app-native/assets/gpu_driver/`.
2. On Windows: `build_apk.ps1 -Mode apk ...` (packages whatever is in `build\app-native`). On Linux: Gradle 9.1
   from the repository root, `gradle assembleRelease -Pb4sVersionCode=19 -Pb4sVersionName=0.1.3-dev19`, with
   `sdk.dir` in `local.properties`; the APK is in `app/build/outputs/apk/release/`.

The owner's heavy builds run this script on a second PC over SSH: [tools/remote/README.md](../tools/remote/README.md).

### adb test binaries

`b4s_headless` and `b4s_gpu` (the game under FEX from `adb shell`, without the app) build from the same
`runtime/` tree without `-DB4S_APP=ON`: [runtime/README.md](../runtime/README.md),
[phase3-renderer.md](research/phase3-renderer.md). The app is the normal way to test now.

## 6. Game files from your own dump

Never commit, upload or attach game files: no `eboot.bin`, `.pkg`, `sce_sys`, `sce_module`, `boot-linked.bin`,
archives, screenshots of game data used as references, dumps, or C or modules made from the game's code. `.gitignore`
keeps `build/`, `*.pkg` and `boot*.bin` out; keep game-derived files under `build/` or outside the repository.

You need Sengoku Basara 4 Sumeragi (Japan, CUSA01159) and update 01.02, dumped from your own console as
fake-signed packages (fPKG) or as an unpacked folder. Retail (PSN-encrypted) packages cannot be read. DLC is
optional.

**With the launcher (no PC needed):** install the APK, allow "all files" access, pick the base and update `.pkg`
files (and DLC), then "Siapkan game". "Baca langsung dari .pkg" (the default) reads the packages in place;
"Ekstrak" unpacks them once to `/sdcard/B4S/CUSA01159` (~30 GB). The launcher then makes
`boot/boot-linked.bin` from the game's `eboot.bin`, `sce_module/libc.prx` and `sce_module/libSceFios2.prx`
and checks it against the tested SHA-256 (`f905f2f1…370f7e`, 28,838,708 bytes; a different dump may still work
and is reported as "different").

**With adb (a folder):** push the unpacked game, update 01.02 merged in, to `/sdcard/B4S/CUSA01159`
(`tools/phone/push_game.sh`, set its `GAME` path; ~28 GB, USB is much faster than wireless adb). The launcher
shows "Folder game: Dipasang lewat adb" and makes the boot files from it.

What is in `/sdcard/B4S`:

| Path | What |
|---|---|
| `CUSA01159/` | the game folder (adb or "Ekstrak"); not used when reading from the .pkg |
| `boot/boot-linked.bin` | the game's code and its modules, relocated (game data): made on the phone by the launcher, or on the PC with `python -I tools/bbprobe/build_boot.py <game dir> third_party/ext/Basara-4-Sumeragi-Native-PC build/out` |
| `boot/import_names.txt` | bundled in the APK: "NID library symbol" lines (`tools/bbprobe/gen_import_names.py`) |
| `boot/content-nodlc.bin`, `boot/content-dlc.bin` | the add-on profile: bundled (no DLC), or written by the launcher from the DLC packages |
| `boot/patches-*.bin` | bundled: our replacement bytes for the eboot (render resolution, shadow map size, effects, fixes), made by `tools/bbprobe/make_patches.py <game dir> <out> --pc-repo third_party/ext/Basara-4-Sumeragi-Native-PC ...` and checked with `tools/bbprobe/check_patches.py`; the launcher's graphics preset picks one (Kustom: its resolution setting), [graphics-presets.md](research/graphics-presets.md) |
| `dlc/<content id>/` | add-ons unpacked from DLC packages |
| `user/` | saves |
| `logs/game.log`, `logs/game-prev.log` | the last two runs' logs |
| `driver/*.so` | optional: another Turnip build |
| `env.txt` | optional: `KEY=VALUE` lines for the game's environment (section 7) |
| `basara.ini` | optional: the PC port's settings file |

The bundled boot files are checked to hold no game bytes (`tools/app/boottest/check_bundled.py`, run by
`tools/app/boottest/sync_assets.sh` when they are made again). Details: [boot-on-device.md](research/boot-on-device.md),
[launcher-pkg.md](research/launcher-pkg.md).

## 7. Testing on a phone

The test phone is a Poco X6 (Snapdragon 7s Gen 2, Adreno 710, HyperOS, 2712x1220); it is the only phone measured
regularly. The APK needs arm64, Android 11 (API 30) or newer and a Vulkan 1.3 driver; the bundled Turnip build is
for Adreno 710/720/722.

```
adb install --no-streaming -r build/apk/b4s-0.1.3-dev19-android-arm64.apk     # HyperOS refuses streamed installs
adb shell appops set --uid io.github.dezer04.b4s MANAGE_EXTERNAL_STORAGE allow  # or allow it in the launcher
```

**env.txt.** `/sdcard/B4S/env.txt` holds `KEY=VALUE` lines (`#` starts a comment). They are read when the game
starts and applied after the launcher's own settings, so they win. Section 8 lists the useful flags. Remove
the file to go back to the defaults.

**Toggles while the game runs.** With `BB_TOGGLE_FILE=/sdcard/B4S/toggles.txt` in env.txt, the runtime reads
that file every 250 ms: `<mask> [<experiment bits>]`, where each set bit turns one renderer optimization off
(`runtime/gpu/shim/bbport_toggles.h`). The log notes each change (`Runtime: disabled optimizations mask=N`).
Example: `adb shell "echo 524288 > /sdcard/B4S/toggles.txt"` turns PoolSmallCopies off, `echo 0` back on: an
A/B inside one session.

**Logs.** `/sdcard/B4S/logs/game.log` (`tools/phone/app_test.sh log` shows its end and logcat). The launcher's
"Kirim log" shares the logs as a zip. "Statistik performa di log" in the settings, or `B4S_GPU_STATS=1` and
`BB_FRAME_STATS=1` in env.txt, add the stats lines below.

**Scripts** (Git Bash or Linux; `ADB=` your adb, `SERIAL=` your phone):

| Script | What |
|---|---|
| `tools/phone/battle_bench.sh <label> [seconds] [KEY=VALUE...]` | the automated Osaka battle: writes env.txt from the arguments, starts the game, title → touchpad → main menu (stable for two stats lines) → right once to 自由合戦 → circle five times; measures for `seconds` (default 60) and prints fps, the big-core clock cap, board temperature and the busiest threads. `COOL=<°C>` waits for the board first (default 40, 0 = no wait), `FORCE=1` runs although another app is in front, `KEEP=1` leaves the game running, `PROFILE=1` adds simpleperf |
| `tools/phone/menu_bench.sh <label> [seconds] [KEY=VALUE...]` | the same start, measured in the main menu (default 40 s) |
| `tools/phone/session_watch.sh <serial> <out dir>` | for sessions played by hand: a timeline of the stats every 2 s and screenshots 15/45/90/150/240 s into the battle |
| `tools/phone/app_test.sh setup\|start\|log\|env\|pad\|shot\|stop\|cool ...` | install, start, logs, env.txt arms, pad input, screenshots |

The bench scripts save each run in `build/phone-logs/<label>/` (game.log, env.txt, screenshots, thermal and
thread samples). The 自由合戦 check reads a screenshot with `tools/phone/menu_check.py`, which is calibrated for a
2712x1220 screen and needs templates made from your own screenshots
(`python -I tools/phone/menu_check.py build`, from `build/phone-ref/menu-labels.txt`; game imagery, never in git).

**Reading the stats lines** (game.log):

| Line | Flag | What to read |
|---|---|---|
| `GPU stats: 26.3 frames/s, 1623 draws and 0 dispatches per frame` | `B4S_GPU_STATS=1` | once a second: fps and draws. Menu ~110-120 draws, battle 1,000-1,800; the bench scripts average fps over lines in the measured part |
| `Frame stats: 26.7 FPS, worst frame 72.9 ms ...; GPU thread 15.65 us/draw, 1565 draws/frame, idle 20.8%; blocked: ...` | `BB_FRAME_STATS=1` | the frame-time spikes and the GPU command thread's cost per draw (the number most changes aim at) and what it waited for |
| `Submit: ... recording thread: commands 21.3 ms, ordered tasks ... guest copies ...` | `BB_FRAME_STATS=1` | the Vulkan recording thread: its time per frame and the guest copies it does |
| `Present: acquire ... vkQueuePresentKHR ... VK_SUBOPTIMAL_KHR 100% of them (kept ...); swapchain recreated .../frame; waited outside the lock ...` | `BB_FRAME_STATS=1` | presentation: recreations should be 0 with the default; "waited outside the lock" is `BB_PRESENT_UNLOCKED=2`'s wait |
| `Draw preparation: N prepared pipelines used, M not` | `BB_FRAME_STATS=1` | how many draws the preparation workers had ready (~75-80 % in battle) |
| `Native mesh (B4S_NDRAW_NATIVE=mesh): ...`, `Native draw paths (B4S_NDRAW_FAST): ...`, `M2 (...)` | `B4S_NDRAW_NATIVE` | the nDraw native path: draws built natively, their µs/draw per path, ring use, fallbacks ([ndraw-native-design.md](research/ndraw-native-design.md) §18.9, §19.10) |
| `GPU: ...` (start-up) | | which defaults and flags took effect (present mode, nDraw mode, depth bias floor, ...) |

**Comparing runs.** The phone throttles: compare runs at the same board temperature (`COOL=`), alternate the
arms (A, B, A, B) and compare cycles per draw (µs/draw × the big-core cap the bench prints) rather than fps
alone. Scene content changes the draw count; use the same route (`battle_bench.sh`).

## 8. Environment flags

Set them in `/sdcard/B4S/env.txt`. Defaults are as on `static-recomp` today. The full set is in the code
(`getenv` in `runtime/`); the ones that matter most:

| Flag | Default | Values and effect |
|---|---|---|
| `BB_PRESENT_SUBOPTIMAL` | unset: keep the swapchain on `VK_SUBOPTIMAL_KHR` | `recreate`: recreate it on every present as before 2026-12-06 (opt-out; keeping it took the Poco X6 menu from 15.9 to ~30 fps, battle 21.6 → 25.2) |
| `BB_PRESENT_UNLOCKED` | 2: wait for the previous present's GPU work outside the submit lock | `0`: off (opt-out); `1`: present on a second queue when the family has one, else wait for this frame's work. 2 gave battle 25.2 → 26.2 fps, worst frame 83-145 → 52-57 ms |
| toggle `524288` (`BB_TOGGLE_FILE`) | PoolSmallCopies on: small guest copies batched for the copy threads | bit set: back on the recording thread (opt-out; on: Osaka battle 26.7 vs 24.3 fps, lowest 19-22 vs 8-14.5) |
| `BB_TOGGLE_FILE` | unset | a file with `<mask> [<experiment bits>]`, re-read every 250 ms (section 7) |
| `BB_COPY_INLINE` | unset (off) | `<bytes>`: guest copies up to that size are done when the draw is decoded |
| `B4S_NDRAW_NATIVE` | unset: off, every draw through PM4 | `shadow`: compare what the executor writes with the nDraw objects, no native drawing; `1`: post-process draws drawn natively (M1); `m2`: the same in the API-slot layout with the descriptor-set cache; `mesh`: post-process and indexed-mesh draws built on the game's render threads (§18-19). Needs `BB_DRAW_PIPE` off (its default). `=mesh` measured equal to PM4 on 2026-12-06 (24.9 fps, 14.6-14.8 µs/draw), so it stays off |
| `B4S_NDRAW_FAST` | 1 (with `=mesh`) | `0`: the stage-2 fast paths off (identity pipelines, texture-set memo, stream-copy reuse), for A/B |
| `B4S_NDRAW_SLOT` | 1 (with `=mesh`) | `0`: native draws bound the PM4 way instead of the API-slot layout |
| `B4S_NDRAW_COMPARE` | 0 | `1` (with `=mesh`): also compare the executor's remaining runs with the nDraw objects (validation; 100 % matched on 2026-12-06) |
| `BB_FRAME_STATS` | unset | `1`: the Frame stats, Submit, Present and Draw preparation lines (and the collection behind them) |
| `B4S_GPU_STATS` | unset | `1`: the GPU stats line every second |
| `BB_GPU_USER_DIR` | set by the app: its private `files/gpu` (Turnip) or `files/gpu-system` (the phone's driver) | the shader and pipeline cache folder; point it at an empty folder to test a cold cache |
| `B4S_PRESET` | unset: the launcher's graphics preset | `kualitas`, `seimbang`, `ringan`, `superringan` (360p), `kustom`, `tinggi` (720p, 2048² shadows): the preset (its patch file) for this start, read by the app, not the game; the phone tests choose one this way without the screen ([graphics-presets.md](research/graphics-presets.md), [shadows-60fps-720p.md](research/shadows-60fps-720p.md)) |
| `B4S_SHADOWS` | unset: the launcher's "Bayangan" (on by default) | `0`: `patches-noshadow.bin` laid over the preset's file (no shadow maps drawn, surfaces lit); `1`: shadows on. Read by the app ([shadows-60fps-720p.md](research/shadows-60fps-720p.md)) |
| `B4S_FPS_LIMIT` | unset: the launcher's "Batas FPS" (30 by default) | `30` or `60`: the frame cap the app sets (`B4S_FRAME_CAP`, and `B4S_FRAME_RATE` when the panel has a mode it divides). Read by the app; `B4S_FRAME_CAP` itself in env.txt still wins ([shadows-60fps-720p.md](research/shadows-60fps-720p.md)) |
| `B4S_RECOMP` | set by the app to the bundled `librecomp.so` | `none`: every function under FEX (also the launcher's "Mode aman"); a path: another module |
| `B4S_SHADER_NANSAFE` | unset = `1`: GCN NaN semantics `legacy,rsq,minmax,clamp` | `0`: none; `all`: also `cvt`; or a comma list of those parts. Fixed the black spots on Hanbei's hair |
| `B4S_FLOOR_BIAS` | unset = `shadow`: the depth bias floor on depth-only passes and square depth targets (shadow maps) | `depthonly`: depth-only passes only; `all`: every depth-writing pass (before 2026-12-03, grass flicker) |
| `B4S_A2M` | unset/0: off | GCN alpha-to-mask emulated in the pixel shader: `1` (the game's register), `dither`, `msaa`; own shader cache folder |
| `B4S_PIPELINE_RETRY` | 10 | how often a failed pipeline creation is tried again (0-10) |
| `BB_DRAW_PIPE` | off | `1`: the draw pipeline thread (not with `B4S_NDRAW_NATIVE`) |
| `BB_PAD_FILE` | unset | a file whose contents are held as pad buttons (the bench scripts use `/sdcard/B4S/pad.txt`) |
| `B4S_NDRAW_STATS`, `B4S_NDRAW_PASSES` | unset | nDraw counting and the pass dump for offline work ([ndraw-native-feasibility.md](research/ndraw-native-feasibility.md)) |

The launcher sets some flags itself (log file, working folders, `BB_UPSCALER=none`, `BB_RCAS=0`, the GPU driver,
frame caps from its settings): `GameActivity.prepareEnvironment`. env.txt overrides them all.

## 9. The static recompiler

Regenerating `librecomp.so` needs your own game binary (the v1.02 `eboot.bin`, or `boot-linked.bin` for the
linked modules). The lifter's C output and the module are derived from the game: keep them in `build/recomp/` or
outside the repository, never commit them. The bundled module is the release `recomp-all6c`.

| Tool | What |
|---|---|
| `tools/recomp/census.py [eboot.bin]` | counts what a lifter must handle (instruction mix, branches, jump tables); prints numbers only |
| `tools/recomp/lifter/lift.py --eboot eboot.bin [--image boot-linked.bin] --funcs all --out build/recomp/all` | x86-64 → C following `runtime/recomp/include/b4s_recomp.h` ([lifter README](../tools/recomp/lifter/README.md)) |
| `tools/recomp/build_module.sh <dir> [out.so]` | compiles the lifter's C output with the NDK into the module the runtime loads (`B4S_RECOMP=<module>`) |
| `tools/recomp/difftest/` | runs each original function natively on an x86-64 Linux host and its C translation on the same inputs, and compares registers, flags, vector state and memory ([difftest README](../tools/recomp/difftest/README.md)) |
| `tools/recomp/bridge_test/` | the runtime bridge's unit tests (x86-64 and arm64) |

Plan, census and status: [static-recomp-plan.md](research/static-recomp-plan.md),
[static-recomp-census.md](research/static-recomp-census.md), [recomp-bridge.md](research/recomp-bridge.md),
[static-recomp-progress.md](research/static-recomp-progress.md) (Indonesian).

## 10. Key documents

| Document | What |
|---|---|
| [PLAN.md](../PLAN.md) | the port plan and its phases |
| [NOTICE.md](../NOTICE.md) | credits and licenses (bundled in the APK) |
| [docs/phone-test-plan.md](phone-test-plan.md) | the phone test plan and checklists |
| [research/static-recomp-progress.md](research/static-recomp-progress.md) | the current state, measurements and next steps (Indonesian) |
| [research/ndraw-native-design.md](research/ndraw-native-design.md) | nDraw design, milestones, results (§19: stage 2 and the 2026-12-06 phone runs) |
| [research/ndraw-native-feasibility.md](research/ndraw-native-feasibility.md) | why a native front end, frame structure, measurements |
| [research/pm4-cpu-path.md](research/pm4-cpu-path.md) | the GPU command thread's CPU cost |
| [research/phase3-renderer.md](research/phase3-renderer.md), [research/adreno-tbr-audit.md](research/adreno-tbr-audit.md) | the renderer on Android; render passes on a tiled GPU |
| [research/phase5-app.md](research/phase5-app.md), [research/launcher-pkg.md](research/launcher-pkg.md), [research/boot-on-device.md](research/boot-on-device.md) | the app, the .pkg launcher, boot files on the phone |
| [research/recomp-bridge.md](research/recomp-bridge.md), [research/static-recomp-plan.md](research/static-recomp-plan.md) | the static recompilation |
| [research/thermal-hyperos.md](research/thermal-hyperos.md), [research/big-core-placement.md](research/big-core-placement.md) | thermal limits and thread placement on the Poco X6 |
| [research/shader-offline.md](research/shader-offline.md) | offline shader translation |
| [research/graphics-presets.md](research/graphics-presets.md), [research/mobile-preset.md](research/mobile-preset.md), [research/shadow-512-black-ground.md](research/shadow-512-black-ground.md) | the launcher's graphics presets; game-side patches for phones |
| [devices/poco-x6-turnip-test.md](devices/poco-x6-turnip-test.md) | the Turnip driver choice |
| [patches/fex/README.md](../patches/fex/README.md) | the FEX patches |
| [tools/remote/README.md](../tools/remote/README.md) | the owner's remote builds |

## 11. Contributing

- **No game data**, anywhere: not in commits, releases, issues or attachments (section 6). This includes
  dumps, templates made from the game's imagery (such as `menu_check.py`'s), and anything made from the game's
  code. `librecomp.so` is the one exception, distributed by the owner as a release asset.
- **No files over 100 MB** in git (GitHub's limit); large binaries go to release assets. No secrets or keys.
- **FEX changes** go into `patches/fex/` as patch files (applied by `fetch_deps.sh` and `build_fexcore.sh`);
  never commit `third_party/FEX` itself. The same for other fetched trees: update `fetch_deps.sh` (version and
  SHA-256) instead.
- **New behaviour behind an env flag**, off by default, until it is measured on a phone. Change a default only
  after an A/B on a real phone (same route, same thermal state, numbers in the commit message or a doc), and keep
  an opt-out flag.
- **Test on a phone** before changing defaults; say in the commit what was and was not run on a phone.
- Mark changes in files taken from other projects with `B4S:` and the date, as the existing code does; keep the
  original license headers.
- Commits: one topic each, a plain summary line, measurements in the body.
