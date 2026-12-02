"""C emission for one decoded guest function (decode.Func), following runtime/recomp/include/b4s_recomp.h.

Shape of a generated function:

    void g_<off>(B4SRecompCtx *c)
    {
        uint64_t rax, rsp, ...;        guest GPRs the function touches, as locals
        B4SVec x0, ...;                vector registers (ymm, the low half is xmm)
        uint8_t cf, zf, ...;           flag bits that a multi-producer reader needs
        loads of the registers live at entry; flags pseudo-producer "entry" (c->rflags)
        L_<addr>:; { one C block per instruction } ...
    }

Registers are synchronized with the context only where control leaves the C function (calls, returns,
tail jumps, escapes): registers that may have changed since the last synchronization ("dirty", a forward
analysis) are written back, and after a call only the registers live afterwards are reloaded (a backward
liveness analysis). Flags: see flags.py.

Every instruction emitter writes C text plus placeholder objects (conditions, flag producers, exits,
synchronization points) that are resolved once the whole function is emitted and analysed.
"""
from decode import Insn
from flags import (AF, CC_USES, CF, FLAGS, IN_CTX, NAME, NICE, OF, PF, SF, STATUS, STYPE, UTYPE, ZF,
                   BITPOS, cc_generic, cc_nice, cc_of, formula, mask, paren1, trunc)

GN = ['rax', 'rcx', 'rdx', 'rbx', 'rsp', 'rbp', 'rsi', 'rdi', 'r8', 'r9', 'r10', 'r11', 'r12', 'r13',
      'r14', 'r15']
RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI = range(8)
VBIT = 16   # vector registers use mask bits 16..31


class Unsupported(Exception):
    pass


def hx(v):
    return f'{v:#x}'


def img(off):
    return f'B4S_IMG({off:#x})'


def lit(v, w=64):
    v &= mask(w)
    return f'{v:#x}ull' if v > 9 else str(v)


# -- placeholders -------------------------------------------------------------------------------------
class PH:
    __slots__ = ('rec', 'arg', 'arg2')

    def __init__(self, rec, arg=None, arg2=None):
        self.rec, self.arg, self.arg2 = rec, arg, arg2


class CondPH(PH):      # condition code arg
    pass


class FlagPH(PH):      # single flag value (0/1) arg
    pass


class ProdPH(PH):      # flag producer code of rec
    pass


class ExitPH(PH):      # materialize flags in arg (mask) into c->rflags
    pass


class SyncOutPH(PH):   # write back dirty registers | arg
    pass


class SyncInPH(PH):    # reload registers live after rec (a call)
    pass


class Rec:
    """One node of the function: an instruction, or a synthetic node (entry, undecodable, fall-off)."""
    __slots__ = ('idx', 'a', 'insn', 'parts', 'reads', 'writes', 'kills', 'uses', 'defs', 'maybe', 'pkind',
                 'pw', 'ptemps', 'pprelude', 'is_call', 'exits', 'succ', 'term', 'esc', 'reads_cond',
                 'IN', 'dirty_in', 'live_out', 'live_in', 'needbits', 'needtemps', 'nice', 'label',
                 'text', 'falls', 'ctarget', 'guses', 'buses', 'flive')

    def __init__(self, idx, a, insn=None):
        self.idx, self.a, self.insn = idx, a, insn
        self.parts = []
        self.reads = self.writes = self.kills = 0
        self.uses = self.defs = self.maybe = 0
        self.pkind = None
        self.pw = 64
        self.ptemps = None
        self.pprelude = None
        self.is_call = False
        self.exits = []
        self.succ = []
        self.term = False
        self.esc = None
        self.reads_cond = []
        self.needbits = 0
        self.needtemps = False
        self.label = False
        self.text = insn.text if insn else ''
        self.falls = None
        self.ctarget = None
        self.guses = 0   # flags the guest instruction itself reads
        self.buses = 0   # flags read by exits to other code (calls, returns, unknown targets)
        self.flive = 0   # flags live at the instruction's start (backward liveness)


