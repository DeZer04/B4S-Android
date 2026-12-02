"""Decoding one guest function for the lifter: recursive descent from its entry over its FDE range,
jump-table recovery, basic blocks.

Every function of the eboot has an .eh_frame FDE, so its byte range is exact, but a linear sweep is not
enough: clang places switch jump tables (int32 offsets relative to the table) inside .text right after the
function's code, and decoding those as instructions gives garbage (std/cli/in/out/x87...) and eventually
bytes capstone rejects (the census' 2,051 "undecodable tails"). Here only bytes reachable from the entry
are decoded; indirect jumps are matched against the table pattern

    lea  rB, [rip + T]                ; table base (may be hoisted)
    movsxd rA, dword ptr [rB + rI*4]  ; entry
    add  rA, rB
    jmp  rA

with the entry count from the bounds check (cmp rI, N; ja/jae) when there is one.
"""
import bisect
import struct

import capstone
from capstone import x86 as X

# Register model: capstone register id -> (class, index, bits, high8)
#   class 'g' = GPR (index in x86 encoding order), 'x' = xmm, 'y' = ymm, 'ip' = rip, None = unsupported
_GPR64 = ['rax', 'rcx', 'rdx', 'rbx', 'rsp', 'rbp', 'rsi', 'rdi'] + [f'r{i}' for i in range(8, 16)]
_GPR32 = ['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi'] + [f'r{i}d' for i in range(8, 16)]
_GPR16 = ['ax', 'cx', 'dx', 'bx', 'sp', 'bp', 'si', 'di'] + [f'r{i}w' for i in range(8, 16)]
_GPR8 = ['al', 'cl', 'dl', 'bl', 'spl', 'bpl', 'sil', 'dil'] + [f'r{i}b' for i in range(8, 16)]
_GPR8H = {'ah': 0, 'ch': 1, 'dh': 2, 'bh': 3}

JCC = {'jo', 'jno', 'jb', 'jae', 'je', 'jne', 'jbe', 'ja', 'js', 'jns', 'jp', 'jnp', 'jl', 'jge', 'jle', 'jg'}
LOOPS = {'loop', 'loope', 'loopne', 'jrcxz', 'jecxz'}
STOPS = {'hlt', 'ud2', 'ud0', 'ud1', 'int3', 'int', 'int1', 'into', 'iret', 'iretd', 'iretq', 'retf', 'retfq',
         'sysret', 'sysexit', 'syscall', 'sysenter'}
PREFIXES = ('lock ', 'rep ', 'repe ', 'repne ', 'repz ', 'repnz ', 'bnd ', 'notrack ', 'xacquire ', 'xrelease ')


class Op:
    __slots__ = ('t', 'size', 'reg', 'imm', 'base', 'index', 'scale', 'disp', 'seg')

    def __repr__(self):
        return f'Op({self.t},{self.size},{self.reg},{self.imm},{self.base},{self.index},{self.scale},{self.disp})'


class Insn:
    __slots__ = ('a', 'n', 'm', 'ops', 'text', 'lock', 'rep', 'a32', 'kind', 'target', 'raw', 'opsz16')

    @property
    def end(self):
        return self.a + self.n


