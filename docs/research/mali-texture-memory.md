# Low-memory textures for drivers that emulate BC (2026-12-07, agent TEXMEM)

A tester's Infinix X6837 (Helio G99, Mali-G57 MC2, 7.7 GB RAM) runs the game through Mesa PanVK
("faux123 v1.1.9"). That driver accepts the BC formats but keeps BC images decompressed. Battles needed about four
times the image memory of an Adreno, and the phone spent the battle swapping. This round adds a low-memory texture
mode, `B4S_TEX_MEM=auto|low|full`. In the low mode, large sampled BC textures are made without their top mip level.
The mode turns on by itself only where the driver emulates BC, so Adreno phones keep full textures.

**Short answer:**

- **Detection:** at start the texture cache asks the driver how much memory a 256x256 single-level BC1 image and a
  BC7 image need (vkCreateImage + vkGetImageMemoryRequirements, made like real BC textures). It compares that with
  the bytes of their blocks: 32 KiB for BC1 and 64 KiB for BC7. Above 2.5x, BC is emulated. One log line gives both
  ratios and the mode. The device name plays no part.
- **What is reduced:** in the low mode, a BC texture that is only ever sampled with normalized coordinates loses its
  top mip level when its largest side is 1024 px or more. It loses more levels while that side is still above
  1024 px. Only 2D, single-layer textures with a mip chain qualify.
  - 1024 → 512, 2048 → 1024, 4096 → 1024.
  - Each level dropped cuts the texture to a quarter: 25 % with one level, 6 % with two.
- **Expected saving on the Mali (estimate):** the allocations in the tester's logs drop to about 30 % of their size.
  If the live set looks the same, the battle's ~1.1-1.3 GB of images becomes about 0.35-0.5 GB. That is −0.7 to
  −0.9 GB of RAM on a phone that swapped 6 GB. Single-level BC textures (UI atlases) are about half of what is
  left. They have no lower mip to fall back to, so they stay as they are.
- **Launcher:** Pengaturan › Grafis › "Kualitas tekstur": Otomatis (default) / Rendah / Penuh. It passes
  `B4S_TEX_MEM`, and env.txt wins.
- **Log:** a line every 10 s in the low mode with how many textures are reduced, their size, their size at full
  size, and the saving (driver-reported sizes).
- **Not run on a phone yet.** The test plan is in section 6.

## 1. Evidence (tester logs, dev27 0.1.3)

Logs: `tlog-d27b/game.log` (native code on) and `tlog-d27/game.log` (FEX only), the same Osaka battle at the Super
Ringan preset (640x360).

- **The driver stores BC decompressed.** Each "Image allocation attempt 1 failed (ErrorOutOfDeviceMemory)" warning
  names the size the driver asked for (`vkGetDeviceImageMemoryRequirements`):

  | texture | BC data | the driver asks | ratio |
  |---|---|---|---|
  | BC1 1024² mips 10 | 0.67 MiB | 6 MiB | 9x |
  | BC1 2048² mips 11 | 2.7 MiB | 24 MiB | 9x |
  | BC1 4096² mips 12 | 10.7 MiB | 96 MiB | 9x |
  | BC7 1024² mips 8 | 1.3 MiB | 6 MiB | 4.5x |
  | BC5 SNORM 1024² mips 10 | 1.3 MiB | 12 MiB | 9x |
  | BC3 4096x2048, 1 level | 8 MiB | 40 MiB | 5x |

- **Totals:** in the battle, game.log's `Memory:` lines show Vulkan images of 1,126 MiB (peak 1,308) and Vulkan memory
  of 2,370 MiB (peak 2,445). The Poco X6 (Adreno 710, Turnip, native BC) shows 312 / 791 MiB in the same battle.
- **The phone runs out of RAM:**
  - swap ~6 GB used of 7.7 GB (peak 6.3-6.6 GB);
  - 550-620 major page faults per second in battle (the Poco: 0.5/s);
  - a frame over 100 ms about once a second;
  - 193 (d27b) and 533 (d27) allocations that failed inside VMA's budget and then succeeded over it (attempt 2).
- **What failed, by kind:** 86 % of the bytes in the failed allocations are BC textures with a mip chain and a
  largest side of 1024 px or more. 13 % are single-level BC3/BC4 textures (4096x2048, 4096x1024, 2048x1024: atlases).
  The rest are a few depth and RGBA8 targets.

## 2. Detection

`TexMem::Init` (`video_core/texture_cache/tex_mem.cpp`) runs once, from the TextureCache constructor, before any
guest image is made.

