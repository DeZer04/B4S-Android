# B4S-Android Research Report & Architecture Review

> **Scope & conventions:** All factual claims about external projects below are cited with verified URLs. All engineering judgements, performance estimates, and critiques are explicitly marked as **(Opinion)**.

---

## 1. PS4 Emulators & Fan Ports on Android/ARM and Their GPU-to-Vulkan/GL Architectures

### Why Almost Every PS4 Emulator Decodes PM4 Instead of Hooking GNM/GNMX

On PS4, `libSceGnm` and `libSceGnmx` are statically compiled into each game's `eboot.bin`; only the thin submission/flip runtime (`libSceGnmDriver`, exposing `sceGnmSubmitCommandBuffers`, `sceGnmSubmitAndFlipCommandBuffers`, `sceGnmMapComputeQueue`, etc.) is a dynamically linked `.sprx` module ([GPCS4](https://github.com/Inori/GPCS4), [shadPS4](https://github.com/shadps4-emu/shadPS4)). Because games emit raw AMD GCN **PM4 packets** directly into Draw/Constant Command Buffers (DCB/CCB) before handing them to `libSceGnmDriver`, general-purpose PS4 emulators intercept `libSceGnmDriver` submissions, parse the PM4 stream, and recompile GCN shader bytecode to SPIR-V for Vulkan ([shadPS4](https://github.com/shadps4-emu/shadPS4), [GPCS4](https://github.com/Inori/GPCS4)).

### Project Survey

