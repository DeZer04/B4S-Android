# B4S-Android — Sengoku Basara 4 Sumeragi Android Port Plan

Draft, updated 2026-11-30; status line updated 2026-12-07.

**Status 2026-12-07 (release 0.1.4):**
- **Playable on phones.** The game's code runs as arm64 code recompiled ahead of time (`librecomp.so`, the
  hybrid of Phase 6). FEXCore runs what the module leaves out.
- **Launcher.** It reads the player's `.pkg` files and builds the boot files on the phone.
- **GPUs.** Adreno 6xx/7xx run the bundled Turnip; Mali phones run a custom PanVK driver.
- **Current work:** Phase 6 (performance per phone class:
  [docs/research/performance-plan.md](research/performance-plan.md)) and Phase 7 (tester builds since 0.1.0
  on 2026-12-02).
- **Where the current state is.** The phase checklists below are kept as first written. The current state is in
  [README.md](../README.md) and [CHANGELOG.md](../CHANGELOG.md).
- **License (2026-12-11).** The project as a whole is GPL-2.0-or-later ([LICENSE](../LICENSE)); the GPLv3 item
  under Phase 0 below was the plan before that.

- **Project:** `F:\basara_work\B4S-Android`
- **Base:** `krixsan/Basara-4-Sumeragi-Native-PC` @ `9fa72fd` (v2.1.2), cloned read-only at `F:\basara_work\Basara-4-Sumeragi-Native-PC`

## 1. Summary

- **What the PC port does:** it pre-links the game's x86-64 code (`eboot.bin` plus 7 PS4 system modules) into `out/boot-linked.bin`, loads it into memory and calls the entry point directly. About 580 HLE functions in `src/` and about 1,540 in `gpu/` stand in for PS4 system libraries. Rendering uses a shadPS4-based Vulkan 1.3 renderer.
- **Why Android is hard:** an ARM64 phone cannot run that x86-64 code. As of November 2026, no public Android project boots PS4 games: the shadPS4 Android forks either have no translator yet or run FEX inside a Debian userland.
- **Recommended approach:** embed **FEXCore**, the x86-64→ARM64 JIT from FEX-Emu (MIT license), inside the app as the guest CPU. The HLE runtime and the renderer stay native ARM64 code. Reuse the **B2HWii-Android** app shell and tooling.
- **Go/no-go gate** at the end of Phase 1: FEX runs the game's real code on a phone and calls into HLE functions.

## 2. Key decision: how to run the game's x86-64 code

