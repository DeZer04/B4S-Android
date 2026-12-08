# Low-end Mali: render pass begins, a 270p preset, BC textures (2026-12-08, agent MALI46)

Target phones: Bifrost Mali-G52 MC2 (Helio G81/G85/G88), Mali-G76 (Exynos 9820, Galaxy S10+), Valhall Mali-G57 MC2
(Helio G99), on the PanVK drivers players use (faux123 v1.1.9, JimVulkan r10). The owner said "coba saja".
Runs: the Poco X6 (Adreno 710: pass counts, GPU time, correctness, regressions) and, late in the day when the owner
offered it, the POCO X7 Pro (Mali-G720 MC7, JimVulkan r10) for one Mali A/B. Neither is a small Mali: their speed
needs the tester recipe in section 5.

"Verified" = read in the code or seen in a log; "measured" = a phone run named in the text; "inferred" = not checked.

## 1. Fewer render pass begins

### 1.1 What ends passes mid-frame (verified)

`BB_TBR_STATS=1` splits every pass begin by what ended the pass before it. Per frame, in battle:

| Run | Passes | New targets | Begun again | of which after a buffer copy | Vertex uploads inside a pass |
|---|---|---|---|---|---|
| X7 Pro, Mali-G720, Seimbang + shadows (`20261208-x7-gpuprof`) | 172.5 | 73.8 | 98.7 | 93.9 | 122.0 |
| Poco X6, Kualitas (`20261207-pb-kq-gp`) | 164.5 | 78.2 | 86.3 | 79.7 | 109.8 |
| Poco X6, Super Ringan, no shadows (`20261208-m46-r360a`) | 117.4 | 47.6 | 69.8 | 68.8 | 92.9 |

Everything else that splits a pass is small: a clear inside the pass ~2, an image barrier 1.5, an image upload 1.0 a
frame. Image barriers that end a pass mostly come with a target change anyway (a target drawn, then sampled).

**The mechanism** (code, `buffer_cache.cpp`, `region_manager.h`, `vk_runtime.cpp`):

1. The game writes its per-frame vertex buffer (sprites, UI, effects) every frame. After two write faults its pages
   become "hot" (`RegionManager::CountWriteFaults`): they stay writable and count as CPU-modified forever, so every
   binding uploads them again (`KeepHotPagesModified`).
2. A sprite draw's V# runs from its first vertex to the end of that buffer, over 128 KiB, so it takes the arena path
   (`ObtainBuffer` -> `SynchronizeMemory`), not the stream ring.
3. Each draw uploads every hot page from its vertices to the buffer's end: a staging copy and `Runtime::CopyBuffer`,
   which calls `EndRendering(BufferCopy)`, then the draw's barrier, then `BeginRendering` of the same pass with LOAD.
   The same pages go up 10-14 times a frame (X7: 287-334 staging copies, 2.6-4.5 MB a frame; Poco Super Ringan 291,
   2.7 MB).
4. On a tiler every one of those begins stores and reloads the tiles. The X7's GPU profile puts the colour-only
   960x540 target set at 13.4 ms a frame for 155.6 draws over **131.4 begins**, more than the main 3D set (11.1 ms
   for 315 draws over 48 begins). On a G52 MC2 (2 shader cores of an older generation against the X7's 7, and far
   less bandwidth) the same ~100 extra begins are expected to cost several times more (inferred; the testers' G52
   logs show `vkQueueSubmit` at 80 ms a frame, the S10+ 224-294 ms).

`BB_TBR_HOIST` (2026-12-03) attacked point 2 by copying each draw's reachable vertex range into the stream ring:
6,316 copies and 76.6 MB a frame, 28.0 -> 19.8 fps. The new switches attack points 1 and 3 instead: upload a page once,
and put the upload where it does not end the pass.

### 1.2 What was changed (both off by default)

