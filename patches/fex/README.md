# FEX for Android: local build notes

Base: FEX-Emu `FEX-2611.1` (commit `4f9c1f1`), MIT license, cloned into `third_party/FEX`.

> **Do not submit these patches to FEX.** FEX's `CLAUDE.md` says AI must not be used to generate code for contributions to FEX. Everything here stays a private, local build adjustment for B4S-Android.

## What's changed

| File | Why |
|---|---|
| `0001-allow-android-system.patch` | FEX's top-level `CMakeLists.txt` only accepts Linux or Windows as `CMAKE_SYSTEM_NAME`. The NDK toolchain reports `Android`. |
| `0002-android-reserve-x18.patch` | On Android, x18 is the platform register (ShadowCallStack). FEX's x64 JIT normally allocates it and never restores it. On Android builds it's removed from `x64::RA` (7 → 6 registers). `RAPairs` counts from the front of the list, so pair allocation is unaffected. |
| `compat/atomic_ref_compat.h` | NDK r28's libc++ 19 has no `std::atomic_ref`. FEX uses it in `SpinWaitLock.h`, `atomic_bitset.h` and others. Force-included with `-include`; inactive when the toolchain has it. `wait` spins and `notify` is a no-op, so it's correct but not optimal. |

## Submodules used

`External/{fmt,xxhash,range-v3,unordered_dense,rpmalloc,vixl,drm-headers}` and `Source/Common/cpp-optparse`, all shallow.

## Build

Run `tools/fex/build_fexcore.sh`. It configures with NDK 28.2 (arm64-v8a, android-30) and a generic ARMv8-A target, then builds `libFEXCore.a`:
- `TUNE_CPU=generic`, `TUNE_ARCH=generic`: FEX otherwise reads the build machine's `/proc/cpuinfo`. The JIT detects the phone's CPU features at runtime anyway.
- Off: tests, FEXConfig, thunks, jemalloc, LTO, ccache, offline telemetry.

Output: `build/fex-android/FEXCore/Source/libFEXCore.a`.
