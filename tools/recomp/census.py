"""Census of the eboot's code for the static recompiler (branch static-recomp, 2026-12-02).

Every function of the v1.02 eboot has an .eh_frame FDE (tools/phone/jit_profile.py reads them), so the
function boundaries are known. This walks each function with capstone and counts what a lifter has to
handle: instruction mix and groups (SSE/AVX/x87...), direct and indirect branches and calls, jump tables,
calls that leave the FDE-covered code (import stubs), lock/rep prefixes, fs: (TLS) accesses, system
instructions. Prints numbers only (no game code).

usage: python -I census.py [eboot.bin] [--top N] [--out report.md]
"""
import argparse
import collections
import sys
from pathlib import Path

import capstone
from capstone import x86

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'phone'))
import jit_profile  # noqa: E402  (Image, functions: the FDE table)

DEFAULT_EBOOT = 'F:/PS4/CUSA01159/uroot/eboot.bin'
BRANCH_GROUPS = {capstone.CS_GRP_JUMP, capstone.CS_GRP_CALL, capstone.CS_GRP_RET}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('eboot', nargs='?', default=DEFAULT_EBOOT)
    ap.add_argument('--top', type=int, default=40)
    ap.add_argument('--out')
    a = ap.parse_args()

    img = jit_profile.Image(a.eboot)
    funcs = jit_profile.functions(img)
    starts = {s for s, _ in funcs}
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True

    mnem = collections.Counter()
    groups = collections.Counter()
    stats = collections.Counter()
    sizes = []
    leaf = 0
    undecoded_funcs = 0
    ext_call_targets = collections.Counter()
    for start, end in funcs:
        size = end - start
        sizes.append(size)
        stats['bytes'] += size
        code = img.read(start, size)
        pos = 0
        calls = 0
        for insn in md.disasm(code, start):
            pos = insn.address + insn.size - start
            stats['insns'] += 1
            mnem[insn.mnemonic] += 1
            for g in insn.groups:
                if g not in BRANCH_GROUPS:
                    groups[md.group_name(g)] += 1
            if insn.prefix[0] == x86.X86_PREFIX_LOCK:
                stats['lock prefix'] += 1
            if insn.prefix[0] in (x86.X86_PREFIX_REP, x86.X86_PREFIX_REPNE) and insn.mnemonic.startswith(
                    ('movs', 'stos', 'cmps', 'scas', 'lods')):
                stats['rep string ops'] += 1
            for op in insn.operands:
                if op.type == x86.X86_OP_MEM and op.mem.segment == x86.X86_REG_FS:
                    stats['fs: (TLS) accesses'] += 1
            ops = insn.operands
            if insn.group(capstone.CS_GRP_CALL):
                calls += 1
                if ops and ops[0].type == x86.X86_OP_IMM:
                    stats['direct calls'] += 1
                    target = ops[0].imm
                    if target not in starts:
                        stats['direct calls to non-function starts'] += 1
                        ext_call_targets[target & ~0xFFF] += 1
                else:
                    stats['indirect calls'] += 1
                    if ops and ops[0].type == x86.X86_OP_MEM and ops[0].mem.base == x86.X86_REG_RIP:
                        stats['indirect calls through rip-relative slots'] += 1
            elif insn.group(capstone.CS_GRP_JUMP):
                if ops and ops[0].type == x86.X86_OP_IMM:
                    stats['direct jumps' if insn.mnemonic == 'jmp' else 'conditional jumps'] += 1
                    if insn.mnemonic == 'jmp' and not (start <= ops[0].imm < end):
                        stats['tail jumps out of the function'] += 1
                else:
                    stats['indirect jumps'] += 1
                    if ops and ops[0].type == x86.X86_OP_MEM and ops[0].mem.index != x86.X86_REG_INVALID:
                        stats['indirect jumps through an indexed table'] += 1
            elif insn.group(capstone.CS_GRP_RET):
                stats['returns'] += 1
            elif insn.mnemonic in ('syscall', 'int', 'int3', 'ud2', 'hlt', 'cpuid', 'rdtsc', 'rdtscp', 'xgetbv',
                                   'pushfq', 'popfq', 'lahf', 'sahf', 'cld', 'std', 'pause', 'mfence', 'lfence',
                                   'sfence', 'prefetchnta', 'prefetcht0', 'clflush'):
                stats[f'special: {insn.mnemonic}'] += 1
        if pos < size:
            undecoded_funcs += 1
            stats['undecoded tail bytes'] += size - pos
        if calls == 0:
            leaf += 1

    sizes.sort()
    lines = []
    out = lines.append
    out(f'# eboot code census ({Path(a.eboot).name})')
    out('')
    out(f'- functions (FDEs): {len(funcs)}, leaf functions (no call): {leaf}')
    out(f'- code bytes: {stats["bytes"]:,}, instructions: {stats["insns"]:,}, distinct mnemonics: {len(mnem)}')
    out(f'- function size: median {sizes[len(sizes) // 2]} B, 90th percentile {sizes[len(sizes) * 9 // 10]} B, '
        f'largest {sizes[-1]:,} B')
    out(f'- functions with bytes capstone could not decode at the end: {undecoded_funcs} '
        f'({stats["undecoded tail bytes"]:,} B)')
    out('')
    out('## Control flow and memory')
    for key in sorted(k for k in stats if k not in ('bytes', 'insns', 'undecoded tail bytes')):
        out(f'- {key}: {stats[key]:,}')
    if ext_call_targets:
        out(f'- pages targeted by direct calls to non-function starts (stubs?): '
            + ', '.join(f'{page:#x} x{n}' for page, n in ext_call_targets.most_common(8)))
    out('')
    out('## Instruction groups (capstone)')
    for name, n in groups.most_common():
        out(f'- {name}: {n:,}')
    out('')
    out(f'## Top {a.top} mnemonics')
    total = stats['insns']
    acc = 0
    for name, n in mnem.most_common(a.top):
        acc += n
        out(f'- {name}: {n:,} ({100 * n / total:.1f} %, cumulative {100 * acc / total:.1f} %)')
    text = '\n'.join(lines) + '\n'
    print(text)
    if a.out:
        Path(a.out).write_text(text, encoding='utf-8')


if __name__ == '__main__':
    main()
