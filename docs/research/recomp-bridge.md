# Static recompilation: the runtime bridge (phase R2, 2026-12-02)

How the runtime loads a recompiled module on the phone and connects it with FEX, so recompiled functions
run as native ARM64 code and everything else keeps running under FEX. Plan: `static-recomp-plan.md`;
contract between the lifter's C, the bridge and the tests: `runtime/recomp/include/b4s_recomp.h`.

Nothing changes while `B4S_RECOMP` is unset: the bridge returns at its first line, the HLE syscall path gets
no new work (the new check sits inside the "unknown index" error branch), and the profiler reads one more
thread-local that stays 0.

## Files

| File | What |
|---|---|
| `runtime/b4s/recomp_bridge.cpp` | loading, entry patches, `b4s_recomp_call` / `b4s_recomp_escape`, the FEX state copies, the 10 s report |
| `runtime/b4s/recomp_bridge.h` | interface to `cpu_fex.cpp`; proposed `B4SRecompSrcInfo`; the module glue's bind type |
| `runtime/b4s/recomp_bridge.S` | `b4s_recomp_host_call`: an AAPCS64 call returning x0, x1, q0, q1 (host_call.S returns x0, q0 only) |
| `runtime/b4s/cpu_fex.cpp` | marked additions: the tagged syscall goes to the bridge; SIGBUS emulation for native code; `N recomp` profile rows; the bridge's init at the first guest call; `b4s_cpu_hle_stub_info/begin/end` |
| `runtime/CMakeLists.txt` | the two sources in `b4s_core`, `recomp/include` for them |
| `tools/recomp/build_module.sh` | generated C folder -> `recomp.so` (NDK, arm64, API 30) + unstripped copy; `EXCLUDE`, `PATCHES`, `STACK_TSO`, `MARCH` options |
| `tools/recomp/bridge_test/` | unit test against a stand-in for FEX: x86-64 (dlopen path) and arm64 under qemu |
| `tools/recomp/phone_recomp_test.sh` | phone test for the main session (push, smoke, A/B bench, profile); not run |

## Loading

1. `cpu_fex.cpp` `b4s_guest_call` calls `b4s_recomp_bridge_init` once (`std::call_once`) before its first
   guest call. The loader has then relocated the image, applied every patch (`--patches`, label waits,
   frame-step limit, 30 fps mode) and set the segment protections; no guest code has run, so FEX has
   compiled nothing the entry patches could make stale (no invalidation needed; SMC checks are off).
2. `B4S_RECOMP=<path>`. Outside `/data/` and with `B4S_PRIVATE_DIR` set (the app), the file is copied to
   `$B4S_PRIVATE_DIR/recomp/recomp.so` first: `/sdcard` is mounted noexec and lies outside the app's linker
   namespace (the app stages a custom GPU driver the same way). The adb binaries load from
   `/data/local/tmp/...` directly.
3. `dlopen(RTLD_NOW | RTLD_LOCAL)`; `b4s_recomp_abi` must equal `B4S_RECOMP_ABI`; the image must be at
   `B4S_RECOMP_IMAGE_BASE` (the generated code uses absolute addresses); the table must be sorted, inside
   the image, without null functions. Any failure: one error line, the game runs under FEX only.
4. `b4s_recomp_module_bind(b4s_recomp_call, b4s_recomp_escape)`: `build_module.sh` links a small glue
   file into every module that defines the two entry points as forwarders. An app's `libmain.so` is not in
   the global symbol scope of the libraries it opens, so a module cannot link against the runtime's
   symbols directly; with the glue it needs only libc (`-Wl,--no-undefined` checks that at build time).
5. A hash table (open addressing, Fibonacci hash, load <= 1/2) maps guest addresses to functions.

## Entry from FEX

Every chosen function's entry gets `jmp rel32` (5 bytes; `jmp [rip+0]; dq` = 14 bytes when the trampoline
is out of range and the function is known to be that long) to its own trampoline. Trampolines are 16 bytes
each in one area from the guest window's allocator (`runtime_low_map`, which hands out addresses after the
image, so rel32 reaches), read-only after writing:

