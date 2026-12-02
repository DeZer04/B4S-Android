# Static recompilation of the eboot (branch `static-recomp`, started 2026-12-02)

Goal: run the game's x86-64 code as ARM64 code compiled ahead of time instead of FEX's JIT, so the CPU side
becomes a native port (with `nDraw` → Vulkan the GPU side would follow, docs/research/ndraw-native-feasibility.md).
FEX stays as the fallback for anything not recompiled, so the work is incremental: one function, then call
trees, then the whole program.

Legal and distribution rule: recompiled output is derived from the game's code. It is generated from the
player's own eboot and never committed or shipped (generated sources go to `build/recomp/`, ignored by git).
For testers the translator itself would run on the phone (phase R4).

## What the code looks like (tools/recomp/census.py, v1.02; docs/research/static-recomp-census.md)

- 48,537 functions, all with .eh_frame FDEs (exact boundaries); 20,683 leaf functions. 16.4 MB, 3.49 M
  instructions, 277 mnemonics; the top 15 mnemonics are 90 % of all instructions (mov 41 %).
- Scalar float code in VEX form (vmovss/vmulss/vaddss...) ~0.5 M instructions; no AVX2 (Jaguar); BMI ~4.7 k;
  x87 48; MMX 7. 648 lock-prefixed instructions; no fs: (TLS) accesses; a few traps (int3/ud2/hlt).
- 173 k direct calls (19 k of them to the import stubs at image page 0x1061000), 37 k indirect calls (C++
  virtual calls), 8.2 k indirect jumps (switch tables), 13.9 k tail jumps, 37 k returns.
- 2,051 functions end in bytes capstone cannot decode (87 KB): to check (data in code, jump tables, or
  encodings capstone misses).

## Design

1. **Lifter** (PC first, Python + capstone): per function, decode, split into basic blocks, emit C:
   `void g_<addr>(Ctx *c)`. Guest registers, flags and vector registers live in `Ctx` (own layout, copied
   at FEX boundaries). Guest addresses equal host addresses (the image sits at 0x800000000 in the runtime),
   so loads and stores are plain pointer accesses.
2. **Flags**: cmp/test + jcc fused into C comparisons; other flags computed only when a later instruction
   in the block (or a successor) reads them (liveness), lazily otherwise.
3. **Stack and calls**: the guest stack stays guest memory with its exact layout (code addresses locals
   through rsp/rbp). A call pushes the return address and calls the C function; ret pops it. A direct call
   to a recompiled function is a C call; to an import stub, a direct call of the HLE host function.
4. **Indirect calls and jumps**: a dispatcher maps guest addresses to recompiled functions; switch tables
   inside a function become a C switch over its block addresses; anything unknown enters FEX at that
   address and comes back when it returns (b4s_guest_call-style), so missing pieces are slow, not wrong.
5. **Floating point and SIMD**: helpers with exact x86 semantics where ARM differs (cvtt* overflow,
   min/max NaN rules, rounding modes from MXCSR, denormals).
6. **Memory ordering**: x86 is TSO, ARM is not. First version: acquire/release for non-stack loads and
   stores (FEX's TSO mode does the same), atomics for lock-prefixed instructions; later relax provably
   thread-local accesses.
7. **Entry from FEX**: a recompiled function's guest entry is patched with an HLE stub (the mechanism the
   label-wait sleep uses: b4s_host_stub), so FEX-run code calling it switches to native code.

## Phases

- **R0 (now)**: census (done), this plan, lifter skeleton for a subset of instructions, a coverage report
  (how many functions lift completely with the supported subset), look at the undecodable tails.
- **R1**: differential tests on an x86-64 Linux host: run a function natively (it is x86-64 SysV code)
  and its recompiled C on the same inputs, compare registers and memory. Leaf functions first.
- **R2**: runtime integration (dev only): a recompiled .so loaded by the runtime, entry patches for chosen
  functions; start with the hottest functions of the JIT profile; measure on the phone.
- **R3**: call trees and whole subsystems, then the whole program with FEX only as fallback.
- **R4**: translation on the phone for testers (no game code in the APK).

## Expectations

From the 2026-12-02 battle profile the game's own CPU work is ~15 ms a frame under FEX; recompiled code is
typically 1.5-3x faster, and it removes JIT compile stutter. It is not the frame-rate limit today (the PM4
renderer and the GPU are), but it is the CPU half of a native port and makes the `nDraw` replacement easier
(game functions become plain C functions).
