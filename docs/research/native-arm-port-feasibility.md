# Native ARM64 instead of FEX for the game's code: feasibility (2026-12-01)

Question: can the PS4 eboot's own x86-64 code (Sengoku Basara 4 Sumeragi, CUSA01159 v1.02) run as native ARM64
ahead of time (static recompilation like B4S-PS3's ps3recomp, a hybrid AOT + FEX, FEX's code caching, or hand
replacement of hot functions) instead of through FEX's JIT? Study only; no engine code changed.

Everything else in the port (HLE runtime, renderer, audio, video) is already native ARM64. Only the game's own
code runs through FEX.

## 1. What the code is

Source: `F:\PS4\CUSA01159\uroot\eboot.bin` via `tools/bbprobe/prepare.py` (`parse_self`, `prepare`). The
statistics come from a linear sweep with GNU objdump on rn4qsla (34 s).

| Item | Value |
|---|---|
| R+X segment | 0x0-0x12bd788 (19.7 MB): code 0xa0-0x106117b, then read-only data, `.eh_frame` (0x1117000) and `.eh_frame_hdr` (0x125eab4) |
| Functions with unwind info (FDEs) | **48,537**: median 72 B, mean 338 B, largest 206,856 B; 16.4 MB of code in FDE ranges |
| Compilation units (CIEs) | 1,374 |
| Instructions (linear sweep) | **3.81 M**; 28,300 undecodable spots (data in code, 0.7 %) |
| Distinct mnemonics | 405; the top 100 cover 99.4 % and the top 200 cover 99.95 % |
| Direct calls / distinct direct-call targets | 213,874 / 15,351 |
| Indirect calls | **39,404** (18 % of calls: C++ virtual calls) |
| Indirect jumps | 20,191: 17,446 through a register (switch jump tables, tail dispatch) and 2,745 through memory (import stubs) |
| Code pointers in data (relocations) | **121,129** pointing to 31,032 distinct functions. 121,085 hit an FDE start exactly; 5,362 vtable-like runs, the longest 1,545 |
| Imports | 447 symbols (536 function-import relocations) |
| C++ exceptions | 1 personality routine, **33** FDEs with an LSDA (effectively `-fno-exceptions`) |
| TLS | TLS segment empty; 25 `fs:`/`gs:` accesses |
| Self-modifying code | none (FEX already runs it with SMC checks off) |

Instruction set (Jaguar profile: AVX at 128 bits, BMI1, no AVX2 or FMA):

| Feature | Instructions |
|---|---|
| VEX-encoded (AVX), all widths | 511,766 (13.4 %); scalar float dominates: `vmovss` 199 k, `vmulss` 72 k, `vaddss` 50 k |
| 256-bit (ymm) | 1,553 |
| AVX2 / FMA3 / F16C | 0 / 0 / 0 |
| SSE4.1 / SSSE3 / SSE4.2 / POPCNT | 9,052 / 60 / 1 / 1 |
| BMI1/BMI2 | 4,690 (`bextr` 4,114) |
| x87 | 584 |
| `lock` prefix / `xadd` / `cmpxchg` / `xchg` with memory | 769 / 437 / 11 / 124 |
| `rep` string ops | 987 |
| MOVBE | 33 |

Verdict on the code: this is ordinary clang output and well suited to static recompilation.
- Every function boundary is known from the FDEs.
- Every address-taken function is known from the relocations.
- Exceptions, TLS and SMC are close to absent.
- The ISA surface is small: 128-bit AVX, BMI1, a few hundred x87 instructions.
- The hard parts are the usual ones: the 17 k register-indirect jumps (jump tables must be recovered), 39 k virtual calls, EFLAGS, and x86 memory ordering.

## 2. How much CPU the game's code takes (the ceiling)

Profile `build/perf-prof2.data` (2026-11-25, the adb harness `b4s_gpu`, Free Battle Osaka, 30 s,
`cpu-clock:u` at 2 kHz):
- 156,862 samples, 78.4 CPU-seconds in 30 s, so **2.61 cores busy** on average.
- JIT code shows as `unknown`.

| Where | Share of all CPU | Cores |
|---|---|---|
| Native runtime and renderer (`b4s_gpu`) | 45.6 % | 1.19 |
| libc (memcpy, mutexes, stdio…) | 15.2 % | 0.40 |
| Turnip driver | 7.3 % | 0.19 |
| **Game code in FEX's JIT** | **31.5 %** | **0.82** |
| FEX compiling blocks (steady state) | < 0.1 % | — |
| FEX block lookup | 0.17 % | — |
| Syscall/HLE glue (`HandleSyscall`, `b4s_host_call`) | 2.8 % | 0.07 |

JIT time per guest thread (share of all CPU):

| Thread | JIT share |
|---|---|
| JobThread ×5 | 12.3 % |
| main | 7.0 % |
| renderingSub | 6.4 % |
| rendering | 3.2 % |
| AudioOutThread | 1.1 % |
| sSound | 0.8 % |
| rest | ~0.9 % |

The busiest single threads are native:

| Thread | Cores |
|---|---|
| GPU command processor | 0.45 |
| Vulkan recorder | 0.42 |
| main guest thread | 0.29 in total; its JIT part is about 18 % of wall time, ~9 ms of a 52 ms frame at 19 fps |

