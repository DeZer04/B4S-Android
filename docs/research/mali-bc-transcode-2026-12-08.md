# BC textures as EAC/ETC2 on Mali: the GPU transcode (2026-12-08, agent BC48)

Follow-up of [mali-lowend-2026-12-08.md](mali-lowend-2026-12-08.md) section 3. PanVK (faux123 v1.1.9, JimVulkan r10)
accepts BC1-BC7 but keeps them decompressed: BC1 9x, BC7 5x, BC5 9x their size (`Texture memory:` start lines of the
tester logs). Mali samples ETC2 and EAC in hardware at the game's 4 or 8 bits per texel. This round makes sampled BC
textures EAC/ETC2 images and converts their blocks on the GPU at each upload.

**Short answer:**

- **Formats:** BC4 -> EAC R11, BC5 -> EAC RG11 (UNORM and SNORM), BC1 -> ETC2 RGB8A1 (BC1's transparent texels stay
  transparent), BC2/BC3/BC7 -> ETC2 RGBA8 (EAC alpha + ETC2 RGB); sRGB stays sRGB. BC6H is left as it is. Every
  mapping keeps the bytes per 4x4 block, so the upload's copy regions are the BC image's.
- **Switch:** `B4S_BC_TRANSCODE=auto` (default): on where the driver stores BC decompressed or has no BC, into the
  EAC/ETC2 formats it stores as blocks (probed at start). `off`; `all`, `eac` (BC4/BC5), `etc2` (BC1/BC2/BC3/BC7)
  or a list (`bc1,bc5`) force it on any driver that samples EAC/ETC2 (the Adreno check). Adreno/Turnip: auto = off.
- **Which textures:** the ones B4S_TEX_MEM may reduce (only sampled with normalized coordinates, in their own
  format): single-sample 2D and 2D-array BC textures, any size and level count, atlases included. Any other use
  (render/storage target, texel loads, size queries, another view format, copies, read-back) gets a BC image first
  through the same promotion as B4S_TEX_MEM.
- **PC validation** (lavapipe on rn4qsla, the shaders themselves): 0 packing errors in 43.0 M checked values (Mesa's
  ETC2/EAC decoder and an independent Python decoder agree with what the encoder meant); the BC7 decoder is
  bit-exact with Mesa's on 65,536 random blocks of every mode; on game pictures the transcode is at 48-50 dB (EAC)
  and 40.6-41.8 dB (ETC2) against the driver's decode of the BC input.
- **Memory (inferred):** on the S10+ battle (785 MiB of Vulkan images at dev45, of which the 112 reduced BC textures
  alone are 216 MiB) the BC part shrinks to 1/9 (BC1, BC5) to 1/5 (BC3, BC7): about -450 to -570 MiB of images,
  Vulkan memory 1.6 GB -> about 1.1 GB. Needs PanVK to expose EAC/ETC2 as blocks: the start line says so.
- **Test APK:** `build/apk-test/b4s-0.1.3-dev47-bc48.apk` (dev47 with only libmain replaced, libmain md5
  `a8ba1fe5b1a471184f97207dd97bec08`, versionCode 74, debug key c0bebd10...). Not run on a phone.

## 1. How it works

### 1.1 Start: the probe and the switch (`texture_cache/tex_mem.cpp`)

`TexMem::Init` already probes BC1/BC7 sizes (`Texture memory:` line). `InitTranscode` runs right after it:

1. It reads `B4S_BC_TRANSCODE` (`auto`/`otomatis`, `off`/`0`/`no`/`mati`, `all`/`on`/`1`/`yes`, `eac`, `etc2`, or a
   comma list of `bc1 bc2 bc3 bc4 bc5 bc7`).
2. For each of the 8 target formats (EAC R11/RG11 UNORM/SNORM, ETC2 RGB8A1 and RGBA8 UNORM/sRGB) it checks
   `Instance::IsFormatSupported` (sampled, transfer source and destination), `getImageFormatProperties2` (2D,
   optimal, no flags), then makes a 256x256 image and reads its size against its blocks' bytes, like the BC probe.
   In `auto` a format the driver inflates (above 2.5x) is not used.
3. `auto` turns on only where BC is emulated (the BC probe above 2.5x) or absent.

