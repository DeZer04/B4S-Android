# Mali kbase 0x88 with JimVulkan PanVK r10: root cause (2026-12-09)

## Ringkasan (Bahasa Indonesia)

- **Penyebab yang paling kuat buktinya: cara r10 mengimpor buffer swapchain.**
  - **Terverifikasi dari source dan binary:** r10 mengimpor setiap dma-buf, termasuk buffer swapchain, dengan flag kbase
    `0x200f`. Artinya GPU-cached dan *non-shareable*. Semua memori r10 sendiri memakai COHERENT_LOCAL (*inner-shareable*).
  - **Terverifikasi dari disassembly:** driver adesyaefull PanVK G925 v0.0.3 mengimpor dengan `0x4200f | UNCACHED_GPU` di
    GPU CSF, yaitu GPU-uncached. Di G925 yang sama, v0.0.3 jalan 74 + 63 menit di ukuran layar tanpa 0x88, sedangkan r10
    mati dalam 6 detik.
  - OpenMali memperbaiki 0x88 yang sama di Poco X8 dengan memberi COHERENT_LOCAL ke dma-buf import (PR #283).
- **Hasil pertama di X7 Pro (bagian 6.1):**
  - **E0 (hook off):** 0x88 muncul 9 ms setelah SurfaceFlinger mulai mem-blur layer di bawah tirai notifikasi lewat GPU
    (`RenderEngine ... NotificationShade ... backgroundBlurRadius`). Ini GPU composition pertama yang membaca buffer
    kita.
  - **E3 (`uncached`):** tidak ada 0x88 walau tirai ditarik berkali-kali, tetapi pemilik HP melihat tekstur berkedip dan
    tanah tiba-tiba hitam.
  - Tersangka artefak: tulisan GPU-uncached ke buffer AFBC 32x8 split. Uji berikutnya berurutan:
    - E4 `local`;
    - E3 + `MESA_GRALLOC_LINEAR=1`;
    - E1 (linear saja).
- **Belum terverifikasi:** kenapa ukuran layar penuh jauh lebih sering kena. Di 720p juga bisa kena, misalnya setelah
  19 menit di G615, tepat setelah tirai notifikasi ditarik.
- **Saklar baru `B4S_KBASE_IMPORT`** (libmain, default `off`). Hook kecil di GOT `ioctl` milik driver mengubah *hanya*
  `KBASE_IOCTL_MEM_IMPORT` dma-buf:
  - `uncached`: flag v0.0.3;
  - `local`: COHERENT_LOCAL ala OpenMali;
  - `log`: kontrol, flag tidak diubah, hanya dicatat.
- **Tanpa build:** `MESA_GRALLOC_LINEAR=1` di env.txt membuat r10 meminta buffer swapchain linear (bukan AFBC), untuk A/B
  AFBC.
- **`B4S_MALI_SURFACE` belum boleh dibuang.** Baru boleh setelah satu varian lulus uji di X7 Pro dan satu G615: ukuran
  layar penuh + tarik notifikasi, tanpa 0x88 dan tanpa artefak. Varian itu `local`, atau `uncached` +
  `MESA_GRALLOC_LINEAR=1`. Setelah itu varian tersebut dijadikan default untuk r10 dan cap dilepas.

## Short answer

| | Status |
|---|---|
| r10 imports the swapchain's dma-bufs GPU-cached and non-shareable (`0x200f`); its own memory is COHERENT_LOCAL | **verified** (source at 58f2c55 and the r10 release .so) |
| PanVK G925 v0.0.3 imports them GPU-uncached (`0x4200f \| UNCACHED_GPU` on CSF) | **verified** (disassembly of its release .so; its source is not public) |
| v0.0.3 never hit 0x88 at the screen's size (137 min, 19 focus losses) where r10 hit it in 6 s on the same G925 | **verified** (tester logs) |
| Another kbase Vulkan port fixed the same exception by changing only the dma-buf import's attributes | **verified** (OpenMali PR #283, device-tested) |
| The other agent at the fault is SurfaceFlinger's RenderEngine: its first GPU composition (the shade's blur) reads our buffer, and the fault follows 9 ms later | **verified on the X7 Pro** (E0, section 6.1) |
| With GPU-uncached imports (`uncached`) the shade no longer kills the device | **seen once** (E3, 3.7 min, many shade pulls), **but with in-scene artifacts** |
| The import attribute is *the* cause of B4S's 0x88 | **strongly suspected**: E0 against E3 points there; E4, E3+linear and E1 decide the form of the fix |
| Why the screen's own size raises the rate | **not known**: hypotheses in section 4 |

