# x86-64 → C lifter (static recompilation, branch `static-recomp`)

Turns the eboot's guest functions into C that follows the contract in
`runtime/recomp/include/b4s_recomp.h`; x86 semantics helpers are in `runtime/recomp/include/b4s_x86_ops.h`.
Plan and census: `docs/research/static-recomp-plan.md`, `docs/research/static-recomp-census.md`.

The output is derived from the game's code: generate it from your own eboot, keep it in `build/recomp/` (or a
scratch directory), never commit it and never put it in the APK.

## Usage

```
python3 -I tools/recomp/lifter/lift.py --eboot eboot.bin [--image boot-linked.bin] --funcs all --out build/recomp/all --jobs 8
    --image                   read code from the linked boot image (BBPROBE5) and add the natively linked
                              modules' functions (libc.prx ...; their .eh_frame_hdr is found in the image)
    --funcs all | leaf | <file of image offsets> | <lo-hi hex range> | <one hex offset>
                              (a list may name entry points without an FDE, e.g. thunks)
    --exit-flags all|none|auto  all (default): CF PF AF ZF SF OF valid in c->rflags at calls/returns;
                              auto: a first pass records, per function, the flags it reads from its entry
                              state and, per call site, the flags read after the call; flags are then
                              materialized only at the calls/returns/tail jumps where someone reads them
                              (whole program: import stubs followed to the module function, entry reads
                              propagated through calls/tail jumps that get the entry flags unchanged,
                              returns through tail jumps; patched variants summarized too and merged with
                              their original; indirect calls take the union over functions
                              whose address is taken, i.e. in relocations/bindings or a rip-relative
                              lea, without pushf-only readers). Exits to unknown code (unresolved
                              indirect jmp, non-local rsp switch) do not count as readers in this model
                              but still pass all six flags; a switch default passes what the table's
                              targets read. Game (flag-model.json): 17 call sites, 4 returns, 2 entry
                              readers (getcontext, longjmp); escapes pass the flags live there
    --hot FILE                hot image offsets: B4S_HOT functions in hot_NNN.c (.text.hot, -O2), the
                              rest B4S_COLD (B4S_COLD_MODE 0, default: plain; 1: clang's cold = optsize,
                              like -Os; 2: + minsize, like -Oz. 1 and 2 hit an LLVM 18/19 SLP + optsize
                              miscompile: a dropped `store <3 x i32>`, see b4s_x86_ops.h; only with
                              -fno-slp-vectorize for those files). The attribute goes on a line of
                              its own, so `void g_<x>(B4SRecompCtx *c)` stays a whole line (build_module.sh
                              EXCLUDE renames definitions by that line)
    --loader-variants         also lift runtime/b4s/loader.c's own patches as variants: B4S_DELTA_LIMIT
                              3..16 x B4S_FPS30, --unlock-fps, and the B4S_LABEL_SLEEP GPU label waits
                              (0xdbe380 0xdbe990 0xdbec30 0xdbed20). A label wait embeds the run-time
                              address of an HLE stub (movabs rax, <stub>; call/jmp rax): its variant hashes
                              the bytes up to that immediate only (b4s_recomp_variants size) and loads the
                              immediate from the image (b4s_ldu64), so the call reaches the stub through
                              b4s_recomp_call, which the bridge runs as an HLE call
    --no-label-variants       leave the B4S_LABEL_SLEEP waits out of --loader-variants (A/B: as before all7c)
    --emitted-scope selected|all   all: direct calls use g_<target> for every eboot function (link the full set)
python3 -I tools/recomp/lifter/hotset.py --eboot eboot.bin --manifest build/recomp/all/manifest.jsonl \
    --image boot-linked.bin --seeds fexcalls.txt --out hot.txt jitprof-<pid>.txt
    # profile top functions per thread + extra seeds (the runtime's "calls into FEX by target" list) +
    # callees 3 levels deep (import stubs followed into the linked modules), zero escapes only, without
    # the functions the runtime's loader patches (--exclude)
```