class Context:
    """What the lifter knows beyond one function."""

    def __init__(self, emitted, func_starts, exit_flags=True, stub_lo=0x1061000, stub_hi=0x1063000, model=None,
                 hot=frozenset()):
        # model (--exit-flags auto): {'entry_reads': {fn: flags it reads from its entry state},
        # 'ret_need': {fn: flags some caller reads after it returns}, 'entry_any': union of entry_reads}
        self.model = model
        self.hot = hot
        self.summary = False   # phase 1 of --exit-flags auto
        self.runtime_imm = {}  # {instruction address: image offset of an imm64 the loader writes at run time}
        self.emitted = emitted          # set of function starts emitted in this output (g_ callable)
        self.func_starts = func_starts  # all FDE function starts
        self.exit_flags = exit_flags
        self.stub_lo, self.stub_hi = stub_lo, stub_hi


class FuncLifter:
    def __init__(self, fn, ctx, name=None):
        self.name = name or f'g_{fn.start:x}'
        self.f = fn
        self.ctx = ctx
        self.recs = []
        self.by_addr = {}
        self.r = None
        self.info = dict(escapes=0, escape_insns=[], writes_mem=False, writes_stack=False, reads_globals=False,
                         rip_refs=0, calls_direct=[], calls_indirect=0, calls_import=0, tail_jumps=[],
                         jmp_indirect=0, switches=len(fn.switch), bad=len(fn.bad), insns=len(fn.insns),
                         falloff=len(fn.falloff), mem_rmw_lock=0, noreturn_calls=len(fn.noret),
                         import_targets=[], nonlocal_rsp=0)
        self.exitmask = STATUS if ctx.exit_flags else 0
        self.rbp_frame = _rbp_frame(fn)
        self.stack_regs = _stack_regs(fn, self.rbp_frame)
        self.tmp = 0

    # -- emission helpers ------------------------------------------------------------------------------
    def emit(self, *parts):
        self.r.parts.extend(parts)

    def gr(self, idx, bits=64, hi=False):
        self.r.reads |= 1 << idx
        n = GN[idx]
        if hi:
            return f'(uint8_t)({n} >> 8)'
        if bits == 64:
            return n
        return f'({UTYPE[bits]}){n}'

    def gw(self, idx, bits, val, hi=False):
        n = GN[idx]
        b = 1 << idx
        self.r.writes |= b
        if bits == 64:
            self.r.kills |= b
            return f'{n} = {val};'
        if bits == 32:
            self.r.kills |= b
            return f'{n} = (uint32_t)({val});'
        self.r.reads |= b
        if hi:
            return f'{n} = ({n} & ~0xff00ull) | ((uint64_t)(uint8_t)({val}) << 8);'
        return f'{n} = ({n} & ~{mask(bits):#x}ull) | ({UTYPE[bits]})({val});'

    def xr(self, idx):
        self.r.reads |= 1 << (VBIT + idx)
        return f'x{idx}'

    def xw(self, idx):
        b = 1 << (VBIT + idx)
        self.r.writes |= b
        self.r.kills |= b
        return f'x{idx}'

    def ea(self, op):
        """Address expression (uint64_t) of a memory operand."""
        if op.seg is not None and op.seg != 'fs':
            raise Unsupported(f'segment {op.seg}')
        if op.seg == 'fs':   # TLS: the guest's fs base from the context
            op2 = _copy_op(op)
            op2.seg = None
            return f'(c->fs_base + {self.ea(op2)})'
        if op.base is not None and op.base[0] == 'ip':
            if op.index is not None:
                raise Unsupported('rip+index')
            self.info['rip_refs'] += 1
            t = self.r.insn.end + op.disp
            if t in self.ctx.func_starts:
                self.info.setdefault('addr_taken', set()).add(t)
            return img(t)
        terms = []
        if op.base is not None:
            if op.base[0] != 'g':
                raise Unsupported('base reg')
            terms.append(self.gr(op.base[1], op.base[2]))
        if op.index is not None:
            if op.index[0] != 'g':
                raise Unsupported('index reg')
            ix = self.gr(op.index[1], op.index[2])
            terms.append(ix if op.scale == 1 else f'{ix} * {op.scale}')
        e = ' + '.join(terms)
        d = op.disp
        if not terms:
            e = lit(d)
        elif d > 0:
            e += f' + {lit(d)}'
        elif d < 0:
            e += f' - {lit(-d)}'
        if self.r.insn.a32:
            return f'(uint64_t)(uint32_t)({e})'
        return f'({e})' if terms and (op.index is not None or d) else e

    def stack(self, op):
        """'S': rsp-based stack slot (FEX: no TSO); 'F': rbp-based slot of a frame-pointer function;
        None: other memory."""
        if op.seg is not None or op.base is None or op.base[0] != 'g':
            return None
        if op.base[1] == RSP:
            return 'S'
        if op.base[1] == RBP and self.rbp_frame:
            return 'F'
        return None

    def ld(self, op, bits, ea=None):
        e = ea or self.ea(op)
        if self.rip(op):
            self.info['reads_globals'] = True
        k = self.stack(op)
        mac = 'B4S_LDS' if k == 'S' else 'B4S_LDF' if k == 'F' else 'B4S_LDX'
        return f'{mac}({UTYPE[bits]}, {e})'

    def st(self, op, bits, val, ea=None):
        e = ea or self.ea(op)
        k = self.stack(op)
        if k:
            self.info['writes_stack'] = True
            return f'B4S_ST{k}({UTYPE[bits]}, {e}, {val});'
        self.info['writes_mem'] = True
        return f'B4S_STX({UTYPE[bits]}, {e}, {val});'

    @staticmethod
    def rip(op):
        return op.t == 'm' and op.base is not None and op.base[0] == 'ip'

    def rd(self, op, bits=None, ea=None):
        """Value of an integer operand as a C expression (zero-extended when assigned to uint64_t)."""
        bits = bits or op.size * 8
        if op.t == 'r':
            k, idx, w, hi = op.reg
            if k != 'g':
                raise Unsupported(f'register {idx}')
            return self.gr(idx, w, hi)
        if op.t == 'i':
            at = self.ctx.runtime_imm.get(self.r.insn.a) if self.r.insn is not None else None
            if at is not None and bits == 64:   # read from the image as the CPU does (e.g. an HLE stub address)
                return f'b4s_ldu64(B4S_IMG({at:#x}))'
            return lit(op.imm, bits)
        if op.t == 'm':
            return self.ld(op, bits, ea)
        raise Unsupported('operand')

    def wr(self, op, val, bits=None, ea=None):
        bits = bits or op.size * 8
        if op.t == 'r':
            k, idx, w, hi = op.reg
            if k != 'g':
                raise Unsupported(f'register {idx}')
            return self.gw(idx, w, val, hi)
        if op.t == 'm':
            return self.st(op, bits, val, ea)
        raise Unsupported('dest operand')

    def mem_ea(self, op):
        """For read-modify-write memory operands: declare `ea` once. Returns (decl, 'ea') or ('', None)."""
        if op.t != 'm':
            return '', None
        return f'uint64_t ea = {self.ea(op)}; ', 'ea'

    # flags
    def cond(self, cc):
        cc = cc_of(cc)
        self.r.uses |= CC_USES[cc]
        self.r.guses |= CC_USES[cc]
        ph = CondPH(self.r, cc)
        self.r.reads_cond.append(ph)
        return ph

    def flag(self, f):
        self.r.uses |= f
        self.r.guses |= f
        ph = FlagPH(self.r, f)
        self.r.reads_cond.append(ph)
        return ph

    def produce(self, kind, w, temps, defs=STATUS, maybe=0, prelude=None):
        r = self.r
        r.pkind, r.pw, r.ptemps, r.pprelude = kind, w, temps, prelude
        r.defs |= defs
        r.maybe |= maybe
        return ProdPH(r)

    # exits
    def call_mask(self, target):
        """Flags to materialize before calling / tail-jumping to target (None: unknown target)."""
        m = self.ctx.model
        if m is None:
            return None
        return m['entry_any'] if target is None else m['entry_reads'].get(target, 0)

    def ret_mask(self):
        m = self.ctx.model
        return None if m is None else m['ret_need'].get(self.f.start, 0)

    def summary(self):
        """(flags read from the entry state, [(call target or -1, flags read after that call)])."""
        calls = [(r.ctarget if r.ctarget is not None else -1, r.needbits) for r in self.recs if r.is_call]
        return self.recs[0].needbits, calls

    def exit_seq(self, mid, extra=0, bmask=None, at_self=True):
        """Exit code: flags into c->rflags, dirty registers written back. mid: the runtime continues inside
        guest code; at_self: right at this instruction (it re-executes under FEX), so only the flags live
        there are needed (backward liveness, resolved in analyse_flags); otherwise (unknown target) all."""
        m = STATUS if mid else (self.exitmask if bmask is None else bmask)
        self.r.uses |= m
        self.r.exits.append(extra)
        if mid and at_self == 'succ':   # switch default: the flags live at the table's targets
            return [ExitPH(self.r, m, 'succ'), SyncOutPH(self.r, extra)]
        if mid and at_self:
            return [ExitPH(self.r, m, 'self'), SyncOutPH(self.r, extra)]
        if mid and self.ctx.summary:
            # an exit into unknown code (indirect tail jump, non-local jump): ABI code there does not read
            # flags a caller left; such exits do not make callers or callees materialize flags
            return [ExitPH(self.r, 0), SyncOutPH(self.r, extra)]
        self.r.buses |= m
        return [ExitPH(self.r, m), SyncOutPH(self.r, extra)]

    def escape(self, addr_c, reason=None):
        """Leave to the runtime at guest address addr_c (C expr)."""
        self.emit(*self.exit_seq(True), f'c->rip = {addr_c}; b4s_recomp_escape(c, {addr_c}); return;')

    def tail(self, target):
        """Continue at image offset `target` outside this function (tail jump / fall-off)."""
        self.info['tail_jumps'].append(target)
        self.info.setdefault('tail_sites', []).append((self.r.idx, target))
        self.emit(*self.exit_seq(False, 0, self.call_mask(target)))
        if target in self.ctx.emitted:
            self.emit(f'B4S_TAILCALL(g_{target:x}(c));')
        else:
            self.emit(f'c->rip = {img(target)}; b4s_recomp_call(c, {img(target)}); return;')

    def rsp_switch(self, i, src):
        """rsp gets a value that does not come from this function's own stack (memory, or a register that is
        not rsp/rbp-derived here): a non-local jump (longjmp, unwinder resume, context switch). The C function
        cannot return to an arbitrary frame, so it escapes right after the switch (contract: a return to
        anywhere but the caller goes through b4s_recomp_escape)."""
        if src is not None and src.t == 'r' and src.reg[0] == 'g' and src.reg[1] in self.stack_regs:
            return
        if not self._reaches_exit(i.end):
            return   # rsp is set again (restored) before any ret / indirect jmp / tail jump: a local switch
        from emit_int import BIT
        self.info['nonlocal_rsp'] += 1
        self.emit(' ', *self.exit_seq(True, BIT(RSP), at_self=False),
                  f'c->rip = {img(i.end)}; b4s_recomp_escape(c, {img(i.end)}); return;')
        self.r.term = True

    def _reaches_exit(self, a):
        """Some path from address a reaches ret, an indirect jmp that is not a resolved switch, a tail jump or
        the end of the function before an instruction writes rsp again."""
        f = self.f
        seen = set()
        work = [a]
        while work:
            x = work.pop()
            if x in seen:
                continue
            seen.add(x)
            j = f.insns.get(x)
            if j is None:
                if x in f.falloff:
                    return True
                continue
            if j.m == 'leave' or (j.ops and j.ops[0].t == 'r' and j.ops[0].reg[0] == 'g' and j.ops[0].reg[1] == RSP
                                  and j.m not in ('push', 'cmp', 'test', 'bt')):
                continue   # rsp replaced again on this path
            if j.kind == 'ret' or (j.kind == 'jmpi' and j.a not in f.switch):
                return True
            if j.kind in ('jmp', 'jcc') and j.target is not None and not self.in_func(j.target):
                return True
            work.extend(f.successors(j))
        return False

    def goto(self, target):
        """Branch to an in-function address."""
        rec = self.by_addr.get(target)
        if rec is None:
            raise Unsupported('branch target not decoded')
        rec.label = True
        return f'{{ goto L_{target:x}; }}'

    def in_func(self, a):
        return self.f.start <= a < self.f.end

    # -- driver ----------------------------------------------------------------------------------------
    def build(self):
        f = self.f
        entry = Rec(0, f.start)
        self.recs.append(entry)
        for a in f.order:
            rec = Rec(len(self.recs), a, f.insns[a])
            self.recs.append(rec)
            self.by_addr[a] = rec
        for a in sorted(f.bad | f.falloff):
            if a in self.by_addr:
                continue
            rec = Rec(len(self.recs), a)
            rec.text = 'undecodable' if a in f.bad else 'falls off the function'
            self.recs.append(rec)
            self.by_addr[a] = rec
        # entry
        self.r = entry
        entry.parts.append(self.produce('ctx', 64, {'r': 'c->rflags'}))
        first = self.by_addr.get(f.start)
        entry.succ = [first.idx] if first else []
        for rec in self.recs[1:]:
            self.r = rec
            if rec.insn is None:
                rec.term = True
                if rec.a in f.bad:
                    rec.guses = STATUS
                    rec.esc = 'undecodable'
                    self.info['escapes'] += 1
                    self.info['escape_insns'].append('(undecodable)')
                    self.escape(img(rec.a))
                else:
                    self.tail(rec.a)
                continue
            self.lift_insn(rec)
        for rec in self.recs[1:]:
            if rec.insn is None or rec.term:
                continue
            i = rec.insn
            succ = [s for s in self.f.successors(i)]
            if i.kind == 'jcc' and not self.in_func(i.target):
                succ = [i.end]
            if i.kind in ('jmp', 'jmpi') and i.a not in self.f.switch:
                succ = [s for s in succ if self.in_func(s)] if i.kind == 'jmp' else []
            rec.succ = [self.by_addr[s].idx for s in succ if s in self.by_addr]
            if i.kind in ('op', 'jcc') or (i.kind in ('call', 'calli') and i.a not in self.f.noret):
                rec.falls = i.end
        self.analyse_flags()
        self.analyse_regs()
        return self.assemble()

    def lift_insn(self, rec):
        i = rec.insn
        save = (len(self.info['tail_jumps']), len(self.info['calls_direct']), self.info['calls_indirect'],
                self.info['calls_import'], self.info['jmp_indirect'])
        try:
            fn = HANDLERS.get(i.m)
            if fn is None and emit_x87.opcode(i) is not None:
                fn = emit_x87.handle
            if fn is None:
                raise Unsupported(i.m)
            if i.rep and i.m not in REP_OK:
                raise Unsupported(f'rep {i.m}')
            if i.lock and i.m not in LOCK_OK:
                raise Unsupported(f'lock {i.m}')
            fn(self, i)
        except Unsupported as e:
            rec.parts = []
            rec.reads = rec.writes = rec.kills = rec.uses = rec.defs = rec.maybe = 0
            rec.pkind = None
            rec.exits = []
            rec.reads_cond = []
            rec.is_call = False
            del self.info['tail_jumps'][save[0]:]
            del self.info['calls_direct'][save[1]:]
            self.info['calls_indirect'], self.info['calls_import'], self.info['jmp_indirect'] = save[2:]
            rec.term = True
            rec.guses = STATUS   # unknown semantics: everything may be read
            rec.esc = str(e) or i.m
            self.info['escapes'] += 1
            self.info['escape_insns'].append(i.m if str(e) in (i.m, '') else f'{i.m}: {e}')
            self.escape(img(i.a))

    # -- flags analysis --------------------------------------------------------------------------------
    def flag_liveness(self):
        """Backward liveness of the six status flags over the function: exits at an instruction itself
        then only materialize what the guest code from there can read."""
        recs = self.recs
        live = [0] * len(recs)
        changed = True
        while changed:
            changed = False
            for r in reversed(recs):
                out = 0
                for s in r.succ:
                    out |= live[s]
                v = r.guses | r.buses | (out & ~r.defs)
                if v != live[r.idx]:
                    live[r.idx] = v
                    changed = True
        for r in recs:
            r.flive = live[r.idx]
            for p in r.parts:
                if isinstance(p, ExitPH) and p.arg2 == 'self':
                    p.arg = STATUS & r.flive
                elif isinstance(p, ExitPH) and p.arg2 == 'succ':
                    out = 0
                    for s in r.succ:
                        out |= live[s]
                    p.arg = STATUS & out

    def analyse_flags(self):
        self.flag_liveness()
        recs = self.recs
        n = len(recs)
        preds = [[] for _ in range(n)]
        for r in recs:
            for s in r.succ:
                preds[s].append(r.idx)
        IN = [None] * n
        OUT = [None] * n
        zero = (0,) * 6
        IN[0] = zero
        work = [0]
        inwork = [False] * n
        inwork[0] = True
        # reverse post-order-ish: process by index (address order) using a worklist
        import heapq
        heap = [0]
        while heap:
            k = heapq.heappop(heap)
            inwork[k] = False
            r = recs[k]
            if k == 0:
                st = zero
            else:
                st = None
                for p in preds[k]:
                    o = OUT[p]
                    if o is None:
                        continue
                    st = o if st is None else tuple(x | y for x, y in zip(st, o))
                if st is None:
                    continue
            IN[k] = st
            out = st
            if r.defs or r.maybe:
                bit = 1 << k
                out = tuple((bit if (r.defs & f) else (s | bit) if (r.maybe & f) else s)
                            for s, f in zip(st, FLAGS))
            if out != OUT[k]:
                OUT[k] = out
                for s in r.succ:
                    if not inwork[s]:
                        inwork[s] = True
                        heapq.heappush(heap, s)
        for r in recs:
            r.IN = IN[r.idx] or (1,) * 6   # unreachable (only after an escape): flags from the entry (ctx)
        # decide, per reader, how each flag is obtained
        for r in recs:
            if not r.uses:
                continue
            for ph in r.reads_cond:
                if isinstance(ph, CondPH):
                    fl = CC_USES[ph.arg]
                    sets = {r.IN[FLAGS.index(f)] for f in FLAGS if fl & f}
                    if len(sets) == 1:
                        s = sets.pop()
                        if s and s & (s - 1) == 0:
                            p = recs[s.bit_length() - 1]
                            if p.pkind in NICE and not p.maybe and \
                                    cc_nice(p.pkind, ph.arg, _tnames(p), p.pw) is not None:
                                p.needtemps = True
                                ph.arg2 = p
                                continue
                    self._need_bits(r, fl)
                else:
                    self._need_bits(r, ph.arg)
            for e in r.parts:
                if isinstance(e, ExitPH):
                    for f in FLAGS:
                        if e.arg & f:
                            s = r.IN[FLAGS.index(f)]
                            if not self._all_ctx(s):
                                self._need_bits(r, f)

    def _all_ctx(self, s):
        while s:
            low = s & -s
            if self.recs[low.bit_length() - 1].pkind not in IN_CTX:
                return False
            s ^= low
        return True

    def _need_bits(self, r, fl):
        for f in FLAGS:
            if fl & f:
                s = r.IN[FLAGS.index(f)]
                while s:
                    low = s & -s
                    self.recs[low.bit_length() - 1].needbits |= f
                    s ^= low

    # -- register analysis -----------------------------------------------------------------------------
    def analyse_regs(self):
        recs = self.recs
        n = len(recs)
        preds = [[] for _ in range(n)]
        for r in recs:
            for s in r.succ:
                preds[s].append(r.idx)
        # dirty (forward, may)
        dirty_out = [0] * n
        dirty_in = [0] * n
        changed = True
        order = list(range(n))
        while changed:
            changed = False
            for k in order:
                r = recs[k]
                d = 0
                for p in preds[k]:
                    d |= dirty_out[p]
                dirty_in[k] = d
                o = 0 if r.is_call else (d | r.writes)
                if o != dirty_out[k]:
                    dirty_out[k] = o
                    changed = True
        # liveness (backward)
        live_in = [0] * n
        live_out = [0] * n
        changed = True
        rorder = order[::-1]
        while changed:
            changed = False
            for k in rorder:
                r = recs[k]
                lo = 0
                for s in r.succ:
                    lo |= live_in[s]
                live_out[k] = lo
                li = r.reads
                for extra in r.exits:
                    li |= dirty_in[k] | extra
                if not r.is_call:
                    li |= lo & ~r.kills
                if li != live_in[k]:
                    live_in[k] = li
                    changed = True
        for r in recs:
            r.dirty_in = dirty_in[r.idx]
            r.live_out = live_out[r.idx]
            r.live_in = live_in[r.idx]

    # -- resolution and assembly -----------------------------------------------------------------------
    def flag_expr(self, r, f):
        return NAME[f]

    def resolve(self, p):
        r = p.rec
        if isinstance(p, CondPH):   # always exactly one pair of outer parentheses
            if p.arg2 is not None:
                q = p.arg2
                return paren1(cc_nice(q.pkind, p.arg, _tnames(q), q.pw))
            return paren1(cc_generic(p.arg, lambda f: NAME[f]))
        if isinstance(p, FlagPH):
            return NAME[p.arg]
        if isinstance(p, ProdPH):
            if not r.needbits and not r.needtemps:
                return ''
            out = []
            t = r.ptemps
            for f in FLAGS:
                if r.needbits & f:
                    out.append(f'{NAME[f]} = {formula(r.pkind, f, t, r.pw)};')
            if r.needtemps:
                for nm in NICE[r.pkind]:
                    out.append(f'f{r.idx}{nm} = {t[nm]};')
            body = ' '.join(out)
            if r.pprelude:
                return f'{{ {r.pprelude} {body} }}'
            return body
        if isinstance(p, ExitPH):
            fl = []
            m = 0
            for f in FLAGS:
                if p.arg & f:
                    s = r.IN[FLAGS.index(f)]
                    if self._all_ctx(s):
                        continue
                    m |= f
                    fl.append(f'((uint64_t){NAME[f]} << {BITPOS[f]})' if BITPOS[f] else f'(uint64_t){NAME[f]}')
            if not m:
                return ''
            return f'c->rflags = (c->rflags & ~{m:#x}ull) | {" | ".join(fl)};'
        if isinstance(p, SyncOutPH):
            m = r.dirty_in | p.arg
            return _sync_out(m)
        if isinstance(p, SyncInPH):
            return _sync_in(r.live_out)
        raise TypeError(p)

    def assemble(self):
        f = self.f
        recs = self.recs
        used = 0
        for r in recs:
            used |= r.reads | r.writes | r.live_in
        bits_used = 0
        temps = []
        for r in recs:
            bits_used |= r.needbits
            if r.needtemps:
                ty = 'double' if r.pkind == 'fcmp' else 'uint64_t'
                temps.append((ty, [f'f{r.idx}{nm}' for nm in NICE[r.pkind]]))
        attr = [] if not self.ctx.hot else ['B4S_HOT' if f.start in self.ctx.hot else 'B4S_COLD']
        lines = attr + [f'void {self.name}(B4SRecompCtx *c)', '{']
        g = [GN[k] for k in range(16) if used >> k & 1]
        if g:
            lines.append('    uint64_t ' + ', '.join(g) + ';')
        v = [f'x{k}' for k in range(16) if used >> (VBIT + k) & 1]
        if v:
            lines.append('    B4SVec ' + ', '.join(v) + ';')
        fb = [f'{NAME[fl]} = 0' for fl in FLAGS if bits_used & fl]
        if fb:
            lines.append('    uint8_t ' + ', '.join(fb) + ';')
        for ty, names in temps:
            lines.append(f'    {ty} ' + ', '.join(f'{nm} = 0' for nm in names) + ';')
        li = recs[0].live_out
        load = _sync_in(li)
        if load:
            lines.append('    ' + load)
        # body in address order; synthetic nodes are in the order too
        body_recs = sorted(recs[1:], key=lambda r: r.a)
        entry_code = self._parts(recs[0])
        if entry_code:
            lines.append('    ' + entry_code)
        if body_recs and body_recs[0].a != f.start:
            first = self.by_addr.get(f.start)
            if first:
                first.label = True
                lines.append(f'    goto L_{f.start:x};')
        # fall-through gaps need labels
        for k, r in enumerate(body_recs):
            if r.falls is not None:
                nxt = body_recs[k + 1].a if k + 1 < len(body_recs) else None
                if nxt != r.falls:
                    t = self.by_addr.get(r.falls)
                    if t is not None:
                        t.label = True
        for k, r in enumerate(body_recs):
            if r.label:
                lines.append(f'L_{r.a:x}:;')
            code = self._parts(r)
            text = r.text.replace('*/', '* /')
            lines.append(f'    /* {r.a:x}: {text} */ {code}' if code else f'    /* {r.a:x}: {text} */')
            if r.falls is not None:
                nxt = body_recs[k + 1].a if k + 1 < len(body_recs) else None
                if nxt != r.falls:
                    if r.falls in self.by_addr:
                        lines.append(f'    goto L_{r.falls:x};')
                    else:  # cannot happen: fall-through targets always get a node
                        lines.append(f'    b4s_recomp_escape(c, {img(r.falls)}); return;')
        lines.append('}')
        text = '\n'.join(lines) + '\n'
        if 'b4s_recomp_escape(c, ' in text:
            # contract ABI 3: every escape tells the runtime the function's entry rsp (its return address is
            # at [escape_rsp]), so FEX finishes just this function; captured before anything changes rsp
            text = text.replace('{\n', '{\n    const uint64_t b4s_entry_rsp = c->gpr[4];\n', 1)
            text = text.replace('b4s_recomp_escape(c, ', 'c->escape_rsp = b4s_entry_rsp; b4s_recomp_escape(c, ')
        return text

    def _parts(self, r):
        out = []
        for p in r.parts:
            if isinstance(p, str):
                out.append(p)
            else:
                s = self.resolve(p)
                if s:
                    out.append(s)
        return ' '.join(x for x in out if x)