What this means:
- **A native port can only speed up a third of the CPU work.** With native code twice as fast as FEX's (optimistic for a lifter), the gain is ~0.4 core, about 16 % of all CPU.
- **On fps the gain is smaller still.** It shows only where a guest thread is on the critical path: the main thread at most ~4-5 ms per frame at 19 fps.
- **The frame is mostly limited by the native renderer threads and the GPU** (CPU/GPU overlap, `docs/research/phase3-renderer.md`). Lower CPU use does help heat on the clock-capped X6.

Caveats:
- This is an 11-25 harness profile. No in-app profile exists yet.
- JIT samples cannot be attributed to guest functions yet, because no JIT symbol map was recorded.

## 3. Tools and what FEX already offers

| Option | What it is | License / state | Fit |
|---|---|---|---|
| remill (lifting-bits) | x86-64 instruction semantics → LLVM IR, AVX included | Apache-2.0, maintained | Lifter only. Needs our own CFG and jump-table recovery (FDEs + relocations make this tractable). Its State-struct IR is slow unless guest registers are promoted per function. |
| McSema | whole-binary CFG + remill | AGPL-3.0, archived (2022) | Not suitable (dead, AGPL) |
| anvill / rellic | remill-based decompilation | AGPL-3.0 | Not suitable |
| rev.ng | QEMU-TCG-based static translator | GPL (check the current terms) | Research grade; heavy |
| Own C-emitting lifter ("x86recomp", like ps3recomp) | clang subset: 405 mnemonics, top 200 cover 99.95 % | ours | Most control; the largest effort |
| FEX `DiskCache` / `EnableCodeCachingWIP` (third_party/FEX 2611.1) | saves compiled blocks to disk | MIT, WIP | Removes compile hitches only; steady-state compile time is already < 0.1 % |
| FEX `GlobalJITNaming` / `BlockJITNaming` | writes `/tmp/perf-<pid>.map` (`Common/JitSymbols.cpp`) | MIT | The way to find hot guest functions (needs a writable path on Android) |
| FEX TSO switches (`TSOEnabled`, `HalfBarrierTSOEnabled`; `B4S_FEX_TSO`) | x86 memory-ordering emulation (LDAPR/STLR) | — | Turning it off shows TSO's share. Unsafe as a global default; native code would get it for free. |

Reference from our own work: B4S-PS3's static recompiler measured 13.9-14.9 fps CPU-only in battle on the X6
(`B4S-PS3/HANDOVER.md`). That is below this FEX route (~19 fps in the harness, ~28 at cool clocks with the 30 fps cap).
Static recompilation is not automatically faster than a mature JIT.

## 4. Options, ranked

| # | Option | Gain | Effort | Risk |
|---|---|---|---|---|
| 1 | **Attribute JIT time to guest functions.** `BlockJITNaming`/`GlobalJITNaming` map into the app's files dir, simpleperf in battle, map samples to FDE functions. | Knowledge: which few functions matter | 1-3 days | low |
| 2 | **FEX tuning measurements.** TSO off (ceiling of ordering cost, test only), `DiskCache` for load and first-use hitches. | 0-20 % of JIT time; fewer hitches | 1-3 days | low-medium |
| 3 | **Native replacements of the top N guest functions** (math, animation, culling, list building), entered from a patched guest entry through the existing host-call path (`b4s_host_call`), checked bit for bit against FEX on recorded inputs. | Proportional to their share. If ten functions are 30 % of JIT time, ~0.1-0.2 core | 1-5 days per function | medium (each is a reimplementation) |
| 4 | **Hybrid AOT.** Lift the hot ~200-2,000 functions (remill or own lifter) to ARM64, everything else stays on FEX; virtual calls dispatch through a table keyed by guest address. | Up to ~1.5-2× on the lifted code | 1.5-3 months | medium-high |
| 5 | **Full static recompilation** of all 48.5 k functions (x86recomp), FEX only as fallback | Ceiling: the 31.5 % JIT share (~0.4 core at 2×) | 3-6+ months | high: flags, float semantics, memory ordering, jump tables, host→guest callbacks (event and Ngs2 effect callbacks) |

Integration points that any native code needs (they exist already):
- Guest memory is mapped at its guest addresses in our process, so native code can use guest pointers directly.
- Imports already land in native HLE functions.
- Host→guest calls go through `GuestCall` and FEX; a recompiled function table would sit in front of that.

## 5. Recommendation

Do not start a full native port now.
- **It does not address what limits the frame.** About two thirds of the CPU, and the critical path in battle, is already native code (renderer threads, guest-memory copies, GPU sync). The JIT's share is ~0.8 core.
- **The cost is out of proportion.** A full recompiler is months of work for at best ~16 % of CPU, and our PS3 recompiler did not beat this route.

Next steps:
1. **Option 1 in the next phone session**, together with an in-app simpleperf profile.
2. **Option 2's TSO-off run** as a one-off measurement.
3. **Then option 3** for whatever few guest functions the profile shows on hot threads (main, renderingSub, JobThread).
4. **Option 4 only if** option 1 shows the guest threads limiting the frame at capped clocks and a small set of functions holding most of the JIT time.

Evidence files:
- `build/perf-prof2.data` with `build/symfs`;
- the objdump statistics: scratch on rn4qsla `~/nativestudy/stats2.json`; the method is in this document.