1. It skips any BC format the driver does not offer for sampling and transfers (`Instance::IsFormatSupported`).
2. It creates a 256x256, 1-level, 2D image of BC1 (`eBc1RgbaUnormBlock`) and of BC7, with the same flags and usage
   as `Image::Image` gives guest BC textures:
   - mutable format and extended usage;
   - block texel view compatible when the device has it;
   - storage usage when the format takes it (dropped otherwise, as `Image::Image` does).
3. It reads `vkGetImageMemoryRequirements` and destroys the image. No memory is bound.
4. It compares the result with the blocks' bytes: (256/4)² × 8 = 32 KiB for BC1 and × 16 = 64 KiB for BC7. The
   ratio decides:
   - above 2.5 (either format): emulated (PanVK: BC1 ≈ 8x, BC7 ≈ 4x);
   - native drivers: ≈ 1x;
   - no BC at all (stock Mali drivers): "no BC formats on this driver", and the mode stays full.
5. `B4S_TEX_MEM`:
   - `auto` (default; also `otomatis`): low when emulated, full otherwise;
   - `low` (also `rendah`, `1`, `on`): always low;
   - `full` (also `penuh`, `0`, `off`): always full.

One line, for example (the PanVK numbers are expected, not yet seen):

```
Texture memory: BC1 256x256 takes 256 KiB for 32 KiB of blocks (8.0x), BC7 256 KiB for 64 KiB (4.0x): the driver stores BC textures decompressed. B4S_TEX_MEM=auto: low: sampled BC textures of 1024 px and more are kept without their top mip level (more levels down to 1024 px: B4S_TEX_MEM_MIN, B4S_TEX_MEM_CAP)
Texture memory: BC1 256x256 takes 32 KiB for 32 KiB of blocks (1.0x), BC7 64 KiB for 64 KiB (1.0x): BC stored as is. B4S_TEX_MEM=auto: full: every texture at full size
```

## 3. Design

### What is reduced

A new image gets `mip_skip` levels left out (`TexMem::SkipFor`) only when all of these hold:

- the low mode is on;
- the image is made by `FindImage` for a **texture binding that only samples with normalized coordinates**
  (`ImageDesc::reducible`: not written, not atomic, not depth, no mip-storage fallback, and
  `Shader::ImageResource::needs_native` false). The shader recompiler already sets `needs_native` for every
  read other than normalized sampling without offsets: texel loads (`texelFetch`), size queries, offsets and
  unnormalized coordinates. The scene-proxy code uses the same flag;
- the guest format is block-compressed (BC1-7), 2D (`Color2D`), with one layer, one sample, not a volume;
- it has a mip chain, and its largest side is at least `B4S_TEX_MEM_MIN` (default 1024).

Then `skip` = 1, plus one more for each halving while the largest side is still above `B4S_TEX_MEM_CAP`
(default 1024). At least one level is always kept. Both values can be set from 16 to 16384 in env.txt.

**Why these defaults:** the phones that need this render at 640x360 to 960x540.

- **1024 textures:** a 1024-texel texture's top level is sampled only where it covers more than ~1000 pixels of a
  360-540-pixel-high frame. That happens in extreme close-ups. Characters and props are mostly sampled at level 1 or
  lower already, so dropping one level costs little.
- **Why not a single dropped level everywhere:** the 2048 and 4096 textures (ground, large props) can show their top
  level near the camera, so capping them at 1024 is visible there. But a 4096² BC1 costs 96 MiB on PanVK; with one
  level dropped it would still be 24 MiB, and at 1024 it is 6 MiB. On the logged allocations, "one level only"
  leaves 36 % of the bytes and the default 28-31 % (section 5).
- **Tuning knobs:** `B4S_TEX_MEM_CAP=2048` keeps 2048 for the big ones (one level only). `B4S_TEX_MEM_MIN=2048`
  leaves the 1024 textures alone.

Non-BC textures are not reduced. The emulation only inflates BC, so an uncompressed texture costs the same on every
driver. In this game the uncompressed sampled images are mostly render targets, GPU-written images and copies, which
must never be reduced. In the logs they are a negligible share of the failed allocations (one RGBA8 1920x1080).

### Guest levels and host levels

`ImageInfo` keeps the guest's description unchanged: size, levels, `mips_layout`, guest address and size. Overlap
resolution, `MipOf`/`SliceOf`, page tracking, invalidation and the upload's source all keep working in guest terms.
`Image::mip_skip` describes the Vulkan image only:

