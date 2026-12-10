# ThinLTO and PGO for libmain.so (2026-12-10, agent PGO, plan item M2-4)

**Status: infrastructure done and committed (main `df05f4d`); the libraries of the frozen libmain source (`b70597c`
+ the PGO commits, which change nothing outside B4S_PGO builds) are built; not run on any phone. ThinLTO alone is
ready for the A/B. The PGO profile needs the testers' runs (§4, §8); the use build then takes one command (§5).**

Marks: **[M]** measured, **[V]** verified here (build output, tool output), **[I]** inferred.

## 0. Summary

| | |
|---|---|
| ThinLTO libmain (v8.2, frozen `b70597c`) | sha256 `44e9f2ce21e8024c6744c6c8fa1818827a37db457f9972a662009cd355278afe`, 20,863,632 B stripped (base `21,253,696`, −390,064 B, −1.8 %) [V] |
| ThinLTO link | 28.4 s alone, peak 1.67 GB (lld); whole build peak 4.8 GB used of 23.5 GB, no swap [M] |
| ThinLTO + PGO link (synthetic profile) | 49.8 s alone, peak 2.0 GB [M] |
| PGO generate libmain | v8.2 `66bbacb5351aae49357bfdd04157ff0695548db16391cee331c0f591113013da` (28,904,312 B), v8.0 `2fb22d328bdd8caa779e10b1f06b637338d438dbfdd5831e592074e76a320032` (28,936,904 B) [V] |
| Instrumentation cost | +18–36 % on two hot loops of libmain (x86 host, single counters, no value profiling); atomic counters ×3.5–5.8 [M]; on a phone ~10–25 % slower where the CPU limits [I] |
| v8.0 profile into the v8.2 use build | yes: 15,080 of the v8.2 build's 15,081 records have the same name and hash in the v8.0 build; one merged profile serves both use builds (§5) [V] |
| Key matching across trees | works: a use build at another path built 8 of 15,081 functions without it (the same 8 comdat variants in every build) [V] |
| Stale profile (306d590 → b70597c) | 306d590 profile → b70597c: 18 more functions without it (pacing, pad, perf, flips), 2 more of the ~1000 hottest [V] |

## 0.1 The libraries (rn4qsla `~/ag/pgo`, copies in this worktree's `build/out-pgo/`, not in git)

Frozen source = `b70597c` (INPUTLAT, FPSRATA, RCPC merged) + this branch's PGO commits; `build_native_linux.sh`,
NDK r28c, android-30, c++_static, FEXCore shared with `~/ag/b4s-ps4`, under `flock -x ~/ag/b4s-ps4.buildlock`.
Each folder has `SHA256SUMS`, the hook libraries, `unstripped/libmain.so` and the build's logs and timings.