| Option | How it works | Pros | Cons |
|---|---|---|---|
| **A. Embed FEXCore (recommended)** | Translates guest code with a JIT at runtime. HLE and renderer stay native ARM64 | FEX already implements x86-64 + AVX semantics. No game code ships in the APK. Guest address = host address, so the runtime's structure barely changes | Nobody has published a FEXCore build for the Android NDK yet. The JIT causes first-run stutter (FEX has a disk code cache for this). Emulating x86's stricter memory ordering (TSO) costs speed |
| B. Static recompilation (the B2HWii method) | Add an x86-64 frontend to the translator: x86-64 → C++ → ARM64 | Your team already works this way. Best performance | x86-64/SSE/AVX semantics written from scratch for about 30 MB of code (eboot + libc + Fiber + Ngs2 + Ajm). Indirect jumps, C++ exceptions and fibers need special handling. Translated game code ends up in the APK, which `B2HWii-Android/docs/architecture.md` warns against |
| C. Run a Linux FEX inside a Debian userland (zgj3880888's approach) | proot/chroot runs a Linux build of the runtime | Quickest to try | Heavy and fragile, two layers deep, no proper in-app integration |

**How far FEX is proven:**
- **Proven:** FEX is open source, funded by Valve, and has monthly releases (FEX 2610 in October 2026). Valve ships it in the Steam Frame (Snapdragon 8 Gen 3, SteamOS/Linux) to run x86 PC games, and quotes 10–20% overhead. That figure is Valve's own and not independently confirmed. FEX also runs embedded in Wine on ARM (its WoW64/ARM64EC mode), where x86 code and native ARM64 code share one process, which is the setup we need.
- **Not proven:** FEXCore embedded inside an Android app built with the NDK. Nobody has published that. Phase 1 exists to test exactly this.

**Fallback:** if Phase 1 fails (FEXCore won't build for bionic, or it's too slow), switch to B. B is still the PS4 version, so it keeps the PS4 HLE and the shadPS4 renderer.

**PS3 version considered and rejected for now (2026-11-24).** The full research is in `docs/research/ps3-agy-report-neon.md`. The facts that decided it:
- Capcom's specs: the PS3 version runs at 720p with a 60 fps target in 1P (30 fps in split-screen), and is about 18 GB. The PS4 version runs at 1080p/60 and needs 31 GB or more.
- Nothing carries over from the PC port. The PS3 version needs a PPU recompiler, an SPU/SPURS recompiler, LV2/cell HLE and an RSX renderer, all built new.
- MT Framework 2.x puts physics, animation, culling and audio on the SPUs. In RPCS3 this exact game hits BGM cut-outs, dialogue softlocks and RSX semaphore timeouts tied to SPU/audio sync.
- RPCS3 is GPL-2.0-only (verified in its README), so it can't be combined with the GPLv3 B2HWii code. Its RSX renderer can't be reused.
- `sp00nznet/ps3recomp` (MIT, active, verified) lifts PPU and SPU code and has HLE. It runs small games only, has no MT Framework title, and doesn't target Android.
- Revisit PS3 only if the PS4 version hits a hard wall on phones (RAM, the 39-bit address space, or no Turnip).

## 3. Test device: Poco X6 5G (minimum-spec benchmark)

Read over adb on 2026-11-22. The full Vulkan dump is in `docs/devices/poco-x6-vkjson.json`.

| Item | Value | What it means |
|---|---|---|
| SoC | Snapdragon 7s Gen 2 (SM7435 "parrot") | Low-end benchmark, below the comfortable target (Snapdragon 8 Gen 2+) |
| CPU | 4× Cortex-A78 @ 2.4 GHz + 4× Cortex-A55 @ 1.96 GHz | The big cores are well above PS4 Jaguar per core; the A55s are slow, so game threads must stay on the A78s |
| CPU features | `atomics`, `lrcpc`; no `lrcpc2`, no LSE2 | Has the basics FEX uses for memory-ordering emulation. Unaligned atomics will be slower |
| RAM | 12 GB (11 GiB visible, about 4.5 GiB free at idle) + 12 GB virtual RAM | The 6 GB guest backing is tight but possible. Watch the low-memory killer |
| Android | 16 (SDK 36), HyperOS 3.0 | |
| Page size | 4 KiB | The renderer's 4 KiB page tracking works here as is |
| Address space | **39-bit** (stack at `0x7ff6…`, user space ends at 512 GiB) | **Confirmed problem:** the PC port's ~1 TiB reservation won't fit. The Phase 0 address audit is now required |
| GPU | Adreno 710, Qualcomm driver V@0615.99 (July 2025) | |
| Vulkan (stock driver) | **1.1.128** (`android.hardware.vulkan.version` = 1.1). No `dynamic_rendering`, no `maintenance4/5`, no `extended_dynamic_state3` | **Blocker:** the renderer requires Vulkan 1.3, so it can't start on the stock driver. It needs Turnip (Mesa) through libadrenotools, or a large renderer backport |
| Vulkan extensions the renderer requires | `push_descriptor` ✅, `EXT_vertex_attribute_divisor` ✅, `EXT_robustness2` ✅, `android_surface` ✅ | Good, once Vulkan 1.3 is available |
| GPU features | geometry shaders ✅, tessellation ✅, `shaderFloat64` ❌, `multiViewport` ❌ | |
| Free storage | **3.9 GB** of 224 GB | Needs about 35 GB free for the game (~30 GB) plus DLC (~3 GB) |

**Suggestion:** if you can borrow a Snapdragon 8 Gen 2+ phone with a Vulkan 1.3 driver later, develop on it and keep the Poco X6 as the minimum-spec check. On the Poco X6 alone, it's harder to tell "too slow" from "broken".

## 4. What carries over

| Part | Reuse? | Work needed |
|---|---|---|
| HLE runtime `src/` (~15.6k lines) | Mostly | Start from the Linux `#else` branches (~680 lines, currently broken). About 13% is Windows-only |
| Renderer `gpu/` (~128k lines, shadPS4) | Mostly | Android surface, xbyak SRT walker, x86 intrinsics, `signal_context` ARM64, 4 KiB page assumptions (Phase 3) |
| `BBPROBE5` pre-link format + `scripts/link_modules.py` | Yes | `prepare.py`, `link_libc.py`, `content_profile.py`, `gen_import_names.py` and `isa_rewrite.py` are private upstream and not in the repo |
| ISA rewrite / `cpu_check` | Drop | FEX implements MOVBE/BMI1/LZCNT/AVX itself |
| fs→gs TCB rewrite + TEB slot hack | Replace | Set each guest thread's GS base in FEX's CPU state |
| Python launcher, `.bat` files, PyInstaller, Inno Setup | Drop | Replaced by the Android launcher |
| From **B2HWii-Android**: Launcher/Game activities (`GameActivity extends SDLActivity`, `:game` process), touch overlay + layout editor, SDL3 gamepad, AAudio backend, libadrenotools/Turnip loading, updater + beta gate, device profiles, logging, crash symbolization, `b-cycle`/`b-bench` tooling | Yes | Rename the package; replace the Wii-specific parts |

## 5. Phases

Sizes: S = days, M = a few weeks, L = a month or more.

### Phase 0 — Groundwork (S)

- [x] Project folder: `F:\basara_work\B4S-Android`. The upstream clone stays read-only.
- [x] Test device: Poco X6 5G read out over adb (section 3).
- [x] **Free about 35 GB on the Poco X6** for the game and DLC. Done on 2026-11-24: 45 GB free.
- [x] **Turnip on the Adreno 710 — PASSED 2026-11-24** (`docs/devices/poco-x6-turnip-test.md`).
  - Vauzi-17 v4.6 (Mesa 27) and K11MCH1 v26 R8 both report Vulkan 1.4 with dynamic rendering and every renderer hard requirement. Both create a device and run GPU work correctly.
  - Pick Vauzi-17 v4.6.
  - Still open: loading through libadrenotools inside the app, presentation, a real draw, and `shaderFloat64`, which no driver has.
- [ ] **Get the PC port building from the repo.** It doesn't build as-is. Missing: `scripts/prepare.py`, `link_libc.py`, `content_profile.py`, `gen_import_names.py`, `isa_rewrite.py`, `win_build.sh`, `tests/` and `tools/gpu_capabilities.c`. Ask krixsan for the scripts (section 7), or stub the targets that need them.
- [x] **Make the `out/` files — DONE 2026-11-25, with no firmware and none of the private scripts** (`docs/research/phase0-results.md`).
  - The launcher refuses without five PS4 firmware modules, so `tools/bbprobe/` now has open replacements for `prepare.py`, `link_libc.py` and `gen_import_names.py`. The repo's own `link_modules.py` links `libc.prx` + `libSceFios2.prx`.
  - The entry point matches upstream (`0x9c3c60`).
- [x] **Save the import map — DONE.** `basara_pc.exe --list-imports` gives 453 runtime + 87 native, **0 unresolved**. The static map is in `docs/research/import-map/`.
  - **No PS4 firmware is needed:** the game imports only Ngs2 directly, and the PC port has HLE for all 12 Ngs2 functions.
- [x] **Audit guest addresses — DONE, it fits.** A 3-minute run on PC put every guest mapping between 64 and 67 GiB, with no fixed high addresses, so it fits a 39-bit space easily. Use a window of about [32, 128) GiB.
  - The run covered boot and title only. Recheck during gameplay.
- [ ] *(Optional)* Build the PC port from source on Windows. The prebuilt v2.1.2 `basara_pc.exe` was enough for Phase 0.
- [ ] **License:** the shadPS4 code is GPL-2.0-or-later and B2HWii is GPLv3, so the combination ships as GPLv3 with source published.

### Phase 1 — CPU spike: FEXCore on Android (L) — GO/NO-GO

- [x] **Build FEXCore with NDK 28.2 — DONE 2026-11-25** (`tools/fex/build_fexcore.sh`, `patches/fex/`). It needed one CMake patch plus a compatibility header for `std::atomic_ref` and `getdents64`; FEX's own sources are unchanged.
  - **Never submit these patches upstream:** FEX's `CLAUDE.md` forbids AI-generated code in contributions.
- [x] **Hello world on the Poco X6 — PASSED 2026-11-25** (`docs/research/phase1-fexprobe.md`).
  - Passed: integer, SSE, **AVX-256**, a **guest→host HLE call through a `syscall` trap (≈20 ns per round trip)**, and **`fs:`-based TLS**.
  - Speed: an integer loop runs at 1.7–1.9× native time; AVX at ≈1.0×.
  - It ran in a plain adb-shell executable, so it didn't need a JNI app.
- [x] **Runtime + loader built for Android (2026-11-25), not yet run on the phone** (`runtime/`, see `runtime/README.md`).
  - The PC runtime (`pcport/`) compiles for arm64 with a POSIX compatibility layer and an Android logger.
  - The FEX backend (`b4s/cpu_fex.cpp`) provides per-thread guest state, HLE stubs through the `syscall` trap with a generic SysV→AAPCS64 trampoline, nested host→guest calls, separate guest stacks, and SIGBUS/SIGSEGV handling for JIT code.
  - The new loader (`b4s/loader.c`) reserves the [32, 128) GiB window first.
  - For the gate there's a headless GPU (72 imports) and a null SDL.
  - Output: `b4s_headless` links against Android system libraries only.
  - Run it with `tools/phone/push_game.sh` (~28 GB, once), then `tools/phone/run_gate.sh`.
- [x] FEX patch: **x18 kept out of FEX's register allocator** (`patches/fex/0002-android-reserve-x18.patch`). `fexprobe` still passes.
- [x] **GATE PART 1 PASSED on the Poco X6 (2026-11-25)** (raw logs `phase1-gate-poco-x6*.txt`, kept outside the repository).
  - Under FEX the game ran its libc/Fios2 module init, entered `0x9c3c60` and created its threads (readAsync, Storage, sSound, AudioOut, PtrUpdate).
  - It mapped guest memory at the same addresses as on PC and initialized SaveData, CommonDialog and audio.
  - It reached its **first `sceGnmSubmitAndFlipCommandBuffers` after 0.6 s**, with about 186k HLE calls.
  - The one fix needed: `is_valid_read_ptr` in `runtime_ngs2.inc` accepted every pointer on POSIX. It now probes with `process_vm_readv`.
- [x] **GATE PART 2 PASSED: CPU-side loop speed on the Poco X6 (2026-11-25)** (raw logs `phase1-fakegpu-*.txt`, kept outside the repository).
  - Setup: a fake GPU (`b4s/gpu_headless.c`) runs only the PM4 effects the CPU sees. That covers EOP/EOS/RELEASE_MEM labels, WRITE_DATA, DMA_DATA and indirect buffers, on the graphics ring and on compute queues. Packet writers fill their reserved space with NOPs.
  - **With the game's 60 FPS limiter:** a steady **59–60 fps** for 90 s.
  - **With the limiter bypassed (`--unlock-fps`):** median 237 fps, but **with the game data only partly copied**, so the game had less to do.
  - **Corrected measurement with the full game data (2026-11-25, raw logs `phase1-soak-*.txt` kept outside the repository):**
    - The game ran with no DLC declared (`tools/phone/content-nodlc.bin`). The release `content.bin` declares the developer's 56 DLC, and with those missing the game stutters more.
    - **Normal mode:** mean **59.2 fps**, median 59.8, minimum 43 over 2 min. Over a 5-minute run there was no slowdown, temperatures stayed at 45–57 °C and nothing throttled.
    - **Unlocked:** mean 124 fps, **median 96 fps**, minimum 52 over 2 min. CPU-side headroom is about **1.6× at the median**, not 4×.
    - The 0x30250 crash was a fake-GPU bug: `DMA_DATA` to a register (das/sas bits). It's fixed.
    - The phone caps the big cores at 1.9–2.4 GHz.
  - Caveats:
    - The scene was boot/title with no input, so it isn't a battle.
    - The game data was still being copied.
    - The real renderer will add its own CPU work: Vulkan command building and shader recompiling.
    - Runs were short, so there's no thermal throttling in these numbers.
  - **Conclusion:** FEX is not the bottleneck at this stage. The GPU/renderer (Phase 3) and heavy battle scenes come next.
- [ ] **Guest→host thunks:**
  - One x86 stub per import that exits FEX and calls the ARM64 HLE function.
  - Generic argument marshalling: SysV `rdi, rsi, rdx, rcx, r8, r9`, `xmm0-7` and stack arguments map to AAPCS64 `x0-x7` and `v0-v7`.
  - Write a small scanner that flags functions taking structs by value or returning large structs (SysV `rdi` vs AArch64 `x8`). Those get hand-written thunks.
- [ ] **Host→guest calls:** add `guest_call(fn, args)` and use it for module `DT_INIT`, the entry point, thread entry, `atexit`, `GuestCallback` and AvPlayer callbacks.
- [ ] Per-thread guest CPU state, with GS base = TCB.
- [ ] **Headless boot:** load `boot-linked.bin` on the phone, apply relocations, run module init and the entry point with the GPU stubbed out. Goal: reach the first GNM submit / VideoOut flip.
- **Gate:** pass if the game reaches its first frame submission headless and the title-screen loop runs at a speed that leaves room for rendering. Measure it on the Poco X6 and treat that as the worst case. Otherwise fall back to Option B.

### Phase 2 — Runtime port to Android (M)

- [ ] **Fix the Linux branches:** `probe.c` uses `log.h` only on `_WIN32`, `runtime_thread.c:529` calls `GetLastError()`, and `log.cpp` is Windows-only. Then build for bionic.
- [ ] **Memory:**
  - Use memfd backing. The bionic wrapper needs API 30, so reuse B2HWii's `api29_compat` shim or set minSdk 30.
  - Shrink the reservation to fit a 39-bit address space, and reserve it early, before SDL, Vulkan or ART take address space.
  - Keep every guest-visible object below 1 TiB (40-bit pointers).
- [ ] **Signals:** chain with FEX's own SIGSEGV handler, with GPU page-tracking faults handled first.
- [ ] **Threads:** pthreads. Replace the Windows priority/affinity heuristics with big-core placement (the 4× A78 on the Poco X6).
- [ ] **Files:** point the VFS at app paths. `runtime_file.c` assumes case-insensitive lookups, so add case folding wherever storage is case-sensitive.
- [ ] **Small pieces:** timers and sleep, RNG (`getrandom`), networking (BSD sockets, mostly the existing Linux branch), crash logs.
- [ ] **Remove** `isa_rewrite`/`isa_emulate`, `cpu_check`, `compat_win`, `crash_reporter` and the minidump code.

### Phase 3 — Renderer on Android (L)

Status 2026-11-25: the renderer builds for Android arm64 (`runtime/gpu/android.cmake`, static
`libbbgpu.a`) and runs on the Poco X6 under FEX with Turnip (Vauzi v4.6). The adb test binary
`b4s_gpu` (`tools/phone/run_gpu.sh`, `drive_gpu.sh`) renders headless and saves frames on request.
Reached and rendered correctly: Capcom logo, DLC-check dialog, title screen (with its movie
background), main menu, a 3D transition. See `docs/research/phase3-renderer.md`.

- [x] **Android surface:** `WindowSystemType::Android` + `VK_KHR_android_surface` (`shim/window.cpp`,
  `vk_platform.cpp`). Not exercised yet: the adb test is headless (`B4S_HEADLESS=1`: offscreen
  swapchain images, no SDL window, no ImGui overlay). The APK (Phase 5) uses the real surface.
- [x] **SRT walker:** a "fake Xbyak" records the walker as bytecode and `compat/srt_vm.cpp` interprets
  it; faulting guest loads return 0 (`srt_vm_loads.S`). arm64 pipeline caches get their own meta
  version; PC recipes stay loadable.
- [x] **x86 intrinsics:** `compat/x86intrin.h` + `b4s_gpu_compat.h` (`__rdtsc` from `cntvct`, `yield`).
- [x] **`common/signal_context.cpp`:** arm64 `GetRip` (pc) and `IsWriteError` (ESR from `ucontext`).
- [x] **Missing upstream files:** `vk_low_latency.h`, `vk_checkpoints.h` and `host_passes/aa_pass.h`
  are not in krixsan's repo (its `.gitignore`); `compat/video_core/` has minimal stand-ins
  (`vk_checkpoints.h` also counts draws for `B4S_GPU_STATS=1`).
- [x] **Driver loading for the adb test:** `B4S_VK_DRIVER=<HAL .so>` (`b4s/vk_driver.c`), no WSI.
- [ ] **Page tracking:** replace the hard-coded 4 KiB with the host page size (16 KiB-page devices).
- [x] **Drivers in the APK — built 2026-11-30, not run yet:** the bundled Vauzi Turnip through
  libadrenotools (`b4s/vk_driver.c`, `B4S_GPU_DRIVER` + `B4S_GPU_HOOK_DIR`), a second copy of the
  system loader so its WSI works. FSR stays off in the app (`BB_UPSCALER=none`: the FSR libraries call
  the system loader's prototypes directly). See `docs/research/phase5-app.md`.
- [ ] **Performance (GPU-bound on the Adreno 710):** at 1920x1080 internal: title ~25-35 fps,
  main menu ~10 fps, 3D transition ~7-8 fps (124 ms GPU/frame: 4 shadow cascades 2048² 17 ms,
  many full-screen 1080p passes). `BB_RENDER_RES=960x540`: title ~31, menu 14-26, 3D ~10-11 fps,
  so resolution alone is not enough: shadows, post-processing passes and per-pass overhead next
  (`BB_GPU_PROFILE=1` gives GPU ms per pass).
  - 2026-11-30, offline (not measured yet, `docs/phone-test-plan.md`): **shadow map size patch**
    (`make_patches.py --shadow-size 1024|512`: the shadow class's `mMapSize`, default 2048;
    `build/out/patches-540p-views-shadow{1024,512}.bin`) and **`B4S_FAST_COPY=1`** (guest copies
    without load-acquires; the copy helper was ~24 % of the Vulkan recorder thread in the battle
    profile). A/B binary `build/runtime-android/b4s_gpu_ab.stripped`, `tools/phone/bench_ab.sh`.
    Build option `B4S_RCPC` (acquire loads as LDAPR) prepared, off.
- [ ] **Stutter:** pipeline cache plus shader pre-compile (`recipe.zip`). FSR1 is already in the renderer.
- [ ] **Colour banding** in the title movie's clouds looks stronger than on PC: check precision of
  the NV12 path (RelaxedPrecision / fp16 on Turnip?).

### Phase 4 — Audio, video, input (M)

- [ ] **Audio output:** SDL3 already uses AAudio on Android. If there's latency or crackling, switch to B2HWii's direct AAudio backend.
  - 2026-11-30: the APK links real SDL3 (AAudio, OpenSL ES fallback) under the PC runtime's
    `runtime_audio.c`; SDL pauses it in the background. Not heard on a phone yet.
- [ ] **Audio decoding:** check in the import map which audio functions run as guest Ngs2/Ajm code and which run as HLE. Guest Ngs2 mixing under FEX may be expensive, and HLE alternatives already exist (`runtime_ngs2.inc`, LibAtrac9).
- [x] **Movies:** AvPlayer on NDK MediaExtractor + MediaCodec (hardware H.264 `c2.qti.avc.decoder`,
  72 fps for 1080p30 on the Poco X6; AAC), `runtime/gpu/compat/avplayer_android.cpp`. Needed early:
  the title screen's background is `op_01.mp4` and the game shows nothing until frames arrive (the
  PC port's bypass `BB_ENABLE_AVPLAYER=0` is black there too). Not done: seeking (`JumpToTime`).
- [ ] **Input:** SDL3 gamepads work as they are. Port the B2HWii touch overlay and map it to a virtual DualShock 4 in `runtime_pad.c`, including the touchpad button.
  - 2026-11-30, built, not run: the app's own on-screen DualShock 4 (`TouchControlsView`: sticks,
    d-pad, face buttons, shoulders, L3/R3, Options, Touchpad) through `runtime_pad_set_touch`; hidden
    while a gamepad is used; optional ○/× swap. No layout editor yet.

### Phase 5 — Android app (M)

Status 2026-11-30: **the APK builds** (`tools/app/build_apk.ps1`, `build/apk/b4s-0.1.0-android-arm64.apk`,
8.6 MB, debug-signed) but **has not run on a phone** (phone tests were on hold). Details and the list
of what is untested: `docs/research/phase5-app.md`; test order: `docs/phone-test-plan.md`.

Status 2026-12-07: **done for testers.**
- Since 0.1.0 (2026-12-02) the launcher reads the game from the player's `.pkg` files in place and links the boot
  files on the phone.
- It has graphics presets, suggested settings per GPU, a driver manager, Kirim Log, and save data backup, import
  and reset.
- Not done: the updater and the beta channel.

- [x] **App module — built, untested:** `app/` (`io.github.dezer04.b4s`), a lean app in the sibling
  ports' structure (AGP 8.13.1 / Gradle 9.1 offline, SDL3 3.4.4's Java glue, `:game` process):
  `LauncherActivity` (status, settings, Start, last log) and `GameActivity` (SDLActivity, libmain.so =
  loader + FEX + runtime + renderer + SDL3 + libadrenotools). Surface loss/recreation and pause at the
  flip while in the background (`gpu/shim/window.cpp`, `vk_swapchain.cpp`, `vk_presenter.cpp`).