class Decoder:
    """Decodes functions of one image. `read(vaddr, size)` returns bytes."""

    def __init__(self, read):
        self.read = read
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.md.detail = True
        self.regs = {}
        for rid in range(1, X.X86_REG_ENDING):
            name = self.md.reg_name(rid)
            if name is None:
                continue
            if name in _GPR64:
                self.regs[rid] = ('g', _GPR64.index(name), 64, False)
            elif name in _GPR32:
                self.regs[rid] = ('g', _GPR32.index(name), 32, False)
            elif name in _GPR16:
                self.regs[rid] = ('g', _GPR16.index(name), 16, False)
            elif name in _GPR8:
                self.regs[rid] = ('g', _GPR8.index(name), 8, False)
            elif name in _GPR8H:
                self.regs[rid] = ('g', _GPR8H[name], 8, True)
            elif name.startswith('xmm') and name[3:].isdigit() and int(name[3:]) < 16:
                self.regs[rid] = ('x', int(name[3:]), 128, False)
            elif name.startswith('ymm') and name[3:].isdigit() and int(name[3:]) < 16:
                self.regs[rid] = ('y', int(name[3:]), 256, False)
            elif name == 'rip':
                self.regs[rid] = ('ip', 0, 64, False)
            else:
                self.regs[rid] = (None, name, 0, False)

    def convert(self, ci):
        """capstone insn -> Insn (plain Python data, fast to use afterwards)."""
        i = Insn()
        i.a = ci.address
        i.n = ci.size
        m = ci.mnemonic
        for p in PREFIXES:
            if m.startswith(p):
                m = m[len(p):]
        i.m = m
        i.text = (ci.mnemonic + ' ' + ci.op_str).strip()
        pfx = ci.prefix
        i.lock = pfx[0] == X.X86_PREFIX_LOCK
        i.rep = {X.X86_PREFIX_REP: 'rep', X.X86_PREFIX_REPNE: 'repne'}.get(pfx[0])
        i.a32 = pfx[3] == 0x67
        i.opsz16 = pfx[2] == 0x66
        i.raw = bytes(ci.bytes)
        ops = []
        for o in ci.operands:
            op = Op()
            op.size = o.size
            op.reg = op.imm = op.base = op.index = op.seg = None
            op.scale = 1
            op.disp = 0
            if o.type == X.X86_OP_REG:
                op.t = 'r'
                op.reg = self.regs.get(o.reg, (None, str(o.reg), 0, False))
            elif o.type == X.X86_OP_IMM:
                op.t = 'i'
                op.imm = o.imm
            elif o.type == X.X86_OP_MEM:
                op.t = 'm'
                mem = o.mem
                op.base = self.regs.get(mem.base) if mem.base else None
                op.index = self.regs.get(mem.index) if mem.index else None
                op.scale = mem.scale
                op.disp = mem.disp
                op.seg = self.md.reg_name(mem.segment) if mem.segment else None
            else:
                op.t = '?'
            ops.append(op)
        i.ops = ops
        # control-flow kind
        i.target = None
        if m in JCC or m in LOOPS:
            i.kind = 'jcc'
            i.target = ops[0].imm if ops and ops[0].t == 'i' else None
            if i.target is None:
                i.kind = 'stop'
        elif m == 'jmp':
            if ops and ops[0].t == 'i':
                i.kind, i.target = 'jmp', ops[0].imm
            else:
                i.kind = 'jmpi'
        elif m == 'call':
            if ops and ops[0].t == 'i':
                i.kind, i.target = 'call', ops[0].imm
            else:
                i.kind = 'calli'
        elif m == 'ret':
            i.kind = 'ret'
        elif m in STOPS:
            i.kind = 'stop'
        else:
            i.kind = 'op'
        return i

    def decode_one(self, addr, code, start):
        off = addr - start
        for ci in self.md.disasm(code[off:off + 16], addr, 1):
            return self.convert(ci)
        return None

    def function(self, start, end):
        """Decodes [start, end). Returns a Func.

        Two passes when the function has jump tables or undecodable bytes: calls whose fall-through runs
        (after nop/int3 padding) into a jump table, undecodable bytes or the end of the function are
        noreturn calls (__stack_chk_fail, abort...): the second pass stops there instead of decoding the
        table data that follows as instructions."""
        code = self.read(start, end - start)
        cache = {}
        f = self._decode(start, end, code, frozenset(), (), cache, ())
        if f.tables or f.bad or f.falloff:
            data = tuple(sorted((t, t + 4 * n) for t, n, _ in f.tables.values()))
            noret = frozenset(i.a for i in f.insns.values()
                              if i.kind in ('call', 'calli') and self._junk_after(f, i.end, data, code))
            if noret or data:
                known = tuple(sorted(t for t, _, _ in f.tables.values()))
                g = self._decode(start, end, code, noret, data, cache, known)
                if len(g.bad) <= len(f.bad) and len(g.switch) >= len(f.switch):
                    f = g
        return f

    def _junk_after(self, f, a, data, code):
        """The fall-through after a call is padding followed by data: a jump table, bytes that do not
        decode, system instructions, or the end of the function (within a few instructions). A wrong
        guess only costs speed: the generated code escapes at the return address if the call returns."""
        for _ in range(8):
            if not (f.start <= a < f.end) or _in_ranges(data, a):
                return True
            i = self.decode_one(a, code, f.start)
            if i is None or i.m in JUNK or any(o.t == 'r' and o.reg[0] is None for o in i.ops):
                return True
            if i.kind in ('jmp', 'jmpi', 'ret', 'call', 'calli'):
                return False
            a = i.end
        return False

    def _decode(self, start, end, code, noret, data, cache, known):
        f = Func(start, end)
        insns = f.insns
        work = [start]
        seen_targets = set()
        pending_jmpi = []
        while True:
            while work:
                a = work.pop()
                while start <= a < end and a not in insns:
                    if data and _in_ranges(data, a):
                        f.bad.add(a)    # control flow into a jump table
                        break
                    i = cache.get(a, False)
                    if i is False:
                        i = cache[a] = self.decode_one(a, code, start)
                    if i is None:
                        f.bad.add(a)
                        break
                    insns[a] = i
                    k = i.kind
                    if k == 'jcc':
                        if start <= i.target < end and i.target not in seen_targets:
                            seen_targets.add(i.target)
                            work.append(i.target)
                    elif k == 'jmp':
                        if start <= i.target < end and i.target not in seen_targets:
                            seen_targets.add(i.target)
                            work.append(i.target)
                        break
                    elif k == 'jmpi':
                        pending_jmpi.append(i)
                        break
                    elif k in ('ret', 'stop'):
                        break
                    elif a in noret:
                        f.noret.add(a)
                        break
                    a = i.end
                else:
                    if not (start <= a < end):
                        f.falloff.add(a)
            if not pending_jmpi:
                break
            # resolve jump tables once the straight-line code around them is known
            preds = self._preds(f)
            while pending_jmpi:
                j = pending_jmpi.pop()
                targets = self.jump_table(f, j, preds, known)
                if targets is not None:
                    f.switch[j.a] = targets
                    for t in targets:
                        if t not in seen_targets:
                            seen_targets.add(t)
                            work.append(t)
        f.finish()
        return f

    # -- jump tables -----------------------------------------------------------------------------------
    @staticmethod
    def _preds(f):
        prev_end, tgt = {}, {}
        for i in f.insns.values():
            if i.kind in ('op', 'jcc', 'call', 'calli') and i.a not in f.noret:
                prev_end.setdefault(i.end, []).append(i)
            if i.kind in ('jcc', 'jmp') and i.target is not None:
                tgt.setdefault(i.target, []).append(i)
        return prev_end, tgt

    @staticmethod
    def _chain_back(f, a, limit, preds):
        """[(insn, via_branch)] before address a: the unique fall-through predecessor, else the unique
        conditional branch to a."""
        prev_end, tgt = preds
        out = []
        cur = a
        while len(out) < limit:
            p = prev_end.get(cur, ())
            t = tgt.get(cur, ())
            if len(p) == 1:
                out.append((p[0], False))
                cur = p[0].a
            elif not p and len(t) == 1 and t[0].kind == 'jcc':
                out.append((t[0], True))
                cur = t[0].a
            else:
                break
        return out

    def jump_table(self, f, j, preds, known=()):
        op = j.ops[0] if j.ops else None
        if op is None or op.t != 'r' or op.reg[0] != 'g' or op.reg[2] != 64:
            return None
        ra = op.reg[1]
        chain = self._chain_back(f, j.a, 48, preds)
        # instructions between the add and the jmp must not touch rA
        k = 0
        while True:
            if k >= len(chain) or k >= 6:
                return None
            i, via = chain[k]
            if via or i.kind != 'op':
                return None
            if i.m == 'add' and len(i.ops) == 2 and _is_reg64(i.ops[0], ra):
                break
            if _writes_gpr(i, ra):
                return None
            k += 1
        if k + 1 >= len(chain):
            return None
        add = chain[k][0]
        if add.ops[1].t != 'r' or add.ops[1].reg[0] != 'g' or add.ops[1].reg[2] != 64:
            return None
        rb = add.ops[1].reg[1]
        ld, via = chain[k + 1]
        if via or ld.m != 'movsxd' or not _is_reg64(ld.ops[0], ra) or ld.ops[1].t != 'm':
            return None
        mem = ld.ops[1]
        if mem.disp != 0 or mem.scale != 4 or mem.base is None or mem.index is None or mem.seg:
            return None
        if mem.base[0] != 'g' or mem.base[1] != rb or mem.index[0] != 'g':
            return None
        ri = mem.index[1]
        rest = chain[k + 2:]
        # table base: lea rB, [rip + T], possibly copied through mov rB, rX
        table = None
        base_regs = {rb}
        cur = rb
        for i, _ in rest:
            if i.kind in ('call', 'calli'):
                break
            if _writes_gpr(i, cur):
                if i.m == 'lea' and i.ops[1].t == 'm' and i.ops[1].base and i.ops[1].base[0] == 'ip' \
                        and i.ops[1].index is None:
                    table = i.end + i.ops[1].disp
                elif i.m == 'mov' and i.ops[1].t == 'r' and i.ops[1].reg[0] == 'g' and i.ops[1].reg[2] == 64 \
                        and i.ops[0].reg[2] == 64:
                    cur = i.ops[1].reg[1]
                    base_regs.add(cur)
                    continue
                break
        if table is None:   # hoisted out of a loop: the only rip-relative lea of these registers that
            cands = set()   # points between this jmp and the end of the function
            for i in f.insns.values():
                if i.m == 'lea' and i.ops[0].t == 'r' and i.ops[0].reg[0] == 'g' \
                        and i.ops[0].reg[1] in base_regs and i.ops[1].t == 'm' and i.ops[1].base \
                        and i.ops[1].base[0] == 'ip' and i.ops[1].index is None:
                    t = i.end + i.ops[1].disp
                    if j.a < t < f.end:
                        cands.add(t)
            if len(cands) != 1:
                return None
            table = cands.pop()
        # bound: cmp rI', N ; ja/jae (fall-through) or jbe/jb (branch) where rI' is rI or a copy of it
        count = None
        idx = {ri}
        for n, (i, via) in enumerate(rest):
            if i.kind == 'jcc':
                if n + 1 < len(rest) and i.m in ('ja', 'jae', 'jbe', 'jb'):
                    m = n + 1      # the flag producer: skip instructions that leave the flags alone
                    while m < len(rest) - 1 and m < n + 5 and rest[m][0].kind == 'op' and \
                            (rest[m][0].m in FLAGLESS or rest[m][0].m.startswith(('cmov', 'set'))):
                        m += 1
                    c = rest[m][0]
                    if c.m == 'cmp' and c.ops[0].t == 'r' and c.ops[0].reg[0] == 'g' and c.ops[1].t == 'i':
                        rc = c.ops[0].reg[1]
                        ok = rc in idx or any(
                            x.m in ('mov', 'movzx', 'movsxd') and x.ops[0].t == 'r' and x.ops[1].t == 'r'
                            and x.ops[0].reg[0] == 'g' and x.ops[1].reg[0] == 'g'
                            and {x.ops[0].reg[1], x.ops[1].reg[1]} & idx
                            and rc in (x.ops[0].reg[1], x.ops[1].reg[1])
                            for x, _ in rest[n + 1:m + 8])
                        nv = c.ops[1].imm & ((1 << (c.ops[0].size * 8)) - 1)
                        if ok:
                            if (not via and i.m == 'ja') or (via and i.m == 'jbe'):
                                count = nv + 1
                            elif (not via and i.m == 'jae') or (via and i.m == 'jb'):
                                count = nv
                break
            if i.kind != 'op':
                break
            if i.m in ('mov', 'movzx', 'movsxd') and i.ops[0].t == 'r' and i.ops[0].reg[0] == 'g' \
                    and i.ops[0].reg[1] in idx and i.ops[1].t == 'r' and i.ops[1].reg[0] == 'g':
                idx.add(i.ops[1].reg[1])
        bounded = count is not None and 0 < count <= 65536
        limit = count if bounded else 1024
        others = sorted({t for t, _, _ in f.tables.values() if t > table} | {t for t in known if t > table})
        stop = min(others[0] if others else f.end, f.end)
        targets = []
        for n in range(limit):
            at = table + 4 * n
            if not bounded and (at + 4 > stop or at in f.insns):
                break
            try:
                raw = self.read(at, 4)
            except ValueError:
                return None
            t = table + struct.unpack('<i', raw)[0]
            if not (f.start <= t < f.end):
                if bounded:
                    return None     # a bounded table must lie fully inside the function
                break
            if not bounded and (t >= table or _inside_insn(f, t)):
                break
            targets.append(t)
        if not targets:
            return None
        f.tables[j.a] = (table, len(targets), bounded)
        return targets


