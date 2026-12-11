# Development guide

How to build B4S-Android, prepare the game from your own copy, test on a phone and contribute.
Updated 2026-12-11 for 1.2.0 (branch `static-recomp`, the default branch). What changed per release:
[CHANGELOG.md](../CHANGELOG.md); how a release is cut: [release/CHECKLIST.md](release/CHECKLIST.md).

Basara 4 Sumeragi (and Basara 4 Sumeragi Lite), the app this repository builds, runs Sengoku Basara 4 Sumeragi (PS4,
Japan, CUSA01159, update 01.02) on Android arm64. The repository holds no game data: every developer and player uses
a dump of their own copy.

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
bash tools/deps/fetch_deps.sh            # FEX + patches, deps, ext, the bundled Turnip, libdeflate
bash tools/deps/fetch_deps.sh recomp     # librecomp.so from the release recomp-all6c (gh auth login first)
bash tools/deps/fetch_deps.sh framegen   # optional: Bloodframe sources for tools/framegen/build_bloodframe.sh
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
| `third_party/deps/snapdragon-gsr` | Snapdragon GSR 1's fragment shader and LICENSE only (`B4S_UPSCALE=gsr`) | `d926f07` | github.com/SnapdragonStudios | BSD-3-Clause |
| `third_party/deps/libdeflate` | the `.pkg` reader's inflate (`fetch_deps.sh deflate`, in the default set; without it the reader uses zlib) | `v1.25` (`c8c56a2`) | github.com/ebiggers | MIT |
| `third_party/ext/Basara-4-Sumeragi-Native-PC` | krixsan's PC port: LibAtrac9 for the build, `launcher/basara4_patches.py` and `scripts/link_modules.py` for `tools/bbprobe` | `9fa72fd` | github.com/krixsan | GPL-2.0-or-later (LibAtrac9 MIT) |
| `third_party/ext/SDL` | SDL3 | 3.4.4 release tarball | libsdl-org | zlib |
| `third_party/ext/libadrenotools` | with `lib/linkernsbypass` | `8fae8ce` | github.com/bylaws | BSD-2-Clause |
| `third_party/drivers/vauzi-710-v4.6` | Turnip for Adreno 710/720/722, bundled in the APK | release 4.6, `Turnip-710-720-722-v4.6.zip` | github.com/Vauzi-17/710 | Mesa: MIT |
| `third_party/drivers/k11mch1-turnip-v26-r8` | optional (`fetch_deps.sh k11`): the adb tests' fallback driver | v26.0.0 R8 | github.com/K11MCH1/AdrenoToolsDrivers | Mesa: MIT |
| `third_party/ext/bloodframe` | optional (`fetch_deps.sh framegen`): Bloodframe with dxbc, pe-parse, volk, sources for `libbloodframe.so` | `c290275` | github.com/ducvd89 | MIT (dxbc zlib) |
| `build/librecomp/librecomp.so` | optional (`fetch_deps.sh recomp`): the recompiled game code | all6c, SHA-256 `0a2bf574…64cd` | this repository's release `recomp-all6c` | derived from the game; distributed with the APK by the owner's decision. The APKs since Super Ringan bundle the newer all6c-sr (71 variants, md5 `676542ab…`), which is not a release asset yet |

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
   powershell -File tools\app\build_apk.ps1 -Mode all -Version <version> -Code <versionCode> [-Edition both] [-Online]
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
   from the repository root, `gradle assembleNormalRelease -Pb4sVersionCode=<versionCode> -Pb4sVersionName=<version>`, with
   `sdk.dir` in `local.properties`; the APK is in `app/build/outputs/apk/normal/release/`. Basara 4 Sumeragi
   Lite (the `lite` flavor, a second app with its own data folder `/sdcard/B4S-Lite`): `assembleLiteRelease`, in
   `app/build/outputs/apk/lite/release/` (`build_apk.ps1 -Edition lite|both` on Windows).

The owner's heavy builds run this script on a second PC over SSH: [tools/remote/README.md](../tools/remote/README.md).

### ThinLTO and PGO builds of libmain.so (optional)

Build-time switches only (no environment switch); details, numbers and the phone plan in
[pgo-thinlto-2026-12-10.md](research/pgo-thinlto-2026-12-10.md). `build_native_linux.sh` takes them as variables and
gives each combination its own tree (`$WS/build/app-android<variant>`) and output folder (`$WS/out<variant>`):

| Variables | CMake | Output |
|---|---|---|
| (none) | | the normal build, `$WS/out` |
| `LTO=thin` | `-DB4S_THINLTO=ON` | `$WS/out-thinlto` |
| `PGO=generate` | `-DB4S_PGO=generate` | `$WS/out-pgogen`: the instrumented library and `pgo-roots.txt` |
| `LTO=thin PGO=use PGO_PROFILE=<file>` | `-DB4S_THINLTO=ON -DB4S_PGO=use -DB4S_PGO_PROFILE=...` | `$WS/out-thinlto-pgouse` |

