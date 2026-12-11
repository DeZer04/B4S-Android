# Phase 1 spike: FEXCore on the Poco X6 (2026-11-25)

**Result: PASSED.** FEXCore (FEX-2611.1), built with NDK 28.2 for Android arm64, runs x86-64 guest code inside a plain Android executable on the Poco X6 (Snapdragon 7s Gen 2, Cortex-A78, no SVE). It runs straight from host memory, with guest address equal to host address. Raw output: `phase1-fexprobe-poco-x6.txt` (kept outside the repository).

## How

- **Build:** `tools/fex/build_fexcore.sh` builds FEXCore and its support libraries. It needed one CMake patch (`patches/fex/0001-allow-android-system.patch`) and one force-included header (`patches/fex/compat/android_compat.h`, providing `std::atomic_ref` and `getdents64`). FEX's own C++ sources are unchanged.
- **Test program:** `tools/fexprobe/` (`fexprobe.cpp`, `guest.S`, `build.sh`).
  - **Guest code:** x86-64 assembly built by the NDK's clang for x86_64, copied as a raw blob into an `mmap`'d page.
  - **Host→guest:** `Context::HandleCallback()` with `Pointers.ThunkCallbackRet` pointing at a `0F 3E` marker.
  - **Guest→host (HLE):** a stub `mov eax, IDX; mov r10, rcx; syscall; ret`. The custom `SyscallHandler` reads the SysV argument registers from `Frame->State`, writes `rax` and steps `rip` over the syscall.
  - **Thread setup:** one guest thread, with a 64-bit code segment in a GDT, a call-ret stack with guard pages, and `fs_cached` pointing at a PS4-style TCB.
  - **Settings:** host features come from `getauxval(AT_HWCAP)`, with per-core `MIDR` from sysfs. Config: `IS64BIT_MODE=1`, `SMCCHECKS=none`.

## Results on the Poco X6

| Test | Result |
|---|---|
| Integer add (first call incl. JIT) | PASS, 0.4 ms |
| Integer loop, bit-exact vs native | PASS |
| SSE `addps`/`mulps` | PASS |
| **AVX-256** `vaddps`/`vmulps` on ymm (128-bit AVX path, no SVE) | **PASS** |
| **Guest→host HLE call** through the `syscall` trap | **PASS** |
| **TLS** through `fs:[0]` (PS4 TCB layout) | **PASS** |
| 200 repeated host→guest calls | PASS |

| Speed (same work) | FEX | Native ARM64 | Ratio |
|---|---|---|---|
| Integer xorshift loop ×100M | 295–321 ms | 167–172 ms | **1.7–1.9×** native time |
| AVX-256 loop ×20M | 92–95 ms | 93–97 ms | **~1.0×** |
| HLE round trip (guest→host→guest) | **18–20 ns** per call | — | — |

What the numbers mean:
- **The JIT is fast:** a tight, fully dependent integer loop costs under 2× native, and vector code is on par with native.
- **Calling the PS4 runtime is cheap:** an HLE call costs about 20 ns.

## Not covered yet (the rest of Phase 1)

- **Not tested:**
  - Many guest threads, each on its own pthread.
  - Nested host→guest callbacks inside an HLE call.
  - The SIGBUS handler for unaligned atomics (needed on the A78, which has no LSE2).
  - Coexistence with GPU page-protection faults.
- **x18:** FEX's JIT uses x18, the register Android reserves for its shadow call stack. Nothing broke here, because bionic calls after guest runs worked, but it needs a deliberate check or a patch that removes x18 from FEX's register allocator.
- **FPCR:** the guest's `LDMXCSR` changes FPCR, and nothing restores it. HLE stubs should save and restore it.
- **Performance:** this measured small kernels. Real game code — about 20 MB — will show JIT warm-up cost and code-cache behavior.
- **The actual gate:** load `boot-linked.bin` and run the game's entry point headless until the first GNM submit / VideoOut flip.
