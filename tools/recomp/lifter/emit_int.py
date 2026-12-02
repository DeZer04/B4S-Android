"""Integer, control-flow, string and flag instruction handlers (registered into emit.HANDLERS)."""
from emit import (RAX, RBX, RCX, RDX, RSI, RDI, RSP, RBP, GN, SyncInPH, Unsupported, handler, img, lit)
from flags import AF, CF, OF, PF, SF, STATUS, STYPE, UTYPE, ZF, mask, trunc
import decode

BIT = lambda k: 1 << k  # noqa: E731


def use(L, idx, read=True, write=False, kill=False):
    b = 1 << idx
    if read:
        L.r.reads |= b
    if write:
        L.r.writes |= b
    if kill:
        L.r.kills |= b


def cond_write(L, op):
    """The write to `op` (a register) only happens on some paths: not a kill, and the old value is read."""
    if op.t == 'r' and op.reg[0] == 'g':
        b = 1 << op.reg[1]
        L.r.kills &= ~b
        L.r.reads |= b


def gpr_op(op):
    return op.t == 'r' and op.reg[0] == 'g'


SEGMENT_SELECTORS = {'cs': 'B4S_SEL_CS', 'ss': 'B4S_SEL_SS', 'ds': 'B4S_SEL_DS', 'es': 'B4S_SEL_ES',
                     'fs': 'B4S_SEL_FS', 'gs': 'B4S_SEL_GS'}


def check_int_ops(i):
    for o in (i if isinstance(i, list) else i.ops):
        if o.t == 'r' and o.reg[0] != 'g':
            raise Unsupported(f'register {o.reg[1]}')
        if o.t == '?':
            raise Unsupported('operand')


def push_code(L, val, nbytes=8):
    use(L, RSP, True, True, True)
    L.info['writes_stack'] = True
    return f'rsp -= {nbytes}; B4S_STS({UTYPE[nbytes * 8]}, rsp, {val});'


def ptr(T, ea):
    return f'B4S_PTR({T}, {ea})'


# -- moves ------------------------------------------------------------------------------------------------
@handler('mov', 'movabs')
def h_mov(L, i):
    d, s = i.ops
    if s.t == 'r' and s.reg[0] is None and s.reg[1] in SEGMENT_SELECTORS:
        # mov r/m, sreg: the selector the runtime's FEX thread holds (b4s_x86_ops.h B4S_SEL_*)
        if d.t == 'm':
            L.info['writes_mem'] = True
            L.emit(f'b4s_stu16({L.ea(d)}, {SEGMENT_SELECTORS[s.reg[1]]});')
            return
        check_int_ops(i.ops[:1])
        L.emit(L.wr(d, f'(uint64_t){SEGMENT_SELECTORS[s.reg[1]]}', d.size * 8))
        return
    check_int_ops(i)
    w = d.size * 8
    L.emit(L.wr(d, L.rd(s, w)))
    if d.t == 'r' and d.reg[1] == RSP and w == 64:
        L.rsp_switch(i, s)


@handler('movzx')
def h_movzx(L, i):
    check_int_ops(i)
    d, s = i.ops
    L.emit(L.wr(d, L.rd(s)))


@handler('movsx', 'movsxd')
def h_movsx(L, i):
    check_int_ops(i)
    d, s = i.ops
    sw = s.size * 8
    L.emit(L.wr(d, f'(uint64_t)(int64_t)({STYPE[sw]}){L.rd(s)}'))


@handler('lea')
def h_lea(L, i):
    check_int_ops(i)
    d, s = i.ops
    w = d.size * 8
    L.emit(L.wr(d, trunc(w, L.ea(s))))
    if d.t == 'r' and d.reg[1] == RSP and (s.base is None or s.base[0] != 'g' or s.base[1] not in L.stack_regs):
        L.rsp_switch(i, None)


@handler('xchg', lock=True)   # xchg with memory is atomic with or without the (redundant) lock prefix
def h_xchg(L, i):
    check_int_ops(i)
    d, s = i.ops
    w = d.size * 8
    if d.t == 'r' and s.t == 'r':
        L.emit(f'{{ uint64_t a = {L.rd(d)}, b = {L.rd(s)}; {L.wr(d, "b")} {L.wr(s, "a")} }}')
        return
    m, r = (d, s) if d.t == 'm' else (s, d)
    T = UTYPE[w]
    L.info['writes_mem'] = True
    L.emit(f'{{ uint64_t ea = {L.ea(m)}; uint64_t a = __atomic_exchange_n({ptr(T, "ea")}, ({T}){L.rd(r)}, '
           f'__ATOMIC_SEQ_CST); {L.wr(r, "a")} }}')


@handler('push')
def h_push(L, i):
    check_int_ops(i)
    s = i.ops[0]
    n = 2 if i.opsz16 and s.t != 'i' and s.size == 2 else 8
    if s.t == 'i':
        v = lit(s.imm, 64)
    else:
        v = L.rd(s, n * 8)
    L.emit(f'{{ uint64_t v = {v}; {push_code(L, "v", n)} }}')


@handler('pop')
def h_pop(L, i):
    check_int_ops(i)
    d = i.ops[0]
    n = d.size
    if n not in (2, 8):
        raise Unsupported('pop size')
    use(L, RSP, True, True, True)
    L.emit(f'{{ uint64_t v = B4S_LDS({UTYPE[n * 8]}, rsp); rsp += {n}; {L.wr(d, "v")} }}')
    if d.t == 'r' and d.reg[1] == RSP:
        L.rsp_switch(i, None)   # pop rsp


@handler('leave')
def h_leave(L, i):
    use(L, RBP, True, True, True)
    use(L, RSP, True, True, True)
    L.emit('rsp = rbp; rbp = B4S_LDS(uint64_t, rsp); rsp += 8;')