- [ ] **Game import:**
  - The user copies the full PS4 folder to the phone: `eboot.bin`, `sce_module`, `sce_sys` and `nativePS4`, about 30 GB, plus about 3 GB of DLC.
  - They pick it through the file browser (`MANAGE_EXTERNAL_STORAGE`) or SAF, and the game reads it in place rather than copying 30 GB.
  - Check that it's `CUSA01159` v1.02 from `param.sfo`.
  - 2026-11-30: fixed folders for now (`/sdcard/B4S/CUSA01159`, PC-built files in `/sdcard/B4S/boot`),
    All files access, `param.sfo` check in the launcher. No folder picker yet.
- [ ] **On-device pre-link:**
  - Port `link_modules.py` to C++.
  - Write our own replacement for the private `prepare.py` (eboot/sprx → `BBPROBE2`).
  - Until both are done, the app imports the PC-generated `out/` files.
- [ ] **Remaining app features:** settings (render scale, FPS cap, GPU driver), DLC installer, saves folder, logs, updater and beta gate.

### Phase 6 — Performance & stability (L)

**Targets:** these are goals, and the real numbers come from the Phase 1 measurement.

| Phone class | Target |
|---|---|
| Poco X6 (Snapdragon 7s Gen 2, 12 GB) | **Locked 30 fps** at reduced resolution. 60 fps only in light scenes |
| Snapdragon 8 Gen 2 and newer | 60 fps |
| Below the Poco X6 (8 GB RAM or less, older Adreno 6xx, Helio) | Not supported. The guest alone needs several GB of RAM |

