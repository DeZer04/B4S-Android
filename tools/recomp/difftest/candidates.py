"""Facts about every eboot function for choosing differential-test candidates (tools/recomp/difftest).

Walks each .eh_frame function (tools/phone/jit_profile.py) with capstone and writes one JSON line per
function: size, instruction count, whether it is a leaf (no call, no tail jump out, no indirect jump),
loops, rip-relative (global) reads and writes, stack and other memory accesses, SIMD/x87/lock/rep use,
system instructions (int3/ud2/syscall/rdtsc/cpuid...) and SSE4a (AMD only: an Intel host cannot run it
natively), and `uflags`: the RFLAGS bits (CF 0x1, PF 0x4, AF 0x10, ZF 0x40, SF 0x80, OF 0x800) that may be
undefined when the function returns (the last writer on some path leaves them undefined: shifts by more
than one leave OF undefined, mul/imul SF ZF AF PF, div everything...), which the harness does not compare.
Calls pass the flags through (an emulated import changes none) and add what the callee may leave
undefined; tail jumps and indirect jumps are exits like ret (callees' values: a fixpoint over the call
graph; an indirect callee counts as leaving all six undefined).
`globals`: image offsets of the data (non-executable segments) it addresses rip-relatively (loads, stores
and lea), which the harness randomizes in some seeds; `callees`: direct call and tail jump targets.
Numbers and offsets only, no code bytes; still keep the output with the other game-derived files
(build/recomp/ or the remote work folder).

usage: python3 candidates.py eboot.bin out.jsonl        (capstone on PYTHONPATH)
"""
import json
import sys
from pathlib import Path

import capstone
from capstone import x86

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent.parent / 'phone'))
import jit_profile  # noqa: E402
import prepare  # noqa: E402  (jit_profile put tools/bbprobe on the path)

SYSTEM = {'int3', 'int', 'int1', 'ud2', 'ud0', 'ud1', 'hlt', 'syscall', 'sysenter', 'cpuid', 'rdtsc', 'rdtscp',
          'rdrand', 'rdseed', 'xgetbv', 'in', 'out', 'rdpmc', 'rdpid'}  # trapping or nondeterministic
SSE4A = {'extrq', 'insertq', 'movntss', 'movntsd'}
STRING = ('movs', 'stos', 'cmps', 'scas', 'lods')
FLAG = {'CF': 0x1, 'PF': 0x4, 'AF': 0x10, 'ZF': 0x40, 'SF': 0x80, 'OF': 0x800}
ALL = 0x8D5
COMPARE = {'ucomiss', 'ucomisd', 'comiss', 'comisd', 'vucomiss', 'vucomisd', 'vcomiss', 'vcomisd', 'ptest', 'vptest',
           'vtestps', 'vtestpd'}  # capstone gives no eflags for these: all six written, none undefined
SHIFTS = {'shl', 'sal', 'shr', 'sar'}
ROTATES = {'rol', 'ror', 'rcl', 'rcr'}


def _mask(e, kinds):
    m = 0
    for name, bit in FLAG.items():
        for kind in kinds:
            if e & getattr(x86, f'X86_EFLAGS_{kind}_{name}', 0):
                m |= bit
    return m


def flag_effect(insn):
    """(written, undefined) RFLAGS masks of one instruction, conservative where the count is a register."""
    m = insn.mnemonic
    if m in COMPARE:
        return ALL, 0
    e = insn.eflags
    written = _mask(e, ('MODIFY', 'RESET', 'SET', 'UNDEFINED'))
    undefined = _mask(e, ('UNDEFINED',))
    ops = insn.operands
    if m in SHIFTS | ROTATES | {'shld', 'shrd'}:
        count = ops[-1].imm if ops and ops[-1].type == x86.X86_OP_IMM else None
        if count is None and len(ops) == 1:
            count = 1
        if count is not None:
            count &= 63 if ops[0].size == 8 else 31
            if count == 0:
                return 0, 0
            if count == 1:
                return written, undefined & ~FLAG['OF']
            return written, undefined | FLAG['OF'] | (FLAG['AF'] if m not in ROTATES else 0)
        return 0, undefined | FLAG['OF'] | (FLAG['AF'] if m not in ROTATES else 0)  # by cl: maybe unchanged
    if m in ('mul', 'imul'):
        return ALL, FLAG['SF'] | FLAG['ZF'] | FLAG['AF'] | FLAG['PF']
    return written, undefined


CALLEE = 16  # state bits 16..27: flags that may still hold a callee's value (shifted FLAG bits)


def undefined_at_return(insns):
    """(U, M, indirect) at the exits (ret, tail jump, indirect jump): U the flags whose last writer on some
    path left them undefined, M (FLAG bits) the flags that may come from a callee unchanged, indirect
    whether an indirect call or jump may supply them."""
    index = {insn.address: k for k, insn in enumerate(insns)}
    effect = [flag_effect(insn) for insn in insns]
    state = [None] * len(insns)
    state[0] = 0
    work = [0]
    result = 0
    indirect = False
    start, end = insns[0].address, insns[-1].address + insns[-1].size
    while work:
        k = work.pop()
        insn = insns[k]
        st = state[k]
        written, undefined = effect[k]
        succ = []
        ops = insn.operands
        target = ops[0].imm if ops and ops[0].type == x86.X86_OP_IMM else None
        if insn.group(capstone.CS_GRP_CALL):
            out = st | ALL << CALLEE  # flags pass through, or the callee's
            indirect |= target is None
            succ.append(k + 1)
        else:
            out = (st & ~written & ~(written << CALLEE)) | undefined
            if insn.group(capstone.CS_GRP_RET):
                result |= st
            elif insn.group(capstone.CS_GRP_JUMP):
                if target is not None and target in index:
                    succ.append(index[target])
                elif target is None or not start <= target < end:  # indirect or tail jump: an exit
                    result |= st | ALL << CALLEE
                    indirect |= target is None
                if insn.mnemonic != 'jmp':
                    succ.append(k + 1)
            else:
                succ.append(k + 1)
        for j in succ:
            if j < len(insns) and (state[j] is None or out & ~state[j]):
                state[j] = out if state[j] is None else state[j] | out
                work.append(j)
    return result & 0xFFFF, (result >> CALLEE) & ALL, indirect