- **The change:** `B4S_KBASE_IMPORT=uncached|local|log`, a libmain switch, off by default, for the A/B on the X7 Pro.
  `uncached` is not yet usable as a default because of the E3 artifacts.
- **The driver fix for JimVulkan:** section 7.

## 1. What the fault tells us, corrected

The decoding in [mali-0x88-native-surface-2026-12-09.md](mali-0x88-native-surface-2026-12-09.md) section 1 stands.
Exception 0x88 is GPU_SHAREABILITY_FAULT, with ADDRESS_VALID set, JASID_VALID clear and a physical address. Two readings
change:

- **"Access type ATOMIC" is not evidence of an atomic.** The field (bits 8-9) is 0, which the header names ATOMIC.
  - OpenMali's `vkcube` produced the same fault with the same 0 (status `0x01800488`). vkcube has no atomics.
  - MineGraph's MT6985 reports also read 0 and were never traced to an atomic either.
  - For a fault the L2 raises on a cache line, the field is not meaningful. The previous doc's search for atomics
    (none in the game's shaders, none in our renderer) remains true, but it was answering the wrong question.
- **"No address space" means kbase cannot say whose access it was.**
  - `kbase_mmu_gpu_fault_interrupt` hands it to every context that holds an address space. That includes the stock
    driver's contexts in our process (HWUI, the X7 Pro logs: groups 0 and 1 got GROUP_ERROR_FATAL) and SurfaceFlinger's.
  - The stock driver recovers (MediaTek's `MTK_SUPPRESS_DEVICE_LOST ... recreating vkqueue`); PanVK reports
    VK_ERROR_DEVICE_LOST.
  - A shareability fault on a physical line is what the L2 reports when one line is reached with two different
    shareability attributes. The question is therefore which memory of ours is mapped with an attribute that differs
    from the other mappings of the same lines. The dma-buf imports are the only candidates.

## 2. The drivers compared (verified)

Sources:

- r10: `JimVulkan/mali-panvk` at 58f2c55, which is the build string of `mali-panvk-27.0.0-devel-r10.zip`
  (`Mesa 27.0.0-devel (git-58f2c55854)` in the .so);
- adesyaefull: the v0.0.2 source tag (`v0.0.2-ahb-plain-20261204`) and the v0.0.3 release .so
  (`...-v0.0.3-Mesa-27.0.0-devel-eed0ec65125.zip`). The v0.0.3 tag holds only a README;
- disassembly: NDK r28c `llvm-objdump`, strings cross-referenced by `adrp`/`add` pairs.

All kbase flags are `base_mem_alloc_flags`. kbase turns COHERENT_SYSTEM into outer-shareable, COHERENT_LOCAL into
inner-shareable and neither into non-shareable. UNCACHED_GPU gives the non-cacheable memory attribute and clears the
shareability (`kbase_update_region_flags`).

| Memory | r10 | v0.0.2 source | v0.0.3 binary |
|---|---|---|---|
| Ordinary buffers (`bo_alloc`) | `0x284f`: RW, SAME_VA, **COHERENT_LOCAL** | the same, or a dma-heap buffer (below) | the same (`0x284f` / `0x244f`) |
| Sync objects | `0xf \| SAME_VA \| CSF_EVENT` | the same | the same |
| **External dma-buf import** (`kbase_kmod_bo_import`: swapchain, AHB) | **`0x200f`: RW, SAME_VA. GPU-cached, non-shareable** | `0x200f` | **`0x4200f`, plus `UNCACHED_GPU` (0x200000) when the GPU is CSF** |
| Internal dma-heap buffers | none | `IMPORT_SHARED \| COHERENT_SYSTEM` | the same; `PANVK_KBASE_IMPORT_COHERENCY=local` (not set by default) makes it COHERENT_LOCAL and checks that the kernel kept it |

- **The v0.0.3 disassembly.** The function that references `kbase: MEM_IMPORT of dma-buf fd %d failed` builds its
  flags as `mov w9,#0x200f; movk w9,#0x4,lsl#16` (0x4200f). It ORs 0x200000 into them under `csel ... ne` on the byte at
  `dev+0x1298`.
  - That byte is `kbase_dev->csf`: the same byte guards `bo_alloc`'s "GPU_UNCACHED needs CSF" check, and a one-line
    accessor returns it.
  - The G720, G615 and G925 are all CSF GPUs.
- **The r10 binary.** It has `mov w8,#0x200f` at the same place.
- **The swapchain path is the same in both.** The Android loader's swapchain (libadrenotools loads a second system
  loader, `runtime/b4s/vk_driver.c`) creates every image with `VkNativeBufferANDROID`. Both drivers then go to
  `vk_android_import_anb` → `pan_kmod_bo_import` → `kbase_kmod_bo_import`. Their gralloc usage is also the same
  (`MALI_GRALLOC_USAGE_NO_AFBC | GRALLOC_USAGE_HW_COMPOSER`).
- **Other v0.0.3 differences.** They are listed for completeness; none touches imported memory.
  - System-scope CS sync signals on kbase.
  - Memory group 6 for ordinary buffers.
  - The Android acquire fence returns VK_TIMEOUT instead of r10's "drawing anyway" after 5 s.
  - Transform-hint handling.
  - A `GPU_SHAREABILITY_FAULT, %s access` decoder string, so its author saw this fault too.
  - Its release note says "Fix crash & improves stability around Android system UI overlays/Screen recording".
- **The other ports.**
  - OpenMali PR #283 (Poco X8, `GPU_SHAREABILITY_FAULT (status 0x01800488)` on frame 2 of vkcube) added COHERENT_LOCAL
    to `kb_bo_import_dmabuf` and verified it on the device.
  - MineGraph panvk-Android issue #3 (MT6985, intermittent 0x88, "related to cache residency") found that COHERENT_SYSTEM
    on imports faults 0x88 immediately on that non-IO-coherent SoC.

## 3. What the logs show

Every tester zip was scanned for kbase lines (`F:\log sumeragi\tester\*\*.zip`). Four sessions carry the driver's
line, all JimVulkan r10:

| Session | Surface | Time to fault | Right before | status / sideband |
|---|---|---|---|---|
| X7 Pro 1.1, 11:00 | 2582x1038 → 2712x1220 | 1.0 min | taps; a focus loss and return about 17 s earlier | `0x04f00488` / `0x15fd217bf` |
| X7 Pro 1.1, 11:04 | 2582x1038 → 2712x1220 | 2.9 min | the last focus loss about 86 s earlier; HWUI QueueBuffer timeouts | `0x00f00488` / `0x1087fb7ff` |
| G925 dev47 | 2466x1280 → 2772x1280 | 0.1 min | **focus lost 2.0 s before** (a touch, InsetsSource warnings) | `0x02f00488` / all ones |
| G615 (X6873) 1.0 | 1600x720 (720p, fixed) | 19.4 min | **swipe from the top edge at y = 13, focus lost, QUEUE_BUFFER_TIMEOUT, fault 3.9 s later** | `0x02f00488` / `0x5ee222bf` |

- **In the X7 Pro sessions the stock Mali driver in our own process got the same fault**, on both of its groups. That
  driver is HWUI, which draws the touch-control window.
- **PanVK G925 v0.0.3** on the G925, at 2772x1280:
  - 73.7 min with 3 focus losses;
  - 62.8 min with 16 focus losses;
  - no 0x88.
- **SurfaceFlinger on the X7 Pro** (`build/phone-logs/x7-x88/sf-*.txt`, captured by the coordinator):
  - our BLAST buffers are AFBC at both sizes: modifier `0x0800000000000072` = 32x8 superblocks, YTR, SPLIT, SPARSE;
    usage `0x20000b00`;
  - MediaTek's gralloc on HyperOS / Android 16 ignores r10's NO_AFBC (bit 29) even with composer usage;
  - our layer is DEVICE composited with ROT_90 at 2712x1220 and at 2400x1080; nothing is client composited.

  So steady-state GPU composition is not the size difference, and neither is AFBC against plain buffers.
- **A run without the cap:** 2.6 minutes at full size (title and menus) without a fault. One run is no counter-evidence:
  the two X7 Pro faults came at 1.0 and 2.9 min with a battle.

## 4. Mechanism and the size question

### Suspected mechanism

- r10's swapchain buffers are mapped GPU-cached and non-shareable. r10 writes them every frame: the presenter's final
  pass writes the whole AFBC image, 13 MB at 2712x1220.
- When some other agent reaches the same physical lines with another shareability while r10's lines are still in the
  shared L2, the L2 raises GPU_SHAREABILITY_FAULT. It has no address space to name, so every context is killed.
  - Candidates for that agent: SurfaceFlinger's RenderEngine (stock driver) when it composites our buffer on the GPU
    (notification shade with blur, screenshots, recents thumbnails, screen recording); HWUI; MediaTek's GPU PQ path
    (`SfPq ... client(gpu) pq only`).
- v0.0.3 never lets a line of an imported buffer stay in the L2 (non-cacheable). OpenMali made the attribute match the
  others instead.
- This fits:
  - the focus-loss-then-fault pattern (G615, G925);
  - v0.0.3 surviving 19 focus losses;
  - the identical fault in OpenMali;
  - **E0 on the X7 Pro**: SurfaceFlinger's first GPU read of our layer (the shade's blur) is followed 9 ms later by the
    fault, in SurfaceFlinger, SystemUI and our process at once (section 6.1).