| Folder | What | libmain.so stripped | sha256 | unstripped sha256 |
|---|---|---:|---|---|
| `base/` | the A/B base (same sources as the others; the staged `bb778cd9` predates RCPC's libmain check) | 21,253,696 | `1f8309dcf0268743ecbe48cea1c87907acd427730d1e453245d74f8d0ce4be5b` | `fefc32a1…` |
| `thinlto/` | ThinLTO, no profile | 20,863,632 | `44e9f2ce21e8024c6744c6c8fa1818827a37db457f9972a662009cd355278afe` | `7aee8f51…` |
| `pgo-generate/` | instrumented, v8.2 (+ `pgo-roots.txt`) | 28,904,312 | `66bbacb5351aae49357bfdd04157ff0695548db16391cee331c0f591113013da` | `f16fe629…` |
| `pgo-generate-v80/` | instrumented, ARMv8.0 (+ `pgo-roots.txt`) | 28,936,904 | `2fb22d328bdd8caa779e10b1f06b637338d438dbfdd5831e592074e76a320032` | `2479f992…` |
| `old-306d590/base/` | the first base rebuild (306d590), = shipped `b91c5ac6` but for the build ID | 21,222,208 | `25cabc24…` | |

The test-only use builds made with synthetic profiles (§5: `use-cross`, `use-stale`, `use-mix80`, 23.3–23.4 MB) stay
on rn4qsla (`~/ag/pgo{,-use}/out-pgo/`): their counts are made up, **never ship them**.

**The `-pgo` APKs** (`build_apk.ps1 -Mode apk -Pgo <folder> ...`, the testers' versionCode, release key):

| APK | `-Pgo` | other libraries |
|---|---|---|
| normal + Lite, v8.2 (`-Edition both`) | `build/out-pgo/pgo-generate` of this worktree (libmain `66bbacb5`) | the staged `build/app-native` (librecomp `d0db3679`, hooks, bloodframe, a6xx Turnip) |
| ARMv8.0 (`-Cpu v80 -Edition both`) | `build/out-pgo/pgo-generate-v80` (libmain `2fb22d32`) | `-Armv80` = a folder with librecomp `7f01dce1` and the v8.0 hooks, e.g. `F:/basara_work/wt-jobcrash/build/jobcrash/armv80` (its libmain is replaced by `-Pgo`'s) |

Keep both `pgo-roots.txt` (they go into `build/pgo/roots/` for the merge) and the unstripped generate libraries (tombstones
of the tester builds).

## 1. What changed in the build

All build-time only (no environment switch), off by default; the normal build is unchanged: the base library built
from this branch differs from the shipped `b91c5ac6` (same sources) only in its 20-byte build ID [V].

- `runtime/CMakeLists.txt`
  - `B4S_THINLTO` (existed, off): `-flto=thin` on C/C++ plus lld's ThinLTO cache (`<build>/thinlto-cache`, pruned past
    4 GB / two weeks).
  - `B4S_PGO=off|generate|use` (new), `B4S_PGO_PROFILE=<.profdata>`, `B4S_PGO_UPDATE=single|atomic` (default single),
    `B4S_PGO_VALUE_PROFILE` (default off):
    - `generate`: `-fprofile-generate -fprofile-update=single`, `-mllvm -disable-vp=true`, the definition
      `B4S_PGO_GENERATE`, `b4s/pgo_dump.c` in `libmain.so`, and `--wrap=exit,--wrap=_exit,--wrap=_Exit` at its link.
    - `use`: `-fprofile-use=<file>` (+ `-disable-vp` as the generate build), the use pass's per-function warnings on
      (`-mllvm -pgo-warn-missing-function`, `-mllvm -no-pgo-warn-mismatch-comdat-weak=false`) for the match count,
      `-z keep-text-section-prefix` at the link (.text.hot / .text.unlikely grouped). **No**
      `-fsplit-machine-functions`: NDK r28c writes the split `.cold` parts an empty unwind entry (B2H aborted at its first
      C++ exception through one; Utage keeps it off, `MKW_SPLIT_FUNCTIONS`).
  - Both cover everything in `libmain.so` (the runtime, pcport, the renderer: shadPS4 video core + shader recompiler +
    sirit, Gnm/VideoOut, SDL3, miniz, FidelityFX, LibAtrac9, the loader). The folder's options are set aside while
    libadrenotools is read, so **libadrenotools and the four hook libraries get neither**: they run in the GPU driver's
    linker namespace without a profile runtime (instrumented they would not link with the NDK's `--no-undefined`).
    Verified: no `-flto` in their compile lines, and the ThinLTO build's hooks differ from the base build's only in
    the 20-byte build ID [V]. FEXCore stays prebuilt by its own script; `librecomp.so` is not touched.
- `runtime/b4s/pgo_dump.c` (new, generate builds only) and two `#ifdef B4S_PGO_GENERATE` lines in `b4s/app_android.c`
  (`SDL_main` starts the writer).
- `tools/app/build_native_linux.sh`: `LTO=thin`, `PGO=generate|use`, `PGO_PROFILE=`; each combination its own tree and
  output (`-thinlto`, `-pgogen`, `-pgouse`, `-thinlto-pgouse`, after `-armv80` for `CPU=v80`). No ccache in PGO builds
  (ccache's base_dir hands clang relative paths, which would put the build folder's place into the profile keys, and it
  does not see a new profile under the same name); use builds start from a fresh tree.
- App: `-Pb4sPgo=true` / `build_apk.ps1 -Pgo <folder>` (§3), the launcher's note, Kirim Log carries the counters.
- Tools: `tools/pgo/merge.sh` (+ `weights.txt`), `tools/phone/pgo_collect.sh`, `tools/pgo/ab_summary.py`,
  `tools/pgo/synth_profraw.py` (test only).

## 2. ThinLTO (task 1)

Built on rn4qsla (WSL, 16 threads, 23.5 GB), `~/ag/pgo`, from the frozen tree, `JOBS=12`, under the build lock [M]:

| | base | ThinLTO |
|---|---:|---:|
| libmain.so stripped | 21,253,696 | 20,863,632 |
| sha256 | `1f8309dcf0268743ecbe48cea1c87907acd427730d1e453245d74f8d0ce4be5b` | `44e9f2ce21e8024c6744c6c8fa1818827a37db457f9972a662009cd355278afe` |
| .text | 8,322,332 | 8,228,852 (−1.1 %) |
| exported symbols (`.dynsym`) | 12,645 | 11,248 |
| link alone (cold, no cache) | 0.46 s, 0.63 GB | 28.4 s, 1.67 GB |
| whole build (ccache warm for compiles) | 46 s | 68 s (184 s with every object compiled afresh) |

- RAM is no issue: the whole ThinLTO build peaked at 4.8 GB used on the host (sampled every 2 s), lld alone
  1.67 GB; no swap. lld's default backend jobs (one per core) are fine at this size.
- Exports: `JNI_OnLoad`, `SDL_main` and all 85 `Java_*` are there, as are the names the fps-auto doc checked
  (`bbgpu_draws_total`, `bbgpu_set_surface_frame_rate`, `b4s_perf_set_user_cap`) and the bridge's
  `--undefined` ones (`b4s_ndraw_init`, `b4s_diag_init`, `b4s_job_guard_init`). The ~1,400 fewer exports are inline
  functions and inline variables (linkonce_odr, e.g. `BbCpuStats::Start`, `BbSettings::FrameGenNames`) that ThinLTO
  may hide because every user has its own copy; nothing looks names up in libmain except SDLActivity (`SDL_main`,
  `JNI_OnLoad`, `Java_*`), librecomp needs only libc, the hooks import from libhook_impl [V].
- The assembly (`b4s/host_call.S`, `b4s/recomp_bridge.S`, `gpu/compat/srt_vm_loads.S`) is assembled as before and
  links; libadrenotools and the hooks link as before (§1) [V].
- Relinking from the same objects gives the same library (checked for every build here) [V].
- Without `B4S_HIDDEN_VISIBILITY`, ThinLTO cannot drop or internalize the ~11,000 exported functions; it still inlines
  across files. Hidden visibility + ThinLTO is the next step if this A/B pays (its own A/B: symbolization of
  tombstones changes).

## 3. The PGO tester build (owner's requirement 2026-12-10)

### 3.1 What it is

- The same app with the instrumented libmain: `build_apk.ps1 -Mode apk -Pgo <folder> [-Edition both] [-Cpu v80]
  -Version <installed version> -Code <installed versionCode> -Signing <release properties>`.
  - Gradle `-Pb4sPgo=true`: `BuildConfig.PGO`, versionName + `-pgo` after the edition's suffix (`1.1.1-pgo`,
    `1.1.1-lite-pgo`), the libraries from `build/app-native-pgo` (a copy of the staged ones, or of
    `build/app-native-armv80` with `-Cpu v80`, with `<folder>/libmain.so` over them). Output
    `build/apk/b4s-<version>-pgo-android-<abi>.apk` (b4slite-…).
  - Same package and key: it installs over the normal app, and the normal app goes back over it. Give it the versionCode
    of the release the testers have: Android refuses a lower code but takes an equal one, so the normal APK of the same
    code reinstalls over it without uninstalling (no data loss). The updater compares codes only, so it stays quiet.
- Launcher: a row at the top of Beranda's status block (B4S Lite: a note under its status line), tap for the details
  (`pgo_label`, `pgo_value`, `pgo_sub`, `pgo_sheet_body`, ID and EN): a profiling build, may run slower, Kirim Log carries
  a profile of B4S code, no personal data, no game data.
- The counters: `pgo_dump.c` writes `files/pgo/libmain-<date>-<time>-<pid>.profraw` (the app's private folder) every 30 s
  and at a clean exit, each time to a fresh `.tmp` then renamed (never in place: Utage's 9c08a59 bug), cumulative (the
  newest file of a session is the whole session); the newest 6 sessions are kept. Over adb (the owner's phone): the
  file `/sdcard/B4S/pgo/dump-now` asks for a write at once plus a copy into that folder, which adb can read for a
  release-signed app (`tools/phone/pgo_collect.sh dump`/`pull`).
- Kirim Log (`LogShare.makeZip`): the newest 4 sessions as `pgo/<maker>-<device>-<date>-<time>-<pid>.profraw` (zip
  deflate; ~0.5 MB per session [I]); `pgo/none.txt` when nothing was written yet.
- What the file holds: the profile runtime's header, one record per function of libmain (its name's MD5, the CFG hash,
  counter counts), the counters, and libmain's function names (compressed) [V, synth_profraw.py reads the same
  layout]. No personal data, no game data, nothing from the save, the game's files or the device.

### 3.2 The cost (task: keep the overhead low)

Measured on the x86 host with clang 18 on two hot pieces of libmain's code, one thread pinned, median of 5 runs [M]:

| | SRT walker, op list (GPU thread, per draw) | SRT walker, interpreter | Ngs2 graph mixer (sound) |
|---|---:|---:|---:|
| plain -O3 | 348.6 ns | 610.3 ns | 50.7 µs |
| **single counters, no value profiling (the tester build)** | **412.9 ns (+18 %)** | **828.4 ns (+36 %)** | **69.2 µs (+36 %)** |
| single, value profiling | 453.9 ns (+30 %) | 920.2 ns (+51 %) | 62.4 µs (+23 %) |
| atomic counters | 1219.2 ns (×3.5) | 3466.0 ns (×5.7) | 293.4 µs (×5.8) |
| atomic, value profiling | 1217.9 ns (×3.5) | 3443.5 ns (×5.6) | 297.5 µs (×5.9) |

- Atomic counters are out: every increment becomes a locked read-modify-write and loops lose counter promotion. On the
  ARMv8.0 build they would also go through outline atomics. Hence `B4S_PGO_UPDATE=single`: concurrent threads lose a few
  increments of shared counters, which PGO tolerates (relative hotness is what counts).
- Value profiling (indirect-call targets, memcpy sizes) is off: it calls into the runtime at every indirect call, and
  the hottest ones go through the Vulkan dispatch table into the driver, which indirect-call promotion cannot use
  anyway. The use build turns it off too (they must agree).
- Instrumenting fewer targets would not lower the cost: a counter costs only when its code runs, and the code that runs
  in battle (the GPU command thread, the recorder, the HLE, the sound) is the code to profile. FidelityFX, miniz and ImGui
  cost nothing unless used.
- What to expect on a phone [I]: libmain's own threads ~20–35 % more CPU time; the recompiled game code (librecomp), FEX,
  the GPU driver and the GPU are not instrumented. Where the GPU limits (Adreno 610/618 at 540p, PowerVR) fps should
  barely move; where libmain's GPU command thread limits (Poco X6 battle at ~30) expect ~10–25 % lower fps. All the
  planned phones stay playable at their usual preset; a tester whose battle drops below ~20 can take the next lighter
  preset for the profiling session (the profile is about which code runs, not how fast).
- Size: the instrumented library is ~7.65 MB (+36 %) larger (counters and names); its .profraw ~2.84 MB (15,081
  functions, 196,511 counters, 302 KB of compressed names) [V].

## 4. Collecting and merging

### 4.1 The flow

1. Freeze libmain's sources (§6), build the generate libraries (`PGO=generate`, and `CPU=v80 PGO=generate`), keep their
   `pgo-roots.txt`.
2. Build the `-pgo` APKs (normal, Lite, ARMv8.0), hand them to the testers with the text of §8.
3. Testers play, then Kirim Log. The owner's own phone: the same, or `tools/phone/pgo_collect.sh run` over adb (Osaka
   Ringan + Kualitas with combat, the menu, a story stage by hand; it asks the game for a write through
   `/sdcard/B4S/pgo/dump-now`, which also copies the file there for adb, then pulls).
4. `tools/pgo/merge.sh import <the zips or the folder they are filed in>` → `build/pgo/raw/<maker>-<device>/`.
5. Copy the generate builds' `pgo-roots.txt` into `build/pgo/roots/` (`v82.txt`, `v80.txt`), edit `tools/pgo/weights.txt`
   if a phone should count more, then `tools/pgo/merge.sh merge` → `build/pgo/libmain-<date>-<time>.profdata` and its
   `.coverage.txt`.
6. The use build (§5).

### 4.2 Weights

Every phone's sessions are summed, then each phone is scaled to the same total of counts (the sum of all its counters;
the phone with the smallest total gets 1000, the others less), times its weight from `weights.txt` (default 1). One tester who
plays an hour, a phone three times as fast, or three phones of one vendor do not outweigh a single weak phone. Integer
weights only (llvm-profdata's `--weighted-input`), so the scale is rounded.

### 4.3 Coverage

`merge.sh` prints, per phone and for the merged profile: functions in the profile, functions run (a counter above 0),
the sum of the counters, and probes of GPU-specific paths (functions run / functions matching): `bc-transcode` (BC → ETC2/EAC,
Mali/Xclipse/PowerVR without BC), `mali` (kbase import hook, Mali surface, dense buffer arenas), `a6xx` (A6xxSkipDraw),
`no-robustness2` (null descriptor stand-ins), `frag-subgroup`. Every function of the generate build is in the profile;
one that no phone ran has zero counts and the use build compiles it as cold (optimized for size, in .text.unlikely, not
inlined into its callers). So a vendor's path is optimized only if a phone of that vendor played: hence the tester mix
(PowerVR, Mali-G57, Adreno 610/618/710), and the coverage table to check it before the use build.
There is no PowerVR-specific code in libmain: PowerVR runs the generic paths plus BC transcoding where its driver lacks
BC.

### 4.4 Profile storage

Outside git: the merged .profdata is ~4 MB, binary, and stale at the next libmain change. Keep it with the
release's files (or as a release asset next to the module), named after the libmain commit it was made from. It holds
no game data (function names of our code and counts).

## 5. The use build and the match rate

```
LTO=thin PGO=use PGO_PROFILE=build/pgo/libmain-<date>.profdata \
  WS=... B4S=... bash tools/app/build_native_linux.sh            # CPU=v80 for the ARMv8.0 one
```

The script turns the profile's tokens into this tree's paths, builds a fresh tree without ccache and ends with:
`profile match: N functions in the profile; built without it: X changed since the profile (hash mismatch), Y not in it;
of its 1000 hottest, Z built without it` (lists in `app-build-*.log.{changed,missing,hot}.txt`).

Checked with synthetic profiles (`synth_profraw.py`: every function of an instrumented build, made-up counts):

| Profile from | Use tree | Result |
|---|---|---|
| frozen v8.2 generate (`~/ag/pgo`) | frozen sources at another path (`~/ag/pgo-use`) | built in 210 s, link 49.8 s at 2.0 GB; **8 functions built without the profile**, 941 "not in it", 2 of the 999 hottest without it. The 8 are comdat functions (inline/template: `TextureCache::GetImage`, `UpdateImage`, `Scheduler::RetireChunk`, `BufferResource::GetSharp`, three `unordered_map` internals, a boost one) that some files compile to another CFG than the copy whose counters the profile kept; the 941 are functions the generate build's `--gc-sections` dropped as unused (SDL's `GENERIC_*` storage, sirit ops: dead code). This is the baseline of every use build [V] |
| 306d590 v8.2 generate | frozen (`b70597c`: INPUTLAT, FPSRATA, RCPC changes since) | 26 without it (the baseline 8 + 18 changed: `TrackFlips`, `Presenter::Present`, `SubmitFlipInternal`, `PresentThread`, `B4sPacing::*`, `pad_latch`, `pad_read_state`, `runtime_pad_report`, `monitor_main`, `b4s_perf_frame`, `b4s_recomp_bridge_init`, ...) and 45 new functions (input latency, fps auto); of the 998 hottest, 4 without it (2 beyond the baseline: `TrackFlips`, `runtime_pad_report`). The per-draw path (PM4, SRT walker, buffer/texture cache) is untouched by those merges [V] |
| frozen v8.0 generate | (key/hash sets compared) | key sets: 15,081 (v8.2) vs 15,083 (v8.0) records; 15,080 identical name+hash; 5 names with another hash (libdeflate's `dispatch_crc32`, a CPU-feature dispatch, and 4 comdat variants), 2 only in v8.0. A v8.0 ThinLTO use build with the merged v8.2 + v8.0 profile matched exactly like the v8.2 one (8 / 941 / 2 of 998) [V] |

Without the path tokens, the file-local functions (5,000 of 15,081 of the profile's keys carry a source path) would match
only in a tree at the same absolute path (Utage: 723 of 825 such keys missed).

## 6. Freshness (task 3)

- Order: merge everything that touches libmain (done: INPUTLAT, FPSRATA, RCPC → `b70597c`), freeze, generate APKs,
  testers, use build from the **same** commit. A use build of a later commit works (stale functions are compiled as
  without a profile, nothing breaks) but loses the benefit where code changed.
- What invalidates a function's counts: any change of its control flow (branches, loops, switch cases, calls that the
  pre-inliner takes in, select instructions, indirect calls) changes its CFG hash; a changed small callee changes its
  callers too (the PGO pre-inliner inlines before the hash). Renaming, moving a file, or a `static` function changing
  file changes the key. Constants and arithmetic alone keep the hash (the counts then just describe the old code).
- What invalidates everything: another NDK/clang version (profile format, pass pipeline), other optimization flags or
  defines in the use build than in the generate build (`-O`, `B4S_PGO_VALUE_PROFILE`). Not `-march`: the v8.0 and v8.2
  builds' keys match (§5).
- Not affected: Java, resources, librecomp, FEXCore, libadrenotools, shaders, docs.
- Check: the match line of the use build. Rule of thumb [I]: refresh the profile when more than ~2 % of the 1000 hottest
  functions are built without it, or when the GPU command thread's files (`liverpool.cpp`, `vk_rasterizer.cpp`,
  `buffer_cache.cpp`, `texture_cache.cpp`, `srt_vm.cpp`) changed in their hot paths.

