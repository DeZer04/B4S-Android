# BC textures on Samsung Xclipse: radv-xclipse (Galaxy S26) and Samsung's driver (Galaxy A56) (2026-12-09)

**Status: root cause from the two tester logs and the radv-xclipse source; fix `B4S_XCLIPSE_BC` in libmain (built,
no new warnings, host-tested). Not run on an Xclipse phone (we have none). The S26's black, slow cutscene is most
likely NOT a BC problem: see section 1.4.**

## Short answer

- **Xclipse hardware samples BC1-BC3 only.** BC4-BC7 need the driver's help, and the two drivers differ:
  - **radv-xclipse** (JimVulkan, v1.9.0 = Mesa 27.0-devel cc87fdf, the S26 log) decodes BC4-BC7 itself at each
    upload into a hidden plane (BC7 -> a BC3 carrier, BC4/BC5 -> EAC). It offers them for sampling and copies, but
    its image format query refuses every emulated format with **`BlockTexelViewCompatible`**
    (`radv_formats.c` 1356-1360). The renderer asks for exactly that on every BC image. Storage is not the problem
    (extended usage makes the driver skip the usage check, line 1275), so the renderer's retry without storage
    could not help.
  - **Samsung's driver** (SPAL 25.3.21, the A56 log) has **no BC4/BC5/BC6H/BC7 at all**: no sampled, transfer-source
    or transfer-destination feature (the start lines "Surface format ... Bc7UnormBlock ... is not fully supported").
    No set of flags helps there.
- **What the renderer did:** it logged `image format BcN type 2D is not supported (flags { MutableFormat |
  BlockTexelViewCompatible | ExtendedUsage }, usage { TransferSrc | TransferDst | Sampled | Storage })` for each
  image (S26: 208 in `game.log`, 20 in `game-prev.log`; A56: 18) and **made the image anyway with the refused
  flags**; no allocation failed and no fallback was used.
  - On radv-xclipse the driver does not check the flags at creation and still decodes the uploads, so these
    textures most likely showed. This is invalid API use and log spam, not a lost picture: the S26 battles ran at
    60 fps with no texture complaint.
  - On Samsung's driver the BC4-BC7 images cannot be sampled, so every BC4/BC7 texture was black. That is the dark
    3D background of the A56 stage select (`stage-select-gelap-20261209.jpg`: the UI, BC1-BC3/RGBA, is fine).
- **The S26 cutscene (black, 1-2 fps):** the GPU itself takes 630-830 ms a frame (the GPU thread is blocked on GPU
  ticks 98 % of the time, 6-10 ms on the CPU). In those 43 s there is 1 BC error, against 207 during 60-fps play.
  The one new signal at its start is a texture view asking for 3 mip levels of the 1-level 1920x1080 D32S8 depth
  image 0x1058a58000 (`barrier for mips 0+3 ... clamped to the image`; only this log of the 243 tester logs has
  it). Since 2026-12-08 the barrier is clamped, but the image view is not: it is made with 3 levels on a 1-level
  image. This is the lead (section 1.4). It is not fixed here: the fix would touch every GPU, so it is the owner's
  call.
- **The fix, `B4S_XCLIPSE_BC=auto` (default) | `off`.** It is decided per format from the driver's own queries,
  not the GPU name, and changes nothing where the driver takes the usual flags:
  - **The format is refused but can be sampled (radv-xclipse BC4-BC7):** the image is made with fewer flags that
    the driver takes: `{ MutableFormat }` and `{ TransferSrc | TransferDst | Sampled }`. That means no storage, no
    extended usage and no block texel views. Every user of such an image fits this (section 2.2).
  - **The format cannot be sampled at all (Samsung BC4/BC5/BC7):** `B4S_BC_TRANSCODE=auto` turns on for those
    formats only. It makes them EAC/ETC2 for every texture binding in their own format, texel loads and size
    queries included, using the Mali transcode shaders. An image made in BC while its shader was still compiling
    is made again in EAC/ETC2 once the shader is ready.
  - Each format's choice is logged once (`Texture formats (B4S_XCLIPSE_BC): ...`). `off` restores the earlier
    path exactly.