CCS = ['o', 'no', 'b', 'ae', 'e', 'ne', 'be', 'a', 's', 'ns', 'p', 'np', 'l', 'ge', 'le', 'g']


def h_cmov(L, i):
    check_int_ops(i)
    d, s = i.ops
    w = d.size * 8
    cc = i.m[4:]
    L.emit(f'{{ uint64_t s = {L.rd(s, w)}, o = {L.rd(d, w)}; uint64_t v = ', L.cond(cc), f' ? s : o; '
           f'{L.wr(d, "v")} }}')


def h_set(L, i):
    check_int_ops(i)
    d = i.ops[0]
    cc = i.m[3:]
    L.emit('{ uint64_t v = ', L.cond(cc), f'; {L.wr(d, "v", 8)} }}')


for _cc in CCS:
    handler('cmov' + _cc)(h_cmov)
    handler('set' + _cc)(h_set)


@handler('cbw', 'cwde', 'cdqe')
def h_cbw(L, i):
    w = {'cbw': 16, 'cwde': 32, 'cdqe': 64}[i.m]
    L.emit(L.gw(RAX, w, f'(uint64_t)(int64_t)({STYPE[w // 2]}){L.gr(RAX, w // 2)}'))


@handler('cwd', 'cdq', 'cqo')
def h_cwd(L, i):
    w = {'cwd': 16, 'cdq': 32, 'cqo': 64}[i.m]
    L.emit(L.gw(RDX, w, f'(uint64_t)((int64_t)({STYPE[w]}){L.gr(RAX, w)} >> {w - 1})'))


@handler('bswap')
def h_bswap(L, i):
    check_int_ops(i)
    d = i.ops[0]
    w = d.size * 8
    if w == 32:
        L.emit(L.wr(d, f'__builtin_bswap32({L.rd(d)})'))
    elif w == 64:
        L.emit(L.wr(d, f'__builtin_bswap64({L.rd(d)})'))
    else:
        raise Unsupported('bswap16')


@handler('movbe')
def h_movbe(L, i):
    check_int_ops(i)
    d, s = i.ops
    w = d.size * 8
    sw = {16: '__builtin_bswap16', 32: '__builtin_bswap32', 64: '__builtin_bswap64'}[w]
    L.emit(L.wr(d, f'{sw}({L.rd(s, w)})'))


@handler('nop', 'pause', 'prefetcht0', 'prefetcht1', 'prefetcht2', 'prefetchnta', 'prefetchw', 'prefetch',
         'endbr64')
def h_nop(L, i):
    pass


@handler('mfence', 'lfence', 'sfence')
def h_fence(L, i):
    L.emit('__atomic_thread_fence(__ATOMIC_SEQ_CST);')


# -- ALU --------------------------------------------------------------------------------------------------
ATOMIC_FN = {'add': '__atomic_fetch_add', 'sub': '__atomic_fetch_sub', 'and': '__atomic_fetch_and',
             'or': '__atomic_fetch_or', 'xor': '__atomic_fetch_xor'}


@handler('add', 'sub', 'and', 'or', 'xor', 'adc', 'sbb', lock=True)
def h_alu(L, i):
    check_int_ops(i)
    d, s = i.ops
    w = d.size * 8
    m = i.m
    T = UTYPE[w]
    kind = {'add': 'add', 'adc': 'adc', 'sub': 'sub', 'sbb': 'sbb'}.get(m, 'logic')
    temps = {'a': 'a', 'b': 'b', 'r': 'r', 'c': 'cin'}
    if i.lock:
        if d.t != 'm' or m in ('adc', 'sbb'):
            raise Unsupported(f'lock {m}')
        L.info['writes_mem'] = True
        L.info['mem_rmw_lock'] += 1
        op = {'add': '+', 'sub': '-', 'and': '&', 'or': '|', 'xor': '^'}[m]
        temps['r'] = trunc(w, f'a {op} b')
        L.emit(f'{{ uint64_t ea = {L.ea(d)}; uint64_t b = {L.rd(s, w)}; '
               f'uint64_t a = {ATOMIC_FN[m]}({ptr(T, "ea")}, ({T})b, __ATOMIC_SEQ_CST); (void)a; ',
               L.produce(kind, w, temps), ' }')
        return
    decl, ea = L.mem_ea(d)
    if m in ('xor', 'sub', 'sbb') and d.t == 'r' and s.t == 'r' and d.reg == s.reg:
        a = b = '0'   # zeroing idiom: the result does not depend on the register (flags included)
    else:
        a = L.rd(d, w, ea)
        b = L.rd(s, w)
    parts = [f'{{ {decl}uint64_t a = {a}, b = {b}; ']
    if m == 'adc':
        parts += ['uint64_t cin = ', L.flag(CF), f'; uint64_t r = {trunc(w, "a + b + cin")}; ']
    elif m == 'sbb':
        parts += ['uint64_t cin = ', L.flag(CF), f'; uint64_t r = {trunc(w, "a - b - cin")}; ']
    else:
        op = {'add': '+', 'sub': '-', 'and': '&', 'or': '|', 'xor': '^'}[m]
        parts.append(f'uint64_t r = {trunc(w, f"a {op} b")}; ')
    parts.append(L.wr(d, 'r', w, ea) + ' ')
    parts.append(L.produce(kind, w, temps))
    parts.append(' }')
    L.emit(*parts)


@handler('cmp', 'test')
def h_cmp(L, i):
    check_int_ops(i)
    d, s = i.ops
    w = d.size * 8
    a = L.rd(d, w)
    b = L.rd(s, w)
    pre = f'uint64_t a = {a}, b = {b};'
    if i.m == 'cmp':
        L.emit(L.produce('sub', w, {'a': 'a', 'b': 'b', 'r': trunc(w, 'a - b')}, prelude=pre))
    else:
        L.emit(L.produce('logic', w, {'r': '(a & b)'}, prelude=pre))


