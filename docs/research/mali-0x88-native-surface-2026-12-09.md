# Mali device loss "kbase 0x88" with the screen-sized surface (2026-12-09)

**Status.** The trigger is found in the tester logs. The fix is a mitigation, and its libmain is built and host-tested
but has not run on a phone.

- **Verified:**
  - what the fault is;
  - that the NaN export cannot cause it;
  - that it comes with one surface setting.
- **Suspected, not known:** the mechanism inside the driver.

## Short answer

- **Report.** On a POCO X7 Pro (Mali-G720 MC7, JimVulkan PanVK r10), build 1.1 (108) lost the device twice, with kbase
  exception 0x88. The tester tied it to playing Oda Nobunaga.
- **The cause is not Oda and not `B4S_NAN_EXPORT`.** Between the 17-minute session without a crash (10:47) and the two
  that crashed (11:00, 11:04), the tester also changed "Layar" from **1080p** to **Resolusi layar HP**.
  - With "Resolusi layar HP" the surface follows the window: 2582x1038, then 2712x1220.
  - Build, preset, shadows, widescreen and the frame cap were the same in all three sessions.
- **The same fault on other phones with the same setting.** Over all 268 tester zips:
  - JimVulkan r10 with the screen-sized surface: **6 of 6 sessions ended in device loss** within 0.1 to 2.9 minutes, on
    three MediaTek Malis (G615, G720, G925). The three sessions whose logs carry the driver's lines all show 0x88.
  - The same driver at a fixed surface of 1080 lines or fewer: 42 sessions, 382 minutes, **no 0x88**.
  - The G925 case is dev47, at the title screen, 6 s after the start. dev47 has no NaN export.
- **Fix (`B4S_MALI_SURFACE`, default on for Malis).**
  - The app gives a Mali's surface a fixed size of at most 1080 lines, width a multiple of 16. On the X7 Pro that is
    2400x1080, the size its 1080p setting ran at.
  - The renderer caps a Mali swapchain at 1080 lines as a backstop.
  - `B4S_MALI_SURFACE=native` in env.txt brings back the old behaviour, for the A/B.
- **`B4S_NAN_EXPORT` stays as it was** (the blue/magenta flood fix, [effect-flood-2026-12-09.md](effect-flood-2026-12-09.md)).

## 1. What the driver reported (verified)

`kbase: queue group 0: group fault (type 0), status 0x00f00488 (exception 0x88), sideband 0x00000001087fb7ff`. The
session at 11:00 gave status `0x04f00488`, sideband `0x15fd217bf`. The fields come from Arm's kbase headers
(`mali_kbase_regmap_csf_macros.h`, `mmu/backend/mali_kbase_mmu_csf.c`, `csf/mali_kbase_csf.c`) and Linux panthor
(`DRM_PANTHOR_EXCEPTION_GPU_SHAREABILITY_FAULT = 0x88`).

| Field | Value | Meaning |
|---|---|---|
| type 0 | `BASE_GPU_QUEUE_GROUP_ERROR_FATAL` | from `kbase_csf_ctx_handle_fault`: a GPU fault, not a command-stream fault |
| bits 0-7 | 0x88 | **GPU_SHAREABILITY_FAULT**: memory reached with a shareability attribute that does not fit |
| bits 8-9 | 0 | access type **ATOMIC** (1 execute, 2 read, 3 write) |
| bit 10 | 1 | ADDRESS_VALID |
| bit 11 | 0 | JASID_VALID = 0: **no address space** named |
| bits 16-31 | 0x00f0 / 0x04f0 | source ID (the unit inside the GPU) |
| sideband | 0x1087fb7ff / 0x15fd217bf | the **physical** address (`GPU_FAULTADDRESS`); each is the last byte of a 64-byte line |

