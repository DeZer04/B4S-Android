# Stock Vulkan drivers (Arm Mali, Qualcomm Adreno) against the renderer (2026-12-07)

The question: can the port run on a phone's own Vulkan 1.3 driver instead of Turnip or PanVK? This note puts together
what the renderer needs, the newest stock driver of each GPU family (gpuinfo.org reports), Android's Vulkan
profiles, and the testers' runs.

## Sources (downloaded to `build/vendor-docs/`, not in git)

- **gpuinfo.org (Vulkan Hardware Database):** one Khronos profile JSON per family in `gpuinfo/`, the newest report of
  Arm's or Qualcomm's own driver. Every file was checked for `driverID` `VK_DRIVER_ID_ARM_PROPRIETARY` or
  `VK_DRIVER_ID_QUALCOMM_PROPRIETARY`: PanVK and Turnip report the same vendor IDs. Also in `gpuinfo/`:
  - `summary.json`: the matrix below, with the full list of missing extensions per family;
  - `android-devices.json`: 3,657 Android devices.
  - Fetched with `api/internal/reports.php` and `api/v3/getprofile.php?id=` by `gpuinfo_fetch.py`, which lives in
    the agent scratchpad.
- **Khronos Vulkan-Profiles** in `khronos/`: `VP_ANDROID_baseline_2021`, `VP_ANDROID_baseline_2022`,
  `VP_ANDROID_15_minimums` and `VP_ANDROID_16_minimums`.
- **Not found:** Arm's and Qualcomm's own driver documentation. developer.arm.com returns a support redirector and
  developer.qualcomm.com redirects to a landing page. gpuinfo's reports are the per-driver source instead.
- **Not done:** the scan of every driver version per family (`gpuinfo_versions.py`). It was stopped on this PC for low
  memory before its first download. It would tell from which Mali release push descriptors appear (between r44 and r49
  by the newest reports).

## What the renderer cannot run without

- **Hard requirements** (`vk_instance.cpp`, CreateDevice):
  - Vulkan 1.3;
  - `VK_KHR_swapchain`;
  - `VK_KHR_push_descriptor`;
  - a vertex attribute divisor extension, EXT or KHR.
- **BC1-BC7 textures** (`textureCompressionBC`). They are not checked at start-up, but the game's textures are BC and
  the texture cache has no decoder of its own. PanVK decodes BC internally, which is why Mali runs on PanVK.

## Newest stock driver per family

push = `VK_KHR_push_descriptor` (maxPushDescriptors); div = vertex attribute divisor (EXT or KHR); BC =
`textureCompressionBC`.

| GPU | Driver | Vulkan | push | div | BC | Notes |
|---|---|---|---|---|---|---|
| Mali-G52 (Bifrost) | r51p0 | 1.3.283 | no | no | no | also no robustness2 or depth_clip_enable |
| Mali-G76 (Bifrost) | r38p1 | **1.1** | no | no | no | no 1.3 driver in any report |
| Mali-G57 | r56p0 | 1.4.343 | 32 | KHR | no | |
| Mali-G68 | r54p1 | 1.3.303 | 32 | KHR | no | |
| Mali-G77 | r56p0 | 1.4.343 | 32 | KHR | **yes** | a single report (POCO X3 GT); G57 on r56 says no |
| Mali-G78 | r54p3 | 1.4.305 | 32 | KHR | no | |
| Mali-G610 | r54p2 | 1.4.305 | 32 | KHR | no | |
| Mali-G615 | **r44p1** | 1.3.247 | **no** | no | no | all 66 G615 devices report r44p1; the tester's phone too |
| Mali-G710 / G715 | r54p3 | 1.4.343 | 32 | KHR | no | |
| Mali-G720 | r49p1 | 1.3.278 | 32 | KHR | no | no robustness2 |
| Adreno 610 / 618 / 660 | 512.819-512.863 | **1.1** | 32 | yes | yes | even the newest drivers stay at 1.1 |
| Adreno 619 / 642L / 650 | 512.819-512.863 | 1.3.295 | 32 | yes | yes | 1.3 only with late drivers |
| Adreno 710 / 720 / 730 / 732 / 735 | 512.676-512.886 | 1.3-1.4 | 32 | yes | yes | |
| Adreno 740 / 750 / 830 | 512.863-512.891 | 1.3-1.4 | 32 | yes | yes | |