@handler('inc', 'dec', 'neg', 'not', lock=True)
def h_unary(L, i):
    check_int_ops(i)
    d = i.ops[0]
    w = d.size * 8
    m = i.m
    T = UTYPE[w]
    if i.lock:
        if d.t != 'm' or m not in ('inc', 'dec'):
            raise Unsupported(f'lock {m}')
        L.info['writes_mem'] = True
        L.info['mem_rmw_lock'] += 1
        fn = '__atomic_fetch_add' if m == 'inc' else '__atomic_fetch_sub'
        op = '+' if m == 'inc' else '-'
        L.emit(f'{{ uint64_t ea = {L.ea(d)}; uint64_t a = {fn}({ptr(T, "ea")}, ({T})1, __ATOMIC_SEQ_CST); (void)a; ',
               L.produce(m, w, {'a': 'a', 'r': trunc(w, f'a {op} 1')}, defs=STATUS & ~CF), ' }')
        return
    decl, ea = L.mem_ea(d)
    a = L.rd(d, w, ea)
    expr = {'inc': 'a + 1', 'dec': 'a - 1', 'neg': '0 - a', 'not': '~a'}[m]
    parts = [f'{{ {decl}uint64_t a = {a}; uint64_t r = {trunc(w, expr)}; {L.wr(d, "r", w, ea)} ']
    if m == 'inc' or m == 'dec':
        parts.append(L.produce(m, w, {'a': 'a', 'r': 'r'}, defs=STATUS & ~CF))
    elif m == 'neg':
        parts.append(L.produce('neg', w, {'a': 'a', 'r': 'r'}))
    parts.append(' }')
    L.emit(*parts)


# -- multiply / divide -------------------------------------------------------------------------------------
@handler('mul', 'imul')
def h_mul(L, i):
    check_int_ops(i)
    ops = i.ops
    signed = i.m == 'imul'
    if len(ops) == 1:
        s = ops[0]
        w = s.size * 8
        b = L.rd(s, w)
        if not signed:
            if w == 64:
                code = (f'uint64_t b = {b}; unsigned __int128 p = (unsigned __int128){L.gr(RAX)} * b; '
                        f'uint64_t hi = (uint64_t)(p >> 64); {L.gw(RAX, 64, "(uint64_t)p")} {L.gw(RDX, 64, "hi")} '
                        '')
                h = '(hi != 0)'
            elif w == 8:
                code = (f'uint64_t b = {b}; uint64_t p = (uint64_t){L.gr(RAX, 8)} * b; {L.gw(RAX, 16, "p")} '
                        '')
                h = '((p >> 8) != 0)'
            else:
                code = (f'uint64_t b = {b}; uint64_t p = (uint64_t){L.gr(RAX, w)} * b; {L.gw(RAX, w, "p")} '
                        f'{L.gw(RDX, w, f"p >> {w}")}')
                h = f'((p >> {w}) != 0)'
        else:
            S = STYPE[w]
            if w == 64:
                code = (f'uint64_t b = {b}; __int128 p = (__int128)(int64_t){L.gr(RAX)} * (int64_t)b; '
                        f'{L.gw(RAX, 64, "(uint64_t)p")} {L.gw(RDX, 64, "(uint64_t)((unsigned __int128)p >> 64)")} '
                        '')
                h = '(p != (int64_t)p)'
            elif w == 8:
                code = (f'uint64_t b = {b}; int64_t p = (int64_t)(int8_t){L.gr(RAX, 8)} * (int8_t)b; '
                        f'{L.gw(RAX, 16, "(uint64_t)p")}')
                h = '(p != (int8_t)p)'
            else:
                code = (f'uint64_t b = {b}; int64_t p = (int64_t)({S}){L.gr(RAX, w)} * ({S})b; '
                        f'{L.gw(RAX, w, "(uint64_t)p")} {L.gw(RDX, w, f"(uint64_t)p >> {w}")}')
                h = f'(p != ({S})p)'
        lo = 'p' if w < 64 or not signed else '(uint64_t)p'
        if w == 64 and not signed:
            lo = '(uint64_t)p'
        L.emit(f'{{ {code} ', L.produce('direct', w, _mul_flags(h, lo, w)), ' }')
        return
    d = ops[0]
    w = d.size * 8
    if len(ops) == 2:
        a, b = L.rd(d, w), L.rd(ops[1], w)
    else:
        a, b = L.rd(ops[1], w), L.rd(ops[2], w)
    S = STYPE[w]
    if w == 64:
        code = (f'uint64_t a = {a}, b = {b}; __int128 p = (__int128)(int64_t)a * (int64_t)b; '
                f'{L.wr(d, "(uint64_t)p")}')
        h = '(p != (int64_t)p)'
    else:
        code = (f'uint64_t a = {a}, b = {b}; int64_t p = (int64_t)({S})a * ({S})b; '
                f'{L.wr(d, "(uint64_t)p")}')
        h = f'(p != ({S})p)'
    L.emit(f'{{ {code} ', L.produce('direct', w, _mul_flags(h, '(uint64_t)p', w)), ' }')


def _mul_flags(h, lo, w):
    """CF = OF = h; SF and PF from the low w bits of the product, ZF = AF = 0 (what the test host does)."""
    return {'cf': h, 'of': h, 'sf': f'(((uint64_t)({lo}) >> {w - 1}) & 1)', 'pf': f'b4s_pf((uint64_t)({lo}))'}


