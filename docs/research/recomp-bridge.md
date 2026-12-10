# Static recompilation: the runtime bridge (phases R2 and R3, contract ABI 3, 2026-12-02)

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
| `runtime/b4s/recomp_bridge.h` | interface to `cpu_fex.cpp`; proposed `B4SRecompSrcInfo` and `B4SRecompVariant`; the module glue's bind type |
| `runtime/b4s/recomp_bridge.S` | `b4s_recomp_host_call`: an AAPCS64 call returning x0, x1, q0, q1 (host_call.S returns x0, q0 only) |
| `runtime/b4s/cpu_fex.cpp` | marked additions: the tagged syscall goes to the bridge; SIGBUS emulation for native code; `N recomp` profile rows; the bridge's init at the first guest call; `b4s_cpu_hle_stub_info/begin/end` |
| `runtime/CMakeLists.txt` | the two sources in `b4s_core`, `recomp/include` for them |
| `tools/recomp/build_module.sh` | generated C folder -> `recomp.so` (NDK, arm64, API 30) + unstripped copy; `EXCLUDE`, `PATCHES`, `STACK_TSO`, `MARCH` options |
| `tools/recomp/bridge_test/` | unit test against a stand-in for FEX: x86-64 (dlopen path) and arm64 under qemu |
| `tools/recomp/bridge_test/fex/` | the bridge with the real FEX: cpu_fex.cpp + FEXCore + a hand-lifted module as a static arm64 binary under qemu (`run_fex.sh`: correctness; `count`: instructions per crossing; `profile <scenario>`: per function) |
| `tools/recomp/phone_recomp_test.sh` | phone test for the main session (push, smoke, A/B bench, profile); not run |
| `runtime/b4s/ndraw_stats.cpp` | the first host wrapper (`b4s_recomp_bridge_wrap`, below): `B4S_NDRAW_STATS` |

## Loading

1. `cpu_fex.cpp` `b4s_guest_call` calls `b4s_recomp_bridge_init` once (`std::call_once`) before its first
   guest call. The loader has then relocated the image, applied every patch (`--patches`, label waits,
   frame-step limit, 30 fps mode) and set the segment protections; no guest code has run, so FEX has
   compiled nothing the entry patches could make stale (no invalidation needed; SMC checks are off).
2. `B4S_RECOMP=<path>`. Outside `/data/` and with `B4S_PRIVATE_DIR` set (the app), the file is copied to
   `$B4S_PRIVATE_DIR/recomp/recomp.so` first: `/sdcard` is mounted noexec and lies outside the app's linker
   namespace (the app stages a custom GPU driver the same way). The adb binaries load from
   `/data/local/tmp/...` directly.
3. `dlopen(RTLD_NOW | RTLD_LOCAL)`; `b4s_recomp_abi` must be 1, 2 or 3 (ABI 2 added the x87 state after
   ymm, which an ABI 1 module never touches; ABI 3 `escape_rsp` in the first reserved word, which older
   modules never set: their escapes are fatal); the image must be at
   `B4S_RECOMP_IMAGE_BASE` (the generated code uses absolute addresses); the table must be sorted, inside
   the image, without null functions. Any failure: one error line, the game runs under FEX only.
4. `b4s_recomp_module_bind(b4s_recomp_call, b4s_recomp_escape)`: `build_module.sh` links a small glue
   file into every module that defines the two entry points as forwarders. An app's `libmain.so` is not in
   the global symbol scope of the libraries it opens, so a module cannot link against the runtime's
   symbols directly; with the glue it needs only libc (`-Wl,--no-undefined` checks that at build time).
5. Patched variants (`b4s_recomp_variants`, below) are chosen; then a hash table (open addressing,
   Fibonacci hash, load <= 1/2) maps guest addresses to functions.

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
  [rsp]), rflags = r11, mxcsr, fs base, ymm0-15, the x87 state (ABI 2, below), `runtime` = the thread's
  bridge data, `rip` = the function, `escape_rsp` = 0. It calls the generated function.