**Game speed:** the PC port removes the game's 60 fps limiter and runs at 144 fps without the game speeding up. So the game's timing follows real time, and 30 fps should play at normal speed, just less smoothly. Check this early in Phase 3.

**GPU work (the Adreno 710 is weaker than the PS4 GPU):**
- [ ] Render scale 0.5–0.75 with FSR1 (already in the PC renderer) or SGSR (from B2HWii).
- [ ] Game patches that lower shadows, fog/post-effects, particles and LOD distance, like B2HWii's "Disable Fog / Reduce Effects". Use the existing `patches.bin` mechanism.
- [ ] Tune the renderer for tile-based mobile GPUs. Avoid needless render-pass loads and stores, which cost a lot of bandwidth on Adreno.
- [ ] Anisotropic filtering and AA off on the Low profile.

**CPU work (FEX overhead):**
- [ ] FEX disk code cache, so translation happens once.
- [ ] Replace hot guest functions with native ARM64 versions by extending the PC port's host-override list (`runtime_is_host_override`): libc memory and string functions, math, and Ngs2 audio mixing.
- [ ] **Hybrid AOT:** profile the game, then precompile the hottest game functions to ARM64 ahead of time with the B2HWii-style recompiler; FEX handles the rest. This combines Options A and B where it pays off most.
- [ ] Main and render threads on the A78 big cores, workers on the A55s.
- [ ] Relax TSO memory ordering only in code regions proven safe.