One line, for example (the PanVK values are expected, not yet seen):

```
Texture transcode: EAC R11 32 KiB for 32 KiB of blocks (1.0x), ETC2 RGBA8 64 KiB for 64 KiB of blocks (1.0x). B4S_BC_TRANSCODE=auto: on, the driver stores BC textures decompressed: sampled textures BC1 -> ETC2 RGB8A1, BC2 -> ETC2 RGBA8, BC3 -> ETC2 RGBA8, BC4 -> EAC R11, BC5 -> EAC RG11, BC7 -> ETC2 RGBA8
Texture transcode: EAC R11 32 KiB for 32 KiB of blocks (1.0x), ETC2 RGBA8 64 KiB for 64 KiB of blocks (1.0x). B4S_BC_TRANSCODE=auto: off, BC stored as is
```

`vk_instance.cpp`: the 8 formats join the format property table (`misc_formats`; `IsFormatSupported` asserts on
formats it has not queried) and the device enables `textureCompressionETC2` when the driver reports it.

### 1.2 Image creation (`texture_cache.cpp` FindImage, `image.cpp`)

`FindImage` makes a new image for a plain sampled binding (`ImageDesc::reducible`, B4S_TEX_MEM's flag) whose view
format is the image's own format with `TexMem::TranscodeFor(info)`: the target format, or none (mode off for that
format, target missing, not a single-sample 2D/2D-array BC texture). `Image::Image` checks the target with
`getImageFormatProperties2` (array layers, extent) and makes the image in it with no create flags (no mutable
format, no block texel views) and only transfer and sampled usage; `Image::transcode` holds the format.
`info.pixel_format` stays the guest's BC format: overlap resolution, page tracking, `mips_layout`, sizes and copy
regions keep working in guest terms. The image may also be reduced (B4S_TEX_MEM): both apply.

The driver's size of the same image in its BC format is queried (`vkGetDeviceImageMemoryRequirements`, the BC
image's flags and usage) for the statistics (`UniqueImage::bc_bytes`, counted out on release).

### 1.3 Sampled-only, as B4S_TEX_MEM's reduced images

`Image::SampledOnly()` (= `mip_skip != 0 || transcode`) replaces B4S_TEX_MEM's `mip_skip != 0` tests wherever the
point was "contents are guest memory's and the image is only sampled":

- `FindImage`: an image serves a request only if it is not sampled-only, or the request is a plain sampled binding
  and (for a transcoded image) its view format is the image's guest format (`serves`). This holds for the FindImage
  memo and for a resolved overlap; otherwise `PromoteImage` makes a BC image with the same description (dirty: it
  uploads every level from guest memory) and frees the transcoded one. Reasons logged: "bound other than as a
  texture", "texel loads, size queries or offsets", "sampled in another format".
- Overlap copies: `ExpandImage`, `ResolveDepthOverlap` and the left overlap never copy out of a sampled-only image;
  a GPU-written mip copied into one promotes it first.
- `FindImageFromRange` (buffer-aliasing copies and clears, texel-buffer sync) never returns one.
- `DownloadImageMemory` refuses one (it is never GPU-written).

`ImageView`: a view in the guest BC format of a transcoded image uses the EAC/ETC2 format. Any other format there
would be a missed promotion: it is logged (`ImageView: ... made as ... asked for as ...`, first 8) and the view is
still made in the image's format, never an invalid view of another class.

### 1.4 Upload (`TextureCache::RefreshImage`, `TileManager::TranscodeImage`)

After `tile_manager.DetileImage`, a transcoded image's detiled BC blocks go through one compute dispatch into a
staging buffer of the same size (device-local, storage-aligned); the copy regions are unchanged and only their
buffer offsets move to that buffer. Details:

- One thread per 4x4 block, 64 per group, the tiling pipelines' push-descriptor layout (source, destination,
  parameters in the stream buffer). Unaligned source offsets are bound at the aligned offset below and skipped in
  words by the shader.
- The top mips a reduced image leaves out are not converted (from `mips_layout[mip_skip].offset`).
- `FlushBarriers` before the dispatch (the detiler's write), `AccessBuffer` after it (compute read of the source,
  compute write of the staging range), so `UploadImage` puts the barrier before its copy.