@handler('div', 'idiv')
def h_div(L, i):
    check_int_ops(i)
    s = i.ops[0]
    w = s.size * 8
    sg = 'i' if i.m == 'idiv' else 'u'
    b = L.rd(s, w)
    if w == 8:
        call = f'b4s_div{sg}8({L.gr(RAX, 16)}, b, &q, &rm)'
        wr = f'{L.gw(RAX, 8, "q")} {L.gw(RAX, 8, "rm", hi=True)}'
    else:
        call = f'b4s_div{sg}{w}({L.gr(RDX, w)}, {L.gr(RAX, w)}, b, &q, &rm)'
        wr = f'{L.gw(RAX, w, "q")} {L.gw(RDX, w, "rm")}'
    L.emit(f'{{ uint64_t b = {b}, q, rm; if (!{call}) {{ ', *L.exit_seq(True),
           f'c->rip = {img(i.a)}; b4s_recomp_escape(c, {img(i.a)}); return; }} {wr} }}')


# -- shifts and rotates ------------------------------------------------------------------------------------
def count_of(L, i, cm):
    """(constant count or None, C expr of the masked count)."""
    if len(i.ops) < 2:
        return 1, '1'
    c = i.ops[-1]
    if c.t == 'i':
        v = c.imm & cm
        return v, str(v)
    if gpr_op(c) and c.reg[1] == RCX:
        return None, f'({L.gr(RCX, 8)} & {cm})'
    raise Unsupported('shift count')


@handler('shl', 'sal', 'shr', 'sar')
def h_shift(L, i):
    check_int_ops(i)
    d = i.ops[0]
    w = d.size * 8
    cm = 63 if w == 64 else 31
    k, cexpr = count_of(L, i, cm)
    decl, ea = L.mem_ea(d)
    a = L.rd(d, w, ea)
    if k == 0:
        if d.t == 'r' and w == 32:
            L.emit(L.wr(d, a))
        return
    m = 'shl' if i.m == 'sal' else i.m
    S = STYPE[w]
    if m == 'shl':
        r = trunc(w, 'a << n')
        if k is not None:
            cf = f'((a >> {w - k}) & 1)' if k <= w else '0'
        else:
            cf = f'((n <= {w}) ? ((a >> ({w} - n)) & 1) : 0)'
        of = f'(((a >> {w - 1}) ^ (a >> {w - 2})) & 1)'
    elif m == 'shr':
        r = 'a >> n'
        cf = '((a >> (n - 1)) & 1)'
        of = f'((a >> {w - 1}) & 1)'
    else:
        r = trunc(w, f'(uint64_t)((int64_t)({S})a >> n)')
        cf = f'((uint64_t)((int64_t)({S})a >> (n - 1)) & 1)'
        of = '0'
    temps = {'cf': cf, 'of': of, 'zf': '(r == 0)', 'sf': f'((r >> {w - 1}) & 1)', 'pf': 'b4s_pf(r)'}
    head = f'{{ {decl}uint64_t a = {a}, n = {cexpr}; uint64_t r = {r}; '
    if k is not None:
        L.emit(head + L.wr(d, 'r', w, ea) + ' ', L.produce('direct', w, temps), ' }')
    else:
        st = L.wr(d, 'r', w, ea)
        if d.t == 'm':
            st = f'if (n) {st}'
        L.emit(head + st + ' if (n) { ', L.produce('direct', w, temps, defs=0, maybe=STATUS), ' } }')


@handler('rol', 'ror')
def h_rot(L, i):
    check_int_ops(i)
    d = i.ops[0]
    w = d.size * 8
    cm = 63 if w == 64 else 31
    k, cexpr = count_of(L, i, cm)
    decl, ea = L.mem_ea(d)
    a = L.rd(d, w, ea)
    if k == 0:
        if d.t == 'r' and w == 32:
            L.emit(L.wr(d, a))
        return
    fn = 'b4s_rol' if i.m == 'rol' else 'b4s_ror'
    r = f'{fn}(a, n % {w}, {w})'
    # OF as if the count were 1, from the original operand (SDM: undefined for counts > 1; this is what the
    # Intel test host does, and equal to the defined value for count 1)
    if i.m == 'rol':
        temps = {'cf': '(r & 1)', 'of': f'(((a >> {w - 1}) ^ (a >> {w - 2})) & 1)'}
    else:
        temps = {'cf': f'((r >> {w - 1}) & 1)', 'of': f'(((a >> {w - 1}) ^ a) & 1)'}
    head = f'{{ {decl}uint64_t a = {a}, n = {cexpr}; uint64_t r = {r}; '
    if k is not None:
        L.emit(head + L.wr(d, 'r', w, ea) + ' ', L.produce('direct', w, temps, defs=CF | OF), ' }')
    else:
        st = L.wr(d, 'r', w, ea)
        if d.t == 'm':
            st = f'if (n) {st}'
        L.emit(head + st + ' if (n) { ', L.produce('direct', w, temps, defs=0, maybe=CF | OF), ' } }')


