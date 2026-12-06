# Crash at the start of evm014_51: 2049 nested native activations (2026-12-06)

A tester on 0.1.3 crashed with SIGABRT in story mode, when the event movie evm014_51 started:

```
[AvPlayer] /app0/nativePS4/movie/evm014_51.mp4: audio 6 ch, 48000 Hz, encoding 2
[ERROR] [recomp  ] recomp: 2049 nested native activations on one thread (image offset 0xc332e0): runaway recursion between native code and FEX
```

**Cause:** a bridge bug, not the game's text parser. krixsan's font-canary patch, which is in every patch
file, redirects one jump in the text parser 0xc328e0 to a code cave. The cave then jumps back into the
middle of the parser. The recompiled variant of the parser takes the jump into the cave for a tail call, so
`b4s_recomp_call` hands the cave to FEX through `CallGuest`. FEX then runs the rest of the parser and its
callers and never returns to the bridge. Every parse of a text with a tag that starts in native code
leaves one native activation on the main thread's host stack for good. After about 18 minutes of story
mode there were 2048 of them, and the bridge's nesting limit stopped the game. evm014_51 just happened to
be where the count passed the limit.

**Fix (libmain only, the module is unchanged):** the loader reports the `--patches` writes, and the bridge
leaves any function whose patched bytes jump into patch code outside it to FEX. This covers 0xc328e0 with
every patch file. A new check also names any native activation that FEX never returns from, long before
the limit is reached.

## Report

- Device: Xiaomi 24129PN74G (SM8750, Adreno 830), Android 16, Mainline Turnip v32.
- App: 0.1.3 (33), preset Ringan (`patches-480p-shadow512-mobile-max.bin`), native code on.
- Module: `librecomp.so`, 111,553,392 bytes. This is module all6c: 51,345 functions, contract ABI 3.
- Files: `game-prev.log`, `last_crash_tombstone.pb`, `device.txt`, `env.txt`.
- The session ran for about 18 minutes (110 lines of 10 s statistics):
  intro op_01, event evp033_20, stage m513 with its briefing, stage m018, stage m500, then evm014_51.

## Evidence

### Log: the nesting count only grows

The 10 s line's `deepest nesting` value is a running maximum over all threads, and it is never reset.
It went up all through the session:

| Time | Deepest nesting | Calls into FEX in those 10 s |
|---|---:|---:|
| 10 s | 21 | 348 |
| 50 s | 36 | 440 |
| 60 s (stage m513, briefing) | 281 | 877 |
| 290 s | 749 | 519 |
| 520 s | 1023 | 399 |
| 730 s | 1210 | 408 |
| 1050 s | 1894 | 525 |
| last line | 2010 | |

- In quiet windows the count rose by 0 to 3, with about 300 calls into FEX (the baseline).
- In busy windows the count rose by 40 to 250, together with 100 to 580 extra calls into FEX.
- Each extra call into FEX is mostly one jump from native code into the cave, which never comes back.
- There were no escapes after boot (`0 escapes resumed under FEX`).
- Genuine recursion would jump once at one event and then stay flat. This count grows steadily.

### Tombstone

