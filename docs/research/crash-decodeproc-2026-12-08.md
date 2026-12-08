# decodeProc: native activations FEX never returns from (2026-12-08)

**Status: cause found, fixed in libmain (the module is unchanged), offline test passes. On the Poco X6 the fix is
seen working from boot to the battle start; the fps check and the per-thread diagnostic run were cut short because
the owner needed the phone (see "Still to do").**

Every game.log since the stranded-activation check (`docs/research/crash-evm014.md`, 2026-12-06) logs, as its
first 8 warnings:

```
recomp: native code entered at image offset 0xd83ae0 (guest rsp R) never returned to the bridge: FEX runs code at
or above its frame (the next entry is image offset 0xedeb30 at rsp R; thread decodeProc, N activations deep)
```

- 174 runs in `build/phone-logs/*/game.log` have the line, and so do nearly all tester logs.
- `native activations FEX never returned from` and `deepest nesting` in the 10 s line grow all session.
- The tester abort (Infinix X6891, Mali-G720, dev45, 51 min) was
  `recomp: 2049 nested native activations on one thread (image offset 0xd3eba0)`, on **SDLThread**, the main
  thread. The last 10 s line before it reads `deepest nesting 2027; 4380 native activations FEX never returned from`.

## Cause

**The GUI file parser 0xd84090 dispatches through two jump tables that the lifter could not resolve. The module
(all6c) lowers both `jmp rax` as a tail call, while the parser's frame is still on the stack.**

- The x86 code: a loop over the file's nodes. For each one it reads a type byte (1..19) and dispatches:

  ```
  0xd845e2  dec eax ; cmp eax, 0x12 ; ja 0xd84603
  0xd845e9  movsxd rax, dword ptr [rsi + rax*4] ; add rax, rsi
  0xd845f0  jmp rax                      ; the second one is at 0xd846f8, the same shape
  ```

- The prologue is `push rbp ; mov rbp, rsp ; push r15..rbx ; sub rsp, 0x448`, a 0x470-byte frame. The targets
  (e.g. 0xd84592, 0xd845f2, 0xd846fa) are inside the function.
- The manifest (`~/ag/recomp/lift/out/all6c/manifest.jsonl`) says `"jmp_indirect":2, "tail_jumps":[]`. The lift
  (`chunk_116.c`) writes:

  ```
  /* d845f0: jmp rax */ { uint64_t t = rax; ... c->rip = t; b4s_recomp_call(c, t); return; }
  ```

- 0xd84090 is not a function entry, an HLE stub or a PLT stub, so `b4s_recomp_call` hands it to `CallGuest`.
  - `CallGuest` assumes a call, with the return address at `[rsp]`, and puts the callback-return marker there.
  - Here `[rsp]` is a local at `rbp - 0x470`, and nothing ever pops it.
- FEX then runs the rest of the parser. Its `ret` returns into 0xd83ae0's code, and FEX keeps running every frame
  above: 0xd83ae0, then 0xdc83e0, the decodeProc loop.
- `RunCallback` never returns. The host frames of the native activation that called the parser stay on the host
  stack, and the thread's depth stays one higher. This is the same thing as the code cave in crash-evm014.md, but
  this time the jump comes from the module's own lowering, not from a patch.

**Why it matches the log exactly:**
- decodeProc's loop runs under FEX from the first GUI file on. For every later job it enters 0xd83ae0 natively
  (`job->vt[0x58]`, through its trampoline). 0xd83ae0 calls the parser natively (`this->vt[0x80]` = 0xd84090), and
  the jump strands that activation.
- FEX then runs 0xdc83e0's loop to `call 0xedeb30` (inflateEnd) at the same rsp as the stranded 0xd83ae0 entry.
- So each GUI file strands one more level: the warnings count `3, 4, 5, ... activations deep` at one R.
- Strandings come in bursts on screen loads (menus, dialogue, battle preparation) and stay flat in battle.

**Across the module** (`~/ag/recomp46/bin/injmp.py` on all6c): 9 such in-body jumps in 5 functions.

| Function | Jump sites | Frame below rbp | What it is |
|---|---|---:|---|
| 0xd84090 | 0xd845f0, 0xd846f8 | 0x470 | the GUI file parser (every GUI load) |
| 0x3452e0 | 0x345480 | 0x50 | jump table |
| 0x554c60 | 0x55624d | 0x1e0 | `jmp rdi` into its own body |
| 0x5625a0 | 0x5643dd | 0x1d0 | jump table (31 cases) |
| 0x158e9e0 | 0x158ed77, 0x158ed8a, 0x158eea1, 0x158eed5 | 0x70 | libc's C++ demangler (`_Z...`) |

- All five keep a frame pointer and write rbp only in the prologue and the epilogue.
- None of them moves rsp in the body, so at every jump `rsp = rbp - frame`. Checked with capstone: the only hits are
  table bytes after the last `ret`.
- The other 5,658 register jumps lowered as tail calls are real tail calls (the frame popped first) or come from
  functions without a frame. For those, the return address is at `[rsp]` and `CallGuest` is right.