| Project | Platform / Status | What Runs | GPU-to-Host Approach |
| :--- | :--- | :--- | :--- |
| **[shadPS4](https://github.com/shadps4-emu/shadPS4)** | Windows/Linux/macOS; most active PS4 emulator | Major 3D commercial titles including *Bloodborne*, *Red Dead Redemption*, and *Sengoku Basara 4 Sumeragi* (with minor audio/cutscene issues depending on build) | `libSceGnmDriver` HLE + **PM4 command processor** (`GpuCommandProcessor`) + GCN→SPIR-V shader recompiler + Vulkan (`vk_rasterizer`, `buffer_cache`, `texture_cache`) |
| **[shadps4-arm64](https://github.com/zenithblue-oss/shadps4-arm64)** (Bachata S4 ecosystem) | Android 12+ / experimental iOS; active community fork | Homebrew, 2D titles, early/experimental 3D menus/intros on flagship Snapdragon + Turnip | shadPS4 core + **FEX-based x86-64→ARM64** translation + shadPS4 **PM4→Vulkan** backend |
| **[shandroidPS4](https://github.com/Tersonous/shandroidPS4)** & **onRps4-Android** | Early/experimental Android ports of shadPS4 | Proof-of-concept JNI integration / Box64 + Winlator-style X/Vortek/Turnip wrapper | shadPS4 **PM4→Vulkan** (Box64 CPU translation in `onRps4-Android`) |
| **[gow3_android](https://github.com/zFitness/gow3_android)** & **[Daedalus Fork](https://github.com/erickmendes22/gow3_android_daedalus_fork)** | Android ARM64 (Bionic); game-specific *God of War III Remastered* ports | Title-specific runtime with Turnip selector, custom resolution scaling, game patches targeting high-end Adreno (e.g. Adreno 830) | **FEXCore** guest x86-64 + native HLE + **shadPS4-derived PM4→Vulkan** renderer |
| **[tlou-remastered-android](https://github.com/erickmendes22/tlou-remastered-android)** | Android ARM64 (Bionic); game-specific *The Last of Us Remastered* (CUSA00552) port | Title-specific runtime; experimental/heavy on mobile hardware | Custom Bionic/FEX x86-64 runtime + reimplemented PS4 libs + **shadPS4-derived PM4→Vulkan** |
| **[basara4-native-pc](https://github.com/razzconnect/basara4-native-pc)** | Windows 10/11 x86-64; active fan port of ***Sengoku Basara 4 Sumeragi* (CUSA01159)** | Native x86-64 execution, unlocked FPS (120/144/240+), up to 4K + FSR 1 / RCAS, ATRAC9 audio | Native host x86-64 CPU (zero CPU JIT) + C/C++ PS4 system-contract HLE + **shadPS4-lineage GNM/PM4→Vulkan 1.3** |
| **[Kyty](https://github.com/InoriRus/Kyty)** (and derivatives like KytyPS5) | Windows/Linux x86-64; early PS4/PS5 emulator (largely superseded) | Samples, homebrew, simple 2D/3D titles | `libSceGnmDriver` HLE + **PM4/AGC packet decoder** + Vulkan |
| **[GPCS4](https://github.com/Inori/GPCS4)** | Windows x86-64 (AVX + Vulkan 1.3); early WIP | Early boot/2D/limited 3D | `libSceGnmDriver` HLE + **PM4 decoder** recovering GNM state + GCN→SPIR-V→Vulkan |
| **[fpPS4](https://github.com/red-prig/fpPS4)** ([fpps4.net](https://fpps4.net)) | Windows x86-64, Free Pascal; active compatibility tracker | Homebrew and many lightweight 2D / simple 3D commercial games ingame/playable | HLE of PS4 system modules (`libkernel`, `libSceGnmDriver`) + **PM4 command parsing** → Vulkan |
| **[psOff](https://github.com/SysRay/psOff_public)** | Windows x86-64 C++; public repo archived | Experimental/educational boot & simple titles | HLE system modules + **PM4→Vulkan** + GCN shader translation |
| **[Obliteration](https://github.com/obhq/obliteration)** ([obliteration.net](https://obliteration.net)) | Windows/Linux/macOS; Rust PS4 kernel rewrite + VMM (KVM/WHP/Hypervisor.framework) | Experimental firmware/kernel booting | Full hypervisor/kernel-level virtualization aiming to run real PS4 system software (not userland HLE) |
| **[RPCSX](https://github.com/RPCSX/rpcsx)** & **[rpcsx-ui-android](https://github.com/RPCSX/rpcsx-ui-android)** | Linux x86-64 PS4/PS5 core + Android UI (`libadrenotools` support; Android builds largely overlap with RPCS3-Android PS3 heritage) | Lightweight homebrew / 2D on PS4; commercial 3D PS4 titles not playable on Android | Modular OS/GPU translation (PS4 PM4→Vulkan on desktop; Android frontend mostly exercised with PS3 workloads) |
| **Spine** | Closed-source Linux x86-64 compatibility layer ("Wine for PS4") | Many 2D/indie and some 3D games on Linux x86-64 | Native x86-64 execution + syscall/`.prx` interception + **PM4→Vulkan** |
| **[bloodborne-recomp](https://github.com/bloodborne-native/bloodborne-recomp)** / **[Supermedo/bloodborne_pc](https://github.com/Supermedo/bloodborne_pc)** / **[PS4Recomp](https://github.com/wie-project/PS4Recomp)** | Static recompilation (x86-64 → C → native x86-64 or ARM64/Apple Silicon; `bbcpu` helper); experimental | Early areas of *Bloodborne* (CUSA03173 v1.09) bootable on PC/macOS ARM; `PS4Recomp` is an experimental AOT framework with `gcn-recompiler` + `spirv-cross` | Ahead-of-time CPU translation + custom runtime + GCN→SPIR-V/Metal graphics translation (still translating PS4 GPU commands/shaders rather than rewriting FromSoftware's engine) |
| **[OpenGNM](https://github.com/PS4-OpenGNM/opengnm)** | Open-source clean-room GNM library | Homebrew SDK target (not an emulator) | Useful public reference for GNM struct layouts and PM4 packet generation |

**Key takeaway:** Every working PS4 emulator and fan port on Android or PC today—including `razzconnect/basara4-native-pc`, `gow3_android`, `tlou-remastered-android`, and `shadps4-arm64`—reuses a **PM4→Vulkan** pipeline derived from or patterned after `shadPS4`. None of them has shipped an engine-level graphics backend replacement for a PS4 title.

---

## 2. Keeping Per-Draw CPU Cost Low on Phone CPUs

Your measured **~27 µs/draw** (~40,000–54,000 cycles on a 1.5–2.0 GHz Cortex-A78) is roughly **5–10× slower** than what mature Vulkan translators and mobile Switch emulators achieve. Here is how other projects drive per-draw CPU cost down:

### A. PS4 Emulation (`shadPS4`)
Recent optimization work in [`shadps4-emu/shadPS4`](https://github.com/shadps4-emu/shadPS4/pulls) directly targets the exact bottlenecks you measured:
- **Sparse arenas with buffer device address support** in `buffer_cache` (e.g., PR `#15696`) to cut allocation and guest-address lookup overhead ([shadPS4 PRs](https://github.com/shadps4-emu/shadPS4/pulls)).
- **Memory tracker rework & batched buffer uploads** (e.g., PRs `#13250`, `#15850`) to reduce per-draw CPU synchronization and upload cost ([shadPS4 PRs](https://github.com/shadps4-emu/shadPS4/pulls)).
- **Texture cache lookup pruning** (e.g., PR `#16408`, restricting page scanning to the first page in `FindImageFromRange`) and offloading texture unmaps onto the GPU thread ([shadPS4 PRs](https://github.com/shadps4-emu/shadPS4/pulls)).
- **Push descriptors (`VK_KHR_push_descriptor`)** and disk/memory `pipeline_cache` in `vk_rasterizer.cpp` to avoid per-draw `vkAllocateDescriptorSets` / descriptor-pool churn ([shadPS4](https://github.com/shadps4-emu/shadPS4)).

### B. Android Switch Emulators (Yuzu, Eden, Sudachi, Citron, Skyline/Strato)
Mobile Switch emulators share your exact constraint—translating a console's raw GPU command stream (Tegra X1 Maxwell pushbuffers) into Vulkan on thermally limited Cortex-A7x/X cores:
- **Macro HLE / Macro JIT:** Instead of interpreting Maxwell GPU microcode macros instruction-by-instruction on the CPU, Yuzu and its Android forks ([Eden](https://github.com/eden-emulator), [Sudachi](https://github.com/sudachi-emu/sudachi)) intercept known macro hashes and execute native C++ fast paths (or JIT-compiled macros), eliminating repetitive per-draw command parsing overhead.
- **Buffer Cache Rewrite (BCR) & Texture Cache Rewrite (TCR):** Yuzu's BCR/TCR replaced naive range searches with coarse page-aligned tracking and dirty-region caches to slash CPU stalls during high-draw-call combat. *(Note: Yuzu progress reports published FPS and frametime gains rather than isolated µs/draw numbers.)*
- **Push descriptors & descriptor set caching + push constants:** Eden/Yuzu rely on `VK_KHR_push_descriptor` (or hashed descriptor set caches) and Vulkan push constants for small, hot uniform data so per-draw constant updates don't churn pools or driver validation; note that Eden has still hit `vk_update_descriptor.cpp` *"Payload overflow, waiting for worker thread"* stalls under heavy draw pressure when descriptor ring buffers are undersized.
- **Decoupled command recording & state dirtying:** Evaluating state changes via global dirty bitmasks rather than rebuilding bindings on every draw, and pooling/reusing Vulkan command buffers across frames.
- **Native Code Execution (NCE) vs. Dynarmic:** On ARM64 Android, NCE runs Switch ARM64 guest code directly on the CPU so the CPU budget can go to the GPU thread—something unavailable to an x86-64 PS4 guest under FEX.

### C. D3D11→Vulkan on Android ([DXVK](https://github.com/doitsujin/dxvk) in Winlator / GameHub / Mobox)
DXVK is the gold standard for keeping per-draw CPU cost down into the **sub-microsecond to low single-digit microsecond** range on desktop CPUs (and roughly **2–5 µs/draw** on mobile ARM cores **(Opinion)**):
- **No guest-address lookup at all:** Because D3D11 passes typed handles (`ID3D11Buffer*`, `ID3D11ShaderResourceView*`, `ID3D11SamplerState*`), DXVK dereferences straight to host Vulkan objects—eliminating `buffer_cache` and `texture_cache` address-range searches entirely ([DXVK](https://github.com/doitsujin/dxvk)).
- **`DxvkCsThread` (Command Stream Thread):** The game thread packs lightweight command chunks (`DxvkCsChunk`) into a lock-free/low-contention queue consumed by a dedicated worker thread (`DxvkCsThread`) that performs Vulkan recording and `vkQueueSubmit` ([DXVK](https://github.com/doitsujin/dxvk)).
- **Persistent per-frame `DxvkDescriptorPool` + dynamic UBO offsets + update templates:** DXVK recycles descriptor pools per in-flight command list, uses `VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC` so frequent constant-buffer offset changes don't require rewriting descriptor sets, and leverages `vkUpdateDescriptorSetWithTemplate` where profitable ([DXVK](https://github.com/doitsujin/dxvk)).
- **Why DXVK stayed cautious on `VK_EXT_descriptor_buffer` / `VK_KHR_push_descriptor`:** In [`doitsujin/dxvk` issue #3069](https://github.com/doitsujin/dxvk/issues/3069), `doitsujin` documented that `vkGetDescriptorEXT` can carry significant per-descriptor overhead when buffer addresses change dynamically every draw, and `VK_KHR_push_descriptor` doesn't automatically win without pipeline-layout redesign—proving that **avoiding redundant updates** matters more than which Vulkan extension you use to push them.
- **Bind-skip & mid-frame flushing (mobile DXVK forks):** Android Winlator forks add redundant `vkCmdBindPipeline` / dynamic-state bind-skipping and mid-frame command-buffer flushes to prevent Adreno submission bubbles and driver hangs.
- **GPL / `DXVK-GPLAsync` & `DXVK_STATE_CACHE`:** Pre-compiling pipeline libraries avoids millisecond-scale pipeline compilation stalls during draws ([DXVK](https://github.com/doitsujin/dxvk)).

---

## 3. Handling Busy-Wait GPU Fences/Labels & What Breaks

### How Mature Emulators Handle Guest GPU Fences, Labels, and Spin-Loops

1. **Host blocking instead of guest spinning (OS/idle-skipping):**
   - **[Dolphin](https://github.com/dolphin-emu/dolphin)** uses **idle skipping** to detect tight guest polling loops and fast-forward/yield rather than burning 100% of a host core.
   - **[RPCS3](https://github.com/RPCS3/rpcs3)** intercepts Cell/RSX synchronization primitives and uses host sleep/wake primitives so PPU/SPU threads block cleanly instead of hammering spinlocks.
   - **Yuzu / Eden / Sudachi** intercept Tegra Host1x **syncpoints** and NVN fence waits, blocking the guest thread on a host condition variable / event signaled by the GPU thread.
2. **Decoupled / asynchronous GPU & "GPU Accuracy" tiers:**
   - Switch emulators (Yuzu, [Sudachi](https://github.com/sudachi-emu/sudachi), Eden) and [RPCS3](https://github.com/RPCS3/rpcs3) separate strict GPU-to-CPU sync (**High/Extreme**) from asynchronous/deferred fences and skipped/cached readbacks (**Normal** / **Fast**).
   - **[shadPS4](https://github.com/shadps4-emu/shadPS4)** implements `EventWriteEop` (`writeAtEndOfPipe`), `WaitRegMem`, and flip IRQ synchronization; it added configurable **`readbacks_mode`** (PR `#4085`, RFC `#4316`) because synchronous `BufferCache::ReadMemory` stalls destroy frame rates. Conversely, shadPS4 issue `#5038` (*Uncharted*) shows that if the GPU command processor lags too far behind due to shader compilation, `m_gfxEopTick` assertions or deadlocks fire when an older frame's EOP label hasn't landed in time ([shadPS4 PRs](https://github.com/shadps4-emu/shadPS4/pulls)).

### What Breaks When Signaling GPU Labels Early ("Fake" Fences)

You are **already** doing early/fake label writes (writing the label after decode + host copies rather than real GPU completion). Across Yuzu, RPCS3, and shadPS4, signaling fences/labels before true completion causes four well-known failure modes:

1. **Dynamic memory overwrite races (Use-After-Free / torn geometry):** Exactly what broke your 2-stage split. When a game sees its EOP label advance, it assumes the GPU is done reading that frame's inline constants, dynamic vertex/index ring buffers, or `CommandCache` memory, and immediately overwrites them for frame `N+1`. If the host has not yet copied those bytes into host-owned staging memory, the recording thread reads overwritten or freed memory.
2. **Stale GPU-to-CPU readbacks:** Occlusion queries, auto-exposure histograms, shadow/visibility readbacks, or GPU compute outputs read back on the CPU return previous-frame or zeroed data → popping objects, broken culling, wrong exposure, or soft-locks (e.g., triggers waiting on query counts).
3. **Frame-pacing drift & queue runaway:** Without back-pressure against actual swapchain/GPU completion (e.g., waiting on a host swapchain fence 1–2 frames deep), the CPU can queue frames faster than the GPU drains them, inflating input latency, exhausting Vulkan staging/descriptor pools, or triggering flip-queue deadlocks (as seen in shadPS4's EOP flip IRQ race fixes).
4. **Hazard / flickering / ghosting bugs:** Present/resolve ordering mismatches where a render target from frame `N` is reused as a texture or cleared before the host GPU finishes presenting or sampling it.

---

## 4. Engine-Level HLE Precedents & MT Framework Internals

### Precedents for Replacing a Console Graphics Backend Instead of Emulating the GPU

1. **[UnleashedRecomp](https://github.com/hedge-dev/UnleashedRecomp) (`XenonRecomp` + `XenosRecomp` + `Plume`) — Closest Architectural Precedent to Your `nDraw` Plan:**
   - Rather than decoding Xbox 360 Xenos PM4 ring buffers, `UnleashedRecomp` intercepts the game's Xbox 360 **Direct3D 9** API boundary via a synthetic `GuestDevice` dispatch table, translates those high-level D3D9 draw/state calls onto Darío's modern **Plume** HAL (Vulkan / D3D12), and uses **[XenosRecomp](https://github.com/hedge-dev/XenosRecomp)** to statically translate Xenos shader microcode into HLSL/SPIR-V ([UnleashedRecomp](https://github.com/hedge-dev/UnleashedRecomp), [XenonRecomp](https://github.com/hedge-dev/XenonRecomp)).
   - *Crucial contrast:* Other `XenonRecomp` ports (e.g. *Need for Speed: Most Wanted*, *Splatterhouse*, *Metal Gear Rising*) actually chose the **PM4 command-ring thread** route instead, specifically because hooking game/D3D layers is tightly coupled to one engine while PM4 decoding preserves hardware fidelity and avoids missing bespoke call sites.
2. **[N64Recomp](https://github.com/N64Recomp/N64Recomp) + [RT64](https://github.com/rt64/rt64) and [Ship of Harkinian](https://github.com/HarbourMasters/Shipwright) (`libultraship`):**
   - N64 games submit high-level microcode display lists (F3DEX2/RSP) rather than raw rasterizer register packets, so replacing the renderer at the display-list / `libultraship` boundary cleanly enables native Vulkan/D3D12, widescreen, high FPS, and even ray tracing ([RT64](https://github.com/rt64/rt64)).
3. **[OpenGOAL](https://github.com/open-goal/jak-project):**
   - Recompiles Naughty Dog's GOAL language natively and replaces the PS2 EE/VU/GS pipeline with a native OpenGL/Vulkan renderer—feasible because the project decompiled and owns the game's engine code.
4. **Native binary loaders with API-level HLE ([gtasa_vita](https://github.com/TheOfficialFloW/gtasa_vita) / [so_util](https://github.com/Rinnegatamante/so_util)):**
   - Loads unmodified Android ARMv7 `.so` binaries directly on PS Vita and hooks OpenGL ES + libc/POSIX imports to VitaGL (`vitaGL`). This works cleanly specifically because OpenGL ES is a **well-defined, self-contained dynamic C ABI**—unlike an internal, statically compiled C++ engine namespace like `nDraw`.

### Capcom MT Framework Internals & Community Documentation

Public Capcom presentations (e.g., CEDEC 2006/2007 and MT Framework 2.0's 2010 debut in *Lost Planet 2*) and reverse-engineering repositories confirm the architecture you see in `CUSA01159`:
- **Design philosophy:** "MT" stands for **Multi-Thread, Meta Tools, Multi-Target**. MT Framework 2.0 rewrote core subsystems for strong multi-threading across PS3/Xbox 360/PC and later scaled across DirectX 10/11, PS4 (GNM), 3DS, Vita, and **Nintendo Switch (NVN)**—e.g. *Monster Hunter Generations Ultimate*, *Dragon's Dogma*, *Resident Evil*, and *The Great Ace Attorney Chronicles* (which ships `.arc` containers and NVN-compiled SPK shader packages).
- **Reflection (`MtDTI`, `MtObject`, `MtProperty`) & runtime hooks:**
  - **[SharpPluginLoader](https://github.com/Fexty12573/SharpPluginLoader)** (for *Monster Hunter World*) exposes wrappers over `MtObject`, `MtDti` (Dynamic Type Information), `MtProperty`, and engine singletons.
  - **[MHW-ClassPropDump](https://github.com/Andoryuuta/MHW-ClassPropDump)** documents dumping full MT Framework DTI class hierarchies and property layouts.
  - **mhgu-forge** provides Rust bindings for MT Framework types in *Monster Hunter Generations Ultimate* on Switch.
- **Asset & format toolsets:**
  - **[PredatorCZ/RevilLib](https://github.com/PredatorCZ/RevilLib)**, **[RevilToolset](https://github.com/PredatorCZ/RevilToolset)**, **[RevilMax](https://github.com/PredatorCZ/RevilMax)** (Lukas Cone's C++ MT Framework / RE Engine format library).
  - **[gibbed/Gibbed.MT](https://github.com/gibbed/Gibbed.MT)** (archive/format unpacking).
  - **[FluffyQuack's ArcTool](https://fluffyquack.com)** (`.arc` extraction/repacking and texture/mesh conversion across RE5/RE6/DDDA/DMC4).
  - **[AsteriskAmpersand](https://github.com/AsteriskAmpersand)** (`.mod3` and Blender/pipeline tools for MHW).
- **No public `nDraw` Vulkan replacement exists:** Community tools extensively document `MtDTI` and asset formats (`.arc`, `.tex`, `.mod`, `.spk`), while low-level graphics internals (`nDraw`, `sRender`, `sShader2`, `rShaderPackage`, `CommandCache`, `CBufferSystem`, `ShadowMapCache`) remain largely undocumented in public GitHub repos.

---

## 5. Adreno 710 / Turnip GPU Optimizations & Fighting Thermal Throttling

### Adreno 710 Hardware Realities (Snapdragon 7s Gen 2)

This is one of the most important hardware facts for your project:
- **Compute / ALUs:** Adreno 710 has **256 ALUs**, rated at **~481 GFLOPS FP32 @ 940 MHz** on Snapdragon 7s Gen 2 (roughly **~26%** of the PS4's 1.84 TFLOPS Liverpool GPU).
- **Tiny GMEM (512 KiB):** Unlike flagship Adreno 7xx GPUs (1–2 MiB GMEM), **Adreno 710 has only 512 KiB of on-chip tile memory (GMEM)** ([Freedreno/Turnip a710 configs](https://docs.mesa3d.org/envvars.html)). On a 512 KiB GMEM budget:
  - A single 2048×2048 `R32G32F` VSM shadow target (8 bytes/pixel) + `D32F` depth (4 bytes/pixel) = 12 bytes/pixel → fits at most **~42K pixels per bin** (tiny tiles, e.g., ~256×160 or smaller depending on alignment), multiplying **binning-pass vertex/geometry replay cost** across dozens of bins!
  - Multi-render-target (MRT) G-buffers shrink bin dimensions even further, increasing vertex-shading/binning overhead or pushing Turnip to fall back to `sysmem`.

### Adreno / Turnip Tile-Based Rendering (TBR) Optimizations

Used by [PPSSPP](https://github.com/hrydgard/ppsspp), [Dolphin](https://github.com/dolphin-emu/dolphin), [Vita3K](https://github.com/Vita3K/Vita3K), Yuzu/Eden, and documented in the [Khronos Vulkan Render Passes guide](https://docs.vulkan.org/samples/latest/samples/performance/render_passes/README.html):
1. **Eliminate unnecessary GMEM unresolves/resolves (`LOAD_OP` / `STORE_OP`):**
   - Never use `VK_ATTACHMENT_LOAD_OP_LOAD` on an attachment that will be cleared or overwritten; use `LOAD_OP_CLEAR` or `LOAD_OP_DONT_CARE` to avoid pulling megabytes from LPDDR into GMEM ([Vulkan Render Passes](https://docs.vulkan.org/samples/latest/samples/performance/render_passes/README.html)).
   - Never use `VK_ATTACHMENT_STORE_OP_STORE` on depth/stencil or transient attachments that are not sampled in a later pass; use `STORE_OP_DONT_CARE` (and `VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT` where applicable).
2. **Avoid mid-pass splits:** Any barrier, copy, blit, compute dispatch, or feedback-loop transition inside a render pass forces Turnip to flush GMEM to `sysmem` and reload it later, destroying bandwidth ([Vulkan Render Passes](https://docs.vulkan.org/samples/latest/samples/performance/render_passes/README.html)). Coalesce clears, copies, and dynamic uploads *before* starting the render pass.
3. **Preserve LRZ (Low-Resolution Z):** Adreno's hardware LRZ acts as an automatic low-res depth pre-pass that rejects occluded fragments before pixel shading. Frequent depth clears/re-binds, depth writes disabled mid-pass, or reversed/changing depth compare directions can invalidate LRZ.
4. **FP16 (`mediump` / `shaderFloat16`):** Adreno's `ir3` compiler and dual-issue FP16 ALU pipelines execute 16-bit math significantly faster and with half the register footprint (improving wave occupancy). *Caveat:* Never drop **VSM shadow depth/moments** ($z, z^2$) to FP16—16-bit precision breaks variance calculations and causes severe banding/shadow corruption.
5. **`TU_DEBUG` flags ([Mesa envvars documentation](https://docs.mesa3d.org/envvars.html)):**
   - `TU_DEBUG=sysmem` vs `TU_DEBUG=gmem`: Essential A/B diagnostic on Adreno 710! Because a710 has only 512 KiB GMEM, heavy MRT or shadow-map passes with poor `LOAD_OP`/`STORE_OP` hygiene can actually run *faster* (or expose whether GMEM thrashing is hurting you) under `sysmem`, whereas well-formed passes with `DONT_CARE` win massively under `gmem`. Note that some Android a710 Turnip builds default to or recommend `TU_DEBUG=sysmem` to work around 512 KiB GMEM bugs.
   - `TU_DEBUG=nobin` / `forcebin`: Measure binning-pass overhead.
   - `TU_DEBUG=nolrz` / `nolrzfc`: Diagnose whether LRZ is helping or causing depth bugs.
   - `TU_DEBUG=noubwc`: Disables Universal Bandwidth Compression (diagnostic only; costs bandwidth if left on).
   - `TU_DEBUG=noconform`: Relaxes strict Khronos conformance checks where safe.
   - `TU_DEBUG=flushall` / `syncdraw`: Debugging GPU hangs only (huge perf hit).

### Fighting Thermal Throttling on Poco X6 5G / Xiaomi HyperOS

- **HyperOS Joyose & Game Turbo behavior:** On Xiaomi/POCO devices, `com.xiaomi.joyose` governs thermal/power budgets and aggressively steps down Snapdragon 7s Gen 2 clocks once skin/core temperatures cross ~42–45°C. Game Turbo's "Performance" mode pushes peak wattage immediately, often *accelerating* thermal saturation and triggering harsher Joyose step-downs after 5–10 minutes.
- **Android Dynamic Performance Framework (ADPF):**
  - **[PerformanceHintManager](https://developer.android.com/games/optimize/adpf/overview)** (`APerformanceHint_createSession` / `reportActualWorkDuration`): Report the actual frame work duration of your main + command-processor + recording threads against a **33.3 ms target** (not uncapped!). This lets the Power HAL place work on big cores *without* pinning max voltage/clocks unnecessarily ([ADPF Best Practices](https://developer.android.com/games/optimize/adpf/best-practices)).
  - **[Thermal API](https://developer.android.com/games/optimize/adpf/overview)** (`AThermal_getThermalHeadroom`): Predict throttling 10–30 s ahead and smoothly step down resolution or shadow cadence before Joyose slams clocks down.
- **[Game Mode API](https://developer.android.com/games/optimize/gamemode/api)** & **[Swappy / Frame Pacing](https://developer.android.com/gamessdk/frame-pacing)** ([Vulkan Swappy](https://developer.android.com/games/sdk/frame-pacing/vulkan/add-functions)): Properly pacing a 30 fps cap eliminates burst-then-stall thermals and avoids presenting jagged 16/33/50 ms intervals.
- **Biggest thermal lever in *your* stack (Opinion):** Eliminating the **67% guest busy-wait spin loop** will do far more for HyperOS thermals than any Game Mode flag—you are currently burning an entire Cortex-A78 big core at 100% IPC doing `cmp/jne` for ~35–40 ms every frame!

---

## 6. FEX / Box64 on Android

### How x86-64 Games Run on Android
- **Containerized runners:** [Winlator](https://github.com/brunodev85/winlator) (and Bionic forks such as [Winlator-Ludashi](https://github.com/StevenMXZ/Winlator-Ludashi) with modular `.wcp` hubs like [WinlatorWCPHub](https://github.com/Arihany/WinlatorWCPHub) / [winlator-nightly-wcp](https://github.com/Xnick417x/winlator-nightly-wcp)), [Mobox](https://github.com/olegos2/mobox) (Termux + Wine + Box64 + Turnip), and GameHub / [gamehub-lite](https://github.com/Producdevity/gamehub-lite).
- **CPU translation engines:** [Box64](https://github.com/ptitSeb/box64) (userspace x86-64 DynaRec + wrapped host libs) and [FEX / FEXCore](https://github.com/FEX-Emu/FEX) (used directly as an embedded library in B4S-Android, `gow3_android`, and `shadps4-arm64`, and via **ARM64EC** Wine/Proton in modern Winlator Bionic/GameHub builds).

### Thunking / HLE of Host Libraries
- **FEX Library Forwarding (Thunks)** ([FEX Thunking Wiki](https://fex-emu.com/wiki/Setting-up-Library-Forwarding/)) forwards guest x86-64 calls (Vulkan, GL, X11, audio) directly into native ARM64 host libraries.
- **ARM64EC** in Wine/Proton allows native ARM64 DLLs (including native ARM64 DXVK/VKD3D) to interoperate directly with FEX-translated x86-64 game code inside one process.
- Your current setup—embedded FEXCore with native ARM64 HLE calls costing **~20 ns**—is already as fast as (or faster than) Winlator/GameHub's thunking boundary!

### FEX JIT Settings That Matter Most on Mobile ARM64

From [FEX-Emu release notes (`2412`](https://fex-emu.com/fex-2412-tagged/), [`2504`)](https://fex-emu.com/fex-2504-tagged/) and [FEX-Emu/FEX](https://github.com/FEX-Emu/FEX):
1. **`SMCChecks = none`** (instead of `mtrack` or `full`): A PS4 `eboot.bin` has **no self-modifying code and no Denuvo/JIT** (PS4 enforces W^X). Disabling SMC checks avoids write-protect page faults and tracking overhead cleanly.
2. **`MultiBlock = true` (with tuned `MaxInst`)**: Chains basic blocks into larger JIT regions, dramatically reducing dispatcher exits and letting ARM64 out-of-order execution work across branches.
3. **TSO tuning (`TSOEnabled`, `VectorTSOEnabled`, `MemcpySetTSOEnabled`, `HalfBarrierTSOEnabled`):**
   - Emulating x86 Total Store Order via ARM64 `DMB`/`LDAR`/`STLR` barriers is one of FEX's largest single CPU overheads.
   - Disabling `VectorTSOEnabled` and `MemcpySetTSOEnabled` (and testing `TSOEnabled=0` cautiously—while keeping real atomics/locks intact) can recover large fractions of guest CPU time, though `TSOEnabled=0` risks subtle multithreading races (especially in MT Framework's multi-threaded `sUnit` job system!). Keep `HalfBarrierTSOEnabled` enabled unless profiling proves otherwise.
   - **`VolatileMetadata`** ([FEX 2504](https://fex-emu.com/fex-2504-tagged/)): Lets FEX omit TSO barriers on non-volatile regions when PE/compiler metadata is present (mainly Windows MSVC binaries, though the same concept explains why relaxing TSO on non-atomic code wins big).
4. **`X87ReducedPrecision = true`:** Cheap speedup if any x87 code exists (minor for PS4 x86-64 binaries compiled with Clang/SSE/AVX, which barely use x87).
5. **`PAUSE` instruction → `WFE`:** FEX updated x86 `PAUSE` translation from ARM `YIELD` (which acts like a NOP on Cortex cores) to **`WFE`** ([FEX 2412](https://fex-emu.com/fex-2412-tagged/)). **Crucial note for your spin loop (Opinion):** Your spin loop `mov edx,[label]; cmp edx,expected; jne` doesn't even contain `PAUSE`, or even if it did, `WFE` wakes on every event/cache-line traffic. Replacing that spin loop with a host futex/condvar sleep is *infinitely* better than relying on `PAUSE`→`WFE`.

---

## 7. Engineering Assessment of the B4S-Android Plan (All Opinions Explicitly Marked)

> Everything in this section represents my **(Opinion)** as an emulator/porting engineer, anchored directly to your 2026-12-02 measurements.

### Where I Think Your Current Plan Is Wrong **(Opinion)**

1. **You are planning a multi-month CPU rewrite (`nDraw` → Vulkan) when your own profiler says you are ALREADY GPU-bound past 30 fps.**
   Look at your numbers:
   - 30 fps budget = **33.3 ms**.
   - Measured active GPU work = **~37 ms** (even at 540p!).
   - Even if replacing `nDraw` reduced command-processor CPU time from **31 ms → 0 ms** and eliminated every microsecond of the **16 ms** GPU idle gap, **37 ms GPU work mathematically caps you at 27.0 fps** (and realistically **22–26 fps** warm/vsynced). You cannot hit 30 fps without cutting GPU time down to **~24–27 ms** first!
2. **You are underestimating the thermal and architectural damage of the 67% guest spin loop.**
   - Spinning on `mov edx,[label]; cmp edx,expected; jne` under FEX JIT for ~35–40 ms/frame burns a full Cortex-A78 big core at 100% power doing nothing, pushing HyperOS Joyose to throttle your big cores from 2.4 GHz down to 1.5–2.0 GHz (−20% to −37% clock speed!).
   - That throttling directly inflates *both* your 15 ms game thread and your 31 ms command processor! Fixing that spin loop is ~1 day of work, not 3 months.
3. **Your 16 ms GPU idle gap almost certainly matches your 15 ms game CPU work because the pipeline is serialized at frame end.**
   - Right now: `Game CPU (15 ms)` → `CmdProc (31 ms) + wait for recording thread` → `write label` → `Game CPU next frame (15 ms)`.
   - Notice: `15 ms + 31 ms = 46 ms` (+ sync ≈ 50–55 ms), and `37 ms GPU + 16 ms GPU idle = 53 ms`!
   - If you **snapshot** inline dynamic buffers on the decode thread and **signal the guest label immediately after snapshotting** (without waiting for the Vulkan recording thread!), the 15 ms game thread runs **in parallel** with Vulkan recording and the GPU! Your CPU critical path collapses from `15 + 31 = 46 ms` to `max(15 ms, decode_time)`—and the 16 ms GPU idle bubble shrinks dramatically.
4. **Reusing the GCN→SPIR-V shader recompiler while replacing `nDraw` has a nasty hidden trap ("Shader ABI Impedance Mismatch").**
   - This is the single biggest technical misconception in Option (a). Unlike D3D11/HLSL, compiled PS4 GCN shaders do **not** declare clean D3D11 slot indices (`t0`, `b1`, `s0`). They read raw **user-data SGPRs** and **indirect descriptor tables (EUD/CUE)** containing GCN `V#`/`T#`/`S#` sharp descriptors, plus dynamically bound **fetch shaders** for vertex input layouts.
   - `shadPS4`'s GCN→SPIR-V recompiler derives every SPIR-V descriptor binding, format/swizzle interpretation, buffer stride, and vertex attribute layout by inspecting the exact GCN user-data SGPRs, sharp descriptors, and fetch-shader bytecode produced by GNM/GNMX!
   - Therefore, if you bypass `nDraw`'s GNM/PM4 generation, you either have to (i) still build synthetic GNM sharp descriptors + user-data tables + fetch shaders from `sShader2`/`rShaderPackage` metadata so the recompiler still understands them, or (ii) reverse-engineer `rShaderPackage`'s entire reflection/slot-binding table and rewrite the shader recompiler's binding front-end. That turns a "clean D3D11-like wrapper" into a sprawling reverse-engineering project across `nDraw`, `sShader2`, `rShaderPackage`, `CBufferSystem`, `CommandCache`, `CopyShadowMapCache`, compute/particles, video decoding, and UI.

---

### Side-by-Side Comparison: Option (a) vs. Option (b) vs. Option (c) **(Opinion)**

#### Option (a): Replace `nDraw` PS4 Backend with Native Vulkan (Hooking Guest Functions + Reusing GCN→SPIR-V)
- **Pros:**
  - Eliminates per-draw guest-address lookups (`buffer_cache` / `texture_cache`) permanently, bringing draw CPU cost down toward DXVK levels (~2–5 µs/draw = ~3–6 ms/frame).
  - Eliminates guest FEX time spent building GNM objects and PM4 packets (saving maybe 2–4 ms of the 15 ms game CPU time).
  - Gives clean `LOAD_OP_CLEAR` / `LOAD_OP_DONT_CARE` / `STORE_OP_DONT_CARE` semantics at the `nDraw::Scene` / `RenderTargetView` / `DepthStencilView` level for Adreno 710's 512 KiB GMEM.
  - Makes resolution scaling, shadow map sizing, and custom passes cleaner long-term.
- **Biggest Risks:**
  1. **Shader ABI / binding & fetch-shader mismatch** with shadPS4's GCN→SPIR-V recompiler (explained above).
  2. **Long tail of edge cases:** `CommandCache` + `sUnit::CommandCacheUpdateThread` deferred recording, `CopyShadowMapCache`, GPU skinning/particles/compute/resolves, `AvPlayer` movie textures, direct struct-field reads bypassing virtual calls. Easy to reach 80% in 6 weeks and spend 4+ months chasing the last 20% of crashes/missing effects across stages.
  3. **Still misses 30 fps** until the 37 ms GPU time (especially 13 ms shadows) is cut!
- **Smallest De-Risking Experiment (2–4 days):**
  - **Do NOT write a Vulkan renderer yet.** Disassemble/trace `rShaderPackage` + `sShader2` + `nDraw::Scene::Draw` for **one** textured skinned mesh draw call and answer two binary questions: *(1)* Does `rShaderPackage` store an explicit, deterministic table mapping `nDraw` slot IDs (`CBuffer`, `Texture`, `Sampler`) to GCN user-data SGPR / EUD offsets, and *(2)* How are vertex fetch shaders created/cached? If you cannot reconstruct the exact SPIR-V binding map for 10 representative shaders (static mesh, skinned soldier, water/flooded ground, shadow caster, post-process) without parsing GNM sharp words, Option (a) will blow up in scope.
- **Expected FPS on Snapdragon 7s Gen 2 (Option (a) alone, without GPU fixes):** **23–27 fps** (bottlenecked by 37 ms GPU; maybe 25–28 fps if cleaner render passes save 3–4 ms on Adreno GMEM).

#### Option (b): Optimize the PM4 Command Processor (Caching, Safe 2-Stage Split, Early Label Writes)
- **Pros:**
  - Preserves **100% of your working game compatibility** across every stage, cutscene, particle, and UI screen today.
  - **27 µs/draw has massive low-hanging fruit!** In a Musou battle frame (~1150 draws), dozens of consecutive draws share the same pipeline, shaders, textures, and global CBuffers (hundreds of soldiers/props differing only by bone/instance constant offsets!).
  - Cutting 27 µs → **8–10 µs/draw** drops command-processor time from **31 ms → ~9–12 ms/frame**—already well under the 33.3 ms budget once overlapped with the 15 ms game thread!
  - Fixing the 2-stage race via **decode-thread bump-allocated staging snapshots** (copying inline dynamic constants/vertices—typically only 2–6 MB/frame = < 0.5 ms on LPDDR5—into a host ring buffer *before* dispatching to the recording thread and *before* writing the guest label) solves the UAF cleanly and eliminates the end-of-frame stall waiting on the recording thread.
- **Biggest Risks:**
  1. **Memory-aliasing edge cases in L1 caching:** If MT Framework reuses a guest address for a different buffer/texture format within a frame without a clear invalidation signal, stale L1 cache entries cause corruption (mitigated by hashing the full `V#`/`T#` sharp words + invalidating on `DMA`/render-target writes/frame boundary).
  2. **Snapshot over-copying or missed inline ranges:** If you miss one dynamic vertex/constant range during decode snapshotting, the UAF race returns. (Mitigated by snapshotting any buffer not flagged immutable, or hooking `nDraw` creation/destruction purely to mark static assets immutable—a tiny 20-line hybrid hint!).
  3. **Still hits the 37 ms GPU wall** if you don't fix shadows + Adreno TBR!
- **Smallest De-Risking Experiment (2–3 days):**
  1. Run Android `simpleperf` (CPU flamegraph) on the command-processor thread for 10 seconds of battle to split that **27 µs/draw** into exact percentages (`buffer_cache`, `texture_cache`, `pipeline_cache`, `descriptor writes`, `hash/allocations`).
  2. Prototype a **dirty-SGPR/register skip + 64-entry direct-mapped L1 cache** in front of `buffer_cache` and `texture_cache` (flushed per frame and on RT write) and measure the new µs/draw. If it drops from 27 µs to < 14 µs in 2 days, you have your proof that PM4 doesn't need to be replaced to hit 30 fps.
- **Expected FPS on Snapdragon 7s Gen 2 (Option (b) alone, without GPU fixes):** **24–27 fps** (GPU-bound at 37 ms).

#### Option (c): What I Would Do First — Targeted "Thermal + GPU + Hybrid PM4" Plan **(Recommended, Opinion)**
Before committing to a full `nDraw` rewrite **or** deep PM4 refactoring, attack the bottlenecks in strict mathematical order of **highest ms saved per engineering day**:

1. **Phase 1 (1–2 days) — Kill the 67% guest spin loop + tune FEX:**
   - Hook/patch the exact `mov edx,[label]; cmp edx,expected; jne` wait loop to sleep on a host `futex` / `std::atomic::wait` woken when the command processor writes the label.
   - Ensure FEX uses `SMCChecks = none`, `MultiBlock = true`, and benchmark `VectorTSOEnabled = 0` / `MemcpySetTSOEnabled = 0` (keeping core `TSOEnabled` safe unless verified).
   - Add an ADPF `PerformanceHintManager` session targeting 33.3 ms.
   - *Why first:* Immediately recovers 300–500 MHz of A78 clock speed when warm and gives you clean, non-throttled baseline numbers for every subsequent experiment.
2. **Phase 2 (3–7 days) — Break the 37 ms GPU wall (Shadows + Adreno 710 TBR):**
   - **Diagnose & fix the shadow map bug** (see specific root-cause hypotheses below!), targeting **1024×1024** first (4× fewer pixels than 2048×2048 → should cut **13 ms → ~4–5 ms** with far better VSM stability than 512×512), and check whether static/far cascades (`ShadowMapCache`) can update every 2nd frame.
   - **Audit Adreno 710 TBR / GMEM on Turnip:**
     - Run a 10-minute A/B test of `TU_DEBUG=sysmem` vs `TU_DEBUG=gmem` vs default, and `TU_DEBUG=nolrz` vs default, logging `BB_GPU_PROFILE`! On Adreno 710's tiny **512 KiB GMEM**, this immediately tells you whether GMEM bin-thrashing or `LOAD_OP_LOAD` unresolves are burning milliseconds.
     - Inspect one battle frame in RenderDoc (or log every `vkCmdBeginRendering` / `vkCmdBeginRenderPass`) to eliminate every unnecessary `LOAD_OP_LOAD`, `STORE_OP_STORE` on depth/transient attachments, and mid-pass render-pass splits.
     - Test selective **FP16 (`RelaxedPrecision`)** on non-shadow fragment shaders in your SPIR-V recompiler (easy ~10–20% fragment ALU win on Adreno 710 if fragment-bound; keep depth/VSM in FP32).
   - *Target:* Cut active GPU time from **37 ms → ~22–26 ms**.
3. **Phase 3 (1–2 weeks) — Cut PM4 CPU cost from 31 ms → ~10–12 ms & close the 16 ms GPU idle gap:**
   - Profile with `simpleperf`, add dirty-state skipping + direct-mapped L1 caches + flat open-addressed hash maps (`ankerl::unordered_dense` / `absl::flat_hash_map`) + dynamic UBO offsets / pre-allocated descriptor rings.
   - Re-enable the **2-stage decode/record split** using a **bump-allocated host staging snapshot** on the decode thread for inline/dynamic buffers, and write the guest GPU label immediately after decode+snapshot completes (while still pacing the swapchain at 1–2 frames in flight so you don't runaway-queue!).
   - *Optional high-leverage hybrid hook:* Instead of replacing all of `nDraw`, hook just **`nDraw::Texture` / `VertexBuffer` / `IndexBuffer` create & destroy** (a handful of functions!) to register immutable guest memory ranges with `buffer_cache`/`texture_cache` so the PM4 decoder skips dirty-tracking and snapshotting on static stage/character meshes and textures!
4. **Phase 4 (Only if still CPU-bound after Phases 1–3) — Re-evaluate Option (a):**
   - If GPU is ~23 ms and PM4 is ~11 ms overlapped with ~13 ms game CPU, **you are already at locked 30 fps!** Replacing all of `nDraw` then becomes purely optional (e.g., for 720p/modding/future cleanup), not a blocker.

---

### Specific Diagnostic Note: Why 512×512 Shadows Turn the Flooded Story Stage Ground Near-Black **(Opinion)**

Because the failure happens *specifically* on a **flooded stage ground** when shrinking the shadow map from 2048→512 in a **VSM + `ShadowMapCacheEnable` / `CopyShadowMapCache` + cascades** pipeline, look at these four concrete suspects (in order of likelihood):

1. **`CopyShadowMapCache` hardcoded extent / mismatched atlas region:** If `ShadowMapCache` caches static shadow cascades in a secondary 2048×2048 texture and `CopyShadowMapCache` copies a hardcoded region (or only one of the two textures got patched to 512×512!), the cache texture either copies out-of-bounds zeros (`depth = 0.0`, which in standard-Z means *everything* is behind depth 0 → 100% shadowed = near-black!) or samples the wrong quadrant of the 512×512 atlas.
2. **Hardcoded texel size (`1/2048`) in the VSM separable blur or shadow bias:** If the VSM blur shader reads a hardcoded or un-updated `texelSize` (or if the blur kernel width in texels stays fixed while world-space texel size grows **4×** at 512×512), a shallow water surface sitting centimeters above a flooded riverbed falls inside the same variance kernel as the riverbed or surrounding banks—driving Chebyshev's $p_{max}$ below MT Framework's **light-bleeding reduction cutoff**, which clamps the entire shallow-water/ground surface straight to **0.0 (black)**!
3. **Unscaled depth/normal bias (shadow acne → self-shadowing):** Shrinking 2048→512 quadruples texel footprint; grazing-angle flat surfaces (like a flooded ground plane!) suffer massive self-shadowing if slope-scaled depth bias isn't scaled by `2048 / newSize`.
4. **Water/ground shader reading a separate reflection/shadow buffer coupled to shadow resolution:** Check whether the flooded stage uses a planar reflection or wet-ground mask whose viewport/scissor or UV scale was accidentally touched by the shadow-size patch.

**Smallest experiment (1 hour):** Test **1024×1024** (instead of 512×512) AND test setting **`ShadowMapCacheEnable = false`** at 512×512.
- If disabling `ShadowMapCacheEnable` makes the black ground disappear → it's a **`CopyShadowMapCache` resolution/rect mismatch** (trivial fix!).
- If 1024×1024 looks clean and cuts shadow GPU time from 13 ms → ~4–5 ms → ship 1024×1024 immediately!

---

### Expected Frame Rate on Snapdragon 7s Gen 2 (Poco X6 5G, 540p Battle) **(Opinion)**

| Strategy | Active GPU Time | Effective CPU Critical Path (warm) | Expected Battle FPS (30 fps cap) |
| :--- | :--- | :--- | :--- |
| **Current baseline** | ~37 ms (+16 ms idle) | ~46–50 ms serial (A78 throttled by 67% spin) | **16–20 fps** |
| **Option (a) only** (`nDraw` → Vulkan, no GPU fix) | ~34–37 ms | ~12–15 ms | **23–27 fps** (still misses 30) |
| **Option (b) only** (PM4 opt + snapshot, no GPU fix) | ~37 ms | ~14–16 ms (overlapped) | **24–27 fps** (still misses 30) |
| **Option (c)** (Kill spin + 1024px shadows + Adreno TBR/FP16 + PM4 L1/snapshot) | **~22–26 ms** | **~13–16 ms** (overlapped, cooler A78) | **28–30 fps (mostly locked 30 fps)** |

---

## 8. Recommendations for B4S-Android **(Opinion)**

1. **Pause the full `nDraw` rewrite for now.** Don't spend months replacing a working backend while active GPU time (37 ms) already exceeds your 33.3 ms budget.
2. **Day 1 — Kill the 67% guest spin loop.** Hook the `mov edx,[label]; cmp edx,expected; jne` wait loop to block on a host futex/condvar woken on label write, and verify FEX `SMCChecks=none` + `MultiBlock=true`. Re-measure warm A78 clocks and frametimes.
3. **Day 2 — Run two 1-hour GPU diagnostics:**
   - Test **1024×1024 shadows** and **`ShadowMapCacheEnable = false` at 512×512** on the flooded stage to isolate the near-black ground bug and reclaim ~8–9 ms of GPU time.
   - A/B test **`TU_DEBUG=sysmem` vs `TU_DEBUG=gmem` vs `TU_DEBUG=nolrz`** and audit all `LOAD_OP`/`STORE_OP`/render-pass splits for Adreno 710's 512 KiB GMEM.
4. **Week 1–2 — Profile and optimize the PM4 command processor (targeting 27 µs → ≤10 µs/draw):**
   - Capture a `simpleperf` flamegraph of `GpuCommandProcessor`.
   - Add dirty-register/SGPR skipping, direct-mapped L1 caches in front of `buffer_cache`/`texture_cache`, flat open-addressed hash maps, and dynamic UBO offsets / descriptor pooling.
   - Re-enable the **2-stage decode/record split** by bump-snapshotting inline dynamic buffers on the decode thread and signaling the guest label immediately after snapshot (eliminating both the UAF race and the 16 ms GPU idle gap).
5. **Use surgical `nDraw` hooks as *hints*, not a full replacement:** Hook only `nDraw::Texture` / `VertexBuffer` / `IndexBuffer` creation/destruction to flag immutable guest ranges (skipping page-tracking/snapshotting on static assets) and `ShadowMapCache` for clean shadow scaling/cadence.
6. **Add ADPF (`PerformanceHintManager` + `ThermalManager`) and proper 30 fps frame pacing** once under 30 ms so HyperOS Joyose stops ping-ponging clocks during long battles.
7. **Revisit full `nDraw` replacement only if** `simpleperf` + L1 caching fails to get PM4 below ~15 ms/frame *after* GPU time is already < 26 ms—and start by verifying `rShaderPackage`→SPIR-V binding determinism on 10 shaders first.

---

## 9. Sources

### PS4 Emulators, Android/ARM Ports & Static Recompilation
- shadPS4: https://github.com/shadps4-emu/shadPS4 and https://github.com/shadps4-emu/shadPS4/pulls
- shadPS4 ARM64 fork (Bachata S4): https://github.com/zenithblue-oss/shadps4-arm64
- Early Android shadPS4 PoC: https://github.com/Tersonous/shandroidPS4
- God of War III Remastered Android ports: https://github.com/zFitness/gow3_android and https://github.com/erickmendes22/gow3_android_daedalus_fork
- The Last of Us Remastered Android port: https://github.com/erickmendes22/tlou-remastered-android
- Sengoku Basara 4 Sumeragi Native PC Port: https://github.com/razzconnect/basara4-native-pc
- Kyty: https://github.com/InoriRus/Kyty
- GPCS4: https://github.com/Inori/GPCS4
- fpPS4: https://github.com/red-prig/fpPS4 and https://fpps4.net
- Obliteration: https://github.com/obhq/obliteration and https://obliteration.net
- psOff: https://github.com/SysRay/psOff_public
- RPCSX & Android UI: https://github.com/RPCSX/rpcsx, https://github.com/RPCSX/rpcsx-ui-android, https://github.com/RPCSX/rpcsx-ui-android-build
- OpenGNM: https://github.com/PS4-OpenGNM/opengnm
- Bloodborne & PS4 Static Recompilation: https://github.com/bloodborne-native/bloodborne-recomp, https://github.com/Supermedo/bloodborne_pc, https://github.com/wie-project/PS4Recomp

### Switch/Console Emulators & DXVK Per-Draw / Sync Techniques
- DXVK: https://github.com/doitsujin/dxvk (including descriptor buffer / push descriptor analysis in issue `#3069`: https://github.com/doitsujin/dxvk/issues/3069)
- Sudachi: https://github.com/sudachi-emu/sudachi
- Dolphin: https://github.com/dolphin-emu/dolphin
- RPCS3: https://github.com/RPCS3/rpcs3
- PPSSPP: https://github.com/hrydgard/ppsspp
- Vita3K: https://github.com/Vita3K/Vita3K

### Engine-Level HLE Precedents & MT Framework Tooling
- UnleashedRecomp / XenonRecomp / XenosRecomp: https://github.com/hedge-dev/UnleashedRecomp, https://github.com/hedge-dev/XenonRecomp, https://github.com/hedge-dev/XenosRecomp
- N64Recomp & RT64: https://github.com/N64Recomp/N64Recomp, https://github.com/rt64/rt64
- OpenGOAL: https://github.com/open-goal/jak-project
- Ship of Harkinian: https://github.com/HarbourMasters/Shipwright
- PS Vita Android `.so` loader precedent: https://github.com/TheOfficialFloW/gtasa_vita, https://github.com/Rinnegatamante/so_util
- MT Framework Reflection & Tooling: https://github.com/Fexty12573/SharpPluginLoader, https://github.com/Andoryuuta/MHW-ClassPropDump, https://github.com/PredatorCZ/RevilLib, https://github.com/PredatorCZ/RevilToolset, https://github.com/PredatorCZ/RevilMax, https://github.com/gibbed/Gibbed.MT, https://github.com/AsteriskAmpersand, https://fluffyquack.com

### Adreno / Turnip TBR & Android Thermal / Frame Pacing
- Mesa Environment Variables (`TU_DEBUG`): https://docs.mesa3d.org/envvars.html
- Khronos Vulkan Samples — Render Passes & Tile-Based Rendering: https://docs.vulkan.org/samples/latest/samples/performance/render_passes/README.html
- Android Dynamic Performance Framework (ADPF): https://developer.android.com/games/optimize/adpf/overview and https://developer.android.com/games/optimize/adpf/best-practices
- Android Game Mode API & Interventions: https://developer.android.com/games/optimize/gamemode/api, https://developer.android.com/games/optimize/gamemode/interventions, https://developer.android.com/games/optimize/gamemode/fps-throttling
- Android Frame Pacing (Swappy): https://developer.android.com/gamessdk/frame-pacing and https://developer.android.com/games/sdk/frame-pacing/vulkan/add-functions

### FEX & Box64 on Android
- FEX-Emu: https://github.com/FEX-Emu/FEX, https://fex-emu.com/fex-2504-tagged/, https://fex-emu.com/fex-2412-tagged/, https://fex-emu.com/wiki/Setting-up-Library-Forwarding/
- Box64: https://github.com/ptitSeb/box64
- Android x86-64 Runners & WCP Hubs: https://github.com/brunodev85/winlator, https://github.com/StevenMXZ/Winlator-Ludashi, https://github.com/olegos2/mobox, https://github.com/Producdevity/gamehub-lite, https://github.com/Xnick417x/winlator-nightly-wcp, https://github.com/Arihany/WinlatorWCPHub
