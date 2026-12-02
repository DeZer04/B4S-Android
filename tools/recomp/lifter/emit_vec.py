"""VEX (AVX1) vector and scalar-float instruction handlers (registered into emit.HANDLERS).

Vector registers are B4SVec locals x0..x15 (32 bytes: ymm, the low half is xmm). Every VEX instruction
writes the whole register: a 128-bit result clears bytes 16..31 (the helpers in b4s_x86_ops.h return
vectors whose unused lanes are zero). Legacy (non-VEX) SSE encodings, which would keep bytes 16..31,
do not occur in the game outside of jump-table data and are escapes.
"""
from emit import HANDLERS, Unsupported, handler, img, lit
from flags import STATUS, UTYPE

BIT = lambda k: 1 << k  # noqa: E731


def vreg(op):
    if op.t != 'r' or op.reg[0] not in ('x', 'y'):
        raise Unsupported('vector operand')
    return op.reg[1], 8 if op.reg[0] == 'y' else 4   # index, float lanes


def lanes(op):
    """Number of 32-bit lanes of the operation, from a register or memory operand size."""
    if op.t == 'r':
        return vreg(op)[1]
    return 8 if op.size == 32 else 4


def vsrc(L, op, nbytes=None):
    """B4SVec expression of a vector operand (register or memory of nbytes)."""
    if op.t == 'r':
        idx, _ = vreg(op)
        return L.xr(idx)
    if op.t == 'm':
        n = nbytes or op.size
        ea = L.ea(op)
        if L.rip(op):
            L.info['reads_globals'] = True
        if n == 32:
            return f'b4s_ldv256({ea})'
        if n == 16:
            return f'b4s_ldv128({ea})'
        if n == 8:
            return f'b4s_v_u64(b4s_ldu64({ea}))'
        if n == 4:
            return f'b4s_v_u32(b4s_ldu32({ea}))'
        if n == 2:
            return f'b4s_v_u32(b4s_ldu16({ea}))'
    raise Unsupported('vector source')


def fsrc(L, op, dbl=False):
    """float/double scalar value of an operand (register lane 0 or memory)."""
    if op.t == 'r':
        idx, _ = vreg(op)
        return f'{L.xr(idx)}.{"f64" if dbl else "f32"}[0]'
    if op.t == 'm':
        if L.rip(op):
            L.info['reads_globals'] = True
        return f'b4s_ldf{64 if dbl else 32}({L.ea(op)})'
    raise Unsupported('scalar source')


def usrc(L, op, bits):
    """Integer bits of a scalar operand: GPR, vector lane 0 or memory."""
    if op.t == 'r' and op.reg[0] == 'g':
        return L.rd(op, bits)
    if op.t == 'r':
        idx, _ = vreg(op)
        return f'{L.xr(idx)}.u{bits}[0]'
    if op.t == 'm':
        if L.rip(op):
            L.info['reads_globals'] = True
        return f'b4s_ldu{bits}({L.ea(op)})'
    raise Unsupported('operand')


def vst(L, op, val_code, nbytes):
    """Store statement of a vector value (C code of a B4SVec, or of an integer for nbytes <= 8)."""
    ea = L.ea(op)
    if L.stack(op):
        L.info['writes_stack'] = True
    else:
        L.info['writes_mem'] = True
    fn = {32: 'b4s_stv256', 16: 'b4s_stv128', 8: 'b4s_stu64', 4: 'b4s_stu32', 2: 'b4s_stu16', 1: 'b4s_stu8'}
    return f'{fn[nbytes]}({ea}, {val_code});'


def dst(L, op):
    idx, n = vreg(op)
    return L.xw(idx), n


def imm(op):
    if op.t != 'i':
        raise Unsupported('imm')
    return op.imm & 0xff


# -- moves ----------------------------------------------------------------------------------------------
ALIGNED = {'vmovaps', 'vmovapd', 'vmovdqa', 'vmovntps', 'vmovntdq', 'vmovntpd', 'vmovntdqa'}


def align_check(L, i, op, nbytes):
    """Aligned moves fault on a misaligned address: escape there (the runtime raises the fault)."""
    a = L.ea(op)
    return [f'if (!B4S_ALIGNED({a}, {nbytes})) {{ ', *L.exit_seq(True),
            f'c->rip = {img(i.a)}; b4s_recomp_escape(c, {img(i.a)}); return; }} ']