| where | full image | reduced image (`s = mip_skip`) |
|---|---|---|
| `Image::Image` | extent `size`, `levels` levels | extent `max(size >> s, 1)`, `levels - s` levels (`HostLevels()`) |
| `RefreshImage` | guest mips 0..n-1 → levels 0..n-1 | guest mips s..n-1 → levels 0..n-1-s; the same buffer offsets (`mips_layout`) and extents; `(w >> s) >> h == w >> (s + h)` |
| `ImageView` | view levels as the T# says | `TexMem::HostLevelRange`: guest [base, base+count) → [base-s, base+count-1-s], clamped into the image; levels above the kept ones read host level 0 (the guest's level s); minimum LOD (`VK_EXT_image_view_min_lod`, absolute levels) lowered by s |
| `Image::GetBarriers` | the caller's range | a range given in guest levels (the texture binding's view range) is mapped the same way; the per-subresource state array has `HostLevels()` levels |

**Sampling is the same shader, one level coarser.** With normalized coordinates the hardware computes the LOD from
the host image's size: λ_host = λ_guest − s, so the guest's level L ≥ s is still read at level L. Closer than that,
the largest kept level is read.

- **Explicit-LOD sampling** reads level L + s instead of L.
- **The sampler's minLod/maxLod and the shader's LOD clamp** count from the view's base, so they also land up to s
  levels coarser.
- **Gather** reads the view's base level.

In every case the result is the same or blurrier, never sharper, so no aliasing appears. Size queries, texel loads,
offsets and unnormalized coordinates would be wrong, so those bindings never get a reduced image (`needs_native`).

### Keeping it sampled-only: promotion

A reduced image is never GPU-written, never a target, never copied and never read back. Its contents are therefore
always exactly guest memory's, and the invariant is kept like this:

- **Any other use gets a full image first** (`TextureCache::PromoteImage`). This covers:
  - a render, depth or storage target;
  - video out;
  - a texture binding with `needs_native`.

  `FindImage` resolves the request as before. If the image it found is reduced and the request is not a plain
  sampled binding, it makes a full image with the same `ImageInfo` (registered, dirty, so its first use uploads
  every level from guest memory and tracks it) and frees the reduced one (deferred, as `ExpandImage` does). The view
  location the overlap loop found stays valid because the description is the same. A binding of the same draw that
  already resolved to the old image is flagged `needs_rebind`, and BindTextures' second pass finds it again. The
  first 20 promotions are logged with the reason ("back to full size").
- **The FindImage memo** returns a cached reduced image only to a plain sampled request.
- **The rasterizer's T# description cache** keys on `needs_native` too, so a T# that one shader samples and another
  reads by texel each get their own description.
- **Copies in overlap resolution:**
  - `ExpandImage` (the new image is full and uploads from guest memory first) and `ResolveDepthOverlap` skip the
    copy out of a reduced image. In `ResolveDepthOverlap` the new image stays dirty so it uploads.
  - In the left overlap (a cached image that is a mip of the merged one), a reduced source is not copied.
  - A reduced merged image is promoted when the source holds GPU-written data. Otherwise it is skipped, since guest
    memory has that data too.
- **Buffer aliasing:** `FindImageFromRange` never returns a reduced image. The compute "image copy" and "image
  clear" shortcuts and the texel-buffer sync then take their usual buffer path. A GPU write there marks the image
  `GpuDirty`, and its next use uploads the kept levels from the buffer cache.
- **`DownloadImageMemory`** refuses a reduced image with a log line. It cannot happen: a reduced image is never
  `GpuModified`.

**Guest writes:** the whole guest range stays tracked, the top mips included. A CPU write anywhere, including a mip
that is not uploaded, marks the image `CpuDirty` (or MaybeCpuDirty) as before. Its next use uploads the kept levels
again from `mips_layout[s..]` and tracks the whole range again, so a write to mip 0 cannot break later uploads.

**Promotion goes one way:** a full image is never reduced again. A T# that both kinds of shader use ends up full
after at most one promotion, until the collector frees it.

### Limitations

- **Single-level BC textures** (the 4096x2048 / 4096x1024 BC3 atlases, 5x on PanVK) stay full: there is no lower
  level to keep. They are about half of what remains. Making them smaller needs a GPU downscale (decode plus resize
  to a smaller BC or RGBA8), a separate step.
- **Cube maps, arrays and volumes** are not reduced.
- **An image whose chain grows** (`ExpandImage`) is made again at full size.
- **The detiler still detiles the whole guest image,** top mip included, on each upload. That is GPU work at load
  time only.