- Pipelines are made on first use, one per shader (`Creating transcode pipeline ...` in the log, at most 5).

### 1.5 Statistics

Every 10 s from the texture collector (`TexMem::Report`), while the transcode is on and has made an image:

```
Texture transcode (B4S_BC_TRANSCODE=auto): 312 textures in EAC/ETC2 now, 61 MiB (430 MiB in their BC formats on this driver: 369 MiB saved); 1040 made, 2 back to BC, 1230 uploads (4.1 M blocks) since the start
```

The first 20 promotions: `Texture transcode: <addr> <w>x<h> <format> mips <n> back to its BC format (<why>)`. The
`Memory:` lines' "Vulkan images" drop by the saving.

## 2. The shaders

### 2.1 `host_shaders/bc45_to_eac.comp` (BC4/BC5 -> EAC R11/RG11)

The prototype of mali-lowend section 3.3, now in the build: parameters in a uniform buffer (`variant` bit 0 SNORM,
bit 1 two channels), word offsets, and two changes:

- **Fix:** the SNORM 8-value/6-value choice now compares the stored endpoints (-127 > -128 is the 8-value mode
  though both decode to -1). The test's random blocks showed it (a texel at +1 for -1, 2046 of 2047).
  `eac_pack_check.py`'s mirror has the same fix.
- **Faster, same output quality:** each texel's nearest of the 8 values by the 7 midpoints of the sorted values, and
  the multiplier 0 tried only on near-flat blocks (range under 64 of 2047). BC5 on lavapipe: 45.6 -> 19.8 ms per
  65,536 blocks.

### 2.2 `host_shaders/bc_to_etc2.comp` (BC1/BC2/BC3/BC7 -> ETC2), four variants (`SRC_BC1/2/3/7`)

- **Decode:** BC1 colours interpolated in float (BC2/BC3 always 4-colour); BC3 alpha like BC4; BC2 4-bit alpha;
  BC7 exactly (all 8 modes, partitions, anchors, p-bits, rotation, index selection; tables from the BPTC spec).