@handler('shld', 'shrd')
def h_shld(L, i):
    check_int_ops(i)
    d, s = i.ops[0], i.ops[1]
    w = d.size * 8
    if w == 16:
        return _shld16(L, i, d, s)
    if w not in (32, 64):
        raise Unsupported(f'{i.m} {w}-bit')
    cm = w - 1
    k, cexpr = count_of(L, i, cm)
    decl, ea = L.mem_ea(d)
    a = L.rd(d, w, ea)
    b = L.rd(s, w)
    if k == 0:
        if d.t == 'r' and w == 32:
            L.emit(L.wr(d, a))
        return
    if i.m == 'shld':
        r = trunc(w, f'(a << n) | (b >> ({w} - n))')
        cf = f'((a >> ({w} - n)) & 1)'
    else:
        r = trunc(w, f'(a >> n) | (b << ({w} - n))')
        cf = '((a >> (n - 1)) & 1)'
    of = f'(((a >> {w - 1}) ^ (a >> {w - 2})) & 1)' if i.m == 'shld' else f'(((a >> {w - 1}) ^ b) & 1)'
    temps = {'cf': cf, 'of': of, 'zf': '(r == 0)', 'sf': f'((r >> {w - 1}) & 1)', 'pf': 'b4s_pf(r)'}
    head = f'{{ {decl}uint64_t a = {a}, b = {b}, n = {cexpr}; '
    if k is not None:
        L.emit(head + f'uint64_t r = {r}; ' + L.wr(d, 'r', w, ea) + ' ', L.produce('direct', w, temps), ' }')
    else:
        st = L.wr(d, 'r', w, ea)
        if d.t == 'r' and w == 64:
            cond_write(L, d)
        L.emit(head + f'if (n) {{ uint64_t r = {r}; ' + st + ' ',
               L.produce('direct', w, temps, defs=0, maybe=STATUS), ' }' +
               (f' else {{ {L.wr(d, "a", w, ea)} }}' if d.t == 'r' and w == 32 else '') + ' }')


def _shld16(L, i, d, s):
    """16-bit shld/shrd: count masked to 5 bits; counts above 16 shift op1:op2:op1 (what the Intel test host
    does, the "P6" behaviour); OF as for count 1."""
    k, cexpr = count_of(L, i, 31)
    decl, ea = L.mem_ea(d)
    a = L.rd(d, 16, ea)
    b = L.rd(s, 16)
    if k == 0:
        return
    fn = 'b4s_shld16' if i.m == 'shld' else 'b4s_shrd16'
    of = '(((a >> 15) ^ (a >> 14)) & 1)' if i.m == 'shld' else '(((a >> 15) ^ b) & 1)'
    temps = {'cf': 'cfv', 'of': of, 'zf': '(r == 0)', 'sf': '((r >> 15) & 1)', 'pf': 'b4s_pf(r)'}
    head = f'{{ {decl}uint64_t a = {a}, b = {b}, n = {cexpr}; '
    body = f'unsigned cfv; uint64_t r = {fn}(a, b, (unsigned)n, &cfv); '
    if k is not None:
        L.emit(head + body + L.wr(d, 'r', 16, ea) + ' ', L.produce('direct', 16, temps), ' }')
    else:
        st = L.wr(d, 'r', 16, ea)
        cond_write(L, d)
        L.emit(head + f'if (n) {{ {body}{st} ', L.produce('direct', 16, temps, defs=0, maybe=STATUS), ' } }')


@handler('cmpxchg16b', 'cmpxchg8b', lock=True)
def h_cmpxchg16b(L, i):
    if i.m != 'cmpxchg16b' or not i.ops or i.ops[0].t != 'm':
        raise Unsupported(i.m)
    m = i.ops[0]
    L.info['writes_mem'] = True
    L.info['mem_rmw_lock'] += 1
    lo, hi = L.gr(RAX), L.gr(RDX)
    nlo, nhi = L.gr(RBX), L.gr(RCX)
    wa = L.gw(RAX, 64, 'olo')
    wd = L.gw(RDX, 64, 'ohi')
    cond_write(L, _rax_op(64))
    o = decode.Op()
    o.t, o.reg, o.size = 'r', ('g', RDX, 64, False), 8
    cond_write(L, o)
    L.emit(f'{{ uint64_t ea = {L.ea(m)}; if (!B4S_ALIGNED(ea, 16)) {{ ', *L.exit_seq(True),
           f'c->rip = {img(i.a)}; b4s_recomp_escape(c, {img(i.a)}); return; }} '
           f'uint64_t olo = {lo}, ohi = {hi}; int eq = b4s_cas128(ea, &olo, &ohi, {nlo}, {nhi}); '
           f'if (!eq) {{ {wa} {wd} }} ', L.produce('direct', 64, {'zf': '(eq != 0)'}, defs=ZF), ' }')


@handler('ldmxcsr', 'vldmxcsr')
def h_ldmxcsr(L, i):
    ea = L.ea(i.ops[0])
    # only round-to-nearest without FTZ/DAZ is modelled: anything else continues in the runtime (FEX), as
    # does a value with reserved bits 16..31 set (#GP on the CPU)
    L.emit(f'{{ uint32_t v = b4s_ldu32({ea}); if (((v >> 13) & 3) || (v & 0xffff8040u)) {{ ', *L.exit_seq(True),
           f'c->rip = {img(i.a)}; b4s_recomp_escape(c, {img(i.a)}); return; }} c->mxcsr = v; }}')


@handler('stmxcsr')
def h_stmxcsr(L, i):
    L.info['writes_mem'] = True
    L.emit(f'b4s_stu32({L.ea(i.ops[0])}, c->mxcsr);')