- ymm: FEX keeps them as `xmm.sse.data` + `avx_high` (no 256-bit SVE), which the bridge finds out once with
  FEX's own accessors (a pattern set through `SetXMMRegistersFromState`, looked for in the state, put back:
  log line `FEX keeps ymm as xmm + upper halves: plain copies`); then the copies are plain 512-byte
  copies instead of the virtual accessors with temporary arrays (another layout: the accessors).
- Flags: FEX keeps them as bytes (CF, ZF, SF, OF packed into an NZCV word, PF/AF raw, DF as 0xff/1). Its
  accessors (`ReconstructCompactedEFLAGS`, `SetFlagsFromCompactedEFLAGS`, ~90 and ~500 instructions) are
  replaced by straight-line code. At the first entry the bridge derives the NZCV bit for each flag from
  `SetFlagsFromCompactedEFLAGS` and checks its conversion both ways against the accessors for 256 flag
  combinations (every byte FEX reads); a mismatch keeps the accessors (same log line as the ymm probe: `flags converted inline
  (checked against FEX's accessors)`, else `flags through FEX's accessors`).
- Back: gregs, flags, ymm, mxcsr (and FPCR, below), fs, x87. Normally the
  function returned with rsp = entry + 8: the state gets rsp = entry and rip = the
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

1. **Recompiled function** (hash lookup): called directly, about 25 arm64 instructions besides the
   callee (Crossing costs). Everything else is in a separate function, so this path saves no
   callee-saved registers of its own beyond its frame.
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
| `B4S_RECOMP_STATS=1` | per-function entry counts, the guest targets native code calls into FEX for (with export names) and the escape addresses, every 10 s |
| `B4S_RECOMP_ESCAPE=fatal` | an escape stops the game with its address (the R2 behaviour; always so for modules before ABI 3) |
| `B4S_RECOMP_HOST_LIBC=0` | libc.prx string/memory functions called from native code run under FEX (default: the host's libc) |
| `B4S_RECOMP_BOOT=<file>` | the boot file whose binding table names the linked modules' exports (default: `boot-linked.bin` next to `B4S_RECOMP`, as the app keeps them, else the loader's argument) |
| `B4S_JIT_PROFILE=<Hz>` (existing) | native time shows as `N recomp 0x<offset>` rows (the function entered from FEX) |
| `B4S_PRIVATE_DIR` (set by the app) | where the module is copied before loading |

## Log lines (game.log, `[INFO ] [recomp  ]`; errors `[ERROR]` on stderr, also logcat tag `B4S/recomp`)

```
recomp: copied /sdcard/B4S/boot/recomp.so (3860024 bytes) to /data/user/0/io.github.dezer04.b4s/files/recomp/recomp.so
recomp: <path>: contract ABI 3 (x87 state copied), 51063 functions (image offsets 0xda0..0x...), code at 0x...; escapes resume under FEX
recomp: N patched variants for M offsets: X use a variant: 0x1d8bc0 (patches-540p.bin ...), Y the original, Z match none (FEX)
recomp: B4S_RECOMP_FUNCS=<file>: 40 image offsets
recomp: 40 of 20687 entries patched (20647 not selected, 0 too small, 0 start with ret, 0 differ, 0 unreadable, 0 out of jump range)
recomp: trampolines at 0x...  (16 bytes each, in table order of the patched functions)
recomp: /sdcard/B4S/boot/boot-linked.bin: 98 native exports named; native calls to strcasecmp strncasecmp ... run the host's libc (B4S_RECOMP_HOST_LIBC=0: the guest's under FEX)
recomp: FEX keeps ymm as xmm + upper halves: plain copies; flags converted inline (checked against FEX's accessors)
recomp: in 10 s: 812345 entries from FEX, 1234 native calls through b4s_recomp_call, 5678 HLE calls from native code, 90 calls into FEX, 3 escapes resumed under FEX; deepest nesting 2
recomp: entries in 10 s by image offset: 0x... (STATS)
recomp: calls into FEX since start by target (image offset): 0x1557090 strcasecmp=... (STATS; names of the linked modules' exports)
recomp: escapes since start by guest address (image offset): 0x154f9ac=... (STATS)
```