FLAGLESS = {'mov', 'movabs', 'movzx', 'movsx', 'movsxd', 'lea', 'nop', 'push', 'pop', 'bswap', 'xchg',
            'vmovss', 'vmovsd', 'vmovaps', 'vmovups', 'vmovd', 'vmovq', 'vxorps'}
JUNK = {'in', 'out', 'insb', 'insw', 'insd', 'outsb', 'outsw', 'outsd', 'cli', 'sti', 'hlt', 'iret', 'iretd',
        'iretq', 'retf', 'int', 'int1', 'into', 'ud0', 'ud1', 'ud2', 'xlatb', 'enter', 'lahf', 'sahf', 'wait',
        'fwait', 'sldt', 'str', 'verr', 'verw', 'lds', 'les', 'xabort', 'xbegin', 'arpl', 'bound'}


def _inside_insn(f, t):
    """t falls inside (not at the start of) an already decoded instruction."""
    if t in f.insns:
        return False
    for back in range(1, 16):
        i = f.insns.get(t - back)
        if i is not None:
            return i.end > t
    return False


def _in_ranges(ranges, a):
    """a inside one of the sorted (lo, hi) ranges."""
    k = bisect.bisect_right(ranges, (a, float('inf'))) - 1
    return k >= 0 and ranges[k][0] <= a < ranges[k][1]