# -- bit operations ----------------------------------------------------------------------------------------
@handler('bt', 'bts', 'btr', 'btc', lock=True)
def h_bt(L, i):
    check_int_ops(i)
    d, s = i.ops
    w = d.size * 8
    T = UTYPE[w]
    m = i.m
    newv = {'bts': 'a | (1ull << k)', 'btr': 'a & ~(1ull << k)', 'btc': 'a ^ (1ull << k)'}.get(m)
    temps = {'cf': '((a >> k) & 1)'}
    defs = CF   # OF SF AF PF: undefined, unchanged on the test host
    if d.t == 'r':
        if i.lock:
            raise Unsupported('lock bt reg')
        k = str(s.imm & (w - 1)) if s.t == 'i' else f'({L.rd(s, w)} & {w - 1})'
        code = f'{{ uint64_t a = {L.rd(d, w)}, k = {k}; '
        if newv:
            code += L.wr(d, trunc(w, newv)) + ' '
        L.emit(code, L.produce('direct', w, temps, defs=defs), ' }')
        return
    sh = {16: 4, 32: 5, 64: 6}[w]
    if s.t == 'i':
        eac = f'uint64_t ea = {L.ea(d)}, k = {s.imm & (w - 1)}; '
    else:
        eac = (f'uint64_t off = {L.rd(s, w)}; uint64_t ea = {L.ea(d)} + (uint64_t)(((int64_t)({STYPE[w]})off >> {sh})'
               f' * {w // 8}), k = off & {w - 1}; ')
    if newv is None:
        L.emit(f'{{ {eac}uint64_t a = B4S_LDX({T}, ea); ', L.produce('direct', w, temps, defs=defs), ' }')
        return
    L.info['writes_mem'] = True
    if i.lock:
        L.info['mem_rmw_lock'] += 1
        fn, mv = {'bts': ('__atomic_fetch_or', '(1ull << k)'), 'btr': ('__atomic_fetch_and', '~(1ull << k)'),
                  'btc': ('__atomic_fetch_xor', '(1ull << k)')}[m]
        L.emit(f'{{ {eac}uint64_t a = {fn}({ptr(T, "ea")}, ({T}){mv}, __ATOMIC_SEQ_CST); (void)a; ',
               L.produce('direct', w, temps, defs=defs), ' }')
        return
    L.emit(f'{{ {eac}uint64_t a = B4S_LDX({T}, ea); B4S_STX({T}, ea, {newv}); ',
           L.produce('direct', w, temps, defs=defs), ' }')


@handler('bsf', 'bsr')
def h_bsf(L, i):
    check_int_ops(i)
    d, s = i.ops
    w = d.size * 8
    v = '__builtin_ctzll(s)' if i.m == 'bsf' else '(63 - __builtin_clzll(s))'
    old = L.rd(d, w)
    st = L.wr(d, v, w)
    cond_write(L, d)
    # PF = parity of the destination afterwards, CF OF SF AF = 0 (test host; SDM: undefined)
    L.emit(f'{{ uint64_t s = {L.rd(s, w)}, o = {old}; if (s) {{ {st} }} ',
           L.produce('direct', w, {'zf': '(s == 0)', 'pf': f'b4s_pf(s ? (uint64_t){v} : o)'}), ' }')


@handler('tzcnt', 'lzcnt', 'popcnt')
def h_cnt(L, i):
    check_int_ops(i)
    d, s = i.ops
    w = d.size * 8
    if i.m == 'tzcnt':
        v = f'(s ? (uint64_t)__builtin_ctzll(s) : {w})'
        temps = {'cf': '(s == 0)', 'zf': '(r == 0)'}
    elif i.m == 'lzcnt':
        v = f'(s ? (uint64_t)(__builtin_clzll(s) - {64 - w}) : {w})'
        temps = {'cf': '(s == 0)', 'zf': '(r == 0)'}
    else:
        v = '(uint64_t)__builtin_popcountll(s)'
        temps = {'zf': '(s == 0)'}
    L.emit(f'{{ uint64_t s = {L.rd(s, w)}; uint64_t r = {v}; {L.wr(d, "r")} ',
           L.produce('direct', w, temps), ' }')


@handler('bextr')
def h_bextr(L, i):
    check_int_ops(i)
    d, s, c = i.ops
    w = d.size * 8
    L.emit(f'{{ uint64_t r = b4s_bextr({L.rd(s, w)}, {L.rd(c, w)}, {w}); {L.wr(d, "r")} ',
           L.produce('direct', w, {'zf': '(r == 0)'}), ' }')   # SF PF AF: 0 on the test host


@handler('andn')
def h_andn(L, i):
    check_int_ops(i)
    d, a, b = i.ops
    w = d.size * 8
    L.emit(f'{{ uint64_t r = {trunc(w, f"~{L.rd(a, w)} & {L.rd(b, w)}")}; {L.wr(d, "r")} ',
           L.produce('direct', w, {'zf': '(r == 0)', 'sf': f'((r >> {w - 1}) & 1)'}), ' }')   # PF AF: 0 (host)


@handler('blsi', 'blsr', 'blsmsk')
def h_bls(L, i):
    check_int_ops(i)
    d, s = i.ops
    w = d.size * 8
    expr = {'blsi': 's & (0 - s)', 'blsr': 's & (s - 1)', 'blsmsk': 's ^ (s - 1)'}[i.m]
    temps = {'cf': '(s != 0)' if i.m == 'blsi' else '(s == 0)', 'sf': f'((r >> {w - 1}) & 1)'}
    if i.m != 'blsmsk':
        temps['zf'] = '(r == 0)'
    L.emit(f'{{ uint64_t s = {L.rd(s, w)}; uint64_t r = {trunc(w, expr)}; {L.wr(d, "r")} ',
           L.produce('direct', w, temps), ' }')


@handler('crc32')
def h_crc32(L, i):
    check_int_ops(i)
    d, s = i.ops
    L.emit(L.wr(d, f'b4s_crc32c({L.rd(d, 32)}, {L.rd(s)}, {s.size})', 32))


@handler('xadd', lock=True)
def h_xadd(L, i):
    check_int_ops(i)
    d, s = i.ops
    w = d.size * 8
    T = UTYPE[w]
    temps = {'a': 'a', 'b': 'b', 'r': 'r'}
    if d.t == 'm':
        L.info['writes_mem'] = True
        L.info['mem_rmw_lock'] += 1
        temps['r'] = trunc(w, 'a + b')
        L.emit(f'{{ uint64_t ea = {L.ea(d)}; uint64_t b = {L.rd(s, w)}; '
               f'uint64_t a = __atomic_fetch_add({ptr(T, "ea")}, ({T})b, __ATOMIC_SEQ_CST); '
               f'{L.wr(s, "a")} ', L.produce('add', w, temps), ' }')
    else:
        L.emit(f'{{ uint64_t a = {L.rd(d, w)}, b = {L.rd(s, w)}; uint64_t r = {trunc(w, "a + b")}; '
               f'{L.wr(s, "a")} {L.wr(d, "r")} ', L.produce('add', w, temps), ' }')