- **Why the first GPU read faults.** Before the shade, only the display read our buffers: DEVICE composition, with no
  GPU L2 involved. The buffer SurfaceFlinger blurs first is the one we presented last. r10 wrote it a frame or two
  earlier, so its last-written lines are very likely still in the L2, tagged non-shareable. SurfaceFlinger's read of
  those physical lines comes with the stock driver's attribute.

### Why the screen's size raises the rate (not known; to test)

- **AFBC superblock alignment.**
  - Every faulting screen size has a width that is not a multiple of the 32-pixel superblock: 2712, 2582, 2466, 2772.
    Some heights are also not multiples of 8: 1220, 1038.
  - Every fixed size is aligned: 2400x1080, 1600x720, and the game's sizes.
  - The edge superblocks are then partly outside the image, and the display reads them with rotation. That changes
    which lines are touched and by whom.
  - Test: `MESA_GRALLOC_LINEAR=1` (plain buffers) at full size; and, if needed, an aligned size above 1080 lines
    (for example 2688x1216).
- **Swapchain recreation at start.** The screen's size is the only setting where the surface is resized at start
  (2582x1038 → 2712x1220). The old buffers go back to the allocator while r10 may still have their lines in the L2.
  - This alone cannot explain faults minutes later.
- **The display path.** A full-size AFBC layer with ROT_90 may take a different MediaTek display path (MML inline
  rotation against decoupled mode) than a scaled one, with different masters reading the buffer.
  - The coordinator can see which in `dumpsys SurfaceFlinger` around the fault.