- The 948 memory-operand jumps load a function pointer: 931 `jmp [rax + off]` (virtual tail calls), 12
  rip-relative, 5 through rcx. Their targets are function entries, not bodies. The only one with an index
  register, 0xd0ba5b `jmp qword ptr [rcx + rax*8 + 0x10]`, comes after the epilogue's pops.

### SDLThread (the abort): inferred, not yet seen by name on a phone

- In the tester's crash session, the deepest nesting (a maximum over threads) grew by about half of the
  strandings in every burst:
  - 910 s: +45 deep / +95 stranded;
  - 1530 s: +151 / +298;
  - 2180 s: +129 / +291;
  - 3060 s: +156 / +299.
- It grew only on screen loads, and the abort was on SDLThread at 2049. So the main thread stranded about as often
  as the four decodeProc threads together, at the same events.
- Two observations from the Poco run below:
  - on boot, title, menus and the battle load, the only in-body jump the bridge met was 0xd84090's;
  - with the fix, no thread stranded anything and the deepest nesting over all threads stayed at 3. On dev45 it was
    24 after the first 10 s and about 34 at the battle.
- The main thread also loads files synchronously. 0xd42410, a pack loader, calls `inflateInit_` itself (0xd42d65)
  for each entry and hands the stream to a manager (`vt[0x68]`), so GUI files reach 0xd83ae0/0xd84090 on threads
  other than decodeProc.
- **Not proven by name:** the per-thread warnings with `B4S_RECOMP_INBODY=0` would show it in one run (see "Still
  to do").

## Fix (libmain only; `librecomp.so` all6c is unchanged)

`runtime/b4s/recomp_bridge.cpp`, every block marked `B4S, 2026-12-08`.

1. **`Classify` (about line 773):** a `kGuest` target inside the lifted bytes of a function that runs natively
   (`Containing`, sizes from `b4s_recomp_src`), but not at its entry, becomes `kInBody`. Only that function's own
   lift jumps there. `CallOther` sends `kInBody` to `JumpIntoBody` (line 1675).
2. **`JumpIntoBody` (lines 876-927):** FEX runs the rest of the function as an **escape** that ends where the
   function returns. It calls `ResumeInGuest` with the return slot at `rbp + 8`, as `b4s_recomp_escape` does with
   `escape_rsp`. Then the function's native caller goes on natively.
   - Conditions:
     - escapes resume (ABI 3);
     - the function starts with `push rbp ; mov rbp, rsp`;
     - `rbp - rsp` equals its prologue's frame;
     - `[rbp + 8]` lies in the image or is the callback marker.
   - Otherwise it uses `CallGuest` as before, logged once per function. That is right for a call or a real tail
     call into the function's bytes, and for a function without a frame.
   - `[rsp]` is not used to tell a jump from a call. In a live frame it can hold a stale return address from an
     earlier callee.
   - The return-address test is not `ProtAt(...) & PROT_EXEC`, because FEX runs the image from memory it need
     not map executable. The draft had that test, and the harness showed it refusing every jump.
   - Log line (once per function): `recomp: image offset 0xd84090 jumps into its own body (to 0xd84592: a jump
     the module took for a tail call, e.g. a jump table it could not resolve): FEX runs the rest of the function,
     up to its return, as an escape`.
   - The 10 s line counts these jumps in `escapes resumed under FEX` (one per parse that starts natively).
   - `B4S_RECOMP_INBODY=0` turns it off and restores the old handoff, for A/B runs.
3. **The frame sizes (lines 2025-2056):** read at load time, before `PatchEntries` overwrites the entries.
   - The prologue: `55 48 89 E5` or `55 48 8B EC`, then `push r64` (`5x`, `41 5x`), then `sub rsp, imm8/imm32`.
   - Stored in `Entry::fp` and `Entry::frame`.
4. **Diagnostics:**
   - `CallGuest` and `ResumeInGuest` record per thread what the innermost live activation handed to FEX
     (`BridgeThread::fex_target`/`fex_return`, two stores each).
   - The "never returned" warning names it: `it handed FEX image offset 0x... with return address ...`.
   - It is now logged for the first 4 strandings of every thread (32 in all), not the first 8 of the process.
     Before, only decodeProc showed up.

**Why it is safe:**
- Under FEX the rest of the parser runs exactly the x86 code, from the jump to its own `ret`, like an escape.
  - Escapes already run this way (`b4s_recomp_escape`, 33 a session at boot on dev45).
- Native code before the jump and the callers after the return stay native.
  - Before the fix, decodeProc's loop (and the main loop's top frames on SDLThread) ran under FEX for the rest of
    the session after the first GUI file.
- It costs nothing per frame:
  - one binary search when a target is first classified (the per-thread cache keeps it);
  - two stores per call into FEX and per entry from FEX;
  - one FEX run of the parser's tail per GUI file.

## Verification

### Offline (rn4qsla, `tools/recomp/bridge_test/fex/run_fex.sh`: real FEXCore and the real bridge under qemu-aarch64)

New scenarios `inbody` / `inbody-old`:
- `jt_fn` has 0xd84090's shape: a frame pointer, a 32-byte frame, a jump table the lift takes for a tail call, a
  local at `[rsp]`.