`CPU=v80` combines with them (`$WS/out-armv80-pgogen`, ...). libadrenotools and its four hook libraries are never built
with LTO or PGO (they differ from the normal build's only in the build ID). The profile flow:

1. Freeze libmain's sources; `PGO=generate` and `CPU=v80 PGO=generate` builds; keep their `pgo-roots.txt`.
2. The `-pgo` APKs: `build_apk.ps1 -Mode apk -Pgo <out-pgogen/jniLibs/arm64-v8a> -Edition both` (and `-Cpu v80 -Pgo
   <out-armv80-pgogen/...>`), with the versionCode the testers have installed (it installs over the normal app, and
   the normal APK of the same code goes back over it). versionName gets `-pgo`, the launcher shows a note, and Kirim
   Log adds `pgo/<maker>-<device>-<session>.profraw` (the instrumented library writes them into the app's files folder
   every 30 s and at a clean exit).
3. Testers play and send the log; the owner's phone can also go through `tools/phone/pgo_collect.sh run` over adb.
4. `tools/pgo/merge.sh import <zips or folder>`, the `pgo-roots.txt` files into `build/pgo/roots/`, then
   `tools/pgo/merge.sh merge` → `build/pgo/libmain-<date>-<time>.profdata` (each phone weighted equally unless
   `tools/pgo/weights.txt` says otherwise; source paths as tokens; a coverage table). Not in git: keep it with the
   release's files.
5. `LTO=thin PGO=use PGO_PROFILE=<that file>` (and `CPU=v80`): the tokens become this tree's paths; the log ends with the
   match line (functions built without the profile because their code changed since, or that it lacks, and how many
   of its 1000 hottest).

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

**Mixed, a .pkg and an extracted folder (2026-12-11):** a base game folder that is not 01.02 (Pilih Folder Game) with
the update 01.02 `.pkg`, or the base game `.pkg` with an extracted 01.02 update folder (Pilih Folder Update, e.g.
`CUSA01159-patch`), or both folders. The launcher checks each side (title, role, the update exactly 01.02, the packages'
fPKG check, the tested `boot-linked.bin`) and reads them in place, the update laid over the base game as two packages are
(index version 2 with a folder layer; nothing is copied, nothing is written into the folders). Design and tests:
[mixed-source-2026-12-11.md](research/mixed-source-2026-12-11.md) (`PkgTest mixed-selftest`, `tools/app/pkgtest/mixed_run.sh`).

What is in `/sdcard/B4S`:

| Path | What |
|---|---|
| `CUSA01159/` | the game folder (adb or "Ekstrak"); not used when reading from the .pkg |
| `boot/boot-linked.bin` | the game's code and its modules, relocated (game data): made on the phone by the launcher, or on the PC with `python -I tools/bbprobe/build_boot.py <game dir> third_party/ext/Basara-4-Sumeragi-Native-PC build/out` |
| `boot/import_names.txt` | bundled in the APK: "NID library symbol" lines (`tools/bbprobe/gen_import_names.py`) |
| `boot/content-nodlc.bin`, `boot/content-dlc.bin` | the add-on profile: bundled (no DLC), or written by the launcher from the DLC packages |
| `boot/patches-*.bin` | bundled: our replacement bytes for the eboot (render resolution, shadow map size, effects, fixes), made by `tools/bbprobe/make_patches.py <game dir> <out> --pc-repo third_party/ext/Basara-4-Sumeragi-Native-PC ...` and checked with `tools/bbprobe/check_patches.py`; the launcher's graphics preset picks one (Kustom: its resolution setting), [graphics-presets.md](research/graphics-presets.md) |
| `dlc/<content id>/` | add-ons unpacked from DLC packages |
| `user/` | saves: `user/savedata/1/CUSA01159/CUSA011590000` (README "Save data", [savedata-backup-import.md](research/savedata-backup-import.md)) |
| `backup/` | the launcher's automatic save backups (`B4S-save-auto-*.zip`, the newest 10) |
| `logs/game.log`, `logs/game-prev.log` | the last two runs' logs; `logs/savedata.log` has the launcher's save backups, imports and resets |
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
adb install --no-streaming -r build/apk/b4s-<version>-android-arm64.apk   # HyperOS refuses streamed installs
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
The templates are Pas captures (the 16:9 picture between black bars; Layar lebar's menu sits in the same place).
With Isi layar "Regang penuh" (`B4S_FIT=stretch` or the launcher's choice) the picture fills the whole screen, so
`battle_bench.sh` reads game.log's `surface view` line and passes `--fit stretch`: menu_check.py squeezes the
screenshot back to 16:9 in the middle before reading it. Without the flag (`--fit auto`) it tells from the
screenshot: one without the side bars that does not read as the menu as it is gets a second, squeezed reading.
`--fit pas` reads every screenshot as it is. The stage select counts at two stats lines with `STAGE_DRAWS` (default
300) draws: ~760-790 with the owner's save, ~335-355 with a new save.

**Reading the stats lines** (game.log):

| Line | Flag | What to read |
|---|---|---|
| `GPU stats: 26.3 frames/s, 1623 draws and 0 dispatches per frame` | `B4S_GPU_STATS=1` | once a second: fps and draws. Menu ~110-120 draws, battle 1,000-1,800; the bench scripts average fps over lines in the measured part |
| `Frame stats: 26.7 FPS, worst frame 72.9 ms ...; GPU thread 15.65 us/draw, 1565 draws/frame, idle 20.8%; blocked: ...` | `BB_FRAME_STATS=1` | the frame-time spikes and the GPU command thread's cost per draw (the number most changes aim at) and what it waited for |
| `Ringkasan 60 s: fps median 42 / p10 39 over 60 s (cap 60), 1450 draws/frame; frames >= 50 ms 3 (1 with >= 10 ms of shader work), >= 100 ms 0, gaps over 500 ms 0; 4 shader/pipeline compiles 51 ms; Frame pacing even (stddev < 2 ms) in 0 of 12 windows, 98 frames over 1.5x median` | `BB_FRAME_STATS=1` | once a minute (B4S, 2026-12-10): a tester's log without a script. `tools/phone/bench_clean.py <run folder, game.log or zip>` splits the battle seconds, isolated and consecutive hitches and their causes ([optimize-plan-2026-12-09.md](research/optimize-plan-2026-12-09.md) Q1) |
| `Submit: ... recording thread: commands 21.3 ms, ordered tasks ... guest copies ...` | `BB_FRAME_STATS=1` | the Vulkan recording thread: its time per frame and the guest copies it does |
| `Present: acquire ... vkQueuePresentKHR ... VK_SUBOPTIMAL_KHR 100% of them (kept ...); swapchain recreated .../frame; waited outside the lock ...` | `BB_FRAME_STATS=1` | presentation: recreations should be 0 with the default; "waited outside the lock" is `BB_PRESENT_UNLOCKED=2`'s wait |
| `Draw preparation: N prepared pipelines used, M not` | `BB_FRAME_STATS=1` | how many draws the preparation workers had ready (~75-80 % in battle) |
| `Native mesh (B4S_NDRAW_NATIVE=mesh): ...`, `Native draw paths (B4S_NDRAW_FAST): ...`, `M2 (...)` | `B4S_NDRAW_NATIVE` | the nDraw native path: draws built natively, their µs/draw per path, ring use, fallbacks ([ndraw-native-design.md](research/ndraw-native-design.md) §18.9, §19.10) |
| `Selection memo (B4S_SELECT_MEMO=1): per frame S pipeline selections; P from a prepared draw; A asked the memo: H hits ...; check: Q compared, D differed` | `B4S_SELECT_MEMO` | the pipeline-selection memo: its hit share (> 95 % expected), the µs of a hit against the regular selection, and with `check` the differences (must be 0) ([native-engine-2026-12-10.md](research/native-engine-2026-12-10.md) §6.6) |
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
| `B4S_NDRAW_NATIVE` | unset: off, every draw through PM4 (native modes stay off on Arm Mali GPUs unless `B4S_NDRAW_MALI=1`, and without draw-preparation workers unless `B4S_NDRAW_NO_WORKERS=1`) | `shadow`: compare what the executor writes with the nDraw objects, no native drawing; `1`: post-process draws drawn natively (M1); `m2`: the same in the API-slot layout with the descriptor-set cache; `mesh`: post-process and indexed-mesh draws built on the game's render threads (§18-19). Needs `BB_DRAW_PIPE` off (its default). `=mesh` measured equal to PM4 on 2026-12-06 (24.9 fps, 14.6-14.8 µs/draw), so it stays off |
| `B4S_NDRAW_FAST` | 1 (with `=mesh`) | `0`: the stage-2 fast paths off (identity pipelines, texture-set memo, stream-copy reuse), for A/B |
| `B4S_NDRAW_SLOT` | 1 (with `=mesh`) | `0`: native draws bound the PM4 way instead of the API-slot layout |
| `B4S_NDRAW_COMPARE` | 0 | `1` (with `=mesh`): also compare the executor's remaining runs with the nDraw objects (validation; 100 % matched on 2026-12-06) |
| `BB_FRAME_STATS` | unset | `1`: the Frame stats, Submit, Present and Draw preparation lines (and the collection behind them) |
| `B4S_GPU_STATS` | unset | `1`: the GPU stats line every second |
| `BB_GPU_USER_DIR` | set by the app: its private `files/gpu` (Turnip) or `files/gpu-system` (the phone's driver) | the shader and pipeline cache folder; point it at an empty folder to test a cold cache |
| `B4S_PRESET` | unset: the launcher's graphics preset | `kualitas`, `seimbang`, `ringan`, `superringan` (360p), `ultraringan` (270p), `kentang` (270p, cut further: [lowend-2026-12-10.md](research/lowend-2026-12-10.md)), `kustom`, `tinggi` (720p, 2048² shadows), `1080p` and `2k` (or `1440p`; 2560x1440, the surface at the game's size; [res-2k-2026-12-10.md](research/res-2k-2026-12-10.md)): the preset (its patch file) for this start, read by the app, not the game; the phone tests choose one this way without the screen ([graphics-presets.md](research/graphics-presets.md), [shadows-60fps-720p.md](research/shadows-60fps-720p.md)) |
| `B4S_SHADOWS` | unset: the launcher's "Bayangan" (on by default) | `0`: `patches-noshadow.bin` laid over the preset's file (no shadow maps drawn, surfaces lit); `1`: shadows on. Read by the app ([shadows-60fps-720p.md](research/shadows-60fps-720p.md)) |
| `B4S_SHADOW_SIZE` | unset: the launcher's "Kualitas bayangan" (Otomatis: the preset's own, 2048 on Tinggi and up, else 512) | `512`, `1024`, `2048`, `auto`: the shadow map side the app's layer sets over the preset. Read by the app ([shadow-quality-2026-12-09.md](research/shadow-quality-2026-12-09.md)) |
| `B4S_SHADOW_BIAS` | unset = on (since 2026-12-11) at 512² and 1024² | `off`: the casters' bias as the game's (tuned for 2048²); `on`: × 2048/size in the shadow layer. Read by the app ([shadow-smooth-2026-12-11.md](research/shadow-smooth-2026-12-11.md)) |
| `B4S_SHADOW_PCF` | unset: comparison samplers LINEAR (hardware 2x2 PCF) where the driver filters D16/D32/D32S8, else NEAREST | `0`: the game's own filter on comparison samplers. Basara's shadow receivers use none ([shadow-smooth-2026-12-11.md](research/shadow-smooth-2026-12-11.md)) |
| `B4S_FPS_LIMIT` | unset: the launcher's "Batas FPS" (30 by default) | a whole number from `15` to `60` (was `30` or `60` until 1.1.1): the frame cap the app sets (`B4S_FRAME_CAP`, `B4S_FRAME_RATE` for a panel mode it divides or, for a lock no mode divides other than 30/60, the fastest mode, and `B4S_PANEL_HZ`). Read by the app; `B4S_FRAME_CAP` itself in env.txt still wins ([fps-lock-2026-12-09.md](research/fps-lock-2026-12-09.md), [shadows-60fps-720p.md](research/shadows-60fps-720p.md)) |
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

### Flags added since 0.1.3-dev18 (0.1.4 to 1.2.0)

Defaults are as in the code. "Launcher" means the app sets the flag from a setting; env.txt still wins.
"Under test" means off by default until phone runs decide. Research docs are in `docs/research/`.

| Flag | Default | Values and effect | Doc |
|---|---|---|---|
| `B4S_LOW_LATENCY` | on (launcher "Mode latensi rendah", on; since 2026-12-10 on every GPU) | at most one frame between the game's flip and the display, in parts: the flip hold, `BB_FRAMES_AHEAD` 1, minimum swapchain images + MAILBOX, no display-time hold, and (since 2026-12-11) `B4S_INPUT_JIT` as the part `jit`; `0` off | [present-gsr2-pacing.md](research/present-gsr2-pacing.md), [input-latency-2026-12-10.md](research/input-latency-2026-12-10.md) |
| `B4S_LOW_LATENCY_OFF` | launcher: `swapchain` on a Mali older than the G720 MC6 | the parts to leave out: `hold`, `ahead`, `swapchain`, `timing`, `jit` (B4S_INPUT_JIT; since 2026-12-11) (comma-separated) | [input-latency-2026-12-10.md](research/input-latency-2026-12-10.md) |
| `B4S_INPUT_JIT` | launcher: `0` since 2026-12-11 (1.1.1-dev17 X3 NFC: it never waited on phones; until a fixed libmain ships; env.txt wins); without the launcher's line: on with low latency mode (its part `jit`); off with `B4S_LOW_LATENCY=0`, `B4S_LOW_LATENCY_OFF=jit` or frame generation | with a cap that binds, the game's pad read waits until the frame submitted after it can still make its cap slot (the frames queued in front of it drain: model -80 ms at a 30 cap with room, -18 ms in an X6-class battle, 0 where the GPU is the limit); the GPU watch runs only while the cap binds; `0` off, `1` on even without low latency mode (never with frame generation). Lines `B4S: B4S_INPUT_JIT ...`, the `Input latency:` line's `B4S_INPUT_JIT on: waited ...` and, since 2026-12-11 (b), an `Input JIT:` line of its own (the wait, the lead as the pass + the GPU path, the game's wait for the GPU queue in its pass, the margin, late frames, the guard). 1.1.1-dev17 never waited on a phone (its GPU watch saw a frame's work done only after the cap released it); fixed in input-latency-2026-12-11b.md | [input-latency-2026-12-11.md](research/input-latency-2026-12-11.md), [input-latency-2026-12-10.md](research/input-latency-2026-12-10.md) |
| `B4S_INPUT_JIT_GUARD` | 1 | the JIT's guard: a 5 s window with over 5 % of the frames (4 at least) late after a read that waited rests the waits for 30 s; the third such window within 10 minutes turns the JIT off for the session (`B4S: B4S_INPUT_JIT guard: ...`, the exit report says which); `0`: no guard (A/B only) | [input-latency-2026-12-11.md](research/input-latency-2026-12-11.md) |
| `B4S_INPUT_STATS` | on | the `Input latency:` line every 5 s (read -> submit -> GPU path -> hold -> cap -> present -> shown, presses from their event time); `0` off | [input-latency-2026-12-10.md](research/input-latency-2026-12-10.md) |
| `B4S_TOUCH_UNBUFFERED` (env.txt, read by the launcher) | on | `0`: the on-screen controls' moves batched to the display frame as before | [input-latency-2026-12-10.md](research/input-latency-2026-12-10.md) |
| `B4S_FRAME_GATE` (env.txt, read by the launcher) | on | `0`: the on-screen controls redraw at once and the in-game menu opens at once, as before 1.1.1-dev17 (FrameGate: a redraw waits while HWUI's RenderThread has not finished the controls' last frame, and, while the window's FrameMetrics match their frames, while it is not on screen 250 ms after its draw, at most 2 s; `B4S UI: frame gate:` and `overlay redraw held` lines; host test `python -I tools/app/check_frame_gate.py`) | `app/.../FrameGateCore.java` |
| `B4S_PAD_UNBUFFERED` (env.txt, read by the launcher) | on | a gamepad's sticks, analog triggers and hat (the D-pad of most pads) at once: unbuffered dispatch of the joystick source class on the focused view and the window (`View.requestUnbufferedDispatch(int)`), instead of batched to the next display frame (up to 16.7 ms at 60 Hz); buttons were never batched; `0`: as before. game.log `B4S UI: gamepad moves: ...` | [input-latency-2026-12-11.md](research/input-latency-2026-12-11.md) |
| `B4S_DELTA_LIMIT` | 6 | the game's frame step clamp in frames: real speed down to 10 fps (5 in its 30 fps scenes); `2` keeps the game's value; at most 16 | [slow-motion.md](research/slow-motion.md) |
| `B4S_PAD_BUFFERED` | 1 | a tap shorter than a game frame is held for one pad read; `0` counts misses only; `none` the old path | [input-path.md](research/input-path.md) |
| `B4S_PAD_MIN_TAP_MS` | 20 | pad changes shorter than this are ignored | [input-path.md](research/input-path.md) |
| `B4S_PAD_AUTOMAP` | 1 | Android pads SDL maps badly get B4S's mapping: numbered buttons (generic USB/OTG pads, PS-style layout), L2/R2 keys as triggers, the 0xFFFFFFFF key mask (`Runtime: controller connected: ...` says which); `0`: SDL's mappings only | [gamepad-otg-2026-12-10.md](research/gamepad-otg-2026-12-10.md) |
| `B4S_TOUCH_PORT` | 0 (launcher "2 pemain: sentuh + gamepad", off) | `1` or `2`: the user the on-screen controls play alone; port 1's gamepad (one pad) plays the other user alone and never hides the controls; ports 2-4's own pads (`port.N=`, auto-join) unused; the in-game menu switches it live (`Runtime: 2 players (touch + gamepad)` lines; host test `tools/bench/pad_route_test.sh`) | [splitscreen-gauges-2026-12-11.md](research/splitscreen-gauges-2026-12-11.md) §7 |
| `SDL_JOYSTICK_HIDAPI` (SDL's own hint) | off on Android (SDL 3.4.4) | `1`: SDL reads USB Xbox/PlayStation/Switch pads itself (Android asks once for USB access and the pad leaves Android's input devices); off: every pad through Android's own drivers | [gamepad-otg-2026-12-10.md](research/gamepad-otg-2026-12-10.md) |
| `B4S_FRAG_SUBGROUP` | `auto` | `auto`: pixel shaders without subgroup operations when the GPU has none in fragment shaders (Adreno 618; own cache folder `-nfsg`); `off`, `on` force it | [adreno6xx-menu-hang.md](research/adreno6xx-menu-hang.md) |
| `B4S_NAN_EXPORT` | `auto` | `auto`: on Arm Mali GPUs, NaN in a colour export to a UNORM/SNORM/SRGB target becomes 0 as GCN's colour buffer makes it (own cache folder `-nx`; off while `B4S_SHADER_NANVIS=1`); `on` any GPU; `off` the translation as before. The Mali's blue/magenta flood at Nobunaga's Basara attack | [effect-flood-2026-12-09.md](research/effect-flood-2026-12-09.md) |
| `B4S_STENCIL_CHECK` | `strict` | a texture binding of the image at a depth target's stencil address samples the depth-stencil image only when it can be a stencil read: `strict` its levels, layers and format fit that image; `levels` only levels and layers; `0`/`off` every binding, as before (one `Stencil read refused` warning per texture/depth pair, at most 8). Galaxy S26 (radv-xclipse): 1-2 fps in the Yukimura/Naotora battle and black cutscenes | [xclipse-depth-mips-2026-12-11.md](research/xclipse-depth-mips-2026-12-11.md) |
| `B4S_MALI_SURFACE` | `auto` | `auto`: on a Mali the app gives the surface a fixed size of at most 1080 lines (width a multiple of 16) where it would take the screen's own size ("Resolusi layar HP"), and the renderer caps a Mali swapchain at 1080 lines; JimVulkan r10 lost the device (kbase 0x88) in every session at the screen's size; `native` (`off`, `0`): the window's size as before (A/B) | [mali-0x88-native-surface-2026-12-09.md](research/mali-0x88-native-surface-2026-12-09.md) |
| `B4S_A6XX_SKIP_PS` | `none` | hex pixel-shader hashes whose draws are skipped on an Adreno 600-699; `force`: skip `bfb438c9` on any GPU (a test) | [adreno6xx-menu-hang.md](research/adreno6xx-menu-hang.md) |
| `B4S_MAX_ANISO` | unset: the game's own (16x) (launcher: 4 on Ringan and Super Ringan) | `<n>`: anisotropic filtering capped at n on every sampler (1 = none) | [poco-runs-2026-12-07.md](research/poco-runs-2026-12-07.md) §8 |
| `B4S_NO_SPARSE` | unset: off (dense arenas) with Turnip on an Adreno 8xx (KGSL chip `0x44…` or "Adreno 8nn"), on elsewhere where the driver offers sparse buffers (since 2026-12-10; line `GPU: sparse binding: ...`) | `1`: no sparse buffers, the dense-arena path of the Mali and Adreno 6xx, on any GPU; `0`: sparse buffers wherever offered, also on Turnip Gen8 (the F7's device losses with V37/v27) | [turnip-gen8-sparse-2026-12-10.md](research/turnip-gen8-sparse-2026-12-10.md), [memory-adaptive.md](research/memory-adaptive.md) |
| `B4S_TEX_MEM` | `auto` (launcher "Kualitas tekstur", Otomatis) | `auto`: `low` when the driver stores BC textures decompressed (PanVK), else `full`; `low`; `full` | [mali-texture-memory.md](research/mali-texture-memory.md) |
| `B4S_TEX_MEM_MIN`, `B4S_TEX_MEM_CAP` | 1024, 1024 | `low`: sampled BC textures of this side or more lose their top level(s), down to the cap | [mali-texture-memory.md](research/mali-texture-memory.md) |
| `B4S_BC_TRANSCODE` | `auto` | sampled BC textures made in EAC/ETC2 and transcoded on the GPU at upload (BC4/BC5 -> EAC R11/RG11, BC1 -> ETC2 RGB8A1, BC2/BC3/BC7 -> ETC2 RGBA8). `auto`: every format where the driver stores BC decompressed or has none (PanVK, stock Mali), into EAC/ETC2 formats it keeps as blocks; `off`; `all`, `eac` (BC4/BC5), `etc2` (BC1/BC2/BC3/BC7) or a list (`bc1,bc5`) force it on any driver that samples EAC/ETC2 (the Adreno check) | [mali-bc-transcode-2026-12-08.md](research/mali-bc-transcode-2026-12-08.md) |
| `B4S_BDA_TABLE` | unset: placeholders unless `BB_DIRECT_MEMORY_ACCESS` shaders need them | `full`: the whole BDA page table and fault buffer (Poco X6: +~520 MiB) | [memory-footprint.md](research/memory-footprint.md) |
| `B4S_CORE_CLASS` | unset: by `cpu_capacity` when every CPU has one and they differ, else by clock | `freq`: the old clock rule (within 85 % of the fastest) | [thread-budget.md](research/thread-budget.md) §9 |
| `B4S_NARROW_PLACE`, `B4S_NARROW_OTHER` | 1; `bb:Copy*,bb:DrawPrep*,bb:DrawScan,JobThread,AudioOutThread,renderingSub` | with 1-2 fast cores: the frame threads on them, the named helpers on the others; `B4S_NARROW_PLACE=0` or `B4S_NARROW_OTHER=none` off | [thread-budget.md](research/thread-budget.md) §9 |
| `B4S_KEEP_MIDDLE` | 1 | with fewer than 3 fast cores and a middle cluster (Snapdragon 8 Gen 1): keep every core but the slowest cluster; `0`: the fast cores alone | [adpf.md](research/adpf.md), `runtime/b4s/thread_placement.c` |
| `B4S_ADPF` | 1 | the ADPF hint session (degrades to nothing on API 30-32 or a refusal); `0` off | [adpf.md](research/adpf.md) |
| `B4S_ADPF_THREADS`, `B4S_ADPF_HELPERS` | `shadPS4:GpuComm,bb:VkRecorder*,main,rendering`; `bb:DrawPrep*,bb:DrawScan` (API 35+) | thread names per session (`name*` = prefix); `none`: no session | [adpf.md](research/adpf.md) |
| `B4S_ADPF_WORK`, `B4S_ADPF_LATE` | running + runnable; 60 | `cpu`: report running time only; the busy % above which a late frame reports its length (0 off) | [adpf.md](research/adpf.md) |
| `B4S_THERMAL_GOV` | on with an Adreno 6xx (KGSL chip `0x06…`), off elsewhere; the app always sets `1` or `0` from launcher "Turunkan FPS saat HP panas" (Pengaturan › Performa), whose default is the same (on for an Adreno 600-699 by the GPU name) until the player touches it | `1`: the thermal governor, the frame cap stepped down whole refresh periods as the phone nears throttling (headroom forecast, or the big cores' clock limit without one; on an Adreno 6xx thermal status 3 counts as hot too), back up when cool; `0` (any value not starting with `1`): off. env.txt wins over the launcher. Until 1.1.1-dev14 the app only ever set `1`: on an Adreno 6xx the switch showed off and turning it off did nothing. Lines `governor: ...`, device.txt `thermal governor: ...` | [adpf.md](research/adpf.md) §5, [a6xx-13min-2026-12-08.md](research/a6xx-13min-2026-12-08.md) |
| `B4S_GOV_COOL_S` | 30 | seconds of cool forecast before the thermal governor (`B4S_THERMAL_GOV`, launcher "Turunkan FPS saat HP panas") steps back up | [adpf.md](research/adpf.md) §5 |
| `B4S_GOV_STEADY` | 1 | the thermal governor without flapping (gov_tick): hot from the big cores' clock limit (no headroom, HyperOS/MIUI) needs the limit at or under `B4S_GOV_CAP_HOT_MHZ` for half of a 10 s window in 2 of the last 3 windows (was one reading); a step down within 180 s of a step up doubles the cool period (`B4S_GOV_COOL_S` x2, up to x8; back to x1 after 10 minutes at the top). `0`: the 1.1.1 rules. The Poco X3 NFC went 30 -> 20 -> 30 13 times in 8 minutes; the host test with this: 3 | [fps-rata-2026-12-10.md](research/fps-rata-2026-12-10.md) §13 |
| `B4S_GOV_MIN_FPS` | 20 (25 until 1.1.1) | the thermal governor's floor. Its steps are whole numbers of refresh periods from the lock down to it (120 Hz: 60, 40, 30, 24, 20), one per hot step, back up one per cool period | [fps-lock-2026-12-09.md](research/fps-lock-2026-12-09.md) |
| `B4S_PANEL_HZ` | set by the app: the panel mode it asked for (or the display's rate now) | the refresh the governor's steps use until the display reports its own (`VK_GOOGLE_display_timing`, the Choreographer) | [fps-lock-2026-12-09.md](research/fps-lock-2026-12-09.md) |
| `B4S_FPS_AUTO` | 0; the app sets `1` for "Otomatis (maks 30/60)" (launcher Batas FPS, in-game menu) | `1`: "Otomatis (paling rata)". The cap moves along the panel's even rates from the lock (the ceiling) down to `B4S_FPS_AUTO_MIN`: the mode with the most of them (120 Hz: 60/40/30/24/20; 60 Hz: 60/30/20; 90 Hz: 45/30), the surface asked for that mode at the start. Down at once when 10 battle s do not hold a rate (over 40 % of frames shown a refresh or more late, or the median under it), or after 60 battle s with over 8 % late; up one rate only at a loading screen after 60 clean battle s (2 % late or less), 120 s since the last step and the rate's back-off (3 min, doubled per failed try, at most 24 min). Battle = 300 draws a frame or more in the game's 60 fps mode; loading = 3 s under 120. Measures at the thermal governor's cap too (steps under it). Off with `B4S_FPS30` and frame generation. env.txt `0`/`1` wins over the launcher. Lines `fps auto: ...`. Until 1.1.1-dev11 it only stepped a 60 lock to 40/45/30 and back at loading screens. Since 2026-12-11 a mode the display does not run 5 s after the surface asked for it (the display's own refresh) is refused for the session: its rungs that the refresh kept does not divide are skipped both ways (a MIUI 60 Hz panel: 30 -> 20 and 20 -> 30, no 24), line `... the system did not grant it ...` | [fps-rata-2026-12-10.md](research/fps-rata-2026-12-10.md), [fps-auto-2026-12-10.md](research/fps-auto-2026-12-10.md) |
| `B4S_FPS_AUTO_MIN` | 20 | the Otomatis ladder's lowest rate (15-60). 20 is 3 game frames an update in battle, far under `B4S_DELTA_LIMIT`'s 6: game speed 100 % | [fps-rata-2026-12-10.md](research/fps-rata-2026-12-10.md) |
| `B4S_PANEL_MODES` | set by the app: the panel's refresh rates (`60,90,120`) | the modes Otomatis (`B4S_FPS_AUTO`) builds its ladder from; without it only the display's refresh now | [fps-rata-2026-12-10.md](research/fps-rata-2026-12-10.md) |
| `B4S_MEM_ADAPT` | 0 | `1`: the memory governor (idle textures, staging rings, spare residency chunk by memory level). **Under test** | [memory-adaptive.md](research/memory-adaptive.md) |
| `B4S_MEM_ADAPT_*` | as in the doc's §4 | period, thresholds per level (`_AVAIL_MB`, `_FAULTS`, `_SWAP_MBS`, `_PSI`, `_VK_SHARE`) and actions (`_IDLE_S`, `_KEEP_MB`, `_FLOOR_MB`) | [memory-adaptive.md](research/memory-adaptive.md) §4 |
| `B4S_MEM_PROFILE` | off | `low`: smaller stream ring, upload staging, kept staging, VMA blocks and residency where env.txt names none; `auto`: `low` with 8.5 GB or less. **Under test** | [memory-adaptive.md](research/memory-adaptive.md) §5 |
| `B4S_STREAM_MB`, `B4S_STAGING_PREWARM_MB`, `B4S_RESIDENCY_MB` | 128, 128, 64 | the stream ring (32-128), the upload staging made at start, the residency chunk (8-64) | [memory-footprint.md](research/memory-footprint.md) |
| `B4S_GC_IDLE_MB` | 0 | `<MiB>`: textures unused for `BB_GC_IDLE_SECONDS` are freed from that much device memory on | [memory-footprint.md](research/memory-footprint.md) |
| `B4S_MEM_STATS` | follows `BB_FRAME_STATS` | "Memory pressure", "CPU contention", "Reclaim" and "Memory split" lines | [battle-stutter.md](research/battle-stutter.md) |
| `B4S_CRIT_NICE`, `B4S_MEM_HEADROOM_MB` | unset, 0 | a nice value for the frame threads; reclaim forced during a load. Neither helped measurably | [battle-stutter.md](research/battle-stutter.md) |
| `B4S_PM4_STREAM_REUSE` | 0 | `1`: a stream copy is reused by later direct draws of the same submission (dev23 logs: 14.9 → 12.2 µs a draw). **Under test** | [cpu-per-draw-plan.md](research/cpu-per-draw-plan.md) |
| `B4S_STREAM_REUSE_SLOTS` | 256 | slots of the reuse memo, a power of two up to 8192 (larger tables hash better). **Under test** | [cpu-per-draw-plan.md](research/cpu-per-draw-plan.md) §3.1 |
| `B4S_CRUMB_EVERY` | 1 | GPU breadcrumbs around groups of N draws (1-1024); a hang report then names N candidates. **Under test** | [cpu-per-draw-plan.md](research/cpu-per-draw-plan.md) §3.2 |
| `B4S_CPU_STATS` | follows `BB_FRAME_STATS` | the "CPU per frame" line every 5 s (ms on a CPU and waiting per thread group, µs a draw, guest yields) | [cpu-per-draw-plan.md](research/cpu-per-draw-plan.md) §3.3 |
| `B4S_PM4_PREP_EARLY` | 0 | `1`: the mesh path's draw preparation for PM4 buffers | [gpu-thread-cost.md](research/gpu-thread-cost.md) |
| `B4S_THREAD_BUDGET` | 0 | `1`: roles by thread name, nice values, smaller pools on phones with 4 fast cores or fewer (`B4S_BUDGET_*` tune it) | [thread-budget.md](research/thread-budget.md) |
| `B4S_AUDIO_LEAN` | 0 | `1`: lean audio mixing (bit-exact on the host test) | [thread-budget.md](research/thread-budget.md) |
| `B4S_AUDIO_RESUME_FLUSH` | 1 | at the return from a background or in-game menu pause, drop the sound queued while the device was paused (each port keeps its normal ~95 ms); `0`: keep it (the old behaviour, ~450 ms late for the rest of the session). The resume's `Runtime: audio queued at the pause / at the return / kept` line shows both; host test `tools/bench/audio_resume_test.sh` | [audio-resume-delay-2026-12-11.md](research/audio-resume-delay-2026-12-11.md) |
| `B4S_AUDIO_LATENCY_GUARD`, `B4S_AUDIO_LATENCY_GUARD_MS` | 1 (pace + drop), 250 | the latency guard, from each port's lowest SDL + ring level of 1.5 s against its normal level (SDL target + prefill − one pull): the pace steers `sceAudioOutOutput`'s period by error / 2 s, at most ±3 %, nothing within ±10 ms (slips and clock drift, nothing dropped, also a fast device); an error over `_MS` (30-450) is dropped at once back to the level with a 256-frame crossfade (`Runtime: audio latency guard: ...`, what came before it included). `0`: neither, `pace` or `drop`: one half. The `Runtime: audio queue port N` line (once a minute per port: the range, how far the device fell behind the clock, the pace taken) stays either way. Host test `tools/bench/audio_resume_test.sh` (stall, slips, drift, fastdrift) | [audio-resume-delay-2026-12-11.md](research/audio-resume-delay-2026-12-11.md) §5 |
| `SDL_AUDIO_DEVICE_SAMPLE_FRAMES` | unset: SDL's 20 ms (960 frames) | SDL's own hint, read from the environment: AAudio's callback size. `480` halves the device's buffers and the feeder's SDL target (2176 → 1216 frames): ~40 ms less end to end. Not tried on a phone; an A/B for lower latency (watch underruns, "queue below a device pull" with `BB_AUDIO_STATS=1`, crackle) | [audio-resume-delay-2026-12-11.md](research/audio-resume-delay-2026-12-11.md) §5.5 |
| `B4S_PKG_INFLATE` | libdeflate (when built in) | `zlib`: the old inflate | [pkg-fast-read.md](research/pkg-fast-read.md) |
| `B4S_PKG_THREADS`, `B4S_PKG_THREADS_CORES`, `B4S_PKG_READAHEAD_KB` | 0, `little`, 0 | read-ahead into the RAM cache by a decode pool (0-4 threads; `little`, `big`, `any`) | [pkg-fast-read.md](research/pkg-fast-read.md) |
| `B4S_PKG_RAM_CACHE_MB` | 4 | the package reader's RAM cache (1-1024) | [pkg-fast-read.md](research/pkg-fast-read.md) |
| `B4S_PKG_DISK_CACHE`, `B4S_PKG_DISK_CACHE_MB` | unset (launcher "Cache data game", Mati) | a folder for decoded blocks and its size (2048 when only the folder is set) | [pkg-fast-read.md](research/pkg-fast-read.md) |
| `B4S_PKG_STATS`, `B4S_PKG_TRACE` | follows `BB_FRAME_STATS`; 0 | "pkgfs stats" and "pkgfs load" lines; a read trace for replay | [pkg-fast-read.md](research/pkg-fast-read.md) |
| `B4S_SPEED_SAMPLED` | 0 | `1`: the perf line also prints the old sampled game speed | [slow-motion.md](research/slow-motion.md) |
| `B4S_FRAMEGEN` | 0 (launcher) | `1`: frame generation through `libbloodframe.so` and the player's own `Lossless.dll` (`B4S_FRAMEGEN_*` tune it) | [frame-generation.md](research/frame-generation.md) |
| `B4S_UPSCALE` | unset: the blit (launcher "Penajam gambar" sets `gsr`) | `gsr`: Snapdragon GSR 1 instead of the presenter's blit | [present-gsr2-pacing.md](research/present-gsr2-pacing.md) |
| `B4S_PACE_VSYNC` | 0 | `1`: the 30 fps cap on whole refresh periods, Choreographer phase | [present-gsr2-pacing.md](research/present-gsr2-pacing.md) |
| `B4S_DISPLAY` | unset: the launcher's "Resolusi layar" (the game's size) | read by the app: `720`, `540`, `1080`, `screen`, `game` | [present-gsr2-pacing.md](research/present-gsr2-pacing.md) |
| `B4S_NDRAW_PREP_LANES`, `B4S_NDRAW_PREP_CORES`, `B4S_NDRAW_SLOT_CACHE`, `B4S_NDRAW_PHASES` | `auto`, `little`, 1, 0 | with `B4S_NDRAW_NATIVE=mesh`: prep lanes per buffer, the cores of the helpers (`any`), stored slot pipelines, the per-step breakdown | [ndraw-native-design.md](research/ndraw-native-design.md) |
| `BB_GPU_PROFILE` | unset | `2` (new): one timestamp per pass and a "by target set" block | [gpu-time.md](research/gpu-time.md) |
| `BB_TU_TRACE`, `BB_TBR_DISCARD` | 0, 0 | Turnip's render-pass trace into game.log; depth/stencil stores learned dead over 60 frames become DONT_CARE | [gpu-time.md](research/gpu-time.md) |
| `BB_TBR_UPLOAD_ONCE`, `BB_TBR_PREPASS` | 0, 0 (the Kentang preset: 1, and 1 on a Mali; set by the app) | `1`: arena pages a draw uploaded are not uploaded again in the same decoder window (the per-frame vertex buffer once, not once per sprite draw); an upload needed inside an open pass goes in front of the pass's begin instead of ending it | [mali-lowend-2026-12-08.md](research/mali-lowend-2026-12-08.md) |
| `B4S_PATCH_FILE` | unset: the launcher's patch file | a patch file path that replaces the launcher's (preset, shadow and cheat layers); `none`: no patches (e.g. `/sdcard/B4S/boot/patches-270p-shadow512-mobile-max-noshadow.bin`) | [mali-lowend-2026-12-08.md](research/mali-lowend-2026-12-08.md) |
| `B4S_ASYNC_SMALL` | unset: off | `depth`: a draw of 12 indices or fewer that is an effect in the 3D scene (depth-tested, no stencil, blending or writing depth, more than 4 indices, no rectangle list) goes without its pipeline while it compiles, like other geometry; full-screen passes still wait. Counted in `GPU: draws dropped` ("small depth-tested effects"). **Under test** | [compile-hitch-2026-12-10.md](research/compile-hitch-2026-12-10.md) |
| `B4S_SHADER_PREPARE` | unset: off | `1` (read by the app): the shader recipe from the player's own cache in `files/shaders` (`BB_SHADER_RECIPE`, `BB_GCN_SHADERS`, `BB_WARMUP_THREADS=4` when it exists; a new cache is filled from it at the start), refreshed in the background once the game has loaded its cache. **Under test** | [compile-hitch-2026-12-10.md](research/compile-hitch-2026-12-10.md) |
| `B4S_SELECT_MEMO` | unset: off (the Kentang preset: `1`, set by the app; `0` turns it off) | `1`: a draw without a prepared pipeline (every draw of the presets without draw-preparation workers and of 2-fast-core phones, ~25 % of Kualitas draws) takes its pipeline from a memo keyed on everything the selection reads (registers, programs, sharps, fetch shader, slot request); misses take the regular selection and fill it. `check`: every hit is also selected the regular way, which is drawn with, and differences are counted and logged. Line `Selection memo (B4S_SELECT_MEMO=...)` with `BB_FRAME_STATS=1`. **Under test** | [native-engine-2026-12-10.md](research/native-engine-2026-12-10.md) §6 |
| `B4S_SELECT_MEMO_NATIVE` | 1 | with `B4S_SELECT_MEMO`: `0` leaves nDraw native draws (`B4S_NDRAW_NATIVE`) to the regular selection (an A/B of the memo on native draws); the `Selection memo` line counts native draws apart (check differences, draws not asked) | [native-engine-2026-12-10.md](research/native-engine-2026-12-10.md) §9.2 |
| `B4S_NDRAW_MALI` | 0 | `1`: `B4S_NDRAW_NATIVE`'s native modes (1, m2, mesh) engage on an Arm Mali GPU too (a test). Without it they stay off there, with one log line: on a Mali-G57 with PanVK `=mesh` ran 30 % slower with more visual errors | [native-engine-2026-12-10.md](research/native-engine-2026-12-10.md) §10.2 |
| `B4S_NDRAW_NO_WORKERS` | 0 | `1`: `B4S_NDRAW_NATIVE`'s native modes engage without draw-preparation workers too (a test). Without it they stay off where DrawPreparation starts no workers (`BB_PREP_WORKERS=0`: the Ringan presets, phones with two fast cores), with one log line: a POCO X3 NFC gave 17.2 against 20.0 fps with `=mesh` there | [native-engine-2026-12-10.md](research/native-engine-2026-12-10.md) §11.2 |
| `B4S_SLOT_CB_CHECK` | 1 | `0`: slot-layout stages (`B4S_NDRAW_NATIVE=m2/mesh`) translated without the shader's own constant-buffer bounds check (an A/B of its GPU cost; reads past a bound range are then the driver's, zero with robustness2); shader cache folder suffix `-ncb` | [native-engine-2026-12-10.md](research/native-engine-2026-12-10.md) §10.3 |

## 9. The static recompiler

Regenerating `librecomp.so` needs your own game binary (the v1.02 `eboot.bin`, or `boot-linked.bin` for the
linked modules). The lifter's C output and the module are derived from the game: keep them in `build/recomp/` or
outside the repository, never commit them. The release asset is `recomp-all6c`. The APKs since Super Ringan bundle
the newer module all6c-sr (71 variants, with the menu-size and 360p variants), which is not a release asset yet.

| Tool | What |
|---|---|
| `tools/recomp/census.py [eboot.bin]` | counts what a lifter must handle (instruction mix, branches, jump tables); prints numbers only |
| `tools/recomp/lifter/lift.py --eboot eboot.bin [--image boot-linked.bin] --funcs all --out build/recomp/all` | x86-64 → C following `runtime/recomp/include/b4s_recomp.h` ([lifter README](../tools/recomp/lifter/README.md)) |
| `tools/recomp/build_module.sh <dir> [out.so]` | compiles the lifter's C output with the NDK into the module the runtime loads (`B4S_RECOMP=<module>`). `MARCH=armv8.2-a+rcpc`: the TSO loads as LDAPR instead of LDAR; such a module exports `b4s_recomp_needs_lrcpc`, and the launcher and the bridge refuse it on a CPU without LRCPC (Exynos 9820/9825/990; [rcpc-2026-12-10.md](research/rcpc-2026-12-10.md)). `MARCH=armv8-a`: the ARMv8.0 build |
| `tools/recomp/difftest/` | runs each original function natively on an x86-64 Linux host and its C translation on the same inputs, and compares registers, flags, vector state and memory ([difftest README](../tools/recomp/difftest/README.md)) |
| `tools/recomp/bridge_test/` | the runtime bridge's unit tests (x86-64 and arm64) |

Plan, census and status: [static-recomp-plan.md](research/static-recomp-plan.md),
[static-recomp-census.md](research/static-recomp-census.md), [recomp-bridge.md](research/recomp-bridge.md),
[static-recomp-progress.md](research/static-recomp-progress.md) (Indonesian).

## 10. Key documents

| Document | What |
|---|---|
| [PLAN.md](PLAN.md) | the port plan and its phases (moved from the repository root on 2026-12-11) |
| [CHANGELOG.md](../CHANGELOG.md), [release/CHECKLIST.md](release/CHECKLIST.md) | what changed per release; the steps to cut one |
| [NOTICE.md](../NOTICE.md) | credits and licenses (bundled in the APK) |
| [research/poco-runs-2026-12-07.md](research/poco-runs-2026-12-07.md) | every measured run behind the README's status table |
| [research/performance-plan.md](research/performance-plan.md) | the performance-first plan: presets, GPU time, memory, CPU, heat, device coverage |
| [research/savedata-backup-import.md](research/savedata-backup-import.md) | save data: where it is, backup, import formats, reset |
| [research/memory-adaptive.md](research/memory-adaptive.md), [research/cpu-per-draw-plan.md](research/cpu-per-draw-plan.md), [research/adpf.md](research/adpf.md) | the memory governor and profile; CPU per draw; ADPF and the thermal governor |
| [docs/phone-test-plan.md](phone-test-plan.md) | the phone test plan and checklists |
| [research/static-recomp-progress.md](research/static-recomp-progress.md) | the current state, measurements and next steps (Indonesian) |
| [research/ndraw-native-design.md](research/ndraw-native-design.md) | nDraw design, milestones, results (§19: stage 2 and the 2026-12-06 phone runs) |
| [research/ndraw-native-feasibility.md](research/ndraw-native-feasibility.md) | why a native front end, frame structure, measurements |
| [research/native-engine-2026-12-10.md](research/native-engine-2026-12-10.md) | the native renderer: the shadPS4 per-frame path audited, the target, milestones N1-N9, milestone 1 (`B4S_SELECT_MEMO`) |
| [research/pm4-cpu-path.md](research/pm4-cpu-path.md) | the GPU command thread's CPU cost |
| [research/phase3-renderer.md](research/phase3-renderer.md), [research/adreno-tbr-audit.md](research/adreno-tbr-audit.md) | the renderer on Android; render passes on a tiled GPU |
| [research/turnip-gen8-sparse-2026-12-10.md](research/turnip-gen8-sparse-2026-12-10.md) | Turnip on an Adreno 8xx: device losses with sparse binding, dense arenas by default (`B4S_NO_SPARSE`), cost, test plan |
| [research/gamepad-otg-2026-12-10.md](research/gamepad-otg-2026-12-10.md) | USB/OTG gamepads: why generic pads did not work (no SDL mapping), B4S's mappings (`B4S_PAD_AUTOMAP`), the connect log lines, a Java event bridge compared, test plan |
| [research/phase5-app.md](research/phase5-app.md), [research/launcher-pkg.md](research/launcher-pkg.md), [research/boot-on-device.md](research/boot-on-device.md) | the app, the .pkg launcher, boot files on the phone |
| [research/mixed-source-2026-12-11.md](research/mixed-source-2026-12-11.md) | a .pkg with an extracted folder (base folder + update .pkg, base .pkg + update folder): the layered read, index version 2, the launcher's choices, tests |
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