Failure lines: `recomp: cannot load ...`, `... not used`, `recomp: N functions differ from the loaded image`,
`recomp: escape at guest 0x...` (with `B4S_RECOMP_ESCAPE=fatal`, from a module before ABI 3, or without a
valid `escape_rsp`: then abort),
`recomp: N unaligned guest memory accesses emulated`.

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

Expectations: an entry from FEX and back costs about 540 arm64 instructions, a native -> FEX call about
740, an HLE call from native code about 240 (Crossing costs): roughly 0.3, 0.4 and 0.1 us on the X6's big
cores. Small functions called very often from FEX lose; whole call trees (one entry, many native calls)
win. Start with functions with long bodies or loops. To check the estimates: a partial module's `in 10 s`
line (crossings a second) against the main thread's CPU % with and without it.

## Escapes: resumed under FEX (R3, contract ABI 3)

The generated code calls `b4s_recomp_escape(c, rip)` where it cannot go on (ud2/hlt/int, `fxsave`-style
code, misaligned `movaps`, a jump into the middle of something), after writing every register and flag
back to c (lifter `exit_seq`) and setting `c->escape_rsp` to the escaping function's entry rsp (a C local
captured at its start: the return address is at `[escape_rsp]`), and returns right after the call.

`ResumeInGuest` runs the rest of that function under FEX: the return address at `[escape_rsp]` is saved
and replaced by the callback-return marker (`Pointers.ThunkCallbackRet`), and FEX runs from `rip` with c's
state until the function returns to the marker. Then the return address goes back, c gets FEX's state with
rsp as x86 leaves it after `ret` (`escape_rsp + 8`, more after `ret imm16`) and `c->rip` = the return
address, FEX's call-ret stack pointer is restored, and `b4s_recomp_escape` returns. The generated function
returns at once, and its caller (native code that called it directly, a `b4s_recomp_call` dispatch, or the
entry from FEX, which then returns to FEX as usual) goes on as after a normal return. FEX has to start at
`rip` with rsp exactly c's, but `HandleCallback` pushes the marker 16 bytes below the rsp it gets and starts
at its target: the target is a 15-byte guest helper in a read-only page next to the trampolines,
`lea rsp, [rsp + 0x100] ; jmp qword ptr [rsp - 0xF8]`, with HandleCallback's marker and `rip` placed at
`rsp - 0x100` / `rsp - 0xF8`, below the guest's red zone; lea and jmp change no flags or registers. The
FEX run nests inside the generated function's host frames (one more native <-> FEX level).

Nothing is needed per call: no frame records, no unwinding (the R3 draft before ABI 3 kept a record per
dispatch and unwound to it: 30 more instructions per dispatched call, and the rest of the innermost
*dispatched* function ran under FEX). Checked before resuming: `escape_rsp` must be set, 8-aligned and not
below the current rsp; otherwise, with `B4S_RECOMP_ESCAPE=fatal`, or for a module before ABI 3 the game
stops with `recomp: escape at guest 0x...` and the reason.

Limits: a guest longjmp or C++ exception unwinding past native frames never reaches the marker (unchanged:
FEX would run on past the native caller). A ud2 or other trap after an escape is a fatal SIGILL under FEX,
as on the PS4. The 10 s line counts `escapes resumed under FEX`; with `B4S_RECOMP_STATS=1` a line lists the
escape addresses.

Tests: unit test (escape from an entry, from a dispatch, through a direct call with the caller going on
natively, `ret 16`, nested native -> FEX -> native -> escape, an escape below the entry rsp, mxcsr/ymm at
the escape both ways, ud2 after an escape, no `escape_rsp`, `B4S_RECOMP_ESCAPE=fatal`, the same module
taken as ABI 2) and the real-FEX harness (escape from an entry and from a dispatch).