- **The 720p case.** It needed a GPU composition event (the shade) and 19 minutes. That is consistent with a rare
  trigger which the size makes frequent.

## 5. The change: `B4S_KBASE_IMPORT` (libmain)

- **Files:**
  - `runtime/b4s/kbase_import_hook.c` / `.h`: new;
  - `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp`: the install, after `CollectDeviceParameters`;
  - `runtime/b4s/vk_driver.c`: one report line at a device loss;
  - `runtime/CMakeLists.txt`.
- **How it works.**
  - r10 reaches kbase only through libc's `ioctl`, called from one wrapper through its PLT (one `R_AARCH64_JUMP_SLOT`
    for `ioctl`; verified in the r10 .so).
  - After the instance is created (the driver is loaded by then; the swapchain's imports come later), the hook finds
    the player's driver with `dl_iterate_phdr`, by the file name of `B4S_GPU_DRIVER`. It walks the driver's dynamic
    relocations and points the `ioctl` slot at `b4s_kbase_ioctl`. The slot is in RELRO, so the page is opened for the
    write and closed again.
  - `b4s_kbase_ioctl` passes every request through unchanged, except `KBASE_IOCTL_MEM_IMPORT` (type 0x80, nr 22, 24 or
    40 bytes) of a dma-buf (type UMM). That one gets the mode's flags.
  - **If the kernel refuses**, the same import is retried with the driver's own flags, and the hook passes the driver's
    flags from then on. So a kernel that dislikes the bits costs one failed ioctl, not a lost swapchain.
- **Modes:**
  - `off` (default; also `0`, `mati`, unset): nothing is patched. One line on a Mali with a custom driver:
    `B4S: kbase import hook off ...`.
  - `uncached` (also `v003`): `| UNCACHED_GPU | IMPORT_SHARED`, which turns r10's `0x200f` into `0x24200f`: v0.0.3's
    flags.
  - `local` (also `coherent`): `| COHERENT_LOCAL`, which gives `0x280f`: OpenMali's fix, the same shareability as the
    driver's own memory.
  - `log`: the hook is in place and the flags are unchanged. It is the control for the hook itself.
- **Scope.** Only an Arm GPU (Vulkan vendor 0x13B5) with a custom driver (`B4S_GPU_DRIVER`). The phone's own Mali driver
  is never touched.
- **Log lines in game.log:**
  - the install: `B4S: kbase import hook (B4S_KBASE_IMPORT=uncached): 1 ioctl slot of .../custom_mali-panvk-...r10_libvulkan_panfrost.so patched; ...`;
  - the first 12 imports: `B4S: kbase import #1 (dma-buf, 13312 KiB): flags 0x200f -> 0x24200f, the kernel's 0x...`;
  - at a device loss: `kbase import hook (...): N dma-buf imports, M with changed flags, R refused, F failed`.
- **Cost.**
  - `uncached`: the presenter's final pass writes the swapchain image without L2 allocation, about 10-13 MB a frame.
    v0.0.3 ran the G925 at 60 fps that way.
  - `local`: none expected.

### Without a build: `MESA_GRALLOC_LINEAR=1`

r10's `vk_android_gralloc_linear()` reads it. With it, the swapchain usage gets CPU read/write rarely, and MediaTek's
gralloc gives linear buffers. It is the AFBC A/B and needs no change of ours.

## 6. What to run (X7 Pro first, then a G615)

All with `B4S_MALI_SURFACE=native B4S_DISPLAY=screen` (the screen's own size, the trigger).

**Provocation.** Play into a battle. About every 20 s, pull the notification shade fully down and up, take a
screenshot, open the Game Turbo sidebar, or go to recents and back.

**Capture:**

- `adb logcat -b all -v threadtime` for the whole session: which processes log GROUP_ERROR_FATAL or
  MTK_SUPPRESS_DEVICE_LOST at the fault's millisecond;
- a 1 s loop of `date; dumpsys SurfaceFlinger | grep -A6 "HWC layers"`: our layer's Comp Type just before the fault.

| Run | env.txt (on top of the two above) | Expected if the import attribute is the cause |
|---|---|---|
| E0 baseline | none | 0x88 within minutes (r10 as shipped) |
| E1 plain buffers | `MESA_GRALLOC_LINEAR=1` | still 0x88. No 0x88 would mean AFBC is part of the trigger; check SF for `compressed: false` and the Comp Type (linear + ROT_90 may go CLIENT) |
| E2 hook control | `B4S_KBASE_IMPORT=log` | still 0x88; the log shows `flags 0x200f (unchanged)` for each swapchain image |
| **E3 the fix** | `B4S_KBASE_IMPORT=uncached` | **no 0x88** in 30+ min with provocation; the log shows `0x200f -> 0x24200f` and the kernel keeping bit 21 |
| E4 alternative | `B4S_KBASE_IMPORT=local` | no 0x88 (OpenMali's variant); if E3 passes and E4 fails, uncached is the one to keep |
| E5 other driver (optional) | v0.0.3 installed, no env | no 0x88, if it loads on a G720 (arch 12) |

**Decision:**

- E3 clean on the X7 Pro and on a G615, with E0/E2 faulting under the same provocation: make `uncached` the default
  for r10. The driver's file name has `mali-panvk-27.0.0-devel-r10`. Alternatively, apply it to any PanVK whose imports
  are `0x200f`. Then drop the surface cap for r10.
- E3 still faulting: the import is not (only) it. Look at E1 and at the capture (which other process was resident,
  the Comp Type).

### 6.1 Results so far (X7 Pro, 1.1 code 111 with libmain 4d6c02e3, r10, full size)

Logs from the coordinator: `build/phone-logs/x7-e0/` in the main tree (`game-E0-crash.log`, `e3-game.log`,
`logcat-all.txt` from `-b all`, `sf-hwc.txt` with 1 s HWC samples).

**E0 (hook off): 0x88 after about 1.2 min, at the first shade pull.**

| Time | Process | Line |
|---|---|---|
| 15:22:02.502 | SystemUI (3717) | `NotificationPanelExpandController: panelVisible to true` |
| 15:22:02.700 | SurfaceFlinger (1718) | `RenderEngine: drawLayersInternal layername:NotificationShade ... backgroundBlurRadius:4 blurInput:1220x2712` |
| 15:22:02.709 | SurfaceFlinger, SystemUI, B4S | the same `status 0x04f00488, sideband 0x5ab217bf`. SurfaceFlinger and SystemUI log GROUP_ERROR_FATAL on groups 0 and 1 and recover (`MTK_SUPPRESS_DEVICE_LOST`); r10 loses the device |

- Our layer was DEVICE with ROT_90 in every HWC sample up to 15:22:01.3.

**E3 (`B4S_KBASE_IMPORT=uncached`): no 0x88 in 3.7+ min.** The owner pulled the shade many times and took screenshots.

- The hook changed exactly the 10 swapchain imports, all 13,296 KiB (2712x1220 AFBC): `flags 0x200f -> 0x24200f, the
  kernel's 0x24500f`. The kernel kept UNCACHED_GPU and IMPORT_SHARED, and added CACHED_CPU and NEED_MMAP as it does for
  r10's own imports.
- **Artifacts:** the owner saw textures flickering and the ground suddenly black. Not yet recorded.
- Suspected cause: GPU-uncached writes into the AFBC 32x8 split buffer.
  - With 16x16 tiles, two tiles write halves of one superblock and share 64-byte header lines.
  - Through the L2, those partial writes are merged. Uncached, a lost or stale header shows as a black superblock (a
    zero header decodes as a solid colour) or as stale blocks.
  - Not verified.

**Next, in this order** (full size, shade pulls, 3-5 min each, watching for artifacts):

| Run | env.txt | Expected |
|---|---|---|
| E4 | `B4S_KBASE_IMPORT=local` | No 0x88 and no artifacts if the stock driver's imports are inner-shareable too: the best fix, cached writes. 0x88 means only uncached avoids it. |
| E3+linear | `B4S_KBASE_IMPORT=uncached` + `MESA_GRALLOC_LINEAR=1` | No 0x88. The artifacts gone would mean they come from uncached writes plus AFBC. |
| E1 | `MESA_GRALLOC_LINEAR=1` (hook off) | 0x88 on a shade pull. Plain buffers written cached and non-shareable still sit in the L2. No 0x88 would make the trigger AFBC-specific. |
| E3+cap (only if needed) | `uncached` with the 1080 cap | Artifacts here mean they come from the hook plus AFBC, not from the full size. |

## 7. For the driver's author (JimVulkan): bug report (not filed)

> **PanVK kbase: dma-buf imports are GPU-cached and non-shareable, unlike all other memory; on MediaTek CSF Malis this
> ends in kbase exception 0x88 (GPU_SHAREABILITY_FAULT) and VK_ERROR_DEVICE_LOST**
>
> **Where:** `src/panfrost/lib/kmod/kbase_kmod.c`, `kbase_kmod_bo_import()`: `req.in.flags = 0xfull |
> BASE_MEM_SAME_VA;` (r10, 58f2c55; the binary has `mov w8,#0x200f`).
>
> **What happens:**
> - Swapchain images (`VkNativeBufferANDROID` → `vk_android_import_anb` → `pan_kmod_bo_import`) and imported AHBs are
>   mapped GPU-cached with no shareability bits. Everything `kbase_kmod_bo_alloc` makes is COHERENT_LOCAL
>   (`KBASE_MEM_FLAGS_RW`).
> - On a POCO X7 Pro (Mali-G720 MC7, Dimensity 8400), an Infinix X6873 (G615 MC6, Dimensity 8300) and a Xiaomi
>   2602BPC18G (G925, Dimensity 9500), all Android 16, a game presenting at the screen's size loses the device within
>   0.1-3 minutes:
>   - `kbase: queue group 0: group fault (type 0), status 0x00f00488 / 0x04f00488 / 0x02f00488 (exception 0x88),
>     sideband <physical address>`;
>   - JASID not valid, so kbase kills every context; the stock driver recovers, PanVK cannot.
> - At smaller fixed sizes it is rarer but still happens, for example right after the notification shade is pulled
>   down.
>
> **Evidence that the import flags are the lever:**
> - On the X7 Pro the fault comes 9 ms after SurfaceFlinger's first GPU composition, the notification shade's blur,
>   starts reading the game's layer. Before that, the layer had only been scanned out by the display. With the
>   game's swapchain imports forced to `| UNCACHED_GPU | IMPORT_SHARED` (an ioctl shim in the app), many shade pulls
>   no longer fault. But GPU-uncached writes into MediaTek's AFBC 32x8 split swapchain buffers then showed
>   black/flickering blocks, so COHERENT_LOCAL, or uncached only for linear buffers, may be the better form.
> - adesyaefull's PanVK G925 v0.0.3 (built on your tree) imports with `0xf | SAME_VA | BASE_MEM_IMPORT_SHARED |
>   BASE_MEM_UNCACHED_GPU` on CSF (its `kbase_kmod_bo_import`). It ran 137 minutes at the screen's size, with 19
>   shade/overlay events, on the G925 where r10 faults in seconds.
> - OpenMali (PR #283) fixed the same exception (`status 0x01800488`, Poco X8) by adding COHERENT_LOCAL to its dma-buf
>   imports.
>
> **Suggested change:**
> - On CSF, import with `0xf | BASE_MEM_SAME_VA | BASE_MEM_IMPORT_SHARED | BASE_MEM_UNCACHED_GPU` (v0.0.3's choice).
>   Or add `BASE_MEM_COHERENT_LOCAL` (OpenMali's).
> - Check `req.out.flags` for the bit and log once if the kernel dropped it.
> - Keep the import retry without the bit for kernels that refuse it.
> - An env switch for the A/B would help testers.
>
> **Related, smaller:**
> - `panvk_AcquireImageANDROID` draws into the buffer after a 5 s poll timeout ("drawing anyway"). v0.0.3 returns
>   VK_TIMEOUT instead; drawing into a buffer the display or compositor still reads is the kind of overlap this fault
>   punishes.
> - MediaTek's gralloc on HyperOS / Android 16 ignores `MALI_GRALLOC_USAGE_NO_AFBC | GRALLOC_USAGE_HW_COMPOSER`: the
>   swapchain still comes back AFBC (32x8, YTR, SPLIT, SPARSE). The comment in `panvk_android.c` expects linear.
> - A decoder line for exception 0x88 in the group-fault message ("GPU_SHAREABILITY_FAULT, physical address, no
>   address space"), as v0.0.3 has, would make reports clearer.

## 8. Can `B4S_MALI_SURFACE` go?

**Not yet.** The cap is the only mitigation that tester data has shown to work: 42 sessions and 382 minutes without
0x88.

- **First:**
  - E0 faults under the provocation (done, 2026-12-09);
  - a variant must be clean of both 0x88 and artifacts, at the screen's size with provocation, for at least 30 minutes
    on the X7 Pro and on one G615. The variant is `local`, or `uncached` + `MESA_GRALLOC_LINEAR=1`. Plain `uncached`
    stopped the fault but brought artifacts (E3).
- **Then:**
  - make that variant the default for r10;
  - drop the cap for r10, as f8ab3ea already does for the G925 driver: `AppFiles.maliSurfaceSafeDriver` and the
    renderer backstop in `vk_swapchain.cpp`;
  - keep the env switch for the A/B.
- **For good:** when JimVulkan ships the import fix, the hook becomes a no-op for that driver (the flags are already
  there), and both the hook and the cap can go.

## 9. Checks and build

- **Host test.** `tools/bench/kbase_import_hook_test.sh` on rn4qsla (clang-18 and gcc, `-Wall -Wextra`, no warnings):
  all pass. It covers:
  - the switch's words, the request match (24- and 40-byte imports; MEM_ALLOC, MEM_FREE, other types and directions
    left alone), and the flags (`0x200f` → `0x24200f` / `0x280f`);
  - the hook end to end on a stand-in driver library built with full RELRO and `-z now`, named like the player's file:
    - before the install, the driver's ioctl is libc's;
    - the install patches one slot, and only once; wrong vendor or no custom driver patches nothing;
    - an import reaches the test's "kernel" with the new flags, and the kernel's answer reaches the driver;
    - the 40-byte form works;
    - a user-buffer import and MEM_ALLOC pass unchanged;
    - a kernel that refuses the bits gets the same import again with the driver's own flags, and later imports keep
      the driver's flags.
- **libmain:**
  - **Sources:** built on rn4qsla in `~/ag/x88` from `~/ag/combo3/src`. Before the build, all 1,726 files of the
    runtime were compared with d65f1d4's by md5: 0 differ, and none is extra. This change's five files were then
    copied over them.
  - **Build:** NDK r28c, the combo cmake line, under `b4s-ps4.buildlock`. 617/617 steps in 179 s. 280 warnings, the
    same as combo3's, with 0 lines only in this build.
  - **Stripped `libmain.so`:** 21,159,616 bytes, SHA-256
    `4d6c02e3561c309fa87697d4a52f363dfcf48523d30124e9cbcc2fab6289b2a1`. It is on rn4qsla as
    `~/ag/x88/out/libmain-x88.so`, and here as `build/x88/libmain.so` in the worktree.
- **Not run on a phone yet.**