The device counts from gpuinfo's device list ("on 1.3+") give each device's oldest report, so they are not shares of
current drivers and are left out.

**Missing on almost every stock driver** (all optional for the renderer):
- `VK_EXT_extended_dynamic_state3`, which Turnip has;
- `VK_EXT_depth_clip_control` (Mali; Adreno 6xx);
- `VK_EXT_shader_stencil_export` (Mali);
- `VK_EXT_attachment_feedback_loop_*`;
- `VK_EXT_memory_budget`;
- `shaderFloat64`, except Adreno 710/740/750;
- the AMD/NV extensions.

## Android's Vulkan profiles

- **No profile requires push descriptors, robustness2, extended dynamic state 3 or BC textures.**
- `VP_ANDROID_15_minimums` (Vulkan 1.3.273) requires `VK_EXT_custom_border_color`, `VK_KHR_maintenance5` and a vertex
  attribute divisor.
- `VP_ANDROID_16_minimums` (1.3.276) is built on 15. Its history says some requirements were delayed for Mali
  Bifrost and Adreno 6xx.
- The baseline profiles (2021, 2022) list ASTC and ETC2 only.

A phone that meets Android 15's profile therefore still may have no push descriptors and no BC.

## Testers' runs

- **Adreno 830, Qualcomm 512.800:**
  - 0.1.1 ran 19 minutes at 28.4 fps, but the game ran at 74 % speed with 355 samples under 25 fps;
  - 0.1.3 (Ringan) ran at 25.8 fps and 65 % speed;
  - one run ended in an ANR;
  - Mainline Turnip v32 on the same phone: 30 fps and 100 % speed.
- **Mali-G615, r44p1 (dev37-test):** stopped at `VK_KHR_push_descriptor`. That is the first hard requirement it
  lacks; vertex attribute divisor and BC come after it.
- **Mali-G76, r32p1 (dev31):** Vulkan 1.1, stopped at the version check.

## What it means

- **Adreno:**
  - The stock path already works where the driver is 1.3 (7xx, 8xx, and 619/642L/650 on late drivers).
  - It is slower than Turnip in the one measured case, so "Otomatis" stays on Turnip.
  - Adreno 610, 618 and 660 have no 1.3 stock driver: Turnip only.
- **Mali, every family:** no BC on any stock driver (one G77 report aside). A stock-driver Mali path needs BC
  decoding or transcoding in the texture cache:
  - to RGBA8: 4-8x the memory;
  - or to ASTC/ETC2: BC1-3 to ETC2, BC4/5 to EAC, BC6H/BC7 to ASTC, as MineGraph's PanVK fork does.
  - This is the large part of the work.
- **Mali on r44 and older, and Bifrost (G52, G76):**
  - No push descriptors. The pipelines already fall back to the descriptor heap when `MaxPushDescriptors()` is too
    small, but about 14 host passes call `pushDescriptorSetKHR` directly (post process, FSR, FXAA, GSR, fault
    buffer, frame generation).
  - No vertex attribute divisor.
  - G76 has no 1.3 driver at all.
- **Mali on r49 and newer** (G57, G68, G610, G710/G715, G720, on phones that got the update): push descriptors and a
  divisor are there, so BC is the only hard gap. The testers' phones (G52, G57 Helio G99, G615 Helio G100, G76) are
  mostly on older drivers.
- **Order if this is pursued:**
  1. Push descriptors optional: the descriptor-heap path for the host passes.
  2. One run on a stock r44 driver (the G615 tester) to find the next gap.
  3. BC transcoding.
  4. A measured comparison against PanVK on the same phone. That a stock driver is faster than PanVK is expected,
     not measured.