- **Explicit-LOD sampling and sampler LOD limits** come out up to `skip` levels blurrier (see above).

## 4. Launcher and statistics

- **Pengaturan › Grafis › Gambar › "Kualitas tekstur":** Otomatis / Rendah / Penuh (saved as `tex_mem` 0/1/2,
  default Otomatis). `GameActivity` sets `B4S_TEX_MEM=auto|low|full` before applying env.txt, so env.txt's
  `B4S_TEX_MEM` wins, and the row says when it does. The choice is in game.log's device line and in device.txt
  ("texture quality: ...").
  - Rendah's description: "Tekstur besar dimuat satu tingkat lebih kecil: memori jauh lebih hemat dan battle lebih
    lancar di HP Mali / RAM kecil. Tekstur sedikit lebih buram kalau dilihat dari dekat."
- **Every 10 s in the low mode** (from the texture collector; nothing in the full mode after the start line):

```
Texture memory (B4S_TEX_MEM=auto: low): 212 textures without their top mip levels now, 235 MiB (1047 MiB at full size: 812 MiB saved, driver sizes); 1234 made, 3 back to full size since the start
```

  "now" counts live images: each one's driver allocation size, and `vkGetDeviceImageMemoryRequirements` for the
  same image with every level. The `Memory:` lines' "Vulkan images" total drops by the saving.

## 5. Expected saving

The allocations that failed inside the budget in the two logs, with this policy applied (one level = 25 % of a mip
chain, two = 6.25 %):

| log | failed allocations | asked for | with the default policy | one level only |
|---|---|---|---|---|
| d27b (native on) | 193 | 4,059 MiB | 1,142 MiB (28 %) | 1,466 MiB (36 %) |
| d27 (FEX only) | 533 | 7,926 MiB | 2,462 MiB (31 %) | 2,822 MiB (36 %) |

Of what is left with the default, the single-level BC atlases are 575 and 1,034 MiB (about half).

- **If the battle's live images look like these allocations,** Vulkan images go from ~1.1-1.3 GB to roughly
  0.35-0.5 GB, and Vulkan memory from ~2.4 GB to ~1.6 GB. That saves 0.7-0.9 GB of RAM, which on that SoC is the
  same RAM the kernel was swapping.
- **Render targets are not in the failed allocations.** They were mostly made before the budget ran out, so the live
  share of reducible textures is somewhat lower than 86 %.
- **On the Poco X6 with `B4S_TEX_MEM=low`** the same textures are native BC: the saving is about 70 % of the large
  BC textures' memory, a smaller amount in MiB.

## 6. Phone test plan

### 6.1 Poco X6: force the low mode, check the picture and that nothing breaks

The low mode is what the Mali gets, and it runs on the Adreno too. Run the A/B pair from a cool phone, with the
owner's permission (the bench force-stops the game). Put the libmain from `build/texmem/libmain.so` in an APK
first; the main session combines it with the other round's libmain changes.

```
SERIAL=<ip:port> COOL=38 bash tools/phone/battle_bench.sh texmem-full 120 B4S_TEX_MEM=full
SERIAL=<ip:port> COOL=38 bash tools/phone/battle_bench.sh texmem-low  120 B4S_TEX_MEM=low
SERIAL=<ip:port> bash tools/phone/menu_bench.sh texmem-menu-low 40 B4S_TEX_MEM=low
# stress: many more textures reduced (every BC texture of 256 px and more, down to 256 px), exercises the view,
# barrier and overlap paths on hundreds of images; the picture is meant to be blurry, not broken
SERIAL=<ip:port> COOL=38 bash tools/phone/battle_bench.sh texmem-stress 120 B4S_TEX_MEM=low B4S_TEX_MEM_MIN=256 B4S_TEX_MEM_CAP=256
```

**Check in `build/phone-logs/<label>/`:**

1. **game.log start line:** `Texture memory: BC1 256x256 takes ... (1.0x) ... BC stored as is. B4S_TEX_MEM=low: ...`
   (the full run says `B4S_TEX_MEM=full`). The ratio near 1.0 confirms the detection on Turnip.
2. **Every 10 s:** `Texture memory (B4S_TEX_MEM=low): N textures without their top mip levels now ...` with N in
   the hundreds in battle, and a saving in MiB. The `Memory:` lines' "Vulkan images" is lower than in texmem-full by
   about that saving.