- **No address space.** kbase cannot tell whose access it was, so `kbase_mmu_gpu_fault_interrupt` reports it to every
  context that holds an address space. That is why the stock Mali driver's groups 0 and 1 in the same process got
  `GROUP_ERROR_FATAL` too. That driver is Android's own UI renderer, and it recovered: `MTK_SUPPRESS_DEVICE_LOST ...
  recreating vkqueue successfully`. PanVK cannot recover, so the device was lost.
- **The fault is not at a draw.** Breadcrumbs are not available on Mali (`VK_AMD_buffer_marker` missing).
  - The last new pipeline came about 10 s before the fault, and no shader was being translated then.
  - The 11:00 session was not in battle (about 535 draws a frame, the player tapping the screen), one minute after the
    start.

## 2. Why it is not the NaN export (verified)

- **The access was an atomic.** The NaN export adds no memory access of any kind.
  - Over the 2,578 SPIR-V modules of the PC recipe, translated with the switch off and on (b4s-shaderc, flood tree),
    2,312 modules change.
  - In each of them the change is exactly **+4 `OpIsNan` and +4 `OpSelect`**. No other opcode count changes.
  - Neither set has an atomic, image write, storage store or barrier.
  - `spirv-val --target-env vulkan1.3`: 0 failures off, 0 on.
- **The game itself has no atomics.** A decode of all 64,898 programs in the game's GCN shader pack (63,968 pixel, 928
  vertex, 2 others) found:
  - no `BUFFER_ATOMIC_*`, `IMAGE_ATOMIC_*` or FLAT atomics;
  - no GDS operation;
  - DS only as `DS_SWIZZLE_B32`, in 14 pixel shaders.
- **The renderer adds none either.**
  - The only atomic it can emit (object motion vectors) is off ("Object motion: off").
  - Occlusion queries are answered on the CPU (`liverpool.cpp`, ZPASS_DONE).
  - So the atomic was the driver's own or another context's, not a shader of ours. PanVK on CSF does atomics through
    command-stream sync objects (SYNC_ADD/SET/WAIT) and the tiler heap.
- **Not compiled with Mesa offline.** There is no drm-shim for kbase or panthor, so PanVK's Valhall compiler cannot run
  without the phone. It is also not needed: an ALU select in a pixel shader issues no memory transaction, and this
  fault is a memory-system fault on an atomic.
- **The same fault without the NaN export.** A Mali-G925 (Xiaomi 2602BPC18G, Dimensity 9500) on dev47 with JimVulkan r10
  hit it at the title screen, 6 s in: status `0x02f00488`, screen-sized surface 2466x1280. dev47 predates `cb784ec`.

## 3. The surface setting (verified from the logs)

Survey of every tester zip, one row per session, duplicates removed (`game.log` and `game-prev.log`, duration = the
per-second perf lines):

| Driver | Surface | Sessions | Minutes | 0x88 logged | Device lost |
|---|---|---|---|---|---|
| JimVulkan r10 | **Resolusi layar HP** (follows the window) | 6 | 7.0 | **3** | **6** |
| JimVulkan r10 | 1080p (fixed 2400x1080) | 5 | 22.1 | 0 | 0 |
| JimVulkan r10 | 720p (fixed) | 7 | 56.8 | 0 | 3 (G615 dev38/39: overlay, no driver log yet) |
| JimVulkan r10 | the game's size (fixed) | 30 | 302.7 | 0 | 1 (G615 dev41, no driver log yet) |
| PanVK G925 v0.003 | Resolusi layar HP | 1 | 73.7 | 0 | 0 |

- **The six sessions at the screen's size:**
  - X7 Pro 1.1: 1.0 and 2.9 minutes, 0x88;
  - G925 dev47: 0.1 minutes, 0x88;
  - G615 (Infinix X6876) dev36: three sessions of 0.7 to 1.5 minutes. They were lost without driver lines, which the
    logs only carry since 1.0.
- **The same phone, build and settings at 1080p:** 16.9 minutes with battle at 29.9 fps, plus 2.9 minutes, without a
  fault.
- **The X7 Pro on 1.0** had never used the screen's size before: 1080p and the game's size only, 76 minutes without a
  fault.
- **The Infinix X6891** (Mali-G720 on the same Dimensity 8400) ran r10 at the game's size for 127 minutes without one.
- **The other PanVK build.** The G925's own PanVK v0.003 played 74 minutes at the screen's size. So it is r10 together
  with that surface, not the GPUs.

## 4. The mechanism (suspected)

These are the differences of the failing setting:

- the surface follows the window, so it is resized at the start (2582x1038 → 2712x1220) and the swapchain is recreated;
- its sizes are not aligned (2712, 2582, 2466, 2603 px wide; 1220, 1038, 1105 lines);
- its buffers are larger than 1080 lines.

A shareability fault means the GPU's L2 saw one physical line under two shareability attributes, or an atomic on memory
that cannot take one. The GPU's L2 is shared by every context, including the compositor's and the UI's stock driver.
Other kbase Vulkan ports report the same 0x88 from swapchain dma-buf imports whose shareability differs from the
driver's own memory, and from GPU atomics on IO-coherent memory:

- OpenMali PR #283 (Poco X8): dma-buf imports now carry `COHERENT_LOCAL`;
- DroidDeck PR #3 (Tensor G4): GPU resources kept out of IO-coherent memory;
- MineGraph panvk-Android issue #3 (MT6985).

Which of the three differences r10 trips over cannot be told without the phone and the driver's source. The fix
removes all three at once: fixed size, 1080 lines at most, width a multiple of 16.

## 5. The change

- **App (`GameActivity.applyDisplayResolution`, `maliFixedSurface`; `AppFiles.maliNativeSurface`).**
  - On a Mali, "Resolusi layar HP" gets `setFixedSize` of at most 1080 lines, the screen's shape, width rounded to a
    multiple of 16. So does a choice the screen would take as its own size (≥ 95 % of its lines).
  - Other choices are unchanged: 1080p/720p below the screen's lines, and the game's size.
  - The game log's device line says so: `surface: Resolusi layar HP (Mali: fixed 2400x1080, at most 1080 lines;
    B4S_MALI_SURFACE=native for the screen's size)`.
- **Renderer (`b4s_mali_surface.h`, `vk_swapchain.cpp` `SetSurfaceProperties`).**
  - On an Arm GPU (vendor 0x13B5), a surface of more than 1080 lines gets a swapchain of 1080 lines, width a multiple of
    16. Android's swapchain scales it to the window.
  - Sizes of 1080 lines or fewer are untouched, so the app's fixed size passes as it is.
  - Once per window size: `B4S: Mali surface 2712x1220: swapchain 2400x1080 (...)` or `... swapchain at that size (1080
    lines or fewer)`.
  - Other GPUs: nothing changes, no line.
- **`B4S_MALI_SURFACE`:**
  - `auto` (default): both of the above on a Mali.
  - `native` (`off`, `0`, `mati`): the window's size, as in 1.1.
- **Cost:** none in GPU time. The presenter's blit gets smaller (2400x1080 instead of 2712x1220), and the compositor
  scales, as with the 1080p choice. The game itself draws at its preset's size (540p or 720p).

## 6. Checks

- **Host test** `tools/bench/mali_surface_test.sh` (clang++-18 on rn4qsla, `-Wall -Wextra`): all pass. It covers:
  - the switch's words;
  - the tester sizes: 2712x1220 → 2400x1080, 2772x1280 → 2336x1080, 2603x1105 → 2544x1080; sizes of 1080 lines or
    fewer kept;
  - other GPUs and `native` unchanged;
  - every screen from 1081 to 1600 lines: 1080 lines, a multiple of 16 within 8.5 px of the shape;
  - that the app's fixed size (the same arithmetic in Java floats) passes the renderer unchanged.
- `tools/bench/nan_export_test.sh`: still passes. Its code is unchanged.
- **libmain:** section 7.

## 7. Build

The libmain was built on rn4qsla in `~/ag/odafix`:

- **Sources.** `~/ag/combo/src` (the 1.1 tree) was copied, then checked file by file against aca38a0's runtime (1,723
  files, md5, 0 differ). The two runtime files were copied over it byte for byte.