```
push rax ; push rcx ; push r11 ; mov eax, 0x40000000 | k ; syscall ; ret ; int3 x4
```

- FEX runs it as guest code. `syscall` makes FEX store rcx = next rip and r11 = rflags, which is why rax,
  rcx and r11 are pushed first; push and mov change no flags, so r11 carries the flags the function was
  entered with. `HandleSyscall` sees the tag (index >= stub count, inside the existing error branch) and
  calls `b4s_recomp_enter_from_fex(frame, k)`.
- The bridge builds a `B4SRecompCtx` **on the host stack** (re-entrancy for free): gregs from the FEX
  state with rax/rcx/r11 from the pushes, rsp = state rsp + 24 (the function's entry rsp, return address at
  [rsp]), rflags = r11, mxcsr, fs base, ymm0-15 (`ReconstructXMMRegisters`), `runtime` = the thread's
  bridge data, `rip` = the function. It runs the generated function.
- Back: gregs, flags (`SetFlagsFromCompactedEFLAGS`), ymm (`SetXMMRegistersFromState`), mxcsr (and FPCR,
  below), fs. Normally the function returned with rsp = entry + 8: the state gets rsp = entry and rip = the
  trampoline's `ret`, so FEX executes a real `ret` that pops the return address, which keeps FEX's
  call-ret stack balanced (the `call` that reached the trampoline pushed an entry) and predicts the
  return. A function that returned with another rsp (`ret imm16`) resumes at the return address directly
  (FEX's call-ret stack keeps one stale entry; its returns check their targets, so that is slower, not
  wrong; logged once per function).