- **Build:** `build/xclipse/libmain.so`, 21,111,424 bytes, sha256 `c1c464aa...062d29` (section 3). A clean build
  gives 280 warnings, the same lines as the freeze build: none new and none in the changed files.
- **Host test:** 28,441 checks, 0 failed. Drivers that take the flags get byte-for-byte the queries, flags, usage
  and result the old code had (20,000 random drivers plus named ones). radv-xclipse BC7 gets `{ MutableFormat }`,
  and Samsung BC7 is refused (section 4).

## 1. What the logs and the drivers say

### 1.1 The two logs

| | Galaxy S26 (SM-S942B), Xclipse 960 | Galaxy A56 (SM-A566B), Xclipse 540 |
|---|---|---|
| log | `Xclipse 960 .../b4s-log-1.0-20261208-230934.zip` (`game.log`, `game-prev.log`) | `Xclipse 540 .../b4s-log-1.0-20261209-000644.zip` (`game-prev.log`; `game.log` is a Turnip try: no device) |
| driver | radv-xclipse 27.0.0-devel-cc87fdf (imported), Vulkan 1.4.368 | Samsung SPAL 25.3.21, Vulkan 1.3.304 |
| start warnings | none for BC (only A2B10G10R10 SNORM/SINT, R32G32B32) | BC4 UNORM/SNORM, BC5 UNORM/SNORM, BC6H U/SFLOAT, BC7 UNORM/sRGB: `missing features={ SampledImage \| TransferSrc \| TransferDst }` |
| `Texture memory:` | `BC1 ... 32 KiB (1.0x), BC7 0 KiB for 64 KiB (0.0x)`: the BC7 probe image was refused | the same (no BC7 at all) |
| `Texture transcode:` | `auto: off, BC stored as is` | the same: no fallback for the missing formats |
| `is not supported (flags` errors | `game.log` 208: BC7 UNORM 147, BC4 UNORM 43, BC5 SNORM 18; `game-prev.log` 20 (BC7 12, BC4 8) | 18: BC7 UNORM 12, BC4 UNORM 6 |
| flags / usage in every error | `{ MutableFormat \| BlockTexelViewCompatible \| ExtendedUsage }` / `{ TransferSrc \| TransferDst \| Sampled \| Storage }` | the same |
| picture | battles 60 fps, no texture complaint; one cutscene black at 1-2 fps | menus 60 fps, 3D background dark |

The usage still shows `Storage` because the renderer's retry without storage was refused too, and the code then
logged the usage it had restored.

### 1.2 Why radv-xclipse refuses (source of the exact build, github.com/JimVulkan/radv-xclipse at cc87fdf)

- `radv_physical_device.c` 3116-3124: `emulate_bc` is on for every Xclipse GPU (`gfx11_shader_core`) unless
  `RADV_XCLIPSE_NO_BC_EMU=1`. By default BC7 shares memory with its BC3 carrier, and BC4/BC5 share theirs with EAC.
- `radv_formats.c` 738-750: for an emulated BC4-BC7, optimal-tiling features are cut to sampled, linear filter,
  transfer source and destination, and blit source. No storage, no colour attachment.
- `radv_formats.c` 1275-1276: extended usage clears the usage the query checks. So `Storage` under extended usage
  is not refused.
- `radv_formats.c` 1356-1360: `BLOCK_TEXEL_VIEW_COMPATIBLE` (or sparse residency) on an emulated format means
  unsupported. **This is the refusal.** BC1-BC3 are not emulated (the texture unit decodes them), so they pass.
- Uploads: `radv_meta_copy.c` 403-497 transcodes each `vkCmdCopyBufferToImage` into an emulated image straight from
  the source buffer, and 1022-1068 does the same for image-to-image copies. Views in the BC format are sent to the
  hidden plane (`radv_image_view.c` 598-616). `vkCreateImage` does not look at the refused flag. The images the
  renderer made therefore worked for sampling. A block texel view (an uncompressed view) of such an image would
  read the carrier's bytes, not the BC7 blocks, and a shader write through it would never be decoded.

The README's advice to Winlator users to turn off their own BCn emulation is about this same driver-side decode.

### 1.3 What the renderer did with a refused BC image

`Image::Image` (`image.cpp`, before this change):