## 7. Phone plan (owner, Poco X6)

1. **Collection** (once the testers' files are in, or with the owner's phone first): `-pgo` APK installed over the
   current one; Wireless debugging; `SERIAL=<ip:port> bash tools/phone/pgo_collect.sh run osaka-ringan osaka-kualitas
   menu story` (about 25 minutes with cooling), or play by hand and Kirim Log. Then reinstall the normal APK.
2. **A/B** after the use build: three APKs of the same Java and the same librecomp `d0db3679`, differing only in
   libmain: base (`1f8309dc…`, `build/out-pgo/base`, from the frozen tree; not the staged `bb778cd9`, which predates
   RCPC's libmain check), ThinLTO (`44e9f2ce…`, `build/out-pgo/thinlto`), ThinLTO+PGO (from §5). Same versionCode,
   reinstalled with `adb install -r` between arms.
   - Ringan and Kualitas, 4 runs per arm and preset, in ABC CBA order to spread the heat:
     `SERIAL=... COOL=38 bash tools/phone/battle_bench.sh pgoab-<arm>-<preset>-<n> 90 B4S_PRESET=<preset>`.
   - `python -I tools/pgo/ab_summary.py base="build/phone-logs/pgoab-base-ringan-*" lto="build/phone-logs/pgoab-lto-ringan-*"
     pgo="build/phone-logs/pgoab-pgo-ringan-*"` (and Kualitas): GPU thread µs/draw (Frame stats), the GPU command and
     renderer threads' CPU µs/draw (CPU per frame), cycles/draw (µs/draw × the big-core limit), fps median and p10.
   - **Pass:** µs/draw (and cycles/draw) −5 % or better and fps median not lower.

## 8. Tester text (Bahasa Indonesia, to paste)

> **Bantu bikin B4S lebih cepat: build PGO (± 15 menit)**
>
> Ini APK khusus "-pgo". Isinya sama dengan versi biasa, tapi libmain-nya menghitung bagian kode B4S mana yang paling
> sering jalan di HP kamu. Hitungan dari beberapa HP (PowerVR, Mali, Adreno 610/618/710) dipakai untuk menyusun versi
> biasa berikutnya supaya lebih cepat.
>
> 1. **Pasang** APK -pgo langsung di atas aplikasi yang sudah ada (jangan uninstall; simpanan dan pengaturan tetap aman).
>    HP Snapdragon 680 (OPPO CPH2631 dan sejenisnya) pakai file **armv8.0**. B4S Lite pakai file **b4slite-…-pgo**.
> 2. Di Beranda ada tulisan **"Build profil (PGO)"**: itu tandanya benar.
> 3. **Main seperti biasa**, dengan driver dan preset yang biasa kamu pakai:
>    - battle sekitar **10 menit** (Free Battle atau stage mana saja, sambil bertarung, bukan diam);
>    - lalu **satu stage cerita**, dan buka-buka **menu** sebentar.
>    Game bisa terasa sedikit lebih berat dari biasa (perkiraan 10–25 %); itu wajar karena sedang menghitung. Kalau
>    terlalu berat, turunkan satu tingkat preset.
> 4. Selesai main, **tunggu sekitar 30 detik** (data disimpan otomatis tiap 30 detik), lalu **keluar dari game**. Di
>    Beranda tekan **Kirim Log** dan kirim zip-nya seperti biasa.
> 5. Setelah terkirim, **pasang lagi APK biasa** (versi yang sama) di atasnya.
>
> Yang terkirim hanya angka hitungan dan nama fungsi kode B4S (folder `pgo` di dalam zip log). Tidak ada data pribadi,
> tidak ada data game, tidak ada simpanan.

## 9. Risks

- **Not run on a phone yet.** The writer, the Kirim Log entry and the launcher note are compile-checked (javac against
  android.jar 35, aapt2, `check_strings.py`) and the native side builds; the first PGO APK session should confirm the
  `PGO: counters written` lines in game.log and the `pgo/` entry in the zip.
- **Vendor paths compiled cold**: a function in the profile with zero counts is compiled cold (smaller, in
  .text.unlikely, not inlined). A path only one vendor runs is cold for everyone if no tester of that vendor played;
  hence the tester mix and the coverage table. Functions not in the profile at all (new since the profile) are compiled
  normally.
- **Counts from racing threads**: single counters lose some increments where threads share code; PGO only needs
  relative hotness [I].
- **ThinLTO hides ~1,400 linkonce_odr exports**: harmless as long as nothing looks them up by name (true today; a future
  `dlsym` into libmain would need the name kept or `B4S_HIDDEN_VISIBILITY`'s export list).
- **Stale profile**: see §6; the match line says how stale.
- **v8.0**: none seen for the keys (§5); the v8.0 use build is built from the same merged profile
  (`CPU=v80 LTO=thin PGO=use`). Its counts come mostly from v8.2 phones, which is fine: the code paths are the same.
- **Hot/cold layout**: `-z keep-text-section-prefix` groups .text.hot / .text.unlikely; no function splitting (B2H's
  unwind abort stays avoided).

## 10. Use build 2026-12-11 (agent PGOUSE)

**ThinLTO + PGO use libmain built from main `a02e62b` with the testers' merged profile (v8.2 and v8.0). It has not been
run on a phone. The A/B is §7.2, and the base arm there can be the gamepad build (same native sources, below).**

- **Profile:** `build/pgo/libmain-20261211-0251.profdata` on the main PC (not in git), sha256
  `4ea26d5cbaa39098254be4f02d147f20ff0bede680c3784981476dd4c84d8e44`. It is merged from the generate builds `66bbacb5`
  (v8.2) and `2fb22d32` (v8.0) of the frozen tree (§0.1), with the path tokens from `build/pgo/roots/`.
  - Five phones at weight 1: Xiaomi garnet (Poco X6, Adreno 710), samsung m1s (S26, Xclipse 960), Xiaomi citrine
    (PowerVR), Infinix X6882 (Mali-G57), Xiaomi surya (Poco X3 NFC, Adreno 618).
  - Coverage: 4,804 of 15,081 functions run. Probes: bc-transcode 15/20, mali 5/18, a6xx 1/1, no-robustness2 7/11,
    frag-subgroup 1/1 (`.coverage.txt` next to the profile).
- **Sources:** libmain's sources are the gamepad build's sources (v8.2 `113e33cf`, v8.0 `ed3d89d4`) [V].
  - In git there is no diff in `runtime/`, `patches/` or `third_party/` and no change to the build script between
    `1a8cac2` and `a02e62b`.
  - On rn4qsla, `runtime/`, `patches/` and `build_native_linux.sh` are identical file by file to `~/ag/gamepad/src`.
  - The shared `third_party/`, pcport, SDL and libadrenotools trees have no file newer than either build.
  - Since the profile's tree, six files changed: the gamepads (`runtime_pad.c`, `pad_automap.h`, `window.cpp`,
    `sdl_headless.c`) and Turnip Gen8 no-sparse (`vk_instance.cpp/.h`).
- **Build:** rn4qsla `~/ag/pgouse`, `LTO=thin PGO=use PGO_PROFILE=<the profile>`, `CPU=v80` for the second build.
  - Own `src/B4S-Android` (`git archive a02e62b runtime patches tools`). `third_party`, pcport, SDL and libadrenotools
    are shared read-only with `~/ag/b4s-ps4`, as in the generate builds.
  - NDK r28c, `JOBS=12`, run under the build lock (exclusive) and the measure lock (shared).

| | v8.2 | v8.0 |
|---|---|---|
| match line | `15081 functions in the profile; built without it: 13 changed since the profile (hash mismatch), 943 not in it; of its 999 hottest, 6 built without it` | the same (same 13 names) |
| whole build (fresh trees, FEXCore too) | 230 s, host peak 4.5 GB used, no swap | 224 s, 4.6 GB, no swap |
| link alone (cold, no ThinLTO cache) | 23.5 s, 1.66 GB (lld); the relink gives the same library | 24.5 s, 1.60 GB; the same |
| libmain.so stripped | 20,480,248 B (gamepad 21,263,488: −783,240, −3.7 %) | 20,511,224 B (gamepad 21,293,632: −782,408, −3.7 %) |
| sha256 | `fe0d280492129adb7aea361e7142c9d7227d12f4d795e395d7a495df28cc2b5f` | `fdf64e9878c359b0abec295545ca89335c29fa4b20409bf04d412493e2162a19` |
| unstripped sha256 | `7e410b4ad986a0aa97b3977d204eb1f2074e266046844f3a114eac8ff04ac28b` | `897311ac1efc9dfdb7c5aa0cbfa2667f9ef29ec99b0ba38781025eab99ae8767` |

- **The match [V]:**
  - 13 changed: §5's baseline of 8 comdat variants plus 5 from the gamepad and no-sparse changes (`Instance::CreateDevice`,
    `BufferCache::BufferCache` through `vk_instance.h`, `WindowSDL::PollEvents`, `current_gamepad`, `pad_event_watch`).
  - 943 not in the profile: the 941 dead functions plus 2 new ones (`joy_scan`, `runtime_pad_sdl_event`).
  - 6 of the 999 hottest built without the profile:
    - 3 are baseline comdat variants (`TextureCache::GetImage`, `UpdateImage`, `BufferResource::GetSharp`).
    - `snprintf` is the FORTIFY inline. It is file-local and is also in the baseline's missing list: its name without a
      path matches a missing copy in another file [I].
    - 2 are from the gamepad change (`WindowSDL::PollEvents`, `current_gamepad`). They are on the input path, not the
      per-draw path.
  - That is 0.6 %, under §6's 2 %, so no refresh is needed.