- Tail jumps into a patched entry work the same way (the return address on the stack is the original
  caller's).
- Which entries: `B4S_RECOMP_FUNCS` unset/`all` = every function of the module, `none` = no patches, else
  a file of image offsets. Skipped and logged: functions whose bytes differ from what the module says it
  was lifted from (needs `b4s_recomp_src`, below: catches the loader's own patches), functions shorter than
  5 bytes (with `b4s_recomp_src`), or, without it, functions that start with `ret` or whose next recompiled
  neighbour is closer than 5 bytes. Functions not entry-patched are still called natively by other native
  code.

## b4s_recomp_call(c, target)

The caller has pushed the return address. In order:

1. **Recompiled function** (hash lookup): `fn(c)` directly.
2. Otherwise the target is classified once per thread (256-entry direct-mapped cache; PLT stubs and
   import slots do not change after loading): following `jmp [rip+disp32]` (the eboot's PLT stubs,
   `ff 25`, 16 bytes apart at 0x1061xxx) through its slot, up to 4 hops, to a recompiled function, an HLE
   stub, or guest code.
3. **HLE import** (an HLE stub, or a PLT stub whose slot holds one, including the inline memcpy/memset
   stubs, whose host function is called instead), and **libc.prx string/memory functions** (with
   `native_libc` the game's libc imports bind to the linked libc.prx, guest code: memcpy, memmove, memset,
   memcmp, memchr, strlen, strnlen, strcmp, strncmp, strcasecmp, strncasecmp, strchr, strrchr, strstr,
   strcpy, strncpy, strcat, strncat run the host's libc instead, same C semantics, memcpy as memmove,
   also where the module has a recompiled copy (lifter v4 lifts the linked modules too);
   `B4S_RECOMP_HOST_LIBC=0` sends them to FEX again; FEX-run code keeps using the guest's libc). On the
   phone (2026-12-02 smoke run) native code called strcasecmp and strncasecmp ~50k times a second through
   FEX. Arguments: exactly what `HandleSyscall` passes: rdi, rsi, rdx, rcx,
   r8, r9, then stack[0], stack[1] in x6/x7 and 8 more stack words (stack = rsp + 8), xmm0-7 in q0-q7.
   `b4s_cpu_hle_begin/end` do the syscall path's bookkeeping (HLE call count, `B4S_HLE_STATS`, the current
   import for crash reports and the profiler, host FPCR while the host runs). Results: rax = x0, rdx = x1,
   xmm0 = q0, xmm1 = q1 (upper ymm halves untouched, as under FEX), then the return address is popped.
   Before the call the FEX state's rsp is set to c's: a host function that calls back into the guest
   (`b4s_guest_call`, nested) builds its frame below the live native frames.
4. **Anything else: FEX** runs the guest code until it returns. c goes into the FEX state; the state's
   rsp is c's + 16 because `HandleCallback` pushes 16 bytes and writes the callback-return marker at the
   new rsp, which is exactly the slot of the pushed return address (saved first), so the callee sees its
   stack arguments where the caller put them. When the guest returns to the marker, `CallbackReturn` adds
   8: c's rsp = state rsp - 8 (as after `ret`), the saved return address goes back into its slot (x86
   leaves it there), FEX's call-ret stack pointer is restored, flags/ymm/mxcsr/fs come back into c.

Nesting (native -> FEX -> native -> HLE -> guest callback -> native ...) works because each native
activation has its own context on the host stack and the FEX state is only read at entries and written at
exits, in LIFO order. Threads: everything per thread is thread-local (bridge data, call cache, counters) or
on the stack; the module tables are read-only after loading. A runaway alternation of native and FEX frames
stops at 2048 nested activations per thread with a clear message (each level costs host stack).

## Floating point state

FEX keeps MXCSR's rounding control and FTZ in FPCR while guest code runs, so native code runs with the same
FPCR (rounding and flush behaviour as FEX's own float code; no switch at entry). At every exit to FEX the
bridge writes `c.mxcsr & 0xFFC0` into the state (FEX keeps no exception flags) and sets FPCR's RMode/FZ from
it if they differ (x86 RC 01/10 = FPCR 10/01). HLE calls from native code run with the host FPCR, as from
FEX. `build_module.sh` compiles with `-ffp-contract=off`, so clang does not fuse mul+add into FMA (the
Jaguar rounds both).

## Memory ordering and unaligned accesses

`B4S_LD`/`B4S_ST` with `B4S_RECOMP_TSO=1` are LDAR/STLR, which fault on unaligned addresses on cores without
LSE2 (the X6's A78/A55). `cpu_fex.cpp`'s SIGBUS handler now also emulates them in module code, through FEX's
own `HandleUnalignedAccess(..., IsJIT = false)` (LDAR/LDAPR/STLR, LDAXR/STLXR, CAS/CASP, LSE atomic memory
ops). Each such access costs a signal where FEX's JIT backpatches the instruction once; the 10 s report
counts them and names the last site. The lifter's current output does every non-stack integer access with
`B4S_LD`/`B4S_ST` (vector and float moves use the relaxed `B4S_LDU`/`B4S_STU`; see the LIFT notes), so
this is a performance risk to watch in the first phone run.

Stack accesses (the lifter's `B4S_LDS`/`B4S_STS`, 461k of the v1 full output's 1.58 M accesses) can be
built as plain loads and stores (`build_module.sh STACK_TSO=0`): on the v1 output that removes 37 % of the
release stores (STLR 916k -> 574k) and 1.9 MB of code, and plain accesses cannot fault on alignment. FEX
exempts rsp-based accesses only (`OpcodeDispatcher::IsNonTSOReg`); lifter v3 routes rbp-based frame locals
through the same macros, and a frame variable the owner polls while another thread writes it needs acquire
loads. Lifter v4 (13:27) keeps them apart (`B4S_LDF`/`B4S_STF` for rbp, TSO), so `build_module.sh` picks
`STACK_TSO=0` when the headers have `B4S_LDF` and 1 otherwise. v4 also makes every other integer access
alignment-safe (`B4S_LDX`/`B4S_STX`: LDAR/STLR when aligned, else a plain access with a fence, FEX's half
barrier), which removes the SIGBUS emulations the phone run showed.

## Environment

| Variable | Effect |
|---|---|
| `B4S_RECOMP=<path>` | the module (unset: nothing happens) |
| `B4S_RECOMP_FUNCS=all\|none\|<file>` | which entries FEX enters natively (file: hex image offsets, `#` comments) |
| `B4S_RECOMP_STATS=1` | per-function entry counts and the guest targets native code calls into FEX for (with export names), every 10 s |
| `B4S_RECOMP_HOST_LIBC=0` | libc.prx string/memory functions called from native code run under FEX (default: the host's libc) |
| `B4S_RECOMP_BOOT=<file>` | the boot file whose binding table names the linked modules' exports (default: `boot-linked.bin` next to `B4S_RECOMP`, as the app keeps them, else the loader's argument) |
| `B4S_JIT_PROFILE=<Hz>` (existing) | native time shows as `N recomp 0x<offset>` rows (the function entered from FEX) |
| `B4S_PRIVATE_DIR` (set by the app) | where the module is copied before loading |

## Log lines (game.log, `[INFO ] [recomp  ]`; errors `[ERROR]` on stderr, also logcat tag `B4S/recomp`)

```
recomp: copied /sdcard/B4S/boot/recomp.so (3860024 bytes) to /data/user/0/io.github.dezer04.b4s/files/recomp/recomp.so
recomp: <path>: contract ABI 1, 20687 functions (image offsets 0xda0..0x1061170), code at 0x...
recomp: B4S_RECOMP_FUNCS=<file>: 40 image offsets
recomp: 40 of 20687 entries patched (20647 not selected, 0 too small, 0 start with ret, 0 differ, 0 unreadable, 0 out of jump range)
recomp: trampolines at 0x...  (16 bytes each, in table order of the patched functions)
recomp: /sdcard/B4S/boot/boot-linked.bin: 98 native exports named; native calls to strcasecmp strncasecmp ... run the host's libc (B4S_RECOMP_HOST_LIBC=0: the guest's under FEX)
recomp: in 10 s: 812345 entries from FEX, 1234 native calls through b4s_recomp_call, 5678 HLE calls from native code, 90 calls into FEX; deepest nesting 2
recomp: entries in 10 s by image offset: 0x... (STATS)
recomp: calls into FEX since start by target (image offset): 0x1557090 strcasecmp=... (STATS; names of the linked modules' exports)
```

Failure lines: `recomp: cannot load ...`, `... not used`, `recomp: N functions differ from the loaded image`,
`recomp: escape at guest 0x...` (then abort), `recomp: N unaligned guest memory accesses emulated`.

## Phone test plan (for the main session)

Script: `tools/recomp/phone_recomp_test.sh` (uses `tools/phone/app_test.sh` and `app_bench.sh`).

1. **Module**: on rn4qsla, `PATCHES="<the --patches files>" tools/recomp/build_module.sh <lift out dir>
   ~/ag/recomp/bridge/<set>/recomp.so` (prints size, function count, exports, undefined symbols, the
   exclusions). PATCHES (and EXCLUDE for anything else) keeps functions the loader patches out of native
   code (below). Ready-made: `~/ag/recomp/bridge/hot/recomp.so` (LIFT's v4 hot set of 13:27: 3,147
   functions, alignment-safe accesses, `b4s_recomp_src`; built with every `build/out/patches-*.bin`, so 5
   functions excluded: 3,142 entries, 16.6 MB) with `hot/funcs-top20.txt` and `hot/funcs-top200.txt` (the
   busiest profile seeds over all threads first). The module of the first smoke run is `hot-1251/`.
   Copy them to the PC (not into the repo).
2. **APK** with this runtime (libmain.so from the normal build; nothing else changes).
3. **First run, few functions**: `hot/funcs-top20.txt` (the 20 busiest profile seeds in the module), or
   any list of functions with `escapes == 0` in LIFT's `manifest.jsonl` (unresolved indirect jumps are
   fine: they go through `b4s_recomp_call`).
   `phone_recomp_test.sh push recomp.so funcs.txt`, then `phone_recomp_test.sh smoke`: checks the load,
   patch summary and the first `in 10 s` line with entries > 0, and that there is no error/escape/FATAL.
4. **Correctness**: play the battle route a few minutes (`app_bench.sh` route) with `B4S_RECOMP_STATS=1`;
   compare a screenshot with the FEX-only run; watch for `unaligned` lines. Then `all` (every function
   of the module) the same way.
5. **Performance**: `phone_recomp_test.sh ab <label> 60` runs the battle bench without the module, then
   with it (same env otherwise; `COOL` waits for the board between runs): compare fps lines, the big-core
   cap and the per-thread CPU table `app_bench.sh` writes (main thread's CPU %). Repeat in swapped order
   once (thermal drift).
6. **Where the time went**: `phone_recomp_test.sh profile <label>`; `tools/phone/jit_profile.py` on the
   pulled jitprof file: native time appears as `[host] N recomp 0x<offset>` rows (time in the function
   entered from FEX and everything it calls natively). For function-level native profiles use simpleperf
   with `--symfs` pointing at `recomp.unstripped.so` (the generated functions are hidden symbols, so the
   stripped module has no names).
7. If something breaks: `B4S_RECOMP_FUNCS=none` (module loaded, no entries) isolates loading;
   bisect the funcs file.

Expectations: an entry from FEX costs a trampoline block, a dispatcher syscall exit, two state copies with
512 bytes of ymm each way and the return block, very roughly 0.2-0.5 us. Small functions called very often
lose; whole call trees (one entry, many native calls) win. Start with functions with long bodies or loops.

## Escapes (not implemented: abort)

`b4s_recomp_escape(c, rip)` prints the guest address, the image offset and the function entered from FEX,
then aborts. Phase R2 only enables functions without escapes. A full escape would:

1. Know where the escaping function's return address is: its entry rsp. The lifter knows rsp's offset from
   the entry at every instruction (or keeps the entry rsp in a local) and would pass it, e.g. in
   `c->reserved[0]` (a contract addition).
2. Save the return address R at [entry_rsp] and write the callback-return marker there.
3. Start FEX at `rip` with c's state and no push: `HandleCallback` always pushes, so start at a 6-byte guest
   helper `lea rsp, [rsp+8] ; ret` (no flag changes) with the state's rsp = c's rsp - 8 + 16 and `rip` stored
   at [c's rsp - 8]: the helper pops `rip` and continues there with c's exact rsp.
4. FEX runs until the escaped code returns through [entry_rsp] to the marker; restore R there, copy the
   state into c with rsp = entry + 8, and `b4s_recomp_escape` returns; the generated code must then
   `return` immediately (the escaping function has finished as far as its native caller is concerned).
5. A longjmp or C++ exception that unwinds past native frames never reaches the marker; that needs
   detection (e.g. comparing rsp at entries with the stack of activations) and is out of scope.

## Verified

- Unit test (`tools/recomp/bridge_test/run.sh` on rn4qsla): x86-64 with the module built by
  `build_module.sh TARGET=host` and loaded through the real `B4S_RECOMP`/dlopen/bind path (130 checks), and
  arm64 as a static Android binary under qemu-aarch64 with the real `recomp_bridge.S` host call and FPCR
  (131 checks), each also with a `B4S_RECOMP_FUNCS` file. Covered: entry patches and trampoline bytes, rax/
  rcx/r11 restore, flags and ymm both ways, direct and indirect native calls, an HLE call with 10 arguments
  (4 on the stack) and the call site / FEX rsp it sees, double and two-register results, PLT stubs to an HLE
  stub / guest code / a recompiled function, native -> FEX -> native nesting with flags and the call-ret
  pointer, guest code reading stack arguments on the FEX path, mxcsr -> FPCR, ymm upper halves, `ret 16`,
  a second thread, the escape abort, the hash mismatch skip and the too-small skip.
- The Android runtime builds (libmain.so) with the bridge; the bridge's files compile without warnings
  (the build's 13 warnings are pcport's own, printed whenever a shared header makes them recompile).
- LIFT's output compiles and links for arm64 with `build_module.sh` (snapshots of `lift/out` at 12:21,
  `-O2 -g0`, 6 jobs at nice 10 on rn4qsla), only libc left undefined:
  - leaf set: 20,687 functions, 32 MB of C -> 3.86 MB module, 45 s;
  - everything: 48,535 functions (all but 2 FDEs), 427 MB of C -> 56.8 MB module (.text 52 MB, ~3.8 arm64
    instructions per x86 instruction; the eboot has 16.4 MB of code), 7 min 41 s, peak 261 MB per clang.
  Findings for the lifter (unaligned TSO accesses, flags materialized at every exit, escapes) are in
  `~/ag/recomp/bridge/notes-for-lift.txt` on rn4qsla. 42,649 functions have no escape and no indirect
  jump (R2 candidates).

## Not verified (needs the phone)

The real FEX side: `HandleCallback` nested inside a syscall handler from native code, the state accessors
on a live thread, `ReconstructXMMRegisters`/`SetXMMRegistersFromState` with the X6's register layout, the
SIGBUS emulation in module code, dlopen of the staged copy from the app's files, the profiler rows, and any
performance number.

## Open risks

- **Unaligned TSO accesses** in native code trap every time (above).
- **Sizes**: without `b4s_recomp_src` the bridge cannot know a function is at least 5 bytes long. Checked
  for the v1.02 eboot against all 48,535 FDEs (LIFT's manifest): 4,719 functions are shorter than 5 bytes;
  3,933 start with `ret` (skipped), and for the other 786 the bytes up to 5 are int3/nop alignment padding
  (no function starts within 5 bytes of another's entry), so the 5-byte patch never touches a neighbour in
  this eboot. Another eboot needs the check again (or `b4s_recomp_src`, proposal below).
- **Loader patches inside recompiled functions**: native code was lifted from the original bytes, so a
  recompiled copy of a patched function silently undoes the patch, and native callers reach it by a direct
  C call that no entry check sees. LIFT's hot set contained four (found by the loader's own byte
  signatures): 0xdbec30 and 0xdbed20 (GPU label waits, `B4S_LABEL_SLEEP`, default on; 0xdbec30 is the
  profile's 66.9 % spin), 0x56060 (frame-step limit, default on, and `B4S_FPS30`), 0xdabe40
  (`--unlock-fps`). `build_module.sh EXCLUDE=...` drops them from the table and turns their definitions
  into stubs that call `b4s_recomp_call` with their address, so FEX runs the patched code (and drops the
  same positions from `b4s_recomp_src`). krixsan's `--patches` files patch more: every resolution file
  rewrites 0x1d8bc0 and 0xaea780 (480p also 0xd51530, 540p-shadow512-mobile-max 0xaaa3f0 and 0xabcc00),
  all in LIFT's hot set; `build_module.sh PATCHES=<files>` finds such functions through the lifter's
  `manifest.jsonl` and excludes them. With `b4s_recomp_src` the bridge also refuses entries whose bytes
  differ at run time (checked: LIFT's hashes match boot-linked.bin, and no relocation lands in a hot
  function), but that alone does not stop direct calls from other recompiled functions.
- **Longjmp/exceptions across native frames** (host stack leaks / wrong returns); `scePthreadExit` does a
  host longjmp out of the whole guest call, which also unwinds native frames (fine: the thread ends).
- **Host stack**: native<->FEX alternation costs host stack per level (guest threads' host stacks are
  the runtime's pthread stacks).
- **Entry cost** for small hot functions (above).
- **Escapes abort** (phase R2 by design).

## Proposals for b4s_recomp.h (main session)

1. Optional export `const B4SRecompSrcInfo b4s_recomp_src[]` (parallel to the table): `{uint32 size, uint32
   fnv1a}` of each function's lifted bytes. The bridge already reads it (type in `recomp_bridge.h` and in
   `build_module.sh`'s forced header, guarded by `B4S_RECOMP_SRC_INFO_DEFINED`).
2. For full escapes: the entry rsp of the escaping function (e.g. `c->reserved[0]`), and "after
   `b4s_recomp_escape` returns, the generated function returns".
3. Say that `c->runtime` must be passed unchanged to callees (the bridge reads it in `b4s_recomp_call`).
4. Generated tail jumps as `__attribute__((musttail)) return g_x(c);`, so tail-jump chains never grow the
   host stack (clang does it at -O2 already, but only as an optimization).