@handler('fxsave', 'fxsave64')
def h_fxsave(L, i):
    """fxsave m512 (b4s_x86_ops.h b4s_fxsave: the image FEX writes on this runtime). #GP on a misaligned
    address: the runtime raises it."""
    m = i.ops[0]
    if m.t != 'm':
        raise Unsupported('fxsave operand')
    L.info['writes_mem'] = True
    xs = ', '.join(L.xr(k) for k in range(16))
    L.emit(*align_check(L, i, m, 16),
           f'{{ const B4SVec b4s_xs_[16] = {{{xs}}}; '
           f'b4s_fxsave(B4S_X87_STATE(c), c->mxcsr, b4s_xs_, {L.ea(m)}, {1 if i.m == "fxsave64" else 0}); }}')


@handler('vmovaps', 'vmovups', 'vmovapd', 'vmovupd', 'vmovdqa', 'vmovdqu', 'vmovntps', 'vmovntdq',
         'vmovntpd', 'vlddqu', 'vmovntdqa')
def h_vmov(L, i):
    d, s = i.ops
    if d.t == 'm':
        idx, n = vreg(s)
        nb = 32 if n == 8 else 16
        chk = align_check(L, i, d, nb) if i.m in ALIGNED else []
        L.emit(*chk, vst(L, d, L.xr(idx), nb))
        return
    idx, n = vreg(d)
    if s.t == 'm':
        if i.m in ALIGNED:
            L.emit(*align_check(L, i, s, 32 if n == 8 else 16))
        v = vsrc(L, s, 32 if n == 8 else 16)
    else:
        v = L.xr(vreg(s)[0])
        if n == 4:
            v = f'b4s_v128({v})'
    L.emit(f'{L.xw(idx)} = {v};')