**Stability and tuning:**
- [ ] Frame cap at 30 on the Low profile (stable 30 beats an unstable 40–50). Dynamic resolution.
- [ ] Thermal throttling: expect the Poco X6 to slow down after long sessions, so leave headroom.
- [ ] Device profiles. The Poco X6 is the "Low" profile.
- [ ] Long-session soak tests. The PC port hits a GPU device-lost after more than 2 hours.
- [ ] Reuse the benchmark and crash tools: `b-bench.sh`, `b-tombstone.py`, `b-sym.sh`.

### Phase 7 — Beta & release (S)

Status 2026-12-07:
- Tester builds since 0.1.0. GitHub pre-release `dev-0.1.3-dev18`; Pixeldrain builds 0.1.3 to 0.1.3-dev35.
- 0.1.4 is the next release ([docs/release/CHECKLIST.md](release/CHECKLIST.md)).
- The README's status table lists the phones tested so far.

- [ ] Closed beta on several phones, from the Poco X6 class up to flagships, with a tested-devices table in the README.
- [ ] Releases through the B2HWii flow: GitHub releases, the in-app updater and the beta channel.

## 6. Risks

| Risk | Impact | Mitigation |
|---|---|---|
| FEXCore can't be embedded with the NDK | Blocks Option A | Phase 1 gate, fall back to B |
| Translated code too slow | Unplayable | JIT cache, TSO tuning, native HLE for heavy audio, keep threads on big cores |
| 39-bit address space (confirmed on the Poco X6) | Guest memory doesn't fit | **Resolved at boot (2026-11-25):** the game uses 64–67 GiB, so a [32, 128) GiB window is enough. Recheck during gameplay |
| Poco X6 stock driver is Vulkan 1.1 | Renderer can't start on stock | **Mostly resolved:** Turnip gives Vulkan 1.4 with all requirements (tested 2026-11-24). Loading through libadrenotools in the app is still to confirm |
| Other mobile Vulkan gaps (geometry shaders on Mali, optional extensions) | Rendering bugs or crashes | Fallbacks for missing features; Adreno first |
| RAM: about 6 GB for the guest, plus JIT and renderer | Android kills the app | Shrink the direct-memory pool, test on the 12 GB Poco X6 |
| Pre-link scripts are private upstream | Can't build the boot image on the phone | **Resolved (2026-11-25):** open replacements are in `tools/bbprobe/` (Python). Port them to C++ for the app in Phase 5 |
| PS4 firmware modules (Ngs2/Ajm/Fiber/Ult/ulobjmgr) | Users would have to dump firmware | **Not needed:** all imports resolve with HLE. Check that HLE audio quality is acceptable |
| 30+ GB game data on the phone | Hard for users | Read in place, no copy |

## 7. Upstream scripts (krixsan)

krixsan owns the PC port repo. These scripts produce the pre-linked game files and are kept out of the public repo on purpose (`.gitignore`: "Keep 100% Private!"):

- `prepare.py`
- `link_libc.py`
- `content_profile.py`
- `gen_import_names.py`
- `isa_rewrite.py`

Options:

1. Ask krixsan through a GitHub issue or discussion to share them, or to collaborate on B4S-Android.
2. Generate the files on PC with the official launcher. This is enough for development.
3. Write our own replacement (needed later for on-device pre-linking anyway).

## 8. Open questions

1. Go with FEXCore (Option A) as the main approach?
2. Ask krixsan for the scripts, or go straight to option 2/3 in section 7?
3. Is a Snapdragon 8 Gen 2+ phone available later for development?