def _is_reg64(op, r):
    return op.t == 'r' and op.reg[0] == 'g' and op.reg[2] == 64 and op.reg[1] == r


def _writes_gpr(i, r):
    return bool(i.ops) and i.ops[0].t == 'r' and i.ops[0].reg[0] == 'g' and i.ops[0].reg[1] == r and \
        i.m not in ('cmp', 'test', 'push', 'bt')


class Func:
    def __init__(self, start, end):
        self.start = start
        self.end = end
        self.insns = {}          # addr -> Insn
        self.bad = set()         # addresses where decoding failed (reached by control flow)
        self.falloff = set()     # addresses >= end (or < start) reached by fall-through
        self.switch = {}         # jmp addr -> [targets]
        self.tables = {}         # jmp addr -> (table addr, entries, bounded)
        self.noret = set()       # calls treated as not returning (their fall-through is data or the end)
        self.order = []

    def finish(self):
        self.order = sorted(self.insns)

    @property
    def leaf(self):
        return not any(i.kind in ('call', 'calli') for i in self.insns.values())

    def successors(self, i):
        """In-function successor addresses of insn i (fall-through and branch targets)."""
        out = []
        k = i.kind
        if k == 'op':
            out.append(i.end)
        elif k == 'call' or k == 'calli':
            if i.a not in self.noret:
                out.append(i.end)
        elif k == 'jcc':
            out.append(i.end)
            if self.start <= i.target < self.end:
                out.append(i.target)
        elif k == 'jmp':
            if self.start <= i.target < self.end:
                out.append(i.target)
        elif k == 'jmpi':
            out.extend(self.switch.get(i.a, ()))
        return out