- **ETC2 RGB:** planar (a least-squares plane per channel, RGB676); differential for both flips, individual only
  where the halves differ more than the 3-bit delta holds (RGBA8 only; RGB8A1 has no individual mode); each half's
  mean as base, the 8 tables, each texel's nearest modifier (the unclamped cost worked out once per texel, the
  clamped one only where a channel passes 0 or 255); the best ETC1 code refined once from its indices. T and H
  (farthest-pair split, all 8 distances, both T orders, H with the distance's low bit given by the colour order)
  only when the block's error is still above 6 per texel.
- **BC1 transparency:** a block with BC1 transparent texels gets the opaque bit clear: differential with the
  punch-through tables (0, +b, transparent, -b) or T/H with index 2 transparent; planar never (it is opaque).
- **EAC alpha (RGBA8):** the 16 tables with the spanning multiplier and the centred base; multiplier 0 is never
  used (flat alpha takes table 13's modifier 0); fully opaque blocks are exact.
- **Search knobs for tests only:** `TRY_TH_ERROR` (T/H on every block: +0.01 dB for 3-4x the time) and
  `PLANAR_SEARCH` (floor/ceil of each planar colour: +0.1-0.2 dB for ~20 % more time). Both off.

## 3. PC validation

### 3.1 Method

`tools/bench/bc_transcode_vk_test.sh` on rn4qsla (WSL, Mesa 25.2.8 lavapipe):

1. Compiles each shader as `android.cmake` does (NDK r28c glslc, Vulkan 1.3) and runs `spirv-val`; compiles the
   test variants (`CHECK_OUTPUT`: binding 3 gets each texel's value as the encoder computed it from its own
   parameters, not from its bits; `CHECK_SOURCE`: the decoded BC block).
2. `bc_transcode_vk_test.cpp` runs the real SPIR-V on lavapipe over 1024x1024 of blocks, samples the BC input with
   lavapipe's BC decoders (the reference), and decodes the output with Mesa's ETC2/EAC decoder
   (`texcompress_etc.c` at Mesa commit 8ff175f0, compiled in through `bc_transcode_mesa_etc.c`: lavapipe has no
   ETC2 sampling). It counts the values where Mesa's decode differs from what the encoder meant (a packing error),
   the PSNR against the reference, and the dispatch time.
3. `etc2_check.py` decodes the same output with an ETC2/EAC decoder written from the Khronos layout (spec bit
   positions for planar) and counts its differences from the encoder and from Mesa.

Data: `tools/bench/bc_transcode_data.py` tiles four 512x512 crops of our own phone screenshots (X7 prep/battle/menu,
Poco battle; no game files read) into one 1024x1024 picture and encodes it with plain encoders: BC1 opaque, BC1 with
dark texels cut out, BC2/BC3 (alpha from luminance), BC4/BC4 SNORM (luminance), BC5/BC5 SNORM (a normal map from
the luminance as height), BC7 mode 6 (half the blocks with alpha); plus random blocks (BC1, BC3, BC4, BC5 SNORM,
BC7 with every mode and some reserved ones).

### 3.2 Results (the final shaders, libmain a8ba1fe5)

| set | output | mismatches (Mesa; Python) | PSNR R / G / B / A against the BC decode | lavapipe us/block |
|---|---|---|---|---|
| bc1 | ETC2 RGB8A1 | 0; 0 of 4,194,304 | 40.94 / 40.94 / 40.81 / exact | 0.33 |
| bc1a (cut-outs) | ETC2 RGB8A1 | 0; 0 | 41.81 / 41.71 / 41.58 / exact (transparency kept) | 0.42 |
| bc2 | ETC2 RGBA8 | 0; 0 | 41.04 / 41.13 / 40.88 / 47.18 | 0.29 |
| bc3 | ETC2 RGBA8 | 0; 0 | 41.04 / 41.13 / 40.88 / 49.04 | 0.28 |
| bc7 (mode 6) | ETC2 RGBA8 | 0; 0 | 40.71 / 40.75 / 40.62 / 48.58 | 0.34 |
| bc4 / bc4s | EAC R11 | 0; 0 of 1,048,576 | 49.81 / 49.82 (EAC scale) | 0.13 / 0.18 |
| bc5 / bc5s (normal map) | EAC RG11 | 0; 0 of 2,097,152 | 48.11, 48.01 / 48.07, 47.95 | 0.30 / 0.28 |
| random bc1 / bc3 / bc4 / bc5s / bc7 | as above | 0; 0 | 25.0 / 24.8 (A 35.6) / 35.6 / 35.5 / 20.2 (A 42.4) | 0.6 / 0.4 / 0.15 / 0.24 / 0.53 |

- **Source decoders:** BC7 (random blocks, every mode): 0 of 4,194,304 values differ from lavapipe's BPTC decode.
  BC1/BC2/BC3: within 1 (Mesa truncates the interpolation, the shader rounds); random BC3 alpha: 702 values within
  2 (llvmpipe's DXT5 alpha interpolation).
- **Context:** the test's BC1 encoder is itself at 37.8-38.2 dB against the picture; the transcode adds an error at
  ~41 dB, so the picture through BC1 -> ETC2 is at ~36.2 dB, about 1.8 dB below sampling the BC1 directly. For BC7
  (normally 45+ dB) ETC2 is a clear step down: "a first step", as planned; ASTC 4x4 is the format for it.
- **ETC2 modes used** on the bc1 set: planar 62.5 %, differential 31.9 %, H 2.9 %, T 2.6 %.
- **GPU time (inferred):** lavapipe here (16 threads, 8-wide AVX2) does 0.13-0.42 us per block. A Mali-G57 MC2 has
  roughly half to a third of that throughput, so a 1024x1024 BC1 or BC5 texture (65,536 blocks) costs about
  40-80 ms of GPU time at upload, a G76 MP12 less than lavapipe. That is load time, and a hitch if a texture
  streams in mid-battle.

The EAC prototype checks still pass: `python -I tools/bench/eac_pack_check.py` (0 of 3,000 random blocks decode
differently; its mirror is the prototype's search) and `bc_eac_proto.py` (49.8-49.9 dB on the whole prep.png, 48 dB
on the earlier crop).

### 3.3 Build

`ssh rn4qsla`, `~/ag/bc48`, under `/home/worklabs/ag/b4s-ps4.buildlock`: dev47's sources (`b4s_audio46_base.tar` +
`b4s_t47_overlay.tar`) plus this round's 14 files (`bc48_overlay.tar`), script
`scratchpad/bc48/bc48_build.sh` (from `sh/t47_build.sh`). Clean build: 280 warnings, the same as t47's build, none
in the changed files. libmain stripped: 21,063,712 bytes, md5 `a8ba1fe5b1a471184f97207dd97bec08`.

## 4. Expected effect

- **S10+ (G76, faux123, Super Ringan, dev45 battle):** Vulkan images 785 MiB, Vulkan memory 1,618 MiB, RSS 3.3 GB,
  2.6-3.3 fps. The 112 reduced BC textures are 216 MiB there (1,008 MiB at full size). Transcoded, those alone take
  ~25-45 MiB. If BC textures are 75-85 % of the 785 MiB (atlases and textures under 1024 px included: a BC3 atlas
  of 4096x2048 takes 40 MiB on PanVK in the G99 logs, 8 MiB as ETC2), images drop by about 450-570 MiB and Vulkan
  memory to about 1.1 GB (inferred). Texture bandwidth of every transcoded texture drops by the same factor.
- **G57/G52 (G99, G85):** the same ratios (BC1 9x, BC5 9x, BC3 5x, BC7 4.5x in the G99 logs) on a smaller live set.
- **Adreno (Turnip):** nothing in auto (BC is native).
- Whether fps follows depends on what fills the S10+'s ~290 ms `vkQueueSubmit` (mali-lowend section 1); the memory
  and the low-memory kills are the sure part.

## 5. Not done, risks

- **Formats:** BC7 -> ASTC 4x4 (needs a real ASTC encoder, 3-5 days) for BC7 quality; BC6H stays decompressed.
  ETC2 quality: a better T/H search and more base candidates would gain on sharp colour edges (the worst texels are
  36-58 of 255 on hard 3+-colour blocks).
- **Disk cache** of transcoded mips (keyed by a hash of the blocks) if the load time grows too much on G52/G57.
- **Stock Mali drivers (no BC at all):** auto turns on, and sampled textures work; but any promoted BC image (texel
  loads, other formats) and non-reducible BC images still need BC: a full stock-driver path needs the transcode for
  those too (or a BC decode to RGBA8).
- **Risks, in the order to watch:**
  1. A use the promotion does not see: an image view or copy of a transcoded image in another format. Logged
     (`ImageView: ... asked for as`); the view is made in the image's format, so a wrong picture rather than a lost
     device.
  2. Promotion thrash: a texture sampled plain by one shader and by texel loads in another is promoted once (one
     way), but each promotion re-uploads it as BC (decompressed on PanVK): many `back to its BC format` lines for
     the same addresses would show it.
  3. GPU time at load and mid-battle uploads (section 3.2); the first upload of each kind also creates its pipeline.
  4. PanVK exposing EAC/ETC2 at all, and keeping them as blocks: the start line tells.
  5. Shader compilers: the BC7 variant is ~85 KB of SPIR-V with local arrays (register spills on Bifrost).

## 6. Phone checks

### 6.1 Poco X6 (Adreno 710): the picture must not change (owner's go-ahead needed; not run)

Adreno samples BC, EAC and ETC2 in hardware, so forcing the transcode there checks the whole path (views,
promotions, uploads, barriers) against the BC picture:

```
PHONE_OK=1 SERIAL=<ip:port> COOL=40 bash tools/phone/bc_transcode_check.sh bc48
```

Three `battle_bench.sh` runs of the Osaka route (90 s each): `B4S_BC_TRANSCODE=off`, `=all`, and `=all` with
`B4S_TEX_MEM=low` (transcoded and reduced images together); it installs the test APK when the phone's libmain
differs and puts env.txt back to the defaults. Its summary, per run:

- the `Texture memory:` / `Texture transcode:` start lines (all: "forced on: sampled textures BC1 -> ...");
- the last `Texture transcode (...)` line: textures and MiB in EAC/ETC2 (on Turnip "saved" is ~0: BC is native);
- promotions and errors (`ImageView: ... asked for as`, `TranscodeImage:`, failed views): errors must be 0;
- PSNR of menu.png, prep.png and battle.png against the off run (menu and prep should be close; battle moves),
  then a look at the screenshots side by side: same textures, no garbage, character faces and UI text unchanged
  apart from slight colour noise.
- fps: the same within noise (the transcode only adds GPU work at uploads).

### 6.2 Tester recipe (Galaxy S10+ G76; also a G57 or G52 phone)

Install `b4s-0.1.3-dev47-bc48.apk` (debug key, same certificate as the releases; versionCode 74 installs over
dev47). Same settings as their last runs (S10+: Super Ringan, shadows off, faux123 v1.1.9). Each run: the same Osaka
free battle for at least 3 minutes, then Kirim Log. `/sdcard/B4S/env.txt`, one run per block:

```
# run 1: reference (transcode off)
B4S_GPU_STATS=1
BB_FRAME_STATS=1
B4S_BC_TRANSCODE=off
```

```
# run 2: the transcode (default on this driver)
B4S_GPU_STATS=1
BB_FRAME_STATS=1
```

```
# run 3 (only if run 2 looks wrong): EAC only, to tell BC4/BC5 from the ETC2 formats
B4S_GPU_STATS=1
BB_FRAME_STATS=1
B4S_BC_TRANSCODE=eac
```

Two screenshots of the same close-up (the battle preparation screen with the character) in run 1 and run 2.
Afterwards env.txt back to empty.

What to read in game.log:

- **Start:** `Texture transcode: EAC R11 ... (1.0x), ETC2 RGBA8 ... (1.0x). B4S_BC_TRANSCODE=auto: on, the driver
  stores BC textures decompressed: ...`. "not supported", a ratio above 2.5x, or "off" means no transcode on that
  driver: send the line.
- **Every 10 s:** `Texture transcode (B4S_BC_TRANSCODE=auto): N textures in EAC/ETC2 now, X MiB (Y MiB in their BC
  formats on this driver: Z MiB saved)`.
- **`Memory:` lines:** "Vulkan images" (S10+ run 1 ~785 MiB; run 2 expected ~250-350 MiB) and "Vulkan memory"
  (1,618 -> ~1,100 MiB), RSS.
- **Speed:** `GPU stats` fps, `Submit: ... vkQueueSubmit X ms` per frame, game speed in the `perf` lines; the time
  from 出陣 to the battle (uploads now run the transcode).
- **Problems:** `back to its BC format` lines (a few are fine; the same address again and again is thrash),
  `ImageView: ... asked for as` (must be absent), `Creating transcode pipeline` (at most 5), a crash notice, or
  Android killing the app (it should happen less).
- **Picture:** garbage, black or wrong textures, blocky colour edges, broken transparency on foliage or UI.

## 7. Files

- `runtime/gpu/shadps4/video_core/host_shaders/bc45_to_eac.comp` (prototype, now built and fixed),
  `bc_to_etc2.comp` (new); `runtime/gpu/android.cmake` and `host_shaders/CMakeLists.txt`: the 5 shader headers.
- `texture_cache/tex_mem.h`, `tex_mem.cpp`: `B4S_BC_TRANSCODE`, the target probe (`ProbeTarget`, `InitTranscode`),
  `TranscodeFor`, the accounting and the 10-s line.
- `texture_cache/image.h`, `image.cpp`: `Image::transcode`, `SampledOnly()`, the EAC/ETC2 image, `UniqueImage::
  bc_bytes`/`transcoded`.
- `texture_cache/image_view.cpp`: the view format.
- `texture_cache/texture_cache.h`, `texture_cache.cpp`: `InsertImage(..., transcode)`, FindImage (`serves`, the
  memo, promotion, creation), the sampled-only guards, `PromoteImage`'s log, `RefreshImage`.
- `texture_cache/tile_manager.h`, `tile_manager.cpp`: `TranscodeImage`, `GetTranscodePipeline`.
- `renderer_vulkan/vk_instance.cpp`: the formats' properties, `textureCompressionETC2`.
- Tests: `tools/bench/bc_transcode_vk_test.{cpp,sh}`, `bc_transcode_fetch.comp`, `bc_transcode_mesa_etc.c`,
  `etc2_check.py`, `bc_transcode_data.py`; `eac_pack_check.py` (SNORM fix). Phone: `tools/phone/bc_transcode_check.sh`.
- `docs/DEVELOPMENT.md`: `B4S_BC_TRANSCODE` in the table.