@handler('vmovss', 'vmovsd')
def h_vmovss(L, i):
    bits = 32 if i.m == 'vmovss' else 64
    ops = i.ops
    if len(ops) == 3:
        d, a, b = ops
        v = f'{L.xr(vreg(b)[0])}.u{bits}[0]'
        L.emit(f'{L.xw(vreg(d)[0])} = b4s_{"ss" if bits == 32 else "sd"}_u{bits}({L.xr(vreg(a)[0])}, {v});')
        return
    d, s = ops
    if d.t == 'm':
        L.emit(vst(L, d, f'{L.xr(vreg(s)[0])}.u{bits}[0]', bits // 8))
        return
    if s.t != 'm':
        raise Unsupported('vmovss reg,reg 2-op')
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_v_u{bits}({usrc(L, s, bits)});')


@handler('vmovd', 'vmovq')
def h_vmovd(L, i):
    bits = 32 if i.m == 'vmovd' else 64
    d, s = i.ops
    if d.t == 'r' and d.reg[0] in ('x', 'y'):
        if s.t == 'r' and s.reg[0] in ('x', 'y'):
            v = f'{L.xr(vreg(s)[0])}.u{bits}[0]'
        else:
            v = usrc(L, s, bits)
        L.emit(f'{L.xw(vreg(d)[0])} = b4s_v_u{bits}({v});')
        return
    v = f'{L.xr(vreg(s)[0])}.u{bits}[0]'
    if d.t == 'm':
        L.emit(vst(L, d, v, bits // 8))
    else:
        L.emit(L.wr(d, v, bits))


@handler('vmovhlps', 'vmovlhps')
def h_vmovhlps(L, i):
    d, a, b = i.ops
    xa, xb = L.xr(vreg(a)[0]), L.xr(vreg(b)[0])
    if i.m == 'vmovhlps':
        v = f'b4s_v_2u64({xb}.u64[1], {xa}.u64[1])'
    else:
        v = f'b4s_v_2u64({xa}.u64[0], {xb}.u64[0])'
    L.emit(f'{L.xw(vreg(d)[0])} = {v};')


@handler('vmovlps', 'vmovhps', 'vmovlpd', 'vmovhpd')
def h_vmovlps(L, i):
    hi = i.m in ('vmovhps', 'vmovhpd')
    if len(i.ops) == 2:
        d, s = i.ops
        if d.t != 'm':
            raise Unsupported(i.m)
        L.emit(vst(L, d, f'{L.xr(vreg(s)[0])}.u64[{1 if hi else 0}]', 8))
        return
    d, a, m = i.ops
    xa = L.xr(vreg(a)[0])
    v = usrc(L, m, 64)
    val = f'b4s_v_2u64({xa}.u64[0], {v})' if hi else f'b4s_v_2u64({v}, {xa}.u64[1])'
    L.emit(f'{L.xw(vreg(d)[0])} = {val};')


@handler('vmovshdup', 'vmovsldup', 'vmovddup')
def h_vdup(L, i):
    d, s = i.ops
    idx, n = vreg(d)
    if i.m == 'vmovddup':
        if n == 4:
            v = f'b4s_bcast64({usrc(L, s, 64)}, 2)'
        else:
            v = f'b4s_movddup({vsrc(L, s, 32)}, 4)'
    else:
        v = f'b4s_{i.m[1:]}({vsrc(L, s, n * 4)}, {n})'
    L.emit(f'{L.xw(idx)} = {v};')


@handler('vbroadcastss', 'vbroadcastsd', 'vbroadcastf128')
def h_vbcast(L, i):
    d, s = i.ops
    idx, n = vreg(d)
    if s.t != 'm':
        raise Unsupported('broadcast from register (AVX2)')
    if i.m == 'vbroadcastss':
        v = f'b4s_bcast32({usrc(L, s, 32)}, {n})'
    elif i.m == 'vbroadcastsd':
        v = f'b4s_bcast64({usrc(L, s, 64)}, {n // 2})'
    else:
        v = f'b4s_insert128({vsrc(L, s, 16)}, {vsrc(L, s, 16)}, 1)'
    L.emit(f'{L.xw(idx)} = {v};')


@handler('vinsertps')
def h_vinsertps(L, i):
    d, a, b, k = i.ops
    k = imm(k)
    if b.t == 'r':
        v = f'{L.xr(vreg(b)[0])}.u32[{(k >> 6) & 3}]'
    else:
        v = usrc(L, b, 32)
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_insertps({L.xr(vreg(a)[0])}, {v}, {k:#x});')


@handler('vextractps')
def h_vextractps(L, i):
    d, s, k = i.ops
    v = f'{L.xr(vreg(s)[0])}.u32[{imm(k) & 3}]'
    if d.t == 'm':
        L.emit(vst(L, d, v, 4))
    else:
        L.emit(L.wr(d, v, 32))


PINS = {'vpinsrb': (8, 15), 'vpinsrw': (16, 7), 'vpinsrd': (32, 3), 'vpinsrq': (64, 1)}


@handler(*PINS)
def h_vpinsr(L, i):
    d, a, s, k = i.ops
    bits, m = PINS[i.m]
    v = usrc(L, s, bits)
    L.emit(f'{{ B4SVec t = b4s_v128({L.xr(vreg(a)[0])}); t.u{bits}[{imm(k) & m}] = ({UTYPE[bits]}){v}; '
           f'{L.xw(vreg(d)[0])} = t; }}')


PEXT = {'vpextrb': (8, 15), 'vpextrw': (16, 7), 'vpextrd': (32, 3), 'vpextrq': (64, 1)}


@handler(*PEXT)
def h_vpextr(L, i):
    d, s, k = i.ops
    bits, m = PEXT[i.m]
    v = f'{L.xr(vreg(s)[0])}.u{bits}[{imm(k) & m}]'
    if d.t == 'm':
        L.emit(vst(L, d, v, bits // 8))
    else:
        L.emit(L.wr(d, v, 64 if bits == 64 else 32))


@handler('vinsertf128')
def h_vinsertf128(L, i):
    d, a, s, k = i.ops
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_insert128({L.xr(vreg(a)[0])}, {vsrc(L, s, 16)}, {imm(k)});')


@handler('vextractf128')
def h_vextractf128(L, i):
    d, s, k = i.ops
    v = f'b4s_extract128({L.xr(vreg(s)[0])}, {imm(k)})'
    if d.t == 'm':
        L.emit(vst(L, d, v, 16))
    else:
        L.emit(f'{L.xw(vreg(d)[0])} = {v};')


@handler('vperm2f128')
def h_vperm2f128(L, i):
    d, a, b, k = i.ops
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_perm2f128({L.xr(vreg(a)[0])}, {vsrc(L, b, 32)}, {imm(k):#x});')


@handler('vzeroupper', 'vzeroall')
def h_vzeroupper(L, i):
    out = []
    for k in range(16):
        if i.m == 'vzeroall':
            out.append(f'{L.xw(k)} = b4s_v_zero();')
        else:
            out.append(f'{L.xw(k)} = b4s_v128({L.xr(k)});')
    L.emit(' '.join(out))


# -- scalar float ---------------------------------------------------------------------------------------
SCALAR = {'vaddss': '+', 'vsubss': '-', 'vmulss': '*', 'vdivss': '/', 'vminss': 'min', 'vmaxss': 'max',
          'vsqrtss': 'sqrt',
          'vaddsd': '+', 'vsubsd': '-', 'vmulsd': '*', 'vdivsd': '/', 'vminsd': 'min', 'vmaxsd': 'max',
          'vsqrtsd': 'sqrt'}


@handler(*SCALAR)
def h_scalar(L, i):
    d, a, b = i.ops
    dbl = i.m.endswith('sd')
    T = 'double' if dbl else 'float'
    op = SCALAR[i.m]
    xa = L.xr(vreg(a)[0])
    f = 'f64' if dbl else 'f32'
    s = fsrc(L, b, dbl)
    bits = 64 if dbl else 32
    if op == 'sqrt':
        e = f'b4s_fsqrt{bits}(y)'
    elif op == 'min':
        e = 'x < y ? x : y'
    elif op == 'max':
        e = 'x > y ? x : y'
    else:
        e = f'b4s_f{ {"+": "add", "-": "sub", "*": "mul", "/": "div"}[op] }{bits}(x, y)'
    pre = f'{T} y = {s}; ' + ('' if op == 'sqrt' else f'{T} x = {xa}.{f}[0]; ')
    L.emit(f'{{ {pre}{L.xw(vreg(d)[0])} = b4s_{"sd" if dbl else "ss"}({xa}, {e}); }}')


@handler('vroundss', 'vroundsd')
def h_vroundss(L, i):
    d, a, b, k = i.ops
    dbl = i.m == 'vroundsd'
    s = fsrc(L, b, dbl)
    fn = 'b4s_roundd' if dbl else 'b4s_roundf'
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_{"sd" if dbl else "ss"}({L.xr(vreg(a)[0])}, {fn}({s}, {imm(k)}));')


@handler('vucomiss', 'vcomiss', 'vucomisd', 'vcomisd')
def h_vucomi(L, i):
    a, b = i.ops
    dbl = i.m.endswith('sd')
    pre = f'double a = {fsrc(L, a, dbl)}, b = {fsrc(L, b, dbl)};'
    L.emit(L.produce('fcmp', 64, {'a': 'a', 'b': 'b'}, defs=STATUS, prelude=pre))


CMP_PRED = ['eq', 'lt', 'le', 'unord', 'neq', 'nlt', 'nle', 'ord', 'eq_uq', 'nge', 'ngt', 'false', 'neq_oq',
            'ge', 'gt', 'true', 'eq_os', 'lt_oq', 'le_oq', 'unord_s', 'neq_us', 'nlt_uq', 'nle_uq', 'ord_s',
            'eq_us', 'nge_uq', 'ngt_uq', 'false_os', 'neq_os', 'ge_oq', 'gt_oq', 'true_us']


def cmp_handler(L, i):
    m = i.m
    suffix = m[-2:]
    pname = m[4:-2]
    ops = i.ops
    if pname == '':
        if len(ops) != 4:
            raise Unsupported(m)
        p = imm(ops[3]) & 31
        ops = ops[:3]
    else:
        p = CMP_PRED.index(pname)
    d, a, b = ops
    xa = L.xr(vreg(a)[0])
    if suffix in ('ss', 'sd'):
        dbl = suffix == 'sd'
        bits = 64 if dbl else 32
        v = f'b4s_fpred({xa}.{"f64" if dbl else "f32"}[0], {fsrc(L, b, dbl)}, {p}) ? ~0ull : 0'
        L.emit(f'{L.xw(vreg(d)[0])} = b4s_{suffix}_u{bits}({xa}, ({UTYPE[bits]})({v}));')
    else:
        n = vreg(d)[1]
        if suffix == 'ps':
            L.emit(f'{L.xw(vreg(d)[0])} = b4s_cmpps({xa}, {vsrc(L, b, n * 4)}, {p}, {n});')
        else:
            L.emit(f'{L.xw(vreg(d)[0])} = b4s_cmppd({xa}, {vsrc(L, b, n * 4)}, {p}, {n // 2});')


for _p in CMP_PRED + ['']:
    for _s in ('ss', 'sd', 'ps', 'pd'):
        handler(f'vcmp{_p}{_s}')(cmp_handler)


# -- conversions ----------------------------------------------------------------------------------------
@handler('vcvtsi2ss', 'vcvtsi2sd')
def h_vcvtsi2ss(L, i):
    d, a, s = i.ops
    bits = s.size * 8
    v = f'(int{bits}_t){L.rd(s, bits)}' if s.t != 'r' or s.reg[0] == 'g' else None
    if v is None:
        raise Unsupported('cvtsi2ss source')
    if i.m == 'vcvtsi2ss':
        L.emit(f'{L.xw(vreg(d)[0])} = b4s_ss({L.xr(vreg(a)[0])}, (float){v});')
    else:
        L.emit(f'{L.xw(vreg(d)[0])} = b4s_sd({L.xr(vreg(a)[0])}, (double){v});')


@handler('vcvtss2sd', 'vcvtsd2ss')
def h_vcvtss2sd(L, i):
    d, a, s = i.ops
    if i.m == 'vcvtss2sd':
        L.emit(f'{L.xw(vreg(d)[0])} = b4s_sd({L.xr(vreg(a)[0])}, (double){fsrc(L, s, False)});')
    else:
        L.emit(f'{L.xw(vreg(d)[0])} = b4s_ss({L.xr(vreg(a)[0])}, (float){fsrc(L, s, True)});')


CVT2SI = {'vcvttss2si': ('cvtt', False), 'vcvtss2si': ('cvt', False), 'vcvttsd2si': ('cvtt', True),
          'vcvtsd2si': ('cvt', True)}


@handler(*CVT2SI)
def h_vcvt2si(L, i):
    d, s = i.ops
    kind, dbl = CVT2SI[i.m]
    w = d.size * 8
    fn = f'b4s_{kind}_f{64 if dbl else 32}_i{w}'
    L.emit(L.wr(d, f'{fn}({fsrc(L, s, dbl)})'))


@handler('vcvtdq2ps', 'vcvttps2dq', 'vcvtps2dq')
def h_vcvtdq2ps(L, i):
    d, s = i.ops
    idx, n = vreg(d)
    L.emit(f'{L.xw(idx)} = b4s_{i.m[1:]}({vsrc(L, s, n * 4)}, {n});')


@handler('vcvtpd2ps', 'vcvttpd2dq', 'vcvtpd2dq')
def h_vcvtpd2ps(L, i):
    d, s = i.ops
    # source: xmm/m128 (2 doubles) or ymm/m256 (4 doubles); capstone's memory size says which
    nsrc = 4 if (s.t == 'r' and s.reg[0] == 'y') or (s.t == 'm' and s.size == 32) else 2
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_{i.m[1:]}({vsrc(L, s, nsrc * 8)}, {nsrc});')


@handler('vcvtps2pd', 'vcvtdq2pd')
def h_vcvtps2pd(L, i):
    d, s = i.ops
    idx, n = vreg(d)
    nd = n // 2   # result doubles: 2 (xmm) or 4 (ymm)
    L.emit(f'{L.xw(idx)} = b4s_{i.m[1:]}({vsrc(L, s, nd * 4)}, {nd});')


# -- packed float ---------------------------------------------------------------------------------------
PACKED = {'vaddps', 'vsubps', 'vmulps', 'vdivps', 'vminps', 'vmaxps', 'vaddpd', 'vsubpd', 'vmulpd', 'vdivpd',
          'vminpd', 'vmaxpd', 'vhaddps', 'vhaddpd'}


@handler(*PACKED)
def h_packed(L, i):
    d, a, b = i.ops
    idx, n = vreg(d)
    k = n if i.m.endswith('ps') else n // 2
    L.emit(f'{L.xw(idx)} = b4s_{i.m[1:]}({L.xr(vreg(a)[0])}, {vsrc(L, b, n * 4)}, {k});')


@handler('vsqrtps', 'vsqrtpd')
def h_vsqrtps(L, i):
    d, s = i.ops
    idx, n = vreg(d)
    k = n if i.m.endswith('ps') else n // 2
    L.emit(f'{L.xw(idx)} = b4s_{i.m[1:]}({vsrc(L, s, n * 4)}, {k});')


@handler('vroundps', 'vroundpd')
def h_vroundps(L, i):
    d, s, k = i.ops
    idx, n = vreg(d)
    c = n if i.m.endswith('ps') else n // 2
    L.emit(f'{L.xw(idx)} = b4s_{i.m[1:]}({vsrc(L, s, n * 4)}, {imm(k)}, {c});')


LOGIC = {'vandps': 'vand', 'vandpd': 'vand', 'vpand': 'vand', 'vandnps': 'vandn', 'vandnpd': 'vandn',
         'vpandn': 'vandn', 'vorps': 'vor', 'vorpd': 'vor', 'vpor': 'vor', 'vxorps': 'vxor', 'vxorpd': 'vxor',
         'vpxor': 'vxor'}


@handler(*LOGIC)
def h_logic(L, i):
    d, a, b = i.ops
    idx, n = vreg(d)
    fn = LOGIC[i.m]
    if fn in ('vxor', 'vandn') and a.t == 'r' and b.t == 'r' and a.reg == b.reg:
        L.emit(f'{L.xw(idx)} = b4s_v_zero();')   # zeroing idiom
        return
    L.emit(f'{L.xw(idx)} = b4s_{fn}({L.xr(vreg(a)[0])}, {vsrc(L, b, n * 4)}, {n // 2});')


# -- shuffles -------------------------------------------------------------------------------------------
@handler('vshufps', 'vshufpd')
def h_vshufps(L, i):
    d, a, b, k = i.ops
    idx, n = vreg(d)
    c = n if i.m == 'vshufps' else n // 2
    L.emit(f'{L.xw(idx)} = b4s_{i.m[1:]}({L.xr(vreg(a)[0])}, {vsrc(L, b, n * 4)}, {imm(k):#x}, {c});')


@handler('vunpcklps', 'vunpckhps', 'vunpcklpd', 'vunpckhpd')
def h_vunpck(L, i):
    d, a, b = i.ops
    idx, n = vreg(d)
    c = n if i.m.endswith('ps') else n // 2
    L.emit(f'{L.xw(idx)} = b4s_{i.m[1:]}({L.xr(vreg(a)[0])}, {vsrc(L, b, n * 4)}, {c});')


PUNPCK = {'vpunpcklbw': (1, 0), 'vpunpcklwd': (2, 0), 'vpunpckldq': (4, 0), 'vpunpcklqdq': (8, 0),
          'vpunpckhbw': (1, 1), 'vpunpckhwd': (2, 1), 'vpunpckhdq': (4, 1), 'vpunpckhqdq': (8, 1)}


@handler(*PUNPCK)
def h_vpunpck(L, i):
    d, a, b = i.ops
    sz, hi = PUNPCK[i.m]
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_punpck({L.xr(vreg(a)[0])}, {vsrc(L, b, 16)}, {sz}, {hi});')


@handler('vpshufd', 'vpshufhw', 'vpshuflw')
def h_vpshufd(L, i):
    d, s, k = i.ops
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_{i.m[1:]}({vsrc(L, s, 16)}, {imm(k):#x});')


@handler('vpermilpd')
def h_vpermilpd(L, i):
    if len(i.ops) != 3 or i.ops[2].t != 'i':
        raise Unsupported('vpermilpd variable')
    d, s, k = i.ops
    idx, n = vreg(d)
    L.emit(f'{L.xw(idx)} = b4s_permilpd({vsrc(L, s, n * 4)}, {imm(k):#x}, {n // 2});')


@handler('vpermilps')
def h_vpermilps(L, i):
    if len(i.ops) != 3 or i.ops[2].t != 'i':
        raise Unsupported('vpermilps variable')
    d, s, k = i.ops
    idx, n = vreg(d)
    L.emit(f'{L.xw(idx)} = b4s_permilps({vsrc(L, s, n * 4)}, {imm(k):#x}, {n});')


@handler('vblendps', 'vblendpd')
def h_vblend(L, i):
    d, a, b, k = i.ops
    idx, n = vreg(d)
    c = n if i.m == 'vblendps' else n // 2
    L.emit(f'{L.xw(idx)} = b4s_{i.m[1:]}({L.xr(vreg(a)[0])}, {vsrc(L, b, n * 4)}, {imm(k):#x}, {c});')


@handler('vpblendw')
def h_vpblendw(L, i):
    d, a, b, k = i.ops
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_pblendw({L.xr(vreg(a)[0])}, {vsrc(L, b, 16)}, {imm(k):#x});')


@handler('vblendvps', 'vblendvpd', 'vpblendvb')
def h_vblendv(L, i):
    d, a, b, m = i.ops
    idx, n = vreg(d)
    if i.m == 'vpblendvb':
        L.emit(f'{L.xw(idx)} = b4s_pblendvb({L.xr(vreg(a)[0])}, {vsrc(L, b, 16)}, {L.xr(vreg(m)[0])});')
        return
    c = n if i.m == 'vblendvps' else n // 2
    L.emit(f'{L.xw(idx)} = b4s_{i.m[1:]}({L.xr(vreg(a)[0])}, {vsrc(L, b, n * 4)}, {L.xr(vreg(m)[0])}, {c});')


@handler('vpshufb')
def h_vpshufb(L, i):
    d, a, b = i.ops
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_pshufb({L.xr(vreg(a)[0])}, {vsrc(L, b, 16)});')


@handler('vpalignr')
def h_vpalignr(L, i):
    d, a, b, k = i.ops
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_palignr({L.xr(vreg(a)[0])}, {vsrc(L, b, 16)}, {imm(k)});')


# -- integer lanes --------------------------------------------------------------------------------------
PINT = {f'vp{op}{t}' for op in ('add', 'sub') for t in 'bwdq'} | {
    'vpmulld', 'vpmullw', 'vpmuludq', 'vphaddd', 'vphaddw', 'vpavgb', 'vpavgw'} | {
    f'vpcmp{op}{t}' for op in ('eq', 'gt') for t in 'bwdq'} | {
    f'vp{op}{s}{t}' for op in ('max', 'min') for s in 'us' for t in 'bwd'}


@handler(*PINT)
def h_pint(L, i):
    d, a, b = i.ops
    if vreg(d)[1] != 4:
        raise Unsupported('256-bit integer (AVX2)')
    same = a.t == 'r' and b.t == 'r' and a.reg == b.reg
    if same and i.m.startswith('vpcmpeq'):
        L.emit(f'{L.xw(vreg(d)[0])} = b4s_v_2u64(~0ull, ~0ull);')   # all-ones idiom
        return
    if same and (i.m.startswith('vpsub') or i.m.startswith('vpcmpgt')):
        L.emit(f'{L.xw(vreg(d)[0])} = b4s_v_zero();')   # zeroing idiom
        return
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_{i.m[1:]}({L.xr(vreg(a)[0])}, {vsrc(L, b, 16)});')


PSHIFT = {'vpsllw', 'vpslld', 'vpsllq', 'vpsrlw', 'vpsrld', 'vpsrlq', 'vpsraw', 'vpsrad'}


@handler(*PSHIFT)
def h_pshift(L, i):
    d, a, c = i.ops
    if vreg(d)[1] != 4:
        raise Unsupported('256-bit integer (AVX2)')
    if c.t == 'i':
        cnt = str(c.imm & 0xff)
    elif c.t == 'r':
        cnt = f'{L.xr(vreg(c)[0])}.u64[0]'
    else:
        cnt = f'b4s_ldu64({L.ea(c)})'
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_{i.m[1:]}({L.xr(vreg(a)[0])}, {cnt});')


@handler('vpslldq', 'vpsrldq')
def h_pbshift(L, i):
    d, a, c = i.ops
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_{i.m[1:]}({L.xr(vreg(a)[0])}, {imm(c)});')


PMOVX = {f'vpmov{s}x{a}{b}' for s in 'sz' for a, b in (('b', 'w'), ('b', 'd'), ('b', 'q'), ('w', 'd'),
                                                       ('w', 'q'), ('d', 'q'))}
SZ = {'b': 1, 'w': 2, 'd': 4, 'q': 8}


@handler(*PMOVX)
def h_pmovx(L, i):
    d, s = i.ops
    m = i.m
    sign = m[5] == 's'
    fr, to = SZ[m[7]], SZ[m[8]]
    nbytes = fr * (16 // to)
    L.emit(f'{L.xw(vreg(d)[0])} = b4s_pmovx({vsrc(L, s, nbytes)}, {fr}, {to}, {int(sign)});')


@handler('vmovmskps', 'vmovmskpd', 'vpmovmskb')
def h_movmsk(L, i):
    d, s = i.ops
    idx, n = vreg(s)
    if i.m == 'vpmovmskb':
        v = f'b4s_pmovmskb({L.xr(idx)})'
    elif i.m == 'vmovmskps':
        v = f'b4s_movmskps({L.xr(idx)}, {n})'
    else:
        v = f'b4s_movmskpd({L.xr(idx)}, {n // 2})'
    L.emit(L.wr(d, v, d.size * 8))


@handler('vstmxcsr')
def h_vstmxcsr(L, i):
    d = i.ops[0]
    L.emit(f'B4S_STX(uint32_t, {L.ea(d)}, c->mxcsr);')
    L.info['writes_mem'] = True


# -- legacy (non-VEX) SSE ---------------------------------------------------------------------------------
# Same operation as the VEX form, but bytes 16..31 of the destination register are kept, a 2-operand
# "op dst, src" is "vop dst, dst, src", and memory operands of packed operations must be 16-byte aligned.
LEG3 = set("""addss subss mulss divss minss maxss sqrtss addsd subsd mulsd divsd minsd maxsd sqrtsd
    addps subps mulps divps minps maxps addpd subpd mulpd divpd minpd maxpd haddps haddpd
    andps andnps orps xorps andpd andnpd orpd xorpd unpcklps unpckhps unpcklpd unpckhpd shufps shufpd
    movhlps movlhps cvtsi2ss cvtsi2sd cvtss2sd cvtsd2ss roundss roundsd insertps blendps blendpd
    pand pandn por pxor paddb paddw paddd paddq psubb psubw psubd psubq pmulld pmullw pmuludq
    pcmpeqb pcmpeqw pcmpeqd pcmpeqq pcmpgtb pcmpgtw pcmpgtd pcmpgtq pmaxub pminub pmaxsw pminsw pmaxud pminud
    pmaxsd pminsd pavgb pavgw psllw pslld psllq psrlw psrld psrlq psraw psrad pslldq psrldq pshufb palignr
    punpcklbw punpcklwd punpckldq punpcklqdq punpckhbw punpckhwd punpckhdq punpckhqdq pinsrb pinsrw pinsrd pinsrq""".split())
LEG3 |= {f'cmp{p}{s}' for p in CMP_PRED for s in ('ss', 'sd', 'ps', 'pd')}
LEG2 = set("""movaps movups movapd movupd movdqa movdqu lddqu movntps movntdq movntpd movd movq
    ucomiss comiss ucomisd comisd cvttss2si cvtss2si cvttsd2si cvtsd2si cvtdq2ps cvttps2dq cvtps2dq cvtps2pd
    cvtpd2ps cvtdq2pd cvttpd2dq cvtpd2dq sqrtps sqrtpd roundps roundpd pshufd pshufhw pshuflw movshdup movsldup
    movddup pextrb pextrw pextrd pextrq extractps movmskps movmskpd pmovmskb movss movsd movlps movhps movlpd movhpd
    pmovsxbd pmovsxdq pmovzxbd pmovzxdq pmovsxwd pmovzxwd""".split())
UNALIGNED_OK = {'movups', 'movupd', 'movdqu', 'lddqu'}


def h_legacy(L, i):
    import copy
    m = i.m
    ops = list(i.ops)
    if not ops:
        raise Unsupported(m)
    d = ops[0]
    if m in ('movss', 'movsd') and len(ops) == 2 and ops[0].t == 'r' and ops[1].t == 'r':
        new = [ops[0], ops[0], ops[1]]   # reg-reg: merge lane 0
    elif m in ('movlps', 'movhps', 'movlpd', 'movhpd') and ops[0].t == 'r':
        new = [ops[0], ops[0], ops[1]]   # loads merge
    elif m in LEG3:
        new = [ops[0], ops[0]] + ops[1:]
    else:
        new = ops
    fn = HANDLERS.get('v' + m)
    if fn is None:
        raise Unsupported(m)
    for o in ops:
        if o.t == 'r' and o.reg[0] not in ('x', 'g'):
            raise Unsupported(f'{m} (MMX)')
    packed = not (m.endswith(('ss', 'sd')) and m not in ('movapd', 'movupd')) and m not in (
        'movd', 'movq', 'movlps', 'movhps', 'movlpd', 'movhpd', 'insertps', 'extractps', 'movddup')
    chk = []
    for o in ops:
        if o.t == 'm' and o.size == 16 and packed and m not in UNALIGNED_OK and not m.startswith(('pinsr', 'pextr', 'pmov')):
            chk = [f'if (!B4S_ALIGNED({L.ea(o)}, 16)) {{ ', *L.exit_seq(True),
                   f'c->rip = {img(i.a)}; b4s_recomp_escape(c, {img(i.a)}); return; }} ']
    keep = d.t == 'r' and d.reg[0] == 'x'
    i2 = copy.copy(i)
    i2.m = 'v' + m
    i2.ops = new
    if keep:
        idx = d.reg[1]
        L.emit(*chk, f'{{ B4SVec keep_ = {L.xr(idx)}; ')
        fn(L, i2)
        L.emit(f' {L.xw(idx)}.u64[2] = keep_.u64[2]; x{idx}.u64[3] = keep_.u64[3]; }}')
    else:
        L.emit(*chk)
        fn(L, i2)


def _legacy_or(prev):
    """movsd/cmpsd are also string instructions: keep the existing handler when no xmm register is involved."""
    def h(L, i):
        if any(o.t == 'r' and o.reg[0] in ('x', 'y') for o in i.ops):
            return h_legacy(L, i)
        return prev(L, i)
    return h


for _m in LEG2 | LEG3:
    if ('v' + _m) in HANDLERS:
        _prev = HANDLERS.get(_m)
        handler(_m)(_legacy_or(_prev) if _prev else h_legacy)