- Signal: SIGABRT in tid 14276, named "SDLThread" (the game's main thread).
  - bb:Copy0 is one of the roughly 70 threads in the tombstone. It is not the thread that crashed.
- Backtrace: `abort` ← `libmain.so+0xe129fc` (the bridge's `Fatal`) ← `b4s_recomp_enter_from_fex+804` ←
  `[anon:FEXMem_Misc]+0x564` (FEX JIT code).
  - The unwinder stops at the JIT code, so the deep frames are not listed.
- Stack: the thread's stack mapping is `[anon:stack_and_tls:14276]`, 65 MiB.
  - At the abort, sp was 6.0 MiB below the top: about 3 KiB of host stack per nesting level.
  - So the 2049 levels were real host frames, not just a counter that drifted.

### Code (all6c lifter output and the v1.02 image on rn4qsla, `~/ag/recomp`)

**0xc332e0 is the parser's tag dispatcher** (1,644 bytes).
- It compares the tag's four-character code (RUBY, FONT, LEFT, RGHT, CNTR, SPKR, ICON, SIZE, TIME, PAGE,
  COL, SPD, RGB, ...).
- Then it tail-jumps to the tag's handler (0xc33a80 ... 0xc36bf0), or calls a virtual method.
- It does not call the parser back.
- Its only caller is 0xc328e0, at 0xc32e74.

**0xc328e0 is the text markup parser that Razz guards** (`docs/research/razz-port-comparison.md` #7).
- Its tag-name loop copies the characters after `<` into a 256-byte buffer at `[rsp+0x20]`.
- The loop's back edge is at 0xc32cf2: `jne 0xc32c30`.

**krixsan's font canary** (`launcher/basara4_patches.py`; `make_patches.py` adds it by default, so every
patch file has it):

```
0xc32cf2:  e9 29 11 43 00 90        jmp 0x1063e20 ; nop            (was: jne 0xc32c30)
0x1063e20: je   -> jmp 0xc32cf8                                     ('>' found: end of the tag name)
           cmp edx, 0xfe ; jae -> mov edx, 0xfd ; jmp 0xc32cf8      (the bound)
           jmp 0xc32c30                                             (next character)
```

**How the module lifted it:**
- The lifter made two versions of 0xc328e0:
  - the original, `g_c328e0` (hash 0xd78331a7);
  - a variant from the patch files, `g_c328e0_p574619f6` (`var_055.c`, hash 0x574619f6).
- The variant matches every patch file, because they all carry the canary.
- Its manifest entry has `"tail_jumps":["0x1063e20"]`. The generated code at the hook is:

  ```
  /* c32cf2: jmp 0x1063e20 */ ... c->rip = B4S_IMG(0x1063e20); b4s_recomp_call(c, B4S_IMG(0x1063e20)); return;
  ```

- 0x1063e20 is not a function. It is not in the table, not an HLE stub and not a PLT stub, so
  `b4s_recomp_call` sends it to `CallGuest`.
- `CallGuest` assumes the target is a function called with its return address at `[rsp]`, and it puts the
  callback-return marker there.
  - Here `[rsp]` is an unused local of the parser's frame, and nothing ever pops it.
- FEX runs the cave, jumps back to 0xc32c30 or 0xc32cf8, and runs the rest of the parser.
  - The parser calls 0xc332e0 once per tag through its trampoline, and each of those calls returns normally.
  - Then the parser returns into its caller's x86 code, and FEX keeps running every frame above it.
- `HandleCallback` never returns, so the host frames of that native call stay on the stack, and the
  thread's nesting depth stays one higher:
  - `EnterFromGuest`
  - the variant
  - `CallGuest`
  - FEX's dispatcher
- From then on the main loop itself runs under FEX in that nested dispatcher. Its next call to 0xc328e0
  enters native code through the trampoline again and strands one more level.
- Across the whole module there are 108 tail jumps to 62 addresses that are not functions. 61 of those
  addresses are import PLT stubs (`jmp [rip+slot]`) of the eboot and the linked modules. The 62nd is the
  cave, which is zero padding in the unpatched image.

## Cause: what is verified and what is inferred

**Verified:**
- The code path: the disassembly, the lifted C, the manifest, and the patch file bytes.
- `tools/bbprobe/check_patches.py` with the new rule picks out exactly 0xc328e0, in all 17 patch files,
  and no other function.
- The mechanism, with the real FEX and the real bridge (offline reproduction below):
  - Without the fix, each call strands one activation. At 3000 calls the bridge stops with
    `2049 nested native activations on one thread (image offset 0x1000)`.
    - 0x1000 is the callee the FEX-run rest of the function enters, just as 0xc332e0 is in the game.
  - With the fix, the same 3000 calls run under FEX, give the correct result, and strand nothing.

**Inferred** (the tester's log has no per-function statistics):
- That all of the tester's 2049 levels are canary strandings. This fits every observation:
  - FEX can only reach 0xc332e0 from the parser's own body, and the parser's body only runs under FEX
    after the cave.
  - The count grows steadily, with bursts that follow the extra calls into FEX.
  - No escapes happened, and the module has no other jump into patch code.
- That there is one stranding per text with a tag (per parse that starts natively).

**Not the game:**
- On PC (the krixsan and Razz ports) and under FEX alone, the cave is just a few jumps, and nothing nests.
- The parser does not recurse. Razz's guard (input end, NUL, 256-byte output) is not needed for this crash.
- Every build with the static-recompilation module and a patch file is affected. That includes 0.1.3 with
  every preset and the owner's builds. Free battle shows less text, so it reaches the limit much later.
- A side effect: from the first stranding on (21 levels within the first 10 s here), the main loop's top
  frames ran under FEX instead of natively.

## Fix

The change is in libmain only; `librecomp.so` (all6c) is unchanged.

1. **`runtime/b4s/loader.c`:** `apply_patches` records each write's image offset and length
   (`note_patch_write`). `runtime_patch_writes()` exports the list.
   - A future loader patch that adds a code cave of its own must record its writes the same way.
2. **`runtime/b4s/recomp_bridge.cpp` `LeaveCaveJumpersToFex`:** it runs at load time, after the variant
   choice and before the lookup table is built.
   - It decodes the branches that overlap a patch write: jmp/call rel32, jcc rel32 and jmp/jcc rel8.
   - A function gets `fn = nullptr` and `cave = true` when such a branch:
     - lies inside the function,
     - targets bytes that a patch wrote outside it,
     - and does not target a function entry.
   - That function then runs under FEX: its entry is not patched, and its lookup slot sends native callers
     to `CallGuest`.
   - New log line: `recomp: 1 patched functions jump into patch code outside them (a code cave), so they run
     under FEX: 0xc328e0 (jump at 0xc32cf2 to 0x1063e20)`. The patch summary adds `1 jump into a code cave`.
3. **Detecting stranded activations (`EnterFromGuest`):**
   - Each thread keeps the guest rsp at the entry of its innermost live native activation.
   - A nested entry is always below it. An entry at or above it proves that the activation never returned.
   - The first 8 cases are logged: `recomp: native code entered at image offset 0x... never returned to the
     bridge: ...`, naming the function, the thread and the depth.
   - The 10 s line then ends with `N native activations FEX never returned from (since start)`.
   - The nesting-limit message now points to these warnings.
   - Cost: one comparison per entry from FEX.
4. **`tools/bbprobe/check_patches.py --module`** applies the same rule and prints
   `0xc328e0 jumps into patch code outside it (0xc32cf2 -> 0x1063e20): FEX`.
5. **`tools/recomp/bridge_test/fex`:** new `cave` and `cave-old` scenarios. `run_fex.sh` runs both after
   the correctness check.

### Why it is safe

- FEX is already the fallback for every patched function that the module has no matching code for.
  - Under FEX, 0xc328e0 runs exactly the patched x86 code that the PC port runs, from its real entry to its
    real `ret`.
- Native callers reach 0xc328e0 only through `b4s_recomp_call`, because the lifter never calls an offset
  that has variants directly.
  - Checked in all6c: the call sites in 0x1e400 and 0xc32890 all dispatch.
- In this direction `CallGuest` behaves as designed: FEX returns to the marker at the parser's own return
  address.
- The parser's callees stay native: 0xc332e0, 0xd3eba0 (the character reader), 0xc33190 and 0xda89e0.
  They are entered through their trampolines, and each of those entries returns.
- Cost:
  - The parser's loop runs as JIT code.
  - Each character read and each tag crosses from FEX to native, a few hundred instructions each.
  - That adds up to tens of µs per text.
  - Before the fix, the main loop's top frames ran under FEX for the rest of the session after the first
    text.
- The rule cannot remove other functions by accident. A false match would need a byte pattern in a patch
  write that decodes to a branch into another patch write. Across all 17 patch files only 0xc328e0 matches.
  Even a wrong match would only move that function to FEX.

## Offline reproduction (rn4qsla, no phone)

`tools/recomp/bridge_test/fex/run_fex.sh` builds `cpu_fex.cpp`, `recomp_bridge.cpp` and FEXCore into an
arm64 binary and runs it under `qemu-aarch64`.

**The guest code** (`fex_guest.S`) has the canary's shape:
- `cave_fn` (0x5000): the frame is set up, then `jmp` to a cave at 0x5400.
- The cave jumps back into `cave_fn`, which then calls `f_add` (native) and returns.
- `fex_module.c` lifts `cave_fn` the way the lifter lifts the variant: a tail jump through
  `b4s_recomp_call`.
- `cave_loop` (FEX code) calls `cave_fn` n times.

**The harness** reports the two writes as the loader does in the `cave` scenario, and reports none in
`cave-old`. The run on 2026-12-06 (`~/ag/crash/fex-harness.log`):

```
== code cave: the bridge leaves the function to FEX
recomp: 1 patched functions jump into patch code outside them (a code cave), so they run under FEX: 0x5000 (jump at 0x500b to 0x5400)
recomp: 9 of 10 entries patched (..., 1 jump into a code cave)
cave 3000: result 303000 (ok)
== code cave, the bridge before the fix (no patch writes reported): it must stop at the nesting limit
recomp: native code entered at image offset 0x5000 (guest rsp 0x40023525ded8) never returned to the bridge: FEX runs code at or above its frame (the next entry is image offset 0x5000 ...)
recomp: 2049 nested native activations on one thread (image offset 0x1000): runaway recursion between native code and FEX, or native code FEX never returned to (see the "never returned" warnings)
```

- The existing correctness check still passes (14 of 14).
- `qemu-aarch64 -s 64 MiB` gives the run the host stack that the game's main thread has on the phone.

To run it again:

```
ssh rn4qsla wsl -e bash -s   # then: cd ~/ag/crash/src/B4S-Android && OUT=~/ag/crash/fex-harness bash tools/recomp/bridge_test/fex/run_fex.sh
```

Not related to this change: `tools/recomp/bridge_test/run.sh` (the stand-in-FEX unit test) already fails 4
of its 310 checks at f1b78b0 (`test_bridge.cpp:228, 285, 340, 533`), with the bridge from HEAD as well.

## Verifying on a phone

1. Install an APK with the new libmain. `librecomp.so` (all6c) and the patch files stay as they are.
   - The build from 2026-12-06 21:09 is on rn4qsla at `~/ag/crash/out/libmain.so` and was copied to
     `build/crash/libmain.so`. It is 20,156,720 bytes, sha256
     `df148fe9a143ffa73feb85cdffcf8fe06db0fa2eb0c2550643f43df8a6c6b245`, md5
     `04a3a80e47142f1c482dca1df1d3789a`.
   - It was built from the shared tree. Besides this change, that tree held the other agents' applied
     changes that are newer than f1b78b0:
     - `runtime/b4s/perf_android.c` from the "speed" agent (21:03);
     - the GPU command-thread files from the "decode" agent (21:06): `liverpool.cpp`, `buffer_cache.h`,
       `vk_draw_pipe.h`, `vk_draw_prep.cpp`, `vk_rasterizer.*`, `vk_scheduler.cpp`, `bbport_pm4_fast.h`
       and `bbport_sections.h`.
2. In `game.log` at boot, look for:
   - `recomp: 1 patched functions jump into patch code outside them (a code cave), so they run under FEX:
     0xc328e0 (jump at 0xc32cf2 to 0x1063e20)`;
   - `... 0 without a matching variant, 1 jump into a code cave)` in the patch summary.
3. Play story mode with dialogue for 15 minutes or more. In the 10 s line:
   - `deepest nesting` must stay small. Before the fix it was 21 after 10 s and 2010 at the crash.
   - There must be no `never returned to the bridge` warning and no `native activations FEX never
     returned from` suffix.
4. The tester's own route is a continuation from their save into the event after stage m500 (evm014_51),
   and it must play through.
   - No particular stage is needed: before the fix, the count grew in every dialogue scene, and an old
     build shows it within minutes.
5. Optional: compare `entries from FEX` per 10 s with an old log. The main loop no longer drops into FEX
   after the first text, so the count may be lower.

**Workaround for 0.1.3 testers until the new build:** turn on Mode aman in the launcher settings
(`B4S_RECOMP=none`). Everything then runs under FEX: slower, but nothing is stranded.

## Follow-ups

- **Lifter, for the next module.** Either way, 0xc328e0 could then run natively again, and the bridge rule
  would find nothing. Options:
  - Lift a variant's jump into patch code that comes back into the function as part of the function:
    follow the cave's branches as if they were local.
  - Or lift a jump out of a function whose frame is still allocated as an escape with `escape_rsp`, not as
    a tail call.
- **Razz's text parser guard** stays optional. If it is ported as a code cave (its hook 0xc32cc0 is also
  inside 0xc328e0), it needs `note_patch_write` for its stub, and the bridge then leaves 0xc328e0 to FEX
  as it does now.

## Files

- `runtime/b4s/loader.c`: `note_patch_write`, `runtime_patch_writes`.
- `runtime/b4s/recomp_bridge.cpp`: `LeaveCaveJumpersToFex`, the stranded-activation check, the report
  line.
- `tools/bbprobe/check_patches.py`: `cave_jumps`.
- `tools/recomp/bridge_test/fex/`: `fex_guest.S`, `fex_module.c`, `fex_harness.cpp`, `run_fex.sh`.
- `docs/research/recomp-bridge.md`: the code-cave rule and the stranded-activation check.