def _copy_op(op):
    from decode import Op
    o = Op()
    for k in Op.__slots__:
        setattr(o, k, getattr(op, k))
    return o


def _stack_regs(f, rbp_frame):
    """GPRs that only ever hold values derived from this function's own rsp (mov r, rsp / lea r, [rsp+x],
    also through rbp in a frame-pointer function): restoring rsp from them is a local stack adjustment."""
    derived = {RSP} | ({RBP} if rbp_frame else set())
    defs = {}
    for i in f.insns.values():
        if i.ops and i.ops[0].t == 'r' and i.ops[0].reg[0] == 'g' and i.m not in ('cmp', 'test', 'push', 'bt') \
                and i.ops[0].reg[1] not in (RSP,):
            defs.setdefault(i.ops[0].reg[1], []).append(i)
    changed = True
    cand = set(defs)
    while changed:
        changed = False
        for r in list(cand):
            ok = True
            for i in defs[r]:
                src = i.ops[1] if len(i.ops) > 1 else None
                if i.m == 'mov' and src is not None and src.t == 'r' and src.reg[0] == 'g' and src.reg[2] == 64 \
                        and src.reg[1] in derived | cand:
                    continue
                if i.m == 'lea' and src is not None and src.t == 'm' and src.base and src.base[0] == 'g' \
                        and src.base[1] in derived | cand:
                    continue
                if i.m in ('add', 'sub', 'and') and i.ops[0].reg[2] == 64:
                    continue   # r = r op x: still derived from the stack (alloca: size, alignment)
                if r == RBP and i.m == 'pop':
                    continue
                ok = False
                break
            if not ok:
                cand.discard(r)
                changed = True
    return frozenset(derived | cand)