## x87 (ABI 2)

`B4SRecompCtx.x87` (`B4SX87`: physical registers R0..R7, FCW, FSW with TOP, abridged tags) is copied to and
from FEX's x87 state at every transition, for modules from ABI 2 on (ABI 1 modules never touch it; the bridge
leaves FEX's alone and gives them a reset `fcw 0x037F, ftw 0`). FEX keeps the same model: `mm[k]` holds
physical register k (80 bits in the low 10 bytes), `FCW` and `AbridgedFTW` are fields, TOP, C0..C3 and IE are
flag bytes (FEX's own FSW reconstruction uses exactly those; the other exception bits are not kept). FEX's
x87 operations read FCW from the state each time, so writing it is enough. Control word, status and tags
are copied every time (a few bytes); the 128 bytes of registers only while the stack of the source side
holds something (`ftw != 0`): normally the stack is empty at calls, st(0) holds a long-double result.
`B4S_FEX_X87REDUCED=1` (FEX's 64-bit x87 mode) would make FEX keep doubles there instead: not for ABI 2+
modules. Tests: unit test (FEX's stack in, a pop and a new control word out, registers copied once) and the
real-FEX harness (`fld1 ; call native ; fstp`: 1.0 seen natively, 2.0 back in FEX).

## Patched variants

Boot patch files and the loader rewrite bytes of some functions (24 functions in the app's
`patches-*.bin`, plus the loader's own). A lifted copy of the original bytes would undo the patch, so such
functions ran under FEX. With variants the lifter lifts the patched bytes too, and the bridge picks what
matches the loaded image. Format (agreed with LIFT; type in `recomp_bridge.h` and `build_module.sh`'s forced
header, guard `B4S_RECOMP_VARIANT_DEFINED`):

```c
typedef struct B4SRecompVariant {
    uint64_t image_offset;
    uint32_t size;      /* bytes hashed from the entry; must cover every byte any patch changes */
    uint32_t fnv1a;     /* FNV-1a 32 of those bytes with this variant's patch applied */
    B4SRecompFn fn;
    const char *label;  /* diagnostics: the patch file(s) */
} B4SRecompVariant;     /* exported as b4s_recomp_variants[], sorted by offset, several per offset, ends with {0} */
```

- `b4s_recomp_table` stays as it is (one entry per offset, strictly sorted: an older bridge ignores the
  new table), with the original lift and its `b4s_recomp_src` entry, whose size must also cover every
  patched byte (the original then fails its hash whenever a patch is applied).
- Per offset the first candidate whose hash matches the image after relocation, the loader's patches and
  `--patches` wins: the original, then the variants in table order. None matching: the offset runs under
  FEX (no entry patch; its lookup slot keeps the key without a function, so native callers go to FEX).
  Offsets with only variants become entries of their own.
- Generated code reaches an offset with variants only through `b4s_recomp_call` (never `g_<off>` or
  `g_<off>_p*` directly): the choice is made at load time; the lookup then returns the chosen one, a native
  call without crossing. Names by hash: `g_<off>_p<fnv1a, 8 hex digits>`; identical patched bytes from
  several patch files are one variant.
- A module with variants needs `b4s_recomp_src` (else it is not used). `build_module.sh EXCLUDE` also drops
  an excluded offset's variants.
- Log line: `recomp: N patched variants for M offsets: X use a variant: 0x... (label), Y the original, Z
  match none (FEX)`; the patch summary counts `without a matching variant`.
- **Code caves (2026-12-06, [crash-evm014.md](crash-evm014.md)):** a function whose patched bytes branch into
  patch code outside it runs under FEX whatever its hash (`LeaveCaveJumpersToFex`, from the loader's
  `runtime_patch_writes`; `tools/bbprobe/check_patches.py --module` reports the same). Its lift would take
  the branch for a tail call, and the cave jumps back into the function's middle, so FEX never returns to
  the bridge: one native activation stranded per run. krixsan's font canary (`0xc32cf2` -> `0x1063e20` in
  the text parser `0xc328e0`, in every patch file) stopped story mode at the 2048-level limit. Log lines:
  `recomp: 1 patched functions jump into patch code outside them (a code cave), so they run under FEX:
  0xc328e0 (jump at 0xc32cf2 to 0x1063e20)`, and `... 1 jump into a code cave` in the patch summary.
- **Jumps into a function's own body (2026-12-08, [crash-decodeproc-2026-12-08.md](crash-decodeproc-2026-12-08.md)):**
  a jump table the lifter could not resolve is lowered as a tail call (`b4s_recomp_call(c, t); return;`) while
  the function's frame is still live. In all6c that is 9 jumps in 5 functions; the GUI file parser 0xd84090
  stranded one native activation per GUI file. `b4s_recomp_call` now classifies a target inside a native
  function's bytes (not its entry) as `kInBody`, and `JumpIntoBody` lets FEX run the rest of that function as an
  escape that ends at its return (`rbp + 8`). This needs a frame-pointer prologue and `rbp - rsp` equal to the
  prologue's frame, both read at load time; otherwise `CallGuest` as before. Log line: `recomp: image offset
  0xd84090 jumps into its own body (to 0xd84592: ...): FEX runs the rest of the function, up to its return, as an
  escape`. `B4S_RECOMP_INBODY=0` turns it off.

Tests: unit test (an offset whose image has variant B's bytes: B via the FEX entry and via
`b4s_recomp_call`; one matching nothing: FEX; one with the original bytes: the original).

## Loader-patched functions called from native code

0xdbec30 and 0xdbed20 (GPU label waits), 0x56060 (frame timing), 0xdabe40 (frame limiter, `--unlock-fps`)
are not in the module (lifter exclusion, or `build_module.sh EXCLUDE` stubs that call `b4s_recomp_call`
with their address). A native call to one is classified as guest code (no recompiled function, no HLE stub,
no PLT stub at that address) and crosses into FEX (about 750 arm64 instructions, Crossing costs), which
runs the function with the loader's patch: 0xdbed20 is 11 instructions (a flag test, two loads from
sRender, then the patched `movabs rax, <stub>; jmp rax` into `b4s_label_wait`); 0xdbec30 has 61
instructions and 5 calls (each a FEX -> native entry again when its callees are in the module).

They are not worth a direct host replacement: they run once or twice a frame (0xdbec30/0xdbed20 from the
present path; 0x56060 on scene changes; 0xdabe40 once a frame), so the crossings cost a few microseconds
a frame (well under 0.1 % at 30 fps), and the label waits then sleep for the GPU anyway. A replacement
would have to reproduce the functions' own loads (sRender field offsets) and the register state the patch
leaves (edx = the label value), which is more risk than the gain. Better: variants for the two whose
patches are fixed bytes, 0xdabe40 (`--unlock-fps`) and 0x56060 (`B4S_DELTA_LIMIT` default 4 with and
without `B4S_FPS30`; other values then match nothing and stay under FEX); the label waits embed the
run-time address of an HLE stub and stay under FEX.

## Host wrappers (`b4s_recomp_bridge_wrap`, 2026-12-02)

`int b4s_recomp_bridge_wrap(image_offset, wrapper, &original)` puts a host function in place of a
recompiled one; the first user is `B4S_NDRAW_STATS` (`runtime/b4s/ndraw_stats.cpp`, wrapping the renderer's
command-list executor 0xdbf170; `ndraw-native-feasibility.md` §11). It must be called after the module is
loaded and before any guest code runs: `b4s_recomp_bridge_init` calls `b4s_ndraw_init` (weak) at its end.
- It replaces the entry's function (what the FEX trampoline runs) and the lookup slot (`b4s_recomp_call`).
- The lifter calls known targets directly (`g_<offset>(c)`), so the table alone misses native callers. On
  arm64 the bridge scans the module's text for `b`/`bl` to the function (all6b: 106 MB, about 26 M words)
  and redirects them through a veneer page within branch reach (`ldr x16, #8 ; br x16 ; .quad wrapper`;
  x16 is free at calls in AAPCS64). For 0xdbf170 these are g_dbe020's and g_dbe0a0's calls.
- The text is a file mapping; making a written file page executable again needs SELinux `execmod`, which
  apps lack. Each patched page is an anonymous copy (anonymous executable memory, as FEX's JIT uses), made
  executable and put in place with `mremap(MREMAP_FIXED)`.
- B4S, 2026-12-11: the veneer pages are reserved with the module. On Android `LoadModule` loads it with
  `android_dlopen_ext(ANDROID_DLEXT_RESERVED_ADDRESS)` into its own reservation, and the 16 pages after it are kept
  for veneers. The old search near the module (`MapNear`) failed for 0x179f90 in 13 of 16 Poco X6 sessions, because
  its call sites span almost all of the text (`jobcrash-2026-12-10.md`). The search is still used for a module
  loaded without the reservation.
- Refused (-1, a log line, nothing changed): no module, not a recompiled function (or no variant matches),
  guest code ran already, or no veneer page in reach. Other hosts than arm64 redirect no direct calls.
- Without a wrap nothing changes; `b4s_recomp_call` is not touched.
- Log line: `recomp: image offset 0xdbf170 wrapped by the host function at 0x...: entry from FEX,
  b4s_recomp_call, 2 direct calls in the module redirected through a veneer page reserved with the module (text
  scanned in N ms)` (before 2026-12-11 without the "through" part).
- Tests (`tools/recomp/bridge_test`, 0x2500/0x2580 of the test module): the wrapper runs for the entry from
  FEX, for `b4s_recomp_call` and (arm64 under qemu) for the direct `bl` of 0x2580; a wrap after guest code
  ran and one of a non-function are refused.

## Crossing costs (R3)

Measured with the real FEX (`run_fex.sh count`, rn4qsla): arm64 instructions per iteration of a loop that
crosses once each way, from qemu's instruction log, (count(1200) - count(200)) / 1000; the loop's own code
is included (a few instructions). `run_fex.sh profile <scenario>` splits them by function.

| Crossing (round trip) | before | after | Where the instructions go now |
|---|---:|---:|---|
| FEX -> native entry -> back (`fexnative`) | 1,020 | 537 | JIT 127 (trampoline, syscall exit, return block), HandleSyscall 29, the entry 180 (context and flags from FEX), ToGuest 132 + flags 62 |
| native -> FEX -> back (`nativefex`) | 1,204 | 742 | JIT 138, ToGuest 132 + flags 62, FromGuest 116 + flags 76, dispatch 98, FEX's HandleCallback 106 (CompileBlock 59 for the block lookup, FindBlock 27, lock 15) |
| native -> HLE import (`hle`) | 276 | 239 | dispatch and argument copies 114, `b4s_cpu_hle_begin/end` 74, `b4s_recomp_host_call` 37 |
| native -> native, `b4s_recomp_call` (`dispatch`) | 87 | 45 | lookup and call 25, the callee and loop 20 |
| native -> native, direct C call (`direct`) | - | 11 | |
| FEX -> FEX call, no bridge (`fexguest`) | - | 23 | |

"before" is the first R3 measurement (the draft's frame records and plain ymm copies already in, FEX's
flag accessors still used); "after" is ABI 3. What changed:

- **Flags** inline instead of FEX's accessors (above): setting them cost 504, now 62; reading 88, now 76
  (-440 per entry from FEX, -450 per native -> FEX call; an entry takes rflags from the trampoline's r11).
- **ymm** as plain copies of FEX's xmm + upper-half arrays (layout probed once) instead of the virtual
  accessors with temporary arrays (in both columns, not measured separately).
- **Lean dispatch**: `b4s_recomp_call`'s table hit is a small function (no stack protector, no
  callee-saved registers of its own); classification, HLE and FEX calls and the TLS fallback are out of
  line. Before the split the hit path saved 12 registers (109 instructions with a frame record, 87 after
  the split, 45 without records in ABI 3).
- `b4s_recomp_host_call` copies the 8 stack words without a loop.

In time: the phone's R2 smoke run used about 13 % of a big core for ~235k crossings a second, ~550 ns or
~1,300 cycles per crossing for ~1,100 instructions, so about 0.5 ns per instruction on this code. With
that ratio: FEX -> native -> FEX ~270 ns, native -> FEX -> native ~370 ns, HLE ~120 ns, dispatch ~25 ns,
direct ~5 ns. hot5's 200-270k crossings a second would cost ~8 % of a core instead of ~13 %. Estimates
until the phone measures them (Not verified).

What is left, and why it stays:

- **State copies** (ToGuest/FromGuest, ~130 each way plus flags): 16 gregs, 512 bytes of ymm, mxcsr/FPCR,
  fs, x87 control words. Lazy ymm (copying only what the other side reads) is not safe: lifted functions
  need not follow the SysV ABI and FEX code can read any register after a return, and B4SRecompCtx's
  32-byte ymm slots cannot alias FEX's separate xmm and upper-half arrays. Copying only what changed
  would cost a comparison as large as the copy.
- **FEX's own entry and exit**: the JIT's syscall exit and return block (127-138), and for native -> FEX
  `HandleCallback`'s block lookup under the code-cache lock (106): FEX internals.
- **HLE bookkeeping** (`b4s_cpu_hle_begin/end`, 74): the HLE call count of the 10 s line, the current
  import for crash reports and the profiler, the host FPCR while the host runs; shared with the syscall
  path. Without them an HLE call would cost ~175.
- **Lookup**: Fibonacci hash with linear probing; on all6's table (51,343 functions) 1.26 probes on
  average, 14 at most. (Address / 16 modulo the size would save the constant but gives 4.5 on average and
  551 at most there: dense code collides.)

## Verified

- Unit test (`tools/recomp/bridge_test/run.sh` on rn4qsla) against a stand-in for FEX: x86-64 with the module
  built by `build_module.sh TARGET=host` and loaded through the real `B4S_RECOMP`/dlopen/bind path (279
  checks), arm64 as a static Android binary under qemu-aarch64 with the real `recomp_bridge.S` host call
  and FPCR (280 checks), each also with a `B4S_RECOMP_FUNCS` file and with `B4S_RECOMP_ESCAPE=fatal`, arm64
  also as an ABI 2 module. Covered: entry patches and trampoline bytes, rax/rcx/r11 restore, flags and ymm
  both ways, direct and indirect native calls, HLE calls (10 arguments, double and two-register results),
  PLT stubs, native -> FEX -> native nesting with flags and the call-ret pointer, mxcsr -> FPCR, ymm upper
  halves, `ret 16`, a second thread, the hash mismatch and too-small skips, host libc for libc.prx exports,
  the escapes (entry, dispatch, through a direct call, `ret 16`, nested, below the entry rsp, state at the
  escape, ud2 after it, no escape_rsp, the fatal mode, an ABI 2 module), x87 (ABI 2), patched variants and
  a context without `runtime`.
- **With the real FEX** (`tools/recomp/bridge_test/fex/run_fex.sh`, R3): cpu_fex.cpp, the bridge and the app
  build's FEXCore as a static arm64 binary under qemu-aarch64, guest code assembled from x86-64: 14 checks
  pass: FEX -> native through a patched entry, native -> FEX (`HandleCallback` nested in the syscall
  handler), native -> HLE, native dispatch and direct calls, an escape from an entry and from a dispatch,
  x87 in both directions (`fld1 ; call ; fstp`), ymm3's upper half and FEX's `ldmxcsr` into native code,
  all 256 bits of a native ymm and the native mxcsr back into FEX (`vmovdqu`, `stmxcsr`). The probes find
  FEX's ymm layout (xmm + upper halves) and check the inline flag conversion against FEX's accessors.
- The Android runtime builds (libmain.so) with the bridge, warnings: 0.
- Modules: LIFT's hot and full outputs build with `build_module.sh` (sizes and times in `STATUS.txt` /
  `notes-for-lift.txt` on rn4qsla); the main session ran hot modules on the phone (smoke passed; 0 SIGBUS
  with lifter v4; host libc took strcasecmp/strncasecmp off the FEX path).
- all6's tables (51,343 functions, 37 variants for 24 offsets) against boot-linked.bin and the 17 patch
  files: every `b4s_recomp_src` hash matches the unpatched image, every variant hash matches its label's
  patch files applied, and with any one patch file every function it touches picks a variant (none left
  to FEX, no original kept for patched bytes). The 4 loader-patched functions are not in the module.

## Not verified

On the phone: the escape resume, x87 copies, variants and the inline flag conversion (all checked with the
real FEX under qemu only), and the crossing costs in ns (qemu gives instruction counts; the ns figures are
estimates from the R2 smoke run's ratio).

## Open risks

- **Crossings**: a FEX <-> native round trip is still 540-740 instructions (Crossing costs); a
  partial module whose native code calls FEX often (hot5: 200-270k crossings a second, ~8 % of a core
  after R3) can still cost more than it saves. The whole-program module makes crossings rare; HLE calls from native code stay (~220k/s).
- **Longjmp/exceptions across native frames** (host stack leaks / wrong returns); `scePthreadExit` does a
  host longjmp out of the whole guest call, which also unwinds native frames (fine: the thread ends).
  Since 2026-12-06 such a leak is visible: an entry from FEX at or above the entry rsp of the innermost
  live native activation means that activation never returned (`recomp: native code entered at image
  offset 0x... never returned to the bridge`; since 2026-12-08 the first 4 of every thread, 32 in all, each
  naming what that activation handed to FEX: `it handed FEX image offset 0x... with return address ...`; the
  10 s line adds `N native activations FEX never returned from`). Code caves were the first case found
  ([crash-evm014.md](crash-evm014.md)), unresolved jump tables the second
  ([crash-decodeproc-2026-12-08.md](crash-decodeproc-2026-12-08.md)).
- **Host stack**: native<->FEX alternation costs host stack per level (guest threads' host stacks are
  the runtime's pthread stacks); an escape's FEX run is one more level.
- **Loader-patched functions** stay under FEX (label waits) or need variants (0x56060, 0xdabe40); patch
  files are covered by variants (lifter) or `build_module.sh PATCHES` (exclusion).
- **Sizes** without `b4s_recomp_src`: checked for v1.02 (the 5-byte patch never touches a neighbour);
  another eboot needs `b4s_recomp_src`.
- **FEX internals the bridge mirrors** (ymm layout, flag representation, x87 fields, callback marker):
  probed or checked at run time where possible (ymm, flags), pinned to FEX-2611.1 otherwise; a FEX update
  needs `run_fex.sh` again.

## Proposals for b4s_recomp.h (main session)

1. `b4s_recomp_src` and `b4s_recomp_variants` as optional exports in the contract (types now in
   `recomp_bridge.h` and `build_module.sh`'s forced header, guarded `B4S_RECOMP_SRC_INFO_DEFINED` /
   `B4S_RECOMP_VARIANT_DEFINED`; LIFT emits src already). No ABI bump: an older bridge ignores both, and a
   module with variants keeps `b4s_recomp_table` strictly sorted.
2. (Done: `escape_rsp`, contract ABI 3.)
3. Say that `c->runtime` must be passed unchanged to callees (the bridge reads it in `b4s_recomp_call` and
   `b4s_recomp_escape`).
4. Calls to an offset with variants only through `b4s_recomp_call` (in the variants paragraph).