- **`BB_TBR_UPLOAD_ONCE=1`** (`BufferCache::SynchronizeMemory`, `UploadOnceMemo`): inside a direct draw's binding, the
  arena pages a read-only binding uploaded are not uploaded again for the later draws of the same decoder window
  (B4S_PM4_STREAM_REUSE's window: no packet that may write guest memory since), the same submission and the same CPU
  write epoch (no write fault since), per arena (4 memos: dense arenas put vertex and index data in different
  buffers). The pages are left out only when no write fault came between the epoch sample and the page walk (the
  walk clears the dirty bits of pages that are not hot). Why it is safe: in one window the game cannot see any GPU
  progress, and it wrote a submitted command buffer's vertices before submitting it; B4S_PM4_STREAM_REUSE (the
  launcher's default since dev37) already relies on the same rule for the stream ring copies. The memo is ~4
  comparisons per binding.
- **`BB_TBR_PREPASS=1`** (`Scheduler::ArmPrePass`, `PrePassCopy`, the `PrePass` front; `BufferCache::PrePassUpload`):
  when a draw begins a new pass, the scheduler records a small "front" closure just before `beginRendering`. An
  upload that a later draw of the pass needs goes into that front (its copies, then one barrier: copy writes before
  any read, as `FlushBarriers` does after an upload) instead of ending the pass. Conditions:
  - the pass is still in the decoder window and write epoch it began in;
  - the recording thread has not recorded the front yet (whichever thread closes the front first wins; neither ever
    waits for the other);
  - no GPU-written bytes in the range, and nothing in the barrier tracker accessed those arena bytes since the last
    barrier (else the copy's order matters and it stays where it was).
  Otherwise the upload goes the old way. Why moving it earlier is safe: the draws of the pass before it read nothing
  of those pages that differs (in one window and epoch a page is either clean or hot and uploaded at its first
  binding), and the earlier reads of those arena bytes in older passes are vertex reads the old path did not fence
  either.
- **Statistics:** with either switch, `BB_TBR_STATS=1` adds a line `TBR: uploads: ...` (bindings that found every page
  uploaded, MB not uploaded again, uploads moved before their pass and those that could not be).

### 1.3 Poco X6 A/B (measured)

Build `b4s-0.1.3-dev45-mali46.apk` (libmain `9488493a`) in every arm; Super Ringan, shadows off, 60 fps limit,
`BB_GPU_PROFILE=2 BB_TBR_STATS=1`, `battle_bench.sh ... 150` with `SYSSTAT=1 MASH=1` (the player fights), order
A1 C1 A2 C2 B1. All five ran at the same throttled state (big-core cap 1,344 MHz, board 46 °C: the phone was warm
from the runs before). A = switches off, C = `BB_TBR_UPLOAD_ONCE=1 BB_TBR_PREPASS=1`, B = `BB_TBR_UPLOAD_ONCE=1` only.
Per-target-set GPU times are means over all battle blocks of the "by target set" profile (`20261208-m46-*`).

| Run | Passes/frame | Begun again (after a buffer copy) | Uploads inside a pass | Staging copies/frame | Colour-only 640x360 set: ms, begins, draws | 3D set (+depth): ms, begins, draws | GPU busy ms (draws) | GPU thread µs/draw | fps clean |
|---|---|---|---|---|---|---|---|---|---|
| A1 | 125.2 | 78.7 (77.7) | 102.2 | 318 (2.79 MB) | 4.22, 82.9, 102.5 | 10.55, 41.0, 561 | 16.4 (674) | 25.4 | 33.0 |
| A2 | 128.2 | 79.6 (78.6) | 103.5 | 329 (2.86 MB) | 4.05, 83.0, 98.6 | 11.42, 42.0, 685 | 17.2 (794) | 25.2 | 35.4 |
| C1 | **51.2** | **1.4 (0.3)** | 1.4 | **25 (0.97 MB)** | **3.18, 19.0, 101.6** | 12.50, 23.5, 693 | 17.3 (806) | 23.1 | 33.9 |
| C2 | **49.6** | **1.5 (0.4)** | 1.5 | **26 (0.98 MB)** | **3.19, 19.6, 96.5** | 12.05, 22.6, 662 | 17.0 (769) | 24.0 | 35.5 |
| B1 | 50.5 | 2.4 (1.3) | 3.2 | 25 (0.97 MB) | 3.18, 20.1, 97.9 | 12.75, 23.6, 686 | 17.7 (795) | 24.2 | 35.3 |

- **Passes: −60 %** (126.7 -> 50.4 a frame); "begun again" 79 -> 1.5, after a buffer copy 78 -> 0.35. The new-target
  passes (46-50) are the game's own and stay.
- **Uploads:** the memo leaves out 93-101 bindings and 1.83-1.85 MB a frame; staging copies 318-329 -> 25-26 a frame
  (2.8 -> 1.0 MB). `BB_TBR_PREPASS` then moves the 1.7-1.8 uploads a frame still found inside a pass (1.4-1.5 a frame
  it cannot move: the front was already recorded or another window began). `BB_TBR_UPLOAD_ONCE` alone does almost all
  of it (B1: 2.4 begun again).
- **GPU time on the Adreno 710: small.** The colour-only set (the sprites) is −0.9 to −1.0 ms a frame (−23 %) at the
  same draw count. The 3D set's begins fall 41-42 -> 22.6-23.6 but its time per draw stays about the same (pooled
  17.6 vs 18.1 µs/draw; MASH gives each run other scenes and draw counts). GPU busy per draw, pooled: 22.9 -> 21.8 µs
  (−5 %). Inferred: Turnip already renders short passes in sysmem (no tile load/store), so begins were cheap on the
  Adreno, and merged passes may move to GMEM with binning. Mali has no sysmem mode: every begin there is a tile load
  and store (PanVK runs a preload shader per tile), so the cut should pay more there; section 1.4 measures a Mali.
- **CPU:** GPU command thread 25.2-25.4 -> 23.1-24.2 µs/draw (−6 %) from the copies it no longer issues. fps (clean
  intervals) 33.0/35.4 vs 33.9/35.5: the throttled CPU (1,344 MHz) limits it, not the GPU.
- **Picture:** `prep.png` (the battle preparation screen, the same in every run) A1 vs C1: mean absolute difference
  0.79/255 and 0.5 % of pixels over 32/255, i.e. the character's idle animation and the fps overlay. The combat
  frames (`battle.png`, different moments with MASH) show HUD, names, HP bars, minimap, slash effects and dialogue
  text intact in every C run. No error lines beyond the usual layer query in any run.

**Still pair (same scene: the battle start without input, `MASH=0`), `20261208-m46-SA` / `-SC`**, the same settings,
big-core cap 1,320 / 1,190 MHz, board 47 °C:

| Run | Passes/frame | Begun again | Colour-only set: ms, begins, draws | 3D set: ms, begins, draws | GPU busy ms (draws) | GPU thread µs/draw | fps clean |
|---|---|---|---|---|---|---|---|
| SA (off) | 124.1 | 74.0 | 3.84, 73.4, 100.9 | 12.94, 43.1, 825 | 18.3 (937) | 22.9 | 36.3 |
| SC (on) | 52.4 | 1.6 | 3.07, 19.4, 102.2 | 14.56, 24.3, 818 | 19.1 (931) | 23.5 | 35.5 |

On the Adreno at the same scene the sprite passes get cheaper (−0.8 ms) but the merged 3D pass gets dearer
(+1.6 ms): +0.9 ms (+5 %) in all, inside the run-to-run spread of a throttled phone but in the direction the MASH
runs also hinted. That is the Turnip sysmem/GMEM effect above, so on Adreno the switches stay off for now (GPU about
+5 %; the GPU command thread 30.2k -> 28.0k cycles per draw, −7 %, µs/draw times the big-core cap). The picture:
`battle.png` of both shows the start gate with the HUD, minimap, player and ally intact (the camera had turned
differently); `prep.png` differs by 2.35/255 on average (animation).

### 1.4 A Mali: POCO X7 Pro (Mali-G720 MC7, JimVulkan r10), measured

Offered by the owner for this through the coordinator, after the Poco runs. The same mali46 APK, Seimbang + shadows,
`battle_bench.sh ... 150` with `MASH=1`, battery 81 -> 75 %, cooled by battery temperature (32-37 °C). The earlier
dev45 profile (`20261208-x7-gpuprof`) is the reference line. The owner needed the phone back before the 60 fps
limit's A arm and the still and 270p pairs.

| Run | Passes/frame | Begun again (after a buffer copy) | Staging copies/frame | Colour-only set: ms, begins, draws | 3D set: ms, begins, draws | Shadow set: ms, draws | GPU busy ms (draws) | fps |
|---|---|---|---|---|---|---|---|---|
| `20261208-x7-gpuprof` (dev45, 30 cap) | 172.5 | 98.7 (93.9) | 287 (3.36 MB) | 11.20, 114.9, 133.2 | 12.14, 43.2, 622 | 1.76, 180 | 26.8 (943) | 30.0 |
| `20261208-x7-m46-A` (off, 30 cap) | 181.5 | 110.1 (104.6) | 383 (3.77 MB) | 11.53, 131.4, 141.5 | 11.79, 42.2, 644 | 2.17, 189 | 27.1 (989) | 30.0 |
| `20261208-x7-m46-C` (on, 30 cap) | **76.9** | **6.2 (0.2)** | **25 (1.04 MB)** | **7.35, 41.9, 136.0** | 13.75, 23.0, 689 | 3.13, 205 | 26.3 (1,052) | 30.0 |
| `20261208-x7-m46-C60` (on, 60 cap, no profiler) | 75.8 | 6.1 (0.1) | 25 (1.03 MB) | | | | | **41.5** clean (p10 29.7) |
| `20261208-x7-m46-A60` (off, 60 cap) | not run | | | | | | | |

- **The sprite passes on the Mali: −4.2 ms a frame (−36 %)** at the same draw count (136-142): 131 begins -> 42.
  On the X6 the same set saved 0.8-1.0 ms: as expected, a begin costs the Mali far more.
- **Passes −58 %** (181.5 -> 76.9); the 6 still begun again are image barriers (2.7-3.1), clears inside a pass (1-1.5)
  and the per-frame image upload (1.0). The memo leaves out 122 bindings and 2.5 MB a frame; the front takes
  3.0-3.3 uploads a frame.
- **GPU busy: 27.1 -> 26.3 ms a frame with 6 % more draws** (MASH gave C more combat): 27.4 -> 25.0 µs per draw
  (−9 %). The 3D and shadow sets drew more in C; the shadow set, which the switches do not touch, went 11.5 ->
  15.3 µs/draw, so their per-draw changes are the scene's, not the switches'.
- **C60:** 41.5 fps in the clean intervals with the GPU command thread idle 62 %: GPU-bound, matching 26.3 ms of
  busy GPU. Its A arm was not run, so there is no measured fps gain yet; at the 30 cap both arms held 30.0.
- **Picture:** `prep.png` A vs C differs by 2.34/255 on average (animation); the combat frames with the switches on
  (`-C60/battle.png`, `-C/battle.png` a cutscene) show HUD, minimap, health bars, combo counter, dialogue and effects
  intact.
- **Expected on the small Malis (inferred):** the G720 MC7 paid ~0.047 ms per sprite pass begin (4.2 ms for 89.5
  begins). A G52 MC2 or G57 MC2 has 2 cores (and Bifrost an older tiler), so the same ~90-110 begins a frame should
  cost several ms more there: the share of their 80-290 ms `vkQueueSubmit` this removes is what section 5 measures.
- The X7 still has the mali46 APK installed; the coordinator restores dev45 when the owner allows.

## 2. A 270p preset for Bifrost Mali

### 2.1 Feasibility: cheap, no module rebuild (verified)

- `make_patches.py --resolution 270p` (new) renders at **500x280**: whole 20 px motion blur tiles (25x14), 16:9 within
  0.5 %. 480x270 would round to 480x280 (1.71:1). 500x280 is 61 % of 360p's pixels and 27 % of 540p's.
- The Super Ringan switches unchanged (`--shadow-size 512 --no-water-reflection --motion-blur off --skip-filters
  dof,bokeh,bloom,godrays --menu-res --effect-volume low --effect-cull-max 6000 --no-stage-fog --model-lod-scale 0.5
  --actor-lod-scale 0.7`). The same command with `--resolution 360p` reproduces the bundled Super Ringan file byte for
  byte (SHA-256 `0e44897b...`), so only the render size differs.
- `check_patches.py --module` (the bundled librecomp.so): 23 functions native, 4 under FEX: the font canary's cave
  `0xc328e0` (as in every preset) and **`0xdbc2e0`, `0xdbcad0`, `0xdbd080`**, the sRender setup functions. They have
  variants for 360p/480p/540p/720p but none for 500x280, so the bridge runs them under FEX: correct, and they run
  once at start (graphics-presets.md §10). Every per-frame function stays native. A module rebuild (all6c-sr's lift
  with this file added) would only make those three native: optional.
- Files (`build/out`): `patches-270p-shadow512-mobile-max.bin` (40 writes, 1,172 B, SHA-256 `39025d27...`) and
  `patches-270p-shadow512-mobile-max-noshadow.bin` (`--no-shadows` added, 52 writes, 1,460 B, `415b50a4...`), plus
  `patches-360p-shadow512-mobile-max-noshadow.bin` (`652a97c8...`) as its 360p twin for A/B.
- **`B4S_PATCH_FILE=<file>`** (new, `runtime/b4s/loader.c`): an env.txt line that replaces the launcher's patch file
  (preset, shadow and cheat layers), `none` for no patches. It lets testers try 270p without a launcher build.

### 2.2 Phone runs: not measured yet

- `20261208-m46-r360a` (Poco X6, Super Ringan without shadows, 60 cap, profile; another agent's build was installed):
  GPU busy 16.6 ms a frame, 117 passes. Its 270p twin was stopped twice because the owner took the phone, and the
  later 360p/270p pairs on the Poco (`B4S_PATCH_FILE`) and on the X7 were given up when the phones were needed
  elsewhere. Nothing at 500x280 ran on a phone.
- What to expect (inferred, graphics-presets.md §10's split of the Ringan profile): the 640x360 scene and full-screen
  passes scale with pixels (500x280 = 61 % of 360p), the shadow passes (off in this preset) and the geometry do not:
  roughly −3 to −5 ms on the X6 at Super Ringan, more on a fill-bound Mali. Text and the HUD get softer still.
- The tester recipe's run 3 (section 5) measures it on the S10+, with the same `B4S_PATCH_FILE` line.

### 2.3 What the launcher entry needs (not done: Java changes are outside the libmain-only test APK)

- `AppFiles`: index 6 in `PRESET_NAMES`/`PRESET_ABOUT`/`PRESET_FILES`/`PRESET_KEYS` (e.g. "Ultra Ringan",
  `ultraringan`, `patches-270p-shadow512-mobile-max.bin`), placed after Super Ringan in `PRESET_ORDER`;
  `gameRenderSize`: `name.contains("270p")` -> `{500, 280}` (the menu movie target); `anisoCap4` and
  `recommendedShadows` as Super Ringan; `recommendedPreset`: `DeviceInfo.bifrostMali(gpu)` -> the new index.
- The file in `app/src/main/assets/boot/` (`BootFiles.installBundled` copies every file there) and
  `check_bundled.py`.
- About an hour plus an APK build and a look check (HUD, names, text at 280 lines are soft; GSR helps).

## 3. BC textures on PanVK: transcode to formats Mali samples in hardware

### 3.1 Why

- PanVK accepts BC1-BC7 but keeps them decompressed (verified, `Texture memory:` start lines): BC1 9.0x and BC7 5.0x
  on the S10+ with faux123 (dev45, `b4s-log-0.1.3-dev45-20261208-122045.zip`), BC1 9x / BC5 SNORM 9x / BC7 4.5x / BC3
  5x in the G99 allocations (mali-texture-memory.md §1). JimVulkan r10 on the S10+ reports 3.0x / 2.0x (a different
  layout, still inflated).
- The S10+ battle (Super Ringan, no shadows, faux123, dev45, `B4S_TEX_MEM` low already on): Vulkan images 785 MiB,
  Vulkan memory 1,618 MiB, RSS 3.3 GB, 3.3 fps, and `vkQueueSubmit` 224-294 ms a frame (the driver waits for the GPU
  inside it). The same battle on the Poco X6 (native BC) holds ~312 MiB of images.
- Mali samples ETC2, EAC and ASTC LDR in hardware (the stock X7 Pro driver reports ASTC LDR,
  `docs/devices/vkprobe-poco-x7pro-stock.txt`; Android's baseline profiles list ETC2 and ASTC). That PanVK exposes
  them is inferred from Mesa, not seen in a tester log: the switch must check `Instance::IsFormatSupported`. A
  transcoded texture keeps the game's 4 or 8 bits per texel in memory and in texture bandwidth, where the
  emulation stores 32 or 64.
- Stock Mali drivers have no BC at all (stock-vulkan-drivers.md): the same transcode is also what a stock-driver path
  needs.

### 3.2 Mapping

| Guest | Mali format | Block | Encode cost | Quality |
|---|---|---|---|---|
| BC4 (UNORM/SNORM) | EAC R11 (UNORM/SNORM) | 8 B -> 8 B | small: 16 tables x 2 multipliers per block | 48 dB against the BC4 decode (measured, 3.3) |
| BC5 (UNORM/SNORM: normal maps) | EAC RG11 | 16 B -> 16 B | 2 x BC4's | same as BC4 per channel |
| BC3 | ETC2 RGBA8 (ETC2 RGB + EAC alpha) | 16 B -> 16 B | ETC2 RGB encode + the BC4 path for alpha | ETC2 RGB below BC1 on sharp colour edges (inferred) |
| BC1 | ETC2 RGB8, or RGB8A1 when the block uses BC1's transparent index | 8 B -> 8 B | ETC2 search (individual/differential, optionally T/H/planar) | as above |
| BC7 | ASTC 4x4, or ETC2 RGBA8 as a cheaper first step | 16 B -> 16 B | ASTC: large (a real encoder); ETC2: BC7 decode + ETC2 | ASTC close to BC7; ETC2 lower |
| BC6H | left as it is (decompressed by the driver) | | | rare in this game (inferred) |

Every mapping keeps the block size and the 4x4 footprint, so the texture cache's copy regions (offsets, row lengths,
mip layout) stay exactly as they are: only the bytes inside each block change.

### 3.3 The prototype (BC4/BC5 -> EAC R11/RG11)

- `runtime/gpu/shadps4/video_core/host_shaders/bc45_to_eac.comp`: one thread per 4x4 block, buffer to buffer, UNORM
  and SNORM, BC4 and BC5. It compiles and validates (glslc and spirv-val of NDK r28c, Vulkan 1.3). It is not in
  `android.cmake`'s shader list and nothing calls it yet, so builds do not change.
- The search: the BC4 block is decoded as a GPU samples it (float palette); for each of EAC's 16 modifier tables, the
  multiplier that spans the block's range and the multiplier 0 (flat blocks) are tried with the base that centres
  the range; each texel takes its nearest modifier. About 4,000 multiply-adds per block: a 1024x1024 BC5 normal map
  (65,536 blocks x 2 channels) is ~0.5 G operations, ~10-20 ms on a G52 MC2 at load time (inferred from its ~40
  GFLOPS).
- Quality, measured with `tools/bench/bc_eac_proto.py` (the same search in numpy) on a 1024x512 crop of `prep.png`
  (`20261208-x7-gpuprof`): each channel compressed to BC4 (the stand-in for the game's data), decoded, transcoded,
  decoded again.

  | Search | EAC vs the BC4 decode | (BC4 itself vs the source) |
  |---|---|---|
  | 1 multiplier + 0, 1 base (the shader) | 47.9-48.1 dB, worst texel 11/255 | 42.6-42.9 dB |
  | 3 multipliers + 0, 3 bases | 48.5-48.7 dB | |
  | 5 multipliers + 0, 5 bases | 48.6-48.8 dB | |

  The transcode adds about a quarter of the error BC4 already has. A wider search buys 0.7 dB at 5-20x the work.
- The shader's bit packing is checked against an independent EAC decoder written from the Khronos layout
  (`tools/bench/eac_pack_check.py`, a line-by-line mirror of the shader): 0 of 3,000 random blocks decode
  differently from the encoder's choice, unsigned and signed. On random blocks (all eight BC4 levels spread over
  the whole range: the worst case) the transcode is at 37 dB, max 29/255.
- The quality model is `tools/bench/bc_eac_proto.py <png>` (numpy, Pillow).

### 3.4 Wiring it into the texture cache (not done; what it needs)

Done later the same day, with BC1/BC2/BC3/BC7 -> ETC2 too: [mali-bc-transcode-2026-12-08.md](mali-bc-transcode-2026-12-08.md)
(`B4S_BC_TRANSCODE`, test APK `b4s-0.1.3-dev47-bc48.apk`). The plan below is what it follows.

Reuse B4S_TEX_MEM's machinery (mali-texture-memory.md §3): a transcoded image is, like a reduced one, sampled-only
with contents that are exactly guest memory's, and any other use promotes it to a full image first.

1. **Switch and detection:** `B4S_BC_TRANSCODE=auto|eac|off`; `auto` = on where `TexMem::Init` finds BC emulated (or
   absent) and `Instance::IsFormatSupported` gives the EAC formats sampled + transfer-dst.
2. **Image creation** (`Image::Image`, `ImageDesc::reducible` path in `FindImage`): for a reducible BC4/BC5 image,
   the Vulkan format becomes `eEacR11{Unorm,Snorm}Block` / `eEacR11G11{Unorm,Snorm}Block`; a flag on the image says so.
3. **Views** (`ImageView::ImageView`): a view asking for the guest BC format of a transcoded image takes the EAC
   format. Any other format (reinterpretation, texel loads) is a non-plain use: promotion.
4. **Upload** (`TextureCache::RefreshImage`, right after `tile_manager.DetileImage`): one dispatch of the shader from
   the detiled buffer into a scratch buffer of the same size, a barrier, then `runtime.UploadImage` with the
   unchanged copy regions.
5. **Copies, downloads, render/storage targets:** the existing promotion and overlap guards for reduced images (a
   transcoded image is never GPU-written, copied or read back).
6. **Cost:** about 1-2 days with a Poco check (`B4S_BC_TRANSCODE=eac` forced on Adreno: the picture must match;
   EAC is in hardware there too) and one Mali tester run. Risk medium: the view and promotion paths.

### 3.5 The rest, in order of value

- **BC1/BC3 -> ETC2 (+EAC alpha):** BC1 is the largest share of the failed allocations in the G99 logs (9x on
  PanVK). An ETC2 encoder shader (ETC1 individual/differential with the 8 intensity tables first; T/H/planar later)
  plus the BC4 path for BC3's alpha. 2-3 days with a quality check in the numpy model. Memory: BC1 9x -> 1x.
- **BC7 -> ETC2 RGBA8 first, ASTC 4x4 later:** BC7 decode in a shader (~300 lines) + the ETC2 encoder; ASTC needs a
  real encoder (3-5 days). BC7 is 4.5-5x on PanVK.
- **Disk cache** of transcoded mips keyed by a hash of the detiled blocks, if load times grow (1-2 days). The GPU
  transcode is cheap enough to try without it first.
- **Expected effect on the S10+ (inferred):** if ~80 % of its 785 MiB of images are BC textures at 5-9x, the
  transcoded set is ~100-150 MiB: about −550 to −650 MiB of Vulkan memory, and the texture bandwidth of every
  sampled BC texture divided by the same factor. Whether that lifts its 3.3 fps depends on what fills its 290 ms of
  `vkQueueSubmit` (passes, section 1; memory and swapping; the driver).

## 4. Files

- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_tbr.h`: `UploadOnce()`, `PrePass()`, their counters.
- `runtime/gpu/shadps4/video_core/buffer_cache/buffer_cache.{h,cpp}`: `UploadOnceMemo`, the memo in
  `SynchronizeMemory`, `UploadWindow`, `PrePassUpload`.
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.{h,cpp}`: `PrePass`, `ArmPrePass`, `PrePassCopy`,
  `SealPrePass` at every pass end (EndRendering, MaybeSplit, EnterDirectMode, LeaveDirectSegment), the stats line.
- `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.{h,cpp}`: `DrawRecord` arms the front of a new pass.
- `runtime/b4s/loader.c`: `B4S_PATCH_FILE`.
- `tools/bbprobe/make_patches.py`: `--resolution 270p` (500x280).
- `runtime/gpu/shadps4/video_core/host_shaders/bc45_to_eac.comp`: the transcode prototype (not built);
  `tools/bench/bc_eac_proto.py`, `tools/bench/eac_pack_check.py`: its quality model and packing check.
- `docs/DEVELOPMENT.md`: the three variables in the table.
- Build: `build/apk-test/b4s-0.1.3-dev45-mali46.apk` = the dev45 APK with only `lib/arm64-v8a/libmain.so` replaced
  (libmain md5 `9488493a9fe0e5d652c8444bd8a9654d`, built in `~/ag/mali46` on rn4qsla from the 12:44 tree plus the
  later `loader.c`/`buffer_cache` changes). It also carries the coordinator's `B4S_SRT_FAST` default ("ops").

## 5. Tester recipe (Galaxy S10+, Mali-G76; also fits a G52 or G57 phone)

Install `b4s-0.1.3-dev45-mali46.apk` (debug key, same certificate as the releases: installs over dev45). Pengaturan:
Super Ringan, Bayangan mati, driver faux123 v1.1.9 (the S10+ ran its battle on it; JimVulkan r10 ran out of memory).
Each run: the same Osaka free battle, at least 3 minutes, then Kirim Log. `/sdcard/B4S/env.txt`, one run per block:

```
# run 1: reference (this APK, switches off)
B4S_GPU_STATS=1
BB_FRAME_STATS=1
BB_TBR_STATS=1
```

```
# run 2: fewer render pass begins
B4S_GPU_STATS=1
BB_FRAME_STATS=1
BB_TBR_STATS=1
BB_TBR_UPLOAD_ONCE=1
BB_TBR_PREPASS=1
```

```
# run 3 (optional): run 2 at 270p; first copy patches-270p-shadow512-mobile-max-noshadow.bin (build/out, 1,460 B,
# SHA-256 415b50a4...) into /sdcard/B4S/boot/
B4S_GPU_STATS=1
BB_FRAME_STATS=1
BB_TBR_STATS=1
BB_TBR_UPLOAD_ONCE=1
BB_TBR_PREPASS=1
B4S_PATCH_FILE=/sdcard/B4S/boot/patches-270p-shadow512-mobile-max-noshadow.bin
```

Optional: run 2 again with `BB_GPU_PROFILE=2` added, for per-pass GPU time (the profiler's timestamps slow the GPU a
little). Afterwards env.txt back to empty (Pengaturan > Opsi Pengujian, or delete the lines).

What to read in game.log (battle part):

- `TBR: N render passes/frame ... begun again (... buffer copy X ...)`: run 2 should show the buffer-copy share near 0
  and N down by about that much; the `TBR: uploads:` line says how many uploads moved before their pass.
- `Submit: ... vkQueueSubmit X ms`: on PanVK this holds the GPU's time (224-294 ms a frame on the S10+ at dev45).
- `GPU stats` fps and `Frame stats`; game speed in the `perf` lines.
- Run 3: `B4S: B4S_PATCH_FILE=... replaces the launcher's patch file` and `Patches: 52 writes`.
- Any visual fault: a screenshot of missing or torn sprites, HUD or effects (they would point at the upload memo).

## 6. Next

1. The S10+ / G52 runs of section 5, and the X7's missing A60 arm when the owner offers the phone again. If run 2
   cuts `vkQueueSubmit` clearly, make `BB_TBR_UPLOAD_ONCE=1` + `BB_TBR_PREPASS=1` the launcher's default on Mali
   (GameActivity, next to the other Mali settings). Keep them off on Adreno for now (§1.3: GPU about +5 % on
   Turnip; `BB_TBR_UPLOAD_ONCE` alone merges the passes too, B1). A still pair with `TU_DEBUG=sysmem` in both arms
   would show whether Turnip's choice for the merged 3D pass is the cause; if so, the switches can be on everywhere.
2. The 270p preset in the launcher (section 2.3), if the testers' run 3 is playable and readable.
3. Wire BC4/BC5 -> EAC into the texture cache (section 3.4), then BC1/BC3 -> ETC2 (3.5). This is the largest memory
   lever left for PanVK.
4. Remaining begins on Mali: the new-target passes (75-86 a frame at Seimbang) are the game's own; the ~2 clears
   inside passes could take `BB_TBR_CLEARATT` on Mali once measured there.