Needs Python 3 and capstone 5 (`pip install capstone`). Output directory:

| file | content |
|---|---|
| `chunk_NNN.c` | the functions (`void g_<off>(B4SRecompCtx *c)`), ~400 per file or ~30k instructions |
| `table.c` | `b4s_recomp_table[]` (sorted, `{0, 0}`-terminated), `b4s_recomp_abi`, `b4s_recomp_count`, `b4s_recomp_src[]` (per entry `{size, fnv1a}`: FNV-1a 32 of the function's bytes, so the runtime can leave loader-patched functions under FEX) |
| `manifest.jsonl` | per function: `off size insns leaf escapes escape_insns writes_mem writes_stack reads_globals rip_refs calls calls_indirect calls_import tail_jumps jmp_indirect switches tables undecodable locked_rmw self_contained file lift_ms` |
| `coverage.md` | totals, escape reasons, undecoded bytes |

Compile flags (both targets): `-O2 -fno-strict-aliasing -ffp-contract=off -fno-math-errno -fwrapv
-I runtime/recomp/include`. `-ffp-contract=off` matters: SSE rounds every operation, a fused multiply-add does
not (the header also sets it by pragma).

## Design

- **Functions**: the .eh_frame FDE table (`tools/phone/jit_profile.py`), one C function per FDE.
- **Decoding** (`decode.py`): recursive descent from the entry inside the FDE range, not a linear sweep.
  clang puts switch tables (int32 offsets relative to the table) into .text right after the function; a
  linear sweep decodes them as garbage (std/cli/in/out/x87...) until capstone gives up — that is what the
  census' 2,051 "undecodable tails" are (lift: 91 KB of tables, 44 KB padding, 21 KB other in 47 functions).
  Jump tables: `lea rB,[rip+T]; movsxd rA,[rB+rI*4]; add rA,rB; jmp rA`, with the table base copied through
  `mov`, hoisted out of loops, unrelated instructions before the `jmp`, and the entry count from the bounds
  check (`cmp rI,N; ja/jae` on the fall-through or `jbe/jb` into the table block, through register copies).
  Calls whose fall-through runs into a table, undecodable bytes or the end of the function are treated as
  noreturn (`__stack_chk_fail`...): if one does return, the code escapes at the return address.
- **Registers**: GPRs are `uint64_t` locals, vector registers `B4SVec` locals (ymm; xmm is the low half).
  They are synchronized with `c->gpr`/`c->ymm` only where control leaves the C function: registers that
  may have changed since the last synchronization (forward "dirty" analysis) are written back before
  calls/returns/escapes; after a call only the registers live afterwards are reloaded (backward liveness);
  at entry the live-in registers are loaded. Partial (8/16-bit) writes merge; 32-bit writes zero-extend.
- **Flags** (`flags.py`): per-flag reaching definitions inside the function. A reader (jcc, setcc, cmovcc,
  adc/sbb, lahf/pushf, ...) whose flags all come from one cmp/sub, test/and/or/xor or (v)ucomiss/comiss gets a
  direct comparison of that producer's saved operands (`(int32_t)a < (int32_t)b`); anything else uses one
  `uint8_t` per flag that every producer reaching the reader computes. With `--exit-flags all` calls,
  returns and tail jumps also read all six flags (the contract); with `--exit-flags auto` only what a
  callee or caller actually reads. An escape that resumes at the instruction itself passes the flags
  live there (backward flag liveness); a switch default the flags live at the table's targets; escapes
  to unknown targets all six.
- **Calls**: push the return address, write back, then `g_<target>(c)` for a target in the same output or
  `b4s_recomp_call(c, target)` for everything else (imports at 0x1061000-0x1062fff, indirect calls, other
  functions); reload, flags from `c->rflags`. `ret` pops and returns. Tail jumps out of the function are
  `B4S_TAILCALL(g_x(c))` (clang `musttail`) / `b4s_recomp_call(...); return;`. Resolved switches are a C
  `switch` over the guest targets whose default continues through `b4s_recomp_call(c, t); return;` (the
  runtime runs any address under FEX until it returns), as do unresolved indirect jumps (mostly virtual
  tail calls).
- **Escapes**: an unsupported instruction, undecodable bytes, a misaligned aligned-vector access or a
  divide error ends the C function with `b4s_recomp_escape(c, rip)` after writing back registers and flags
  (FEX continues and raises the fault exactly like the hardware). The function still compiles. Contract
  ABI 3: a function with escapes captures its entry rsp first (`const uint64_t b4s_entry_rsp = c->gpr[4];`)
  and stores it in `c->escape_rsp` right before each `b4s_recomp_escape`, so the runtime runs only the
  rest of that function under FEX (its return address is at [escape_rsp]); other paths pay nothing.
- **Non-local stack switches** (longjmp, unwinder resume, context switches): an instruction that loads rsp
  from memory (`mov rsp, [m]`, `pop rsp`) or from a register that is not derived from this function's own
  stack (mov/lea/add/sub/and chains from rsp or the rbp frame: alloca is local), when some path from it
  reaches `ret`, an indirect jmp or a tail jump before rsp is written again, escapes right after the
  switch (manifest `nonlocal_rsp`). In the game only libc's longjmp (0x156fd00) does this; no eboot code
  reaches it statically.
- **Memory**: GPR loads/stores go through `B4S_LDX/B4S_STX` (b4s_x86_ops.h): the contract's `B4S_LD/B4S_ST`
  (acquire/release under TSO) when the address is naturally aligned, else a plain unaligned access with an
  acquire fence after / release fence before (arm64 LDAR/STLR fault on misaligned addresses without LSE2).
  Keep that slow path inline: as an out-of-line call it made the module 34 % larger (the call clobbers the
  caller-saved registers on every access's slow path, so the allocator spills around them).
  Stack slots: base `rsp` → `B4S_LDS/B4S_STS` (FEX treats them as non-TSO; build_module.sh makes them plain),
  base `rbp` in functions with the `push rbp; mov rbp, rsp` prologue that never reassign rbp →
  `B4S_LDF/B4S_STF`; both default to the `B4S_LDX` path. `fs:` operands use `c->fs_base`, vector and string accesses `B4S_LDU/B4S_STU` (memcpy). Lock-prefixed
  instructions, `xchg` with memory and `cmpxchg`/`xadd` are `__atomic_*` (seq_cst).

## Supported instructions

Integer: mov/movabs/movzx/movsx/movsxd/lea/xchg/push/pop/leave, add/adc/sub/sbb/and/or/xor/cmp/test,
inc/dec/neg/not, mul/imul (1/2/3 operands, 128-bit), div/idiv (all widths, #DE → escape), shl/sal/shr/sar/
rol/ror (count masking, count 0 keeps flags, CL counts), shld/shrd (32/64), bt/bts/btr/btc (register,
immediate and bit-string memory forms, lock), bsf/bsr/tzcnt/lzcnt/popcnt, bextr/andn/blsi/blsr/blsmsk,
bswap/movbe/crc32, cmovcc/setcc, cbw/cwde/cdqe/cwd/cdq/cqo, xadd/cmpxchg (lock), clc/stc/cmc/cld/std,
lahf/sahf/pushfq/popfq, movs/stos (rep, DF, exact overlap behaviour), lods, cmps/scas (rep/repne),
jcc/jmp/call/ret (imm16), loop/loope/loopne/jrcxz, nop/pause/prefetch/fences.

Vector (VEX/AVX1): all moves (aligned forms check alignment), vmovss/sd/d/q/hlps/lhps/lps/hps/shdup/sldup/
ddup, broadcasts, vinsertps/vextractps, vpinsr*/vpextr*, vinsertf128/vextractf128/vperm2f128, scalar and
packed add/sub/mul/div/min/max/sqrt (x86 NaN rules, see below), vhaddps, vroundss/sd/ps/pd, (v)ucomiss/comiss/
ucomisd/comisd, vcmp{ss,sd,ps,pd} (all 32 predicates), cvtsi2ss/sd, cvt(t)ss2si/sd2si (x86 "integer
indefinite" on NaN/overflow), cvtss2sd/sd2ss, cvtdq2ps/(t)ps2dq/pd2ps/(t)pd2dq/ps2pd/dq2pd, logic
(and/andn/or/xor ps/pd, vpand/vpandn/vpor/vpxor), shuffles (shufps/pd, unpck*, punpck*, pshufd/hw/lw,
permilps imm, blendps/pd, blendv*, pblendw, pshufb, palignr), integer lanes (padd/psub/pcmpeq/pcmpgt bwdq,
pmulld/pmullw/pmuludq, phaddd/w, pmin/pmax, pavg), shifts (psll/psrl/psra by imm or xmm, pslldq/psrldq),
pmovsx/zx, movmskps/pd, pmovmskb, vzeroupper/vzeroall, vstmxcsr, vhaddpd, vpermilpd.

Legacy (non-VEX) SSE: mapped onto the VEX handlers (`op dst, src` = `vop dst, dst, src`), keeping bytes 16..31
of the destination; packed m128 operands must be 16-byte aligned (escape otherwise). ldmxcsr/vldmxcsr
(only round-to-nearest without FTZ/DAZ; anything else, or reserved bits, escapes), stmxcsr. Also: lock xchg,
cmpxchg16b (inline `lock cmpxchg16b` on x86, `caspal` on arm64 with LSE), shld/shrd r16.

x87 (`emit_x87.py`, decoded by opcode/ModRM bytes): fld/fst/fstp m32/m64/m80/st(i), fild/fist/fistp/fisttp
m16/m32/m64, add/sub/subr/mul/div/divr (st(i) forms, m32/m64/m16int/m32int, the popping forms),
fcom/fucom/fcomp/fcompp/fucompp/ficom, fcomi/fucomi(p), ftst, fcmovcc, fxch, fchs, fabs, fsqrt, fscale,
fprem, fprem1, frndint, fxtract, fld1, fldz, fincstp/fdecstp, ffree, fnstsw (ax/m16), fnstcw, fldcw,
fnstenv, fldenv, fnclex, fninit, fwait. The state is `c->x87` (contract ABI 2); the soft float in
b4s_x86_ops.h is exact 80-bit: precision and rounding control, denormals, tininess after rounding, C1,
IE/DE/ZE/OE/UE/PE, stack faults with tags, the x87 NaN rules. Checked bit for bit against the real x87
(i7-10870H): 0 mismatches in 1,000,000 random cases per operation, results + status word.

Native since all7f: `fxsave`/`fxsave64` (`b4s_fxsave`) and `mov r/m, sreg` with the values this runtime's FEX
produces (cs 0x30, ss 0, MXCSR & 0xFFC0, MXCSR_MASK 0xFFC0, FIP 0, FOP/FDP untouched; `-DB4S_FXSAVE_HOST=1`, set
through the out dir's cflags.txt for the x86 difftest, gives a Linux process's values instead). libc getcontext
0x1593cd0 has no escape left, so it records its real return address (under the ABI 3 escape it recorded the
runtime's return marker).

Escapes left: traps (ud2, hlt, int: fatal anyway), MMX, system instructions (in/out/cli/sti/iret/retf),
loads of segment registers, fxrstor, x87 transcendentals (fsin/fcos/fptan/fpatan/f2xm1/fyl2x...), the other
x87 constants (fldpi...), fbld/fbstp, fsave/frstor, enter, xlatb, rcl/rcr, AVX2 forms.

## Patched variants (`--patches`)

`lift.py --patches <BBPATCH2/G3PATCH2 files>` also lifts every function a patch file changes, from the
patched bytes, as `g_<off>_p<fnv1a>` (identical bytes from several files: one variant, all files in the
label), exported in `b4s_recomp_variants[] = {image_offset, size, fnv1a, fn, label}` (sorted, `{0}`-ended,
type behind `B4S_RECOMP_VARIANT_DEFINED`). size is the FDE length (as for the original's `b4s_recomp_src`
entry). The runtime keeps, per offset, the first of original and variants whose hash matches the loaded
image. Calls and tail jumps to an offset with variants always go through `b4s_recomp_call` (also inside the
variants), never directly to one version.

`--loader-variants` adds the runtime loader's own fixed-byte patches (runtime/b4s/loader.c): the frame-rate
setter 0x56060 for every B4S_DELTA_LIMIT 3..16 (the float written over the 2.0 of `mov dword [rax+0x68],
2.0`; 4 is the default) with and without B4S_FPS30=1 (the jne/jp after `vucomiss xmm0, 30.0` as nops), 29
variants, and the 60 fps limiter bypass of --unlock-fps in 0xdabe40. The B4S_LABEL_SLEEP GPU label waits
(sleep_on_gpu_labels, ported byte for byte: 0xdbe380, 0xdbe990, 0xdbec30, 0xdbed20) are not fixed bytes:
`movabs rax, <stub>` holds the address b4s_host_stub chose at run time (an mmap'd stub area plus the slot
index). Their variants are hashed only up to that immediate (size = bytes before it, so the hash covers the
loader's `mov rdi, rax; mov esi, ecx; [mov edx, ecx;] movabs rax` but not the rest of the function) and the
lifted `movabs` reads the immediate from the image (`b4s_ldu64`), so `call rax` goes to the stub through
`b4s_recomp_call` (the bridge's HLE route). Weaker check than the other variants: bytes after the immediate
are not verified (a fix needs a contract change, see STATUS.txt). build_module.sh EXCLUDE still drops
the variants of excluded offsets (0xdbec30 0xdbed20 by default).

## Exactness notes

- Float arithmetic goes through `b4s_fadd32`... which return x86's NaN: the first source operand if it is
  a NaN (quieted), else the second, else the negative default NaN 0xFFC00000. Plain C would let the
  compiler swap the operands of `x*y` and ARM makes a positive default NaN. `-DB4S_X86_NAN=0` turns this
  off for speed. min/max are `x < y ? x : y` (x86 returns the second operand on NaN or equal zeros).
- MXCSR: the eboot never runs ldmxcsr/vldmxcsr (only libc.prx's fenv functions do), so rounding is
  round-to-nearest and there is no FTZ/DAZ; an ldmxcsr that would change that escapes. Rounding
  conversions use rint.
- rep movs/stos: a count whose byte size wraps or a range that wraps the address space is done element by
  element, so it faults where the CPU does.
- Aligned vector moves on a misaligned address escape (`B4S_ALIGNED`, define to 1 to drop the check).
- Flags the SDM calls undefined follow what the Intel test host (i7-10870H) does, measured on random
  inputs (compiled code never reads them, but the differential tests compare them):
  OF after shl/rol/shld by more than 1: MSB(a)^bit(w-2)(a) (as for count 1); ror: MSB(a)^LSB(a); shrd:
  MSB(a)^LSB(src); shr: MSB(a); sar: 0; AF after shifts and logic ops: 0. mul/imul: SF = MSB and PF =
  parity of the low result, ZF = AF = 0. div/idiv: all flags unchanged. bt/bts/btr/btc: only CF, the rest
  unchanged. bsf/bsr: PF = parity of the destination afterwards, CF OF SF AF = 0, destination unchanged
  for a zero source. tzcnt/lzcnt/popcnt/andn/bextr/blsi/blsr/blsmsk: the undefined ones are 0.
  The PS4's Jaguar may differ in these; FEX makes its own choices too.
- Not modelled: x87/MMX state, segment bases (no fs:/gs: in the game), self-modifying code,
  `B4S_LD` on misaligned GPR addresses (fine on x86; on arm64 an acquire load needs alignment — runtime
  policy).
