# Research brief for agy: performance roadmap for B4S-Android (2026-12-02)

You are helping plan the next performance work for **B4S-Android**: Sengoku Basara 4 Sumeragi (PS4,
CUSA01159 v1.02, Capcom's MT Framework) running natively on Android arm64 phones. Write your answer in
**Bahasa Indonesia**. Research the web (projects, papers, talks, driver docs, issue trackers) and give a
prioritized, evidence-backed plan. Cite sources with links. Say clearly what is verified and what is your
estimate.

## How the port works today

- **CPU:** the game's whole x86-64 code (51,345 functions: eboot plus the PS4 libc and libSceFios2) is
  **statically recompiled to C, compiled to arm64** and shipped in the APK as `librecomp.so` (like
  N64Recomp/Zelda64Recomp or XenonRecomp ports). FEXCore (x86 JIT) remains only as a fallback: in battle,
  native code calls into FEX 14-22 times a second. x87 runs on an exact 80-bit soft float. Memory order is
  kept with acquire/release accesses (TSO).
- **OS/HLE:** a PC port's high-level emulation of the PS4 libraries (krixsan's Basara-4-Sumeragi-Native-PC),
  adapted to Android, with SDL2.
- **GPU:** the game still builds **PS4 PM4 command buffers** (Gnm/Gnmx). A shadPS4-derived Vulkan renderer
  decodes them on a "GpuComm" thread, translates GCN shaders to SPIR-V, and records Vulkan on a separate
  recorder thread ("host copies" of guest memory are done there). One frame in flight: the game's main thread
  waits on an end-of-frame GPU label before the next frame.
- **Game data:** read from the player's own .pkg files (fake PKG) in place, or unpacked.

## Measurements (battle, Free Battle Osaka, 540p render, 512² shadows)

| | Poco X6 (Snapdragon 7s Gen 2, Adreno 710, Turnip Mesa 27-devel) | Snapdragon 8 Elite (Adreno 830, Qualcomm driver 512.800) |
|---|---|---|
| battle fps | ~16-17 | ~26 (menus ~38) |
| game main thread waiting on the GPU label | 52-58 % of the time | 52 % |
| GpuComm PM4 decode cost | 16.7 us/draw x ~1,200 draws/frame | 3.7-4.9 us/draw |
| GpuComm blocked waiting for the recorder's host copies | ~50-57 % | 36-65 % |
| GPU time per frame (earlier profile, 2048² shadows) | ~37-54 ms (shadows 13 ms; ~17 ms GPU idle between submissions; ~100 tiny render passes per frame on one target) | not measured |

Per-frame statistics of the game's own draw lists (our shadow decoder of the sRender executor):
1,196 draws, 57 render passes, 154 distinct pipeline keys (99 % the same as the previous frame), textures 99 %
and shaders 100 % the same objects frame to frame, 57 % of draws have the same textures/samplers as the
previous draw, 12,678 constant-buffer binds (2.5 MB) per frame, about half of the CB data new every frame.
The game rebinds every shader, texture, sampler, CB and vertex buffer on every draw (no early-out).

## Ideas we already have (evaluate them, add better ones)

1. **Early end-of-frame label:** write the end-of-frame label without waiting for the recorder's host copies,
   because the game's per-frame data lives in three rotating heap blocks (frame % 3). This allows CPU/GPU
   overlap.
2. **Native draw front end ("nDraw native"):** hook the game's draw-list executor (now native C) and record
   Vulkan directly. No PM4 encode/decode, object-identity caches for pipelines and descriptor sets, and a ring
   buffer for constant buffers.
3. **GPU side on tiled mobile GPUs:** merge the ~100 tiny render passes, use loadOp/storeOp correctly (clears
   as loadOp, DONT_CARE for depth that isn't read later), fewer barriers, lower shadow resolution, render-scale
   presets.
4. **Smaller and faster recompiled code:** hot/cold splitting, -Os for cold code, no flag materialization at
   function boundaries (in progress: module 111 MB to 97 MB).

## Questions to research

1. How do other **PS4 emulators/ports on Android** handle GPU command translation cost and frame pipelining?
   shadPS4 forks for Android, Obsidian, Kenji-NX-style projects, and anything else real. What worked, and what
   numbers do they report?
2. **Static recompilation projects with native renderers:**
   - N64Recomp/RT64, XenonRecomp/rexglue (Xbox 360), PS3 recompilers, Unleashed Recompiled, sm64 ports, and
     similar;
   - how they replace the console's GPU command path, and how they keep correctness;
   - lessons for an "nDraw native" front end on top of a GCN-level (PS4) renderer.
3. **Adreno (6xx/7xx/8xx) Vulkan performance best practices**, from Qualcomm's guides, Arm/Mali guides where
   relevant, and Turnip/Mesa notes:
   - render pass count and merging, load/store ops, GMEM/bypass, LRZ;
   - descriptor management: push descriptors, descriptor buffers, dynamic UBO offsets;
   - pipeline caching;
   - command buffer recording costs;
   - Turnip vs Qualcomm proprietary drivers, and what differs between them for emulators (e.g. what Yuzu, Eden,
     Citron, Winlator, Dolphin and Vita3K learned).
4. **Frame pacing and game timing on Android:** variable timestep vs a fixed 30 fps mode, Swappy/ADPF, thermal
   headroom APIs, sustained performance, and big-core placement.
5. **Multi-frame in flight for emulated consoles** that wait on GPU labels or fences: how emulators safely
   relax "one frame in flight" (dishonest or early fences, async presentation), and the risks.

## Output wanted

- A **roadmap in phases** (quick wins of days, medium work of weeks, large work of months). For each item: the
  expected gain on Adreno 710 and on Adreno 830, risk, effort, and how to measure it.
- A recommended order.
- A short "what not to do" list (approaches that failed elsewhere).
- Sources.