- **Not instrumented [V]:** 0 `__llvm_profile` symbols (unstripped symtab and dynsym), no `__llvm_prf_*` sections and
  no `pgo_dump`. For comparison, the generate build has 47 `__llvm_profile` symbols.
- **Loads like the gamepad build [V]:**
  - ELF64 AArch64 DYN, SONAME `libmain.so`, BIND_NOW, LOAD alignment 16 KB.
  - The same 11 NEEDED libraries (libandroid, liblog, libm, libvulkan, libmediandk, libz, libOpenSLES, libGLESv1_CM,
    libGLESv2, libdl, libc) and the same 626 imports.
  - Exports: 11,245 against the gamepad build's 12,644. The 1,402 missing ones are the linkonce_odr inline functions and
    variables that ThinLTO hides (§2). The only one that is not a `::` or template name is `vtable for VmaBlockMetadata`,
    which the ThinLTO-only `44e9f2ce` also lacks.
  - `SDL_main`, `JNI_OnLoad`, all 85 `Java_*` (the same set as the gamepad build) and the bridge/diagnostic names
    (`b4s_ndraw_init`, `b4s_diag_init`, `b4s_job_guard_init`, `bbgpu_draws_total`, `bbgpu_set_surface_frame_rate`,
    `b4s_perf_set_user_cap`) are all exported.
  - Layout (v8.2): `.text.hot` 528 KB and `.text.unlikely` 4.0 MB next to `.text` 3.1 MB.
- **v8.0, `tools/app/isa_scan.py` [V]:** 0 unknown. The classes and functions are the same as in the gamepad v8.0 build
  (and the verdict of armv80-2026-12-10.md §2):
  - LSE 33, all inside compiler-rt's `__aarch64_*` helpers. There is one more helper than in the gamepad build,
    `__aarch64_cas4_rel`. 2,982 helper call sites.
  - DotProd 8 (`adler32_arm_neon_dotprod`), SHA3 40 (`crc32_arm_pmullx12_crc_eor3`) and Crypto 294.
  - CRC32 133: the 4 extra instructions are in libdeflate's HWCAP-guarded `crc32_arm_crc_pmullcombine`.
  - MTE `stg` 1 (libunwind).
- **Hook libraries:** they differ from the gamepad build's only in the 20-byte build ID, so package only `libmain.so`
  from these folders.
- **Folders:** `build/out-pgouse/{arm64,armv80}` of the `pgouse` worktree (not in git). Each has `SHA256SUMS`,
  `unstripped/libmain.so`, the match lists (`pgo-{changed,missing,hot,hot-lost}.txt`), and the log, time and memory
  files.