- `jt_loop` is FEX code that calls it 3000 times.

Run 2026-12-08 16:00 (`~/ag/recomp47/out/fex-harness.log`):

```
passed: 0 failed                                   (the 14 correctness checks)
cave 3000: result 303000 (ok)                      (crash-evm014's scenarios, unchanged)
== jump into the function's own body: FEX runs the rest as an escape
inbody 3000: result 78000 (ok)
recomp: image offset 0x6000 jumps into its own body (to 0x6029: ...): FEX runs the rest of the function, up to its return, as an escape
== the same with B4S_RECOMP_INBODY=0 (the handoff before the fix): it must stop at the nesting limit
recomp: native code entered at image offset 0x6000 (...) never returned to the bridge: ... 2 activations deep; it handed FEX image offset 0x6029 with return address guest address 0x0) ...
recomp: 2049 nested native activations on one thread (image offset 0x1000): ...
```

- The first run of the draft failed `inbody`: `rbp + 8 holds no return address`, because of the PROT_EXEC test.
  It is fixed as described above.

### Poco X6 (6018c441), 2026-12-08 16:02, cut short

The run:
- APK `build/recomp47/b4s-0.1.3-dev46-r47fix.apk`;
- the `battle_bench.sh` route (`build/phone-logs/20261208-r47-on/`: env, menu/prep screenshots);
- boot, title, main menu, free battle, character select, tips, stage select, battle preparation, 出陣, battle load.

The log has 13 lines of 10 s statistics. The game.log was not pulled before the phone was handed back; these lines
were read from it live:

| 10 s line | calls into FEX | escapes | deepest nesting | never returned |
|---:|---:|---:|---:|---:|
| 1 (boot, title) | 286 | 88 | 3 | 0 |
| 2-4 | ~300 | 0 | 3 | 0 |
| 5-13 (menus, battle load) | 1,265-4,797 | 4 (line 11) | 3 | 0 |

- No `never returned` warning, and no `native activations FEX never returned from` suffix.
- The fix fired: `image offset 0xd84090 jumps into its own body (to 0xd84592 ...)`.
- dev45's first 10 s had 33 escapes and 52 strandings. With the fix it had 88 escapes, so the 55 extra are the
  parser jumps that used to strand.

**dev45-era Poco runs on the same route** (`build/phone-logs/20261208-m46-*`, `-cpu-*`):
- deepest nesting 20-24 with 52 stranded after the first 10 s;
- about 34 with 85-87 stranded after the battle load.

## Still to do (needs the Poco again)

1. **fps:** `battle_bench.sh` with the test APK and with dev46 (libmain 42aac94e), same preset, 60 s of battle
   each. Nothing per frame changed; if anything the main thread runs less under FEX.
2. **Name SDLThread's handoffs:** the same APK with `B4S_RECOMP_INBODY=0 B4S_RECOMP_STATS=1` in env.txt.
   - The per-thread warnings should read `thread SDLThread ... it handed FEX image offset 0xd845xx/0xd846xx/0xd84592`.
   - Anything else is a second mechanism.
3. **A longer story/dialogue run** (15 min or more): `deepest nesting` stays in single digits, and no
   `never returned` line appears.

## Builds

- Sources: dev46 (`b4s_audio46_base.tar` + `b4s_dev46_overlay.tar`) plus `runtime/b4s/recomp_bridge.cpp` and
  `tools/recomp/bridge_test` from the tree. Built on rn4qsla in `~/ag/recomp47/build-fix46` (`r47_build.sh`, the
  dev45/dev46 configure, under the build lock).
- `libmain.so`: 20,642,520 bytes, md5 `b4a5466921f2b6558a8d087d98369287`.
- Test APK: `build/recomp47/b4s-0.1.3-dev46-r47fix.apk`. It is `build/apk/b4s-0.1.3-dev46-android-arm64.apk` with
  only libmain replaced, zipaligned and signed with the debug key.

## Follow-ups

- **Lifter, next module:** lower an unresolved in-function `jmp reg` as an escape with `escape_rsp` (the frame is
  still allocated), not as a tail call; or resolve these tables. The bridge rule then finds nothing.
- `tools/bbprobe/check_patches.py --module` could list the in-body jumps from the manifest, as it does the code caves.

## Tools (rn4qsla)

- `~/ag/recomp46/bin/disx.py off[:size]` disassembles the boot image (capstone from `~/ag/recomp/lift/pylib`).
- `~/ag/recomp46/bin/refs.py off` lists relocations and direct `call`/`jmp rel32` to an offset.
- `~/ag/recomp46/bin/injmp.py <lifter out>` classifies the indirect jumps a module lowered as tail calls.
- `~/ag/recomp46/bin/rbpchk.py off:size` lists rbp writes.
- `~/ag/recomp46/bin/vt.py addr:count` dumps vtable slots. Its kind-0 relocation read is wrong: use `r[1]`.
- `~/ag/recomp47/`: the dev46 sources with the fix (`src`), dev45 with the fix (`src45`), build trees, `out/`
  (logs, libmain).