- **Build.** NDK r28c with the combo cmake line, under `b4s-ps4.buildlock`.
- **Results:**
  - 615/615 steps in 183 s;
  - 280 warnings, the same as the combo build, with 0 lines only in this build.
- **Stripped `libmain.so`:**
  - 21,131,392 bytes, SHA-256 `046ea7bad5d3d14fc0ab9add2a4a1df5d59b34961d848157d7ba7b262dafef7a`;
  - on rn4qsla as `~/ag/odafix/out/libmain-odafix.so`, and here as `build/odafix/libmain.so` in the worktree.
- **Java.** The two Java files were type-checked with javac (JDK 21, android-35 `android.jar`, stub `R`/`BuildConfig`).
  No APK was built.

## 8. What the tester should try (POCO X7 Pro, JimVulkan r10)

1. **APK with this change, no env.txt lines, "Layar" left at "Resolusi layar HP", Oda as before.**
   - Expected: no device loss.
   - `game.log`'s device line ends in `(Mali: fixed 2400x1080, ...)`.
   - The renderer prints `B4S: Mali surface 2400x1080: swapchain at that size`.
2. **A/B of the trigger.** In `/sdcard/B4S/env.txt` put `B4S_MALI_SURFACE=native` and play Oda again at "Resolusi layar
   HP". The 0x88 loss should come back within a few minutes. Remove the line afterwards.
3. **A/B of the old suspect.** In env.txt put `B4S_NAN_EXPORT=off` (without `B4S_MALI_SURFACE`) and play Oda, Basara
   attack included.
   - Expected: no device loss (the surface is fixed), and the blue/magenta flood comes back at the Basara attack.
   - Remove the line afterwards.
4. **Without the new APK (1.1 code 108).** Setting "Layar" to 1080p is the workaround, as in the 17-minute session.