def data_ranges(path):
    """[(start, end)] of the eboot's loadable segments that are not executable."""
    _, _, ph, _, _ = prepare.parse_self(Path(path).read_bytes())
    return [(p['vaddr'], p['vaddr'] + p['memsz']) for p in ph
            if p['type'] in (prepare.PT_LOAD, prepare.PT_SCE_RELRO) and p['memsz'] and not p['flags'] & 1]


def analyse(md, code, start, end, data=()):
    f = dict(off=f'{start:x}', size=end - start, insns=0, calls=0, tail=0, ijmp=0, icall=0, loop=0, ret=0,
             rip=0, ripw=0, stack=0, mem=0, memw=0, simd=0, x87=0, lock=0, rep=0, sys=0, sse4a=0)
    globals_, callees = [], []
    pos = 0
    insns = list(md.disasm(code, start))
    for insn in insns:
        pos = insn.address + insn.size - start
        f['insns'] += 1
        m = insn.mnemonic
        ops = insn.operands
        if insn.group(capstone.CS_GRP_CALL):
            f['calls'] += 1
            if not (ops and ops[0].type == x86.X86_OP_IMM):
                f['icall'] += 1
            elif f'{ops[0].imm:x}' not in callees:
                callees.append(f'{ops[0].imm:x}')
        elif insn.group(capstone.CS_GRP_JUMP):
            if ops and ops[0].type == x86.X86_OP_IMM:
                t = ops[0].imm
                if not start <= t < end:
                    f['tail'] += 1
                    if f'{t:x}' not in callees:
                        callees.append(f'{t:x}')
                elif t <= insn.address:
                    f['loop'] += 1
            else:
                f['ijmp'] += 1
        elif insn.group(capstone.CS_GRP_RET):
            f['ret'] += 1
        if m in SYSTEM:
            f['sys'] += 1
        if m in SSE4A:
            f['sse4a'] += 1
        if m.startswith('f') and m not in ('fxsave', 'fxrstor', 'fxsave64', 'fxrstor64'):
            f['x87'] += 1
        if insn.prefix[0] == x86.X86_PREFIX_LOCK:
            f['lock'] += 1
        if insn.prefix[0] in (x86.X86_PREFIX_REP, x86.X86_PREFIX_REPNE) and m.startswith(STRING):
            f['rep'] += 1
        uses_vec = False
        for op in ops:
            if op.type == x86.X86_OP_REG:
                name = insn.reg_name(op.reg) or ''
                if name.startswith(('xmm', 'ymm')):
                    uses_vec = True
            elif op.type == x86.X86_OP_MEM:
                base = op.mem.base
                write = bool(op.access & capstone.CS_AC_WRITE)
                if base == x86.X86_REG_RIP:
                    f['rip'] += 1
                    f['ripw'] += write
                    t = insn.address + insn.size + op.mem.disp
                    if len(globals_) < 32 and any(a <= t < b for a, b in data) and f'{t:x}' not in globals_:
                        globals_.append(f'{t:x}')
                elif base in (x86.X86_REG_RSP, x86.X86_REG_RBP):
                    f['stack'] += 1
                else:
                    f['mem'] += 1
                    f['memw'] += write
        f['simd'] += uses_vec
    f['decoded'] = pos == end - start
    f['leaf'] = f['decoded'] and not (f['calls'] or f['tail'] or f['ijmp'])
    f['uflags'], f['ucallee'], f['uindirect'] = undefined_at_return(insns) if insns else (0, 0, False)
    f['globals'] = globals_
    f['callees'] = callees
    return f


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    img = jit_profile.Image(sys.argv[1])
    funcs = jit_profile.functions(img)
    data = data_ranges(sys.argv[1])
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    leaves = 0
    facts = []
    for start, end in funcs:
        f = analyse(md, img.read(start, end - start), start, end, data)
        leaves += f['leaf']
        facts.append(f)
    # callees' undefined flags reach the caller's exits through M: a few rounds over the call graph
    u = {f['off']: f['uflags'] for f in facts}
    for _ in range(4):
        changed = False
        for f in facts:
            if not f['ucallee']:
                continue
            via = ALL if f['uindirect'] else 0
            for c in f['callees']:
                via |= u.get(c, 0)
            new = f['uflags'] | (f['ucallee'] & via)
            if new != u[f['off']]:
                u[f['off']] = new
                changed = True
        if not changed:
            break
    with open(sys.argv[2], 'w') as out:
        for f in facts:
            f['uflags'] = u[f['off']]
            del f['ucallee'], f['uindirect']
            out.write(json.dumps(f, separators=(',', ':')) + '\n')
    print(f'{len(funcs)} functions, {leaves} leaves -> {sys.argv[2]}')


if __name__ == '__main__':
    main()