def _rbp_frame(f):
    """push rbp; mov rbp, rsp at the entry and rbp otherwise only restored (pop rbp / leave)."""
    order = f.order
    if len(order) < 2:
        return False
    a, b = f.insns[order[0]], f.insns[order[1]]
    if a.m != 'push' or not a.ops or a.ops[0].t != 'r' or a.ops[0].reg[:3] != ('g', RBP, 64):
        return False
    if b.m != 'mov' or b.ops[0].t != 'r' or b.ops[0].reg[:3] != ('g', RBP, 64) or b.ops[1].t != 'r' or \
            b.ops[1].reg[:3] != ('g', RSP, 64):
        return False
    for addr in order[2:]:
        i = f.insns[addr]
        if i.m in ('leave',):
            continue
        if i.m == 'pop' and i.ops and i.ops[0].t == 'r' and i.ops[0].reg[:2] == ('g', RBP):
            continue
        for k, o in enumerate(i.ops):
            if o.t == 'r' and o.reg[0] == 'g' and o.reg[1] == RBP and i.m not in ('cmp', 'test', 'push', 'bt') \
                    and (k == 0 or i.m in ('xchg', 'xadd', 'cmpxchg')):
                return False
    return True


def _tnames(p):
    """Temp names of producer p for its nice readers."""
    return {nm: f'f{p.idx}{nm}' for nm in NICE[p.pkind]}


def _sync_out(m):
    out = []
    for k in range(16):
        if m >> k & 1:
            out.append(f'c->gpr[{k}] = {GN[k]};')
    for k in range(16):
        if m >> (VBIT + k) & 1:
            out.append(f'c->ymm[{k}] = x{k};')
    return ' '.join(out)


def _sync_in(m):
    out = []
    for k in range(16):
        if m >> k & 1:
            out.append(f'{GN[k]} = c->gpr[{k}];')
    for k in range(16):
        if m >> (VBIT + k) & 1:
            out.append(f'x{k} = c->ymm[{k}];')
    return ' '.join(out)


HANDLERS = {}
REP_OK = set()
LOCK_OK = set()


def handler(*names, rep=False, lock=False):
    def deco(fn):
        for n in names:
            HANDLERS[n] = fn
            if rep:
                REP_OK.add(n)
            if lock:
                LOCK_OK.add(n)
        return fn
    return deco


import emit_int  # noqa: E402,F401  (registers integer/control-flow handlers)
import emit_vec  # noqa: E402,F401  (registers vector handlers)
import emit_x87  # noqa: E402  (x87, decoded by opcode bytes)