1. It asked for `flags = MutableFormat | ExtendedUsage | BlockTexelViewCompatible` (the last because
   `IsBlockTexelViewSupported()`: BC1 takes it) and `usage = TransferSrc | TransferDst | Sampled | Storage`.
2. When that was refused, it asked again without storage (engine: AMD's Windows driver and BC6H). That was refused
   too, so the usage was restored.
3. It logged the error and **made the image with the refused flags and usage**. `supported_samples` became 1.
   Uploads stayed buffer copies (`TextureCache::RefreshImage`).

`TexMem`'s probe (`ProbeSize`) used the same flags, so its BC7 image was refused: `BC7 0 KiB (0.0x)`. The
transcode's `auto` then saw "BC1 native, not emulated" and stayed off. On Samsung's driver nothing caught the
missing formats.

### 1.4 The S26 cutscene: black at 1-2 fps

Facts from `game.log`:

- The slow part is 62 frames in about 43 s (monotonic 84196-84239 s; the tester's "about 4 minutes" is not all in
  this log). Frames take 630-830 ms. The `Frame stats` lines say `GPU ticks 98.4-98.8 %`: the GPU command thread
  waits for the GPU almost all the time, and is on the CPU only 6-10 ms a frame. It stays slow with as few as
  250-650 draws a frame, so the cost per frame is fixed, not per draw.
- No image is registered in it. Uploads are 0.8 MB a frame, the CPU-written 768x64 RGBA32F texture of the frames
  before too.
- **BC: 1 error in those 43 s** (one BC4 image), against 207 during play at 60 fps before and after. radv-xclipse
  decodes BC only at uploads and copies into BC images, and this window has none.
- **What starts with it:** `GetBarriers: Image 0x1058a58000 (D32SfloatS8Uint, 1 mips, 1 layers): barrier for mips
  0+3, layers 0+1 clamped to the image`, first at line 2759. The first 775-ms frame follows at line 2775. The
  message is capped at 8 lines, and all 8 are in this window. No other of the 243 tester logs has it. The clamp
  is from 2026-12-08: before it, the same situation was an assert (`image.cpp`'s comment: a POCO F4 "barrier for
  mip 1" of a one-mip D32S8 after 30 minutes, an SD 870 after 6.7 minutes).
- The clamp covers the barrier only. The `ImageView` constructor (`image_view.cpp`, `level_count =
  info.range.extent.levels`) makes the view with 3 levels on a 1-level image; it clamps only for B4S_TEX_MEM's
  `mip_skip`. On RADV that gives a descriptor whose last level is 2. Sampling levels 1-2 then addresses memory
  past the depth image.

**Lead (inferred, not proven):** this cutscene samples the 1920x1080 depth buffer through a 3-level view (depth of
field or a downsample). On radv-xclipse the reads past the image would fault in the GPU's page tables, and the
Xclipse kernel driver's fault handling would cost hundreds of ms a frame and leave black output. On Turnip such
reads are cheap. To confirm: the same cutscene with the kernel log (`dmesg` / `logcat -b kernel`: amdgpu "page
fault" lines), or a test libmain that clamps the view's level count to the image's levels, as the barrier already
is (`ImageView`: `level_count = min(level_count, image.HostLevels() - base_level)`), or that recreates the depth
image with the levels asked for. Either touches every GPU, so it is left to the owner. `B4S_XCLIPSE_BC` does not
change it.

## 2. The fix: `B4S_XCLIPSE_BC`

### 2.1 The decision (`texture_cache/bc_create.h`, `BcCreate::Choose`)

One function, used by `Image::Image` and `TexMem`'s probe. It is given the driver's image format query for the
image's format, type and tiling:

1. Flags and usage as asked: taken unless the answer is "format not supported".
2. Without storage, when storage was asked for: taken when supported. Another error makes the image as asked.
   Steps 1 and 2 are the old code, query for query.
3. **New, BC formats only, `B4S_XCLIPSE_BC` not off:** usage `TransferSrc | TransferDst | Sampled` with these
   flags, the first one supported wins:
   - the flags minus extended usage;
   - also minus block texel views;
   - also minus mutable format.

   Flags that do not concern the format are kept (a 3D image's 2D array / 2D view compatibility). A set already
   asked for is skipped.
4. Refused: made as asked, as before.

`Image::Image` makes the image with the choice. If it took fewer flags it sets `Image::bc_plain`; if nothing was
taken, the format is noted for the transcode (2.3).

### 2.2 radv-xclipse: BC4-BC7 with fewer flags (`Image::bc_plain`)

The query succeeds at "minus block texel views": flags `{ MutableFormat }` (plus the volume flags of a 3D image),
usage `{ TransferSrc | TransferDst | Sampled }`. `supported_samples` comes from that query. Every user of the image
fits:

- **Uploads:** `RefreshImage` -> `Runtime::UploadImage`: buffer copies. The driver transcodes them as before.
- **Copies:** `vkCmdCopyImage` between size-compatible formats needs no create flag. The overlap copies
  (`CopyImage`, `CopyMip`) keep their transfer usage.
- **Views:** the texture cache could, in theory, give a BC image to an uncompressed request of the same block size
  and block count at the same address (`ResolveOverlap`, `IsVulkanFormatCompatible(BC7, R32G32B32A32)` is true).
  The Mali transcode logs show B4S never does: 12 sessions with transcoding (G57, G76, G720, G925; up to 580 BC
  textures each, battles and menus) have 0 "back to its BC format" promotions and 0 `asked for as` view errors. A
  transcoded image asked for in another format would have shown both. As a safety net, `ImageView` makes a
  `bc_plain` image's views only in formats its flags allow:
  - its own format;
  - another format of its compatibility class, when it has mutable format;
  - a size-compatible format, when it has block texel views.

  Anything else is logged (first 8: `ImageView: ... made with flags ..., asked for as ...; viewed as ...`) and made
  in the image's own format. A wrong picture is better than an invalid view.
- **Storage:** no storage T# has a BC format (GCN cannot write BC), so no storage binding reaches a BC image. The
  view guard logs one if it ever happens.
- **`TexMem` probe:** it makes the BC7 probe with the same fewer flags. The `Texture memory:` line now shows
  radv-xclipse's real BC7 size: 64 KiB, 1.0x, with the default carrier sharing (inferred from the driver's
  layout). Before, it showed 0.

Nothing else on radv-xclipse changes: BC1-BC3 take the usual flags, and every BC format can be sampled, so the
transcode stays off. One line per format and image type is printed, for example (expected):

```
Texture formats (B4S_XCLIPSE_BC): the driver refuses Bc7UnormBlock 2D with flags { MutableFormat | BlockTexelViewCompatible | ExtendedUsage }, usage { TransferSrc | TransferDst | Sampled | Storage }; such images are made without { BlockTexelViewCompatible | ExtendedUsage } and { Storage } (flags { MutableFormat }, usage { TransferSrc | TransferDst | Sampled }): viewed in their own format class, filled by buffer copies
```

### 2.3 Samsung's driver: BC4/BC5/BC7 transcoded (`tex_mem.cpp`, `texture_cache.cpp`)

- **At start** (`TexMem::InitTranscode`): every guest BC format without sampled, transfer-source and
  transfer-destination features is "unsampleable". That is the same test as the start warnings. In `auto`, when
  the driver keeps BC as is (BC1 native), the transcode now turns on for exactly those formats, where before it
  was off:

  ```
  Texture transcode: EAC R11 32 KiB for 32 KiB of blocks (1.0x), ETC2 RGBA8 64 KiB for 64 KiB of blocks (1.0x). B4S_BC_TRANSCODE=auto: on for the BC formats the driver cannot sample (B4S_XCLIPSE_BC): sampled textures BC4 -> EAC R11, BC5 -> EAC RG11, BC7 -> ETC2 RGBA8
  ```

  sRGB and SNORM keep their own targets. Such a format also takes a target the driver inflates (above 2.5x; any
  picture beats none). The A56 log shows EAC and ETC2 at 1.0x anyway. An explicit `B4S_BC_TRANSCODE` value
  (`off`, `eac`, a list) is still obeyed.
- **Which images** (`TextureCache::FindImage`, `sample_any`): every texture binding (not storage) whose view format
  is the guest's BC format, when that format is unsampleable and transcoded (`TexMem::MustTranscode`). Texel loads,
  size queries and offsets are included. The transcoded image has the BC image's size and levels; only
  B4S_TEX_MEM's reduced images need normalized coordinates, and those keep needing them. `serves` lets such a
  binding use a transcoded image with all its levels. A reduced image wanted by one gets all its levels in
  EAC/ETC2.
- **Shader not ready yet:** the transcode shaders are compiled on their own threads (`B4S_TRANSCODE_ASYNC`, the
  freeze fix). An image made before its shader is ready is made in BC, which this driver cannot sample, and is
  marked `Image::transcode_wanted`. So is a BC image made by an overlap copy (`ExpandImage`: a BC view of an
  uncompressed image). The next `FindImage` of a texture binding in its own format makes it again in EAC/ETC2 from
  guest memory, once the shader is ready and unless the GPU wrote it (`PromoteImage(..., transcode)`;
  `Texture formats ...: made again in EAC/ETC2`). The flag is set only in those two places, so a texture promoted
  to BC for another use is never turned back. A promotion stays one-way, and nothing can thrash.
- **What stays without a picture:** a BC4-BC7 image this driver cannot sample, made other than for a texture
  binding in its own format: a view in another format, or an image the GPU wrote. B4S has shown neither on Mali
  (2.2). Also BC6H, which the transcode cannot make and B4S does not use in any log. Such images are counted, and
  the first 8 are logged (`made in its BC format, which the driver refuses`). Every 10 s with the transcode
  stats: `Texture formats (B4S_XCLIPSE_BC): N BC textures made in a format the driver refuses, M made again in
  EAC/ETC2`.

### 2.4 What stays as it was

- **Every driver that takes the usual flags** (Adreno/Turnip, PanVK, RADV for BC1-BC3, AMD's BC6H without storage)
  gets the same queries, flags, usage, result and log as before. The host test proves this for the decision code.
  Those drivers can sample every BC format, so `MustTranscode` is false, `sample_any` and `remake` are false in
  `FindImage`, and the transcode's `auto` decision is unchanged.
- **A driver without any BC format** (stock Mali, the X7 Pro's own driver) also counts as "refusing". `auto`
  already transcoded all BC there ("on, no BC formats"). It now also transcodes non-reducible texture bindings, can
  make images again once a shader is ready, and accepts inflated targets. That stock-Mali path was not usable
  before (a G57 on its own driver crashed in `libGLES_mali.so` at the first frame); 1.0.3 offers PanVK there
  anyway.
- **`B4S_XCLIPSE_BC=off`** (`0`, `no`, `mati`): the images are made with the refused flags and logged per image, as
  before; no transcode for unsampleable formats. It is read once at start, and the setting is printed.

## 3. Build

`ssh rn4qsla`, WSL, `~/ag/xclipse` (a copy of `~/ag/freeze/src`, that is HEAD with the freeze fixes, plus the
8 files of this change, byte for byte as in the working tree). The cmake line is `freeze_build.sh`'s (r10's), and
the build ran under `flock -x /home/worklabs/ag/b4s-ps4.buildlock`. Script:
`scratchpad/xclipse/sh/xclipse_build.sh`.

- Clean build (`CLEAN=1`, the build folder removed first): `[615/615] Linking CXX shared library libmain.so`.
  **280 warnings, the same 280 lines as the freeze build** (`comm` of the path-normalized lines: 0 new), and 0 in
  the changed files.
- `build/xclipse/libmain.so` (stripped): **21,111,424 bytes, sha256
  `c1c464aa86955632e84e1366dec6da49980c4947d9fe970a127910405f062d29`**, md5 `0829b9d0b180633c41dbe88aa08e5ebe`.
- The 8 source files in `~/ag/xclipse/src` have the same md5 as this working tree.

## 4. Host test (`scratchpad/xclipse/test/bc_create_test.cpp`)

Compiled with clang 18 (`-Wall -Wextra`, 0 warnings) on rn4qsla against the tree's `bc_create.h` and
Vulkan-Headers. Result: **28,441 checks, 0 failed.**

- **Old path kept:** a copy of the old `Image::Image` query code and of the old `ProbeSize` code runs side by side
  with the new code against stub drivers. The calls, flags, usage, result (which gives the sample counts) and
  error log must be identical. The stubs:
  - takes everything (Turnip, PanVK);
  - RADV native BC1;
  - AMD BC6H without storage;
  - answers another error;
  - storage retry answers another error.

  Each runs with three flag sets, with the switch on and off. Then 20,000 random drivers (any answer to any query)
  over every flag and usage set the renderer makes. Wherever the switch is off, the format is not BC, or the old
  code did not log "not supported", the new code is identical. Where it logged, the old queries come first, and a
  plain choice never has storage or extended usage and keeps the volume flags.
- **radv-xclipse:** `radv_get_image_format_properties`' rules for an emulated format are modelled from the source.
  BC7 2D gives `{ MutableFormat }` / `{ TransferSrc | TransferDst | Sampled }` after 4 queries. 3D keeps
  `2DArrayCompatible | 2DViewCompatibleEXT`. BC1 is taken as asked. The old code is shown to log the error and keep
  the refused flags, as in the log.
- **Samsung:** no features gives Refused, as asked, after 5 queries and with no per-image error (noted once
  instead). With the switch off, 2 queries and the error, as before.
- **Not BC** (A2B10G10R10 SNORM refused outright): refused after the old 2 queries and logged as before. Fewer
  flags are never tried.

Not host-tested: the `FindImage`/`TexMem` wiring (`sample_any`, making an image again, the transcode's `auto`
decision). It needs the texture cache and a device, and is checked by reading the code against 2.3/2.4.

## 5. Open risks, and what a tester run should show

- **No Xclipse phone was used.** The radv-xclipse result rests on its source at the exact commit in the log. The
  Samsung result rests on the start warnings and the screenshot.
- **S26 (radv-xclipse):** the picture should not change. The `image.cpp:547 ... is not supported` errors are gone,
  replaced by one `Texture formats (B4S_XCLIPSE_BC)` line per BC4/BC5/BC7 format, and `Texture memory:` shows BC7 at
  ~64 KiB. **The cutscene will very likely still be slow and black** (1.4).
- **A56 (Samsung driver):** the stage select's 3D background and the battles must show their BC7/BC4 textures.
  Watch:
  - the `Texture transcode:` start line ("on for the BC formats the driver cannot sample");
  - the two `shader made in N ms on its own thread` lines (Samsung's compiler on the ~85 KB BC7 shader is untried);
  - `made again in EAC/ETC2` lines at start;
  - the 10-s stats.

  BC7 through ETC2 RGBA8 is at about 41 dB of the BC decode (mali-bc-transcode-2026-12-08.md): slightly softer
  colour edges than BC7. Each BC4/BC5/BC7 upload costs a compute dispatch.
- **Images that stay black on Samsung:** the counter tells. If it grows, the missing piece is a BC -> RGBA8 decode
  for non-texture uses, which does not exist yet.
- **radv-xclipse with `RADV_XCLIPSE_NO_BC_EMU=1`** hides BC4-BC7 like Samsung's driver, and then the transcode path
  is used.

Tester recipe:

- **S26:** play as before to the same cutscene, then send the log. For an A/B, put `B4S_XCLIPSE_BC=off` in
  `/sdcard/B4S/env.txt` and the old errors come back.
- **A56** (the phone's own driver, not Turnip): stage select, a battle and a cutscene, with a screenshot of the
  stage select. Then `B4S_XCLIPSE_BC=off` for the old dark picture.

## 6. Files

- `runtime/gpu/shadps4/video_core/texture_cache/bc_create.h` (new): `BcCreate::Choose`.
- `texture_cache/image.h`, `image.cpp`: `Image::bc_plain`, `Image::transcode_wanted`; `Image::Image` uses `Choose`
  and notes refused formats.
- `texture_cache/image_view.cpp`: the view guard for `bc_plain` images.
- `texture_cache/tex_mem.h`, `tex_mem.cpp`:
  - `XclipseBcOn`, `MustTranscode`;
  - the unsampleable formats and the transcode's `auto` for them; inflated targets for them (`TargetsFor`);
  - `ProbeSize` with `Choose`;
  - `NoteBcCreate` / `NoteBcRefusedImage` / `NoteBcRemade` and the 10-s line.
- `texture_cache/texture_cache.h`, `texture_cache.cpp`: `PromoteImage(..., transcode)`; `FindImage`'s `sample_any`,
  `serves`, `remake` and `transcode_wanted`; `ExpandImage` marks its BC image too.
