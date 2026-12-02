# Poco X6: Turnip driver test (Phase 0)

Run on 2026-11-24 over adb with `tools/vkprobe` (`vkprobe.c`).

The probe loads a driver, creates an instance and a device with the PC renderer's hard requirements enabled, then fills a 1 MiB buffer on the GPU and reads it back. The requirements come from `vk_instance.cpp:281-298` in the PC port, plus Vulkan 1.3 dynamic rendering. Full outputs are the `vkprobe-poco-x6-*.txt` files in this folder.

## Result

| | Stock Qualcomm | Turnip Vauzi-17 v4.6 | Turnip K11MCH1 v26.0.0 R8 |
|---|---|---|---|
| Mesa | — | 27.0.0-devel (`6384fd6037`) | 26.0.0-devel (`5ac41be677`) |
| Device Vulkan version | **1.1.128** | **1.4.367** | **1.4.335** |
| Vulkan conformance | — | 1.4.6.1 | 1.4.0.0 |
| `dynamicRendering`, `synchronization2`, `maintenance4` | ❌ | ✅ | ✅ |
| `push_descriptor`, vertex divisor, `robustness2` (+ `nullDescriptor`) | ✅ | ✅ | ✅ |
| Swapchain | ✅ | ✅ via the loader + `VK_ANDROID_native_buffer` | ✅ same |
| Optional extensions (of 23 the renderer can use) | 6 | **19** | 18 |
| `shaderFloat64` | ❌ | ❌ | ❌ |
| Device creation | OK | OK | OK |
| GPU work (fill + read back) | PASS | PASS | PASS |
| **Verdict** | **Not ready** (no Vulkan 1.3) | **READY** | **READY** |

- **Pick:** Vauzi-17 v4.6. It's tuned for Adreno 710/720/722, newer, and has one more optional extension (`compute_shader_derivatives`). Keep K11MCH1 R8 as the fallback.
- **Archives:**
  - Vauzi-17 v4.6: `third_party/drivers/vauzi-710-v4.6/`, SHA-256 `766a0a09…f11498`, from https://github.com/Vauzi-17/710/releases/tag/4.6
  - K11MCH1 R8: `third_party/drivers/k11mch1-turnip-v26-r8/`, SHA-256 `e634db0f…813715`, from https://github.com/K11MCH1/AdrenoToolsDrivers/releases/tag/v26.0.0-rc08

## What this does and doesn't prove

- ✅ Turnip loads on this phone's Adreno 710 and exposes everything the renderer hard-requires. It creates a device and executes GPU commands correctly.
- ⚠️ **Loading path:** the probe loads the driver straight through its HAL entry (`HMI`) from a shell process. The real app will load it through libadrenotools, the same way B2HWii does. That should work, but isn't tested yet.
- ⚠️ **Not tested:** presentation to a window (swapchain), shader compilation and a real draw. These come with the Android surface work in Phase 3.
- ⚠️ **`shaderFloat64` is missing** on every driver here. Check whether any of the game's shaders use 64-bit floats; shadPS4 would then need a fallback.
- ℹ️ **Memory:** Turnip reports one 8.4 GiB device-local heap, which is unified memory shared with system RAM.

## How to rerun

1. Build `tools/vkprobe/vkprobe.c` with the NDK: `clang --target=aarch64-linux-android30 -O2 -o out/vkprobe vkprobe.c -ldl`.
2. Push it and the driver `.so` files to `/data/local/tmp/b4s/`.
3. `chmod 755` the probe.
4. Run `./vkprobe system` and `./vkprobe <driver.so>`.