3. **"back to full size" lines:** a few are fine, with the reason ("texel loads, size queries or offsets", "bound
   other than as a texture"). Many of them for the same textures every few seconds would be thrash: report it.
4. **No new errors:**
   - `grep -E "DownloadImageMemory: .* not read back|Failed to create image view|invalid view|has no Vulkan image" game.log`
     should print nothing;
   - no crash notice;
   - the battle reaches the measurement as in texmem-full.
5. **Screenshots:** menu.png, prep.png, battle.png of texmem-low next to texmem-full.
   - Expected: the same picture, a little softer on large textures in close-ups (character faces in prep.png, the
     ground near the camera in battle.png).
   - Not expected:
     - black, white or garbage textures;
     - textures that flicker between sharp and blurry each frame;
     - wrong textures on objects;
     - missing UI text (UI atlases are single-level and must look identical).
6. **fps:** the same as texmem-full within noise. The low mode does less upload and less memory traffic, so if
   anything it is faster.

### 6.2 What the Mali tester should send

The default (Kualitas tekstur = Otomatis) already turns the mode on for PanVK. Steps:

1. Install the APK. In Pengaturan › Lanjutan › Pengujian, turn on "Statistik performa di log". Leave Kualitas
   tekstur at Otomatis and env.txt empty. Close other apps.
2. Play the same Osaka free battle as before (Super Ringan) for at least 3 minutes, with some close-up camera
   moments. Then "Kirim Log" (the zip with game.log and device.txt).
3. Optionally the A/B: set Kualitas tekstur to Penuh, play the same battle again, and send that log too. This
   repeats the old behaviour on the new build.
4. Two screenshots of the same close-up (the battle preparation screen with a character) at Otomatis and at Penuh.
   These show whether the blur is acceptable.

**What to read in the log:**

- **The start line:** a ratio of ~8x/4x and "the driver stores BC textures decompressed", with "B4S_TEX_MEM=auto:
  low". If it says full, the detection failed: send the line.
- **"Texture memory (...)" every 10 s:** the textures reduced and the MiB saved.
- **The `Memory:` lines:**
  - Vulkan images should be about 0.35-0.5 GB, down from 1.1-1.3 GB;
  - Vulkan memory about 1.6 GB, down from 2.4 GB.
- **The "Memory pressure" lines:** swap used and major page faults per second in battle (they were ~6 GB and
  550-620/s).
- **The frame stall lines:** how often a frame goes over 100 ms (it was about once a second).
- **The count of "Image allocation attempt 1 failed":** it was 193-533 per session.
- **The "back to full size" lines,** if any.

## 7. Files

- `runtime/gpu/shadps4/video_core/texture_cache/tex_mem.h`, `tex_mem.cpp` (new): the policy and level mapping
  (pure functions), the probe, the mode, the accounting and the 10-s line.
- `texture_cache/image.h`, `image.cpp`:
  - `Image::mip_skip`, `HostLevels()`;
  - the reduced extent and level count;
  - the full-size query for the statistics;
  - the barrier range mapping;
  - `UniqueImage::full_bytes`, counted out on release.
- `texture_cache/image_view.cpp`: the view's level range and minimum LOD in host levels.
- `texture_cache/texture_cache.h`, `texture_cache.cpp`:
  - `ImageDesc::reducible`;
  - `InsertImage(..., mip_skip)` and `PromoteImage`;
  - FindImage (memo check, promotion, reduced creation);
  - the overlap copy guards;
  - `FindImageFromRange`;
  - `RefreshImage`;
  - the download guard;
  - `TexMem::Init`/`Report` calls.
- `renderer_vulkan/vk_rasterizer.cpp`: `needs_native` in the T# description cache key.
- Launcher: `AppFiles.java` (`TEX_MEM_*`, `texMemChoice`, `texMemFromEnv`, `texMemDescription`), `SettingsPage.java`
  (the row), `GameActivity.java` (`B4S_TEX_MEM`, device line), `DeviceInfo.java` (device.txt).
- `tools/bench/tex_mem_test.cpp`, `tex_mem_test.sh` (new): the host test.

**Host checks done:**

- `bash tools/bench/tex_mem_test.sh`, a unit test of `SkipLevels`, `HostLevelRange` and `HostMinLod`: it passes
  (clang++ on rn4qsla);
- a syntax check of the changed files with the app build's flags;
- the full libmain build: HEAD 035c010 plus these changes, `build/texmem/libmain.so`, md5
  01fcf247146772832191792797d75aba. The later commit 9b39a8f (core classes) touches none of these files.

This repository has no texture-cache tests to run.