@handler('cmpxchg', lock=True)
def h_cmpxchg(L, i):
    check_int_ops(i)
    d, s = i.ops
    w = d.size * 8
    T = UTYPE[w]
    temps = {'a': 'a', 'b': 'b', 'r': trunc(w, 'a - b')}
    if d.t == 'm':
        L.info['writes_mem'] = True
        L.info['mem_rmw_lock'] += 1
        accw = L.gw(RAX, w, 'b')
        cond_write(L, _rax_op(w))
        L.emit(f'{{ uint64_t ea = {L.ea(d)}; uint64_t a = {L.gr(RAX, w)}, nv = {L.rd(s, w)}; {T} e = ({T})a; '
               f'__atomic_compare_exchange_n({ptr(T, "ea")}, &e, ({T})nv, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); '
               f'uint64_t b = e; if (a != b) {{ {accw} }} ', L.produce('sub', w, temps), ' }')
        return
    dw = L.wr(d, '(a == b) ? nv : b')
    accw = L.gw(RAX, w, 'b')
    cond_write(L, _rax_op(w))
    L.emit(f'{{ uint64_t a = {L.gr(RAX, w)}, b = {L.rd(d, w)}, nv = {L.rd(s, w)}; {dw} if (a != b) {{ {accw} }} ',
           L.produce('sub', w, temps), ' }')


def _rax_op(w):
    o = decode.Op()
    o.t = 'r'
    o.reg = ('g', RAX, w, False)
    o.size = w // 8
    return o


# -- flag instructions -------------------------------------------------------------------------------------
@handler('clc', 'stc')
def h_clc(L, i):
    L.emit(L.produce('direct', 64, {'cf': '0' if i.m == 'clc' else '1'}, defs=CF))


@handler('cmc')
def h_cmc(L, i):
    L.emit('{ uint8_t ncf = !', L.flag(CF), '; ', L.produce('direct', 64, {'cf': 'ncf'}, defs=CF), ' }')


@handler('cld')
def h_cld(L, i):
    L.emit('c->rflags &= ~(uint64_t)B4S_DF;')


@handler('std')
def h_std(L, i):
    L.emit('c->rflags |= B4S_DF;')


@handler('lahf')
def h_lahf(L, i):
    use(L, RAX, True, True, False)
    L.emit('rax = (rax & ~0xff00ull) | ((uint64_t)((', L.flag(SF), ' << 7) | (', L.flag(ZF), ' << 6) | (',
           L.flag(AF), ' << 4) | (', L.flag(PF), ' << 2) | 2 | ', L.flag(CF), ') << 8);')


@handler('sahf')
def h_sahf(L, i):
    L.emit(f'{{ uint64_t ah = {L.gr(RAX, 8, True)}; ',
           L.produce('rflags', 64, {'r': 'ah'}, defs=SF | ZF | AF | PF | CF), ' }')


@handler('pushfq', 'pushf')
def h_pushf(L, i):
    parts = ['{ uint64_t v = (c->rflags & ~0x8d5ull) | 0x202']
    for f, pos in ((CF, 0), (PF, 2), (AF, 4), (ZF, 6), (SF, 7), (OF, 11)):
        parts += [' | ((uint64_t)', L.flag(f), f' << {pos})']
    parts.append(f'; {push_code(L, "v")} }}')
    L.emit(*parts)


@handler('popfq', 'popf')
def h_popf(L, i):
    use(L, RSP, True, True, True)
    L.emit('{ uint64_t v = B4S_LDS(uint64_t, rsp); rsp += 8; c->rflags = (v & 0x3f7fd5ull) | 2; ',
           L.produce('ctx', 64, {'r': 'c->rflags'}), ' }')


# -- strings -----------------------------------------------------------------------------------------------
SW = {'b': 1, 'w': 2, 'd': 4, 'q': 8}


def string_width(i, base):
    if not i.m.startswith(base) or len(i.m) != len(base) + 1 or i.m[-1] not in SW:
        raise Unsupported(i.m)
    if i.a32:
        raise Unsupported('a32 string op')
    return SW[i.m[-1]]


@handler('movsb', 'movsw', 'movsd', 'movsq', rep=True)
def h_movs(L, i):
    if len(i.ops) != 2 or i.ops[0].t != 'm' or i.ops[1].t != 'm':
        raise Unsupported(i.m)
    n = string_width(i, 'movs')
    for r in (RSI, RDI):
        use(L, r, True, True, True)
    L.info['writes_mem'] = True
    if i.rep:
        use(L, RCX, True, True, True)
        L.emit(f'b4s_rep_movs(&rsi, &rdi, &rcx, {n}, (c->rflags & B4S_DF) != 0);')
    else:
        L.emit(f'b4s_movs(&rsi, &rdi, {n}, (c->rflags & B4S_DF) != 0);')


@handler('stosb', 'stosw', 'stosd', 'stosq', rep=True)
def h_stos(L, i):
    n = string_width(i, 'stos')
    use(L, RDI, True, True, True)
    v = L.gr(RAX, n * 8)
    L.info['writes_mem'] = True
    if i.rep:
        use(L, RCX, True, True, True)
        L.emit(f'b4s_rep_stos(&rdi, &rcx, {v}, {n}, (c->rflags & B4S_DF) != 0);')
    else:
        L.emit(f'b4s_stos(&rdi, {v}, {n}, (c->rflags & B4S_DF) != 0);')


@handler('lodsb', 'lodsw', 'lodsd', 'lodsq')
def h_lods(L, i):
    n = string_width(i, 'lods')
    use(L, RSI, True, True, True)
    L.emit(f'{{ uint64_t v = b4s_ldstr(rsi, {n}); rsi += (c->rflags & B4S_DF) ? -{n}ll : {n}; '
           f'{L.gw(RAX, n * 8, "v")} }}')


@handler('cmpsb', 'cmpsw', 'cmpsd', 'cmpsq', 'scasb', 'scasw', 'scasd', 'scasq', rep=True)
def h_cmps(L, i):
    scas = i.m.startswith('scas')
    if not scas and (len(i.ops) != 2 or i.ops[0].t != 'm' or i.ops[1].t != 'm'):
        raise Unsupported(i.m)
    n = string_width(i, 'scas' if scas else 'cmps')
    w = n * 8
    use(L, RDI, True, True, True)
    if scas:
        get = f'a = {L.gr(RAX, w)}; b = b4s_ldstr(rdi, {n}); rdi += st;'
    else:
        use(L, RSI, True, True, True)
        get = f'a = b4s_ldstr(rsi, {n}); b = b4s_ldstr(rdi, {n}); rsi += st; rdi += st;'
    temps = {'a': 'a', 'b': 'b', 'r': trunc(w, 'a - b')}
    head = f'{{ uint64_t a = 0, b = 0; int64_t st = (c->rflags & B4S_DF) ? -{n}ll : {n}; '
    if not i.rep:
        L.emit(head + get + ' ', L.produce('sub', w, temps), ' }')
        return
    use(L, RCX, True, True, True)
    brk = 'a != b' if i.rep == 'rep' else 'a == b'
    L.emit(head + f'int done = 0; while (rcx) {{ {get} rcx--; done = 1; if ({brk}) break; }} if (done) {{ ',
           L.produce('sub', w, temps, defs=0, maybe=STATUS), ' } }')


# -- control flow ------------------------------------------------------------------------------------------
def h_jcc(L, i):
    t = i.target
    m = i.m
    if m in decode.JCC:
        head = ['if ', L.cond(m[1:]), ' ']
    elif m == 'jrcxz':
        head = [f'if ({L.gr(RCX)} == 0) ']
    elif m == 'jecxz':
        head = [f'if ({L.gr(RCX, 32)} == 0) ']
    else:  # loop, loope, loopne
        w = 32 if i.a32 else 64
        dec = L.gw(RCX, w, f'{L.gr(RCX, w)} - 1')
        L.emit(dec + ' ')
        c = f'{L.gr(RCX, w)} != 0'
        if m == 'loop':
            head = [f'if ({c}) ']
        elif m == 'loope':
            head = [f'if (({c}) && ', L.flag(ZF), ') ']
        else:
            head = [f'if (({c}) && !', L.flag(ZF), ') ']
    if L.in_func(t):
        L.emit(*head, L.goto(t))
    else:
        L.emit(*head, '{ ')
        L.tail(t)
        L.emit(' }')


for _m in decode.JCC | decode.LOOPS:
    handler(_m)(h_jcc)


@handler('jmp')
def h_jmp(L, i):
    if i.kind == 'jmp':
        if L.in_func(i.target):
            L.emit(L.goto(i.target))
        else:
            L.tail(i.target)
        return
    check_int_ops(i)
    t = L.rd(i.ops[0], 64)
    targets = L.f.switch.get(i.a)
    if targets:
        cases = ' '.join(f'case {img(x)}: {L.goto(x)}' for x in sorted(set(targets)))
        L.emit(f'{{ uint64_t t = {t}; switch (t) {{ {cases} default: ', *L.exit_seq(True, at_self='succ'),
               'c->rip = t; b4s_recomp_call(c, t); return; } }')
        return
    L.info['jmp_indirect'] += 1
    L.emit(f'{{ uint64_t t = {t}; ', *L.exit_seq(True, at_self=False), 'c->rip = t; b4s_recomp_call(c, t); return; }')


@handler('call')
def h_call(L, i):
    L.r.is_call = True
    ret = img(i.end)
    if i.kind == 'call':
        T = i.target
        if L.ctx.stub_lo <= T < L.ctx.stub_hi:
            L.info['calls_import'] += 1
            L.info['import_targets'].append(T)
        else:
            L.info['calls_direct'].append(T)
        if T in L.ctx.emitted:
            call = f'g_{T:x}(c);'
        else:
            call = f'c->rip = {img(T)}; b4s_recomp_call(c, {img(T)});'
        L.r.ctarget = T
        L.emit('{ ' + push_code(L, ret) + ' ', *L.exit_seq(False, BIT(RSP), L.call_mask(T)), call, ' ')
    else:
        check_int_ops(i)
        L.info['calls_indirect'] += 1
        t = L.rd(i.ops[0], 64)
        L.emit(f'{{ uint64_t t = {t}; ' + push_code(L, ret) + ' ', *L.exit_seq(False, BIT(RSP), L.call_mask(None)),
               'c->rip = t; b4s_recomp_call(c, t); ')
    if i.a in L.f.noret:
        # the callee does not return (its fall-through is data): if it ever does, the context is complete
        # (everything was written back before the call), continue in the runtime at the return address
        L.emit(f'c->rip = {ret}; b4s_recomp_escape(c, {ret}); return; }}')
        return
    L.emit(SyncInPH(L.r), ' ', L.produce('ctx', 64, {'r': 'c->rflags'}), ' }')


@handler('ret')
def h_ret(L, i):
    n = 8 + (i.ops[0].imm & 0xffff if i.ops and i.ops[0].t == 'i' else 0)
    use(L, RSP, True, True, True)
    L.emit(f'rsp += {n}; ', *L.exit_seq(False, BIT(RSP), L.ret_mask()), 'return;')
