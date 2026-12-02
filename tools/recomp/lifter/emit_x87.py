"""x87 instructions (opcodes D8..DF, fwait) on the exact 80-bit soft float of b4s_x86_ops.h.

The state lives in the context (B4S_X87_STATE(c) = &c->x87, contract ABI 2), so nothing has to be
synchronized at calls or exits. Instructions are decoded from their opcode and ModRM bytes (not capstone's
mnemonics, whose st(i) operand order for fsub/fsubr/fdiv/fdivr is easy to get backwards).
"""
from emit import RAX, Unsupported
from flags import STATUS

LEGACY_PREFIXES = {0xF0, 0xF2, 0xF3, 0x2E, 0x36, 0x3E, 0x26, 0x64, 0x65, 0x66, 0x67}
X = 'B4S_X87_STATE(c)'

# arithmetic (op, rev) of the /r field: 0 add, 1 mul, 2 com, 3 comp, 4 sub, 5 subr, 6 div, 7 divr
ARITH = {0: (0, 0), 1: (1, 0), 4: (2, 0), 5: (2, 1), 6: (3, 0), 7: (3, 1)}


def opcode(i):
    """(opcode byte D8..DF, modrm) or (0x9B, None) for fwait, or None."""
    k = 0
    raw = i.raw
    while k < len(raw) and (raw[k] in LEGACY_PREFIXES or 0x40 <= raw[k] <= 0x4F or raw[k] == 0x9B):
        if raw[k] == 0x9B and k + 1 < len(raw) and raw[k + 1] not in range(0xD8, 0xE0):
            return 0x9B, None
        k += 1
    if k >= len(raw):
        return (0x9B, None) if raw and raw[-1] == 0x9B else None
    if 0xD8 <= raw[k] <= 0xDF and k + 1 < len(raw):
        return raw[k], raw[k + 1]
    return None


def is_x87(i):
    return i.m in ('wait', 'fwait') or opcode(i) is not None and opcode(i)[0] != 0x9B or \
        (i.m.startswith('f') and opcode(i) is not None)


def mem(L, i):
    for o in i.ops:
        if o.t == 'm':
            return L.ea(o)
    raise Unsupported('x87 memory operand')


def handle(L, i):
    oc = opcode(i)
    if oc is None or oc[0] == 0x9B:
        if i.m in ('wait', 'fwait'):
            return   # unmasked x87 exceptions are not modelled: fwait is a nop
        raise Unsupported(i.m)
    op, modrm = oc
    mod, reg, rm = modrm >> 6, (modrm >> 3) & 7, modrm & 7
    call = None
    if mod != 3:
        ea = mem(L, i)
        if op in (0xD8, 0xDC, 0xDA, 0xDE):   # arithmetic / compare with a memory operand
            kind = {0xD8: 32, 0xDC: 64, 0xDA: 132, 0xDE: 116}[op]
            if reg in ARITH:
                o, rev = ARITH[reg]
                call = f'b4s_x87_op_m({X}, {o}, {rev}, {ea}, {kind})'
            else:   # fcom / fcomp / ficom / ficomp
                conv = {32: f'b4s_x87_from_f32({X}, b4s_ldu32({ea}), 0)', 64: f'b4s_x87_from_f64({X}, b4s_ldu64({ea}), 0)',
                        132: f'b4s_x87_from_int((int32_t)b4s_ldu32({ea}))', 116: f'b4s_x87_from_int((int16_t)b4s_ldu16({ea}))'}[kind]
                call = f'b4s_x87_fcom({X}, {conv}, 0, 1, {1 if reg == 3 else 0})'
        elif op == 0xD9:
            call = {0: f'b4s_x87_fld_m32({X}, {ea})', 2: f'b4s_x87_fst_m({X}, {ea}, 32, 0)',
                    3: f'b4s_x87_fst_m({X}, {ea}, 32, 1)', 4: f'b4s_x87_fldenv({X}, {ea})',
                    5: f'b4s_x87_fldcw({X}, {ea})', 6: f'b4s_x87_fnstenv({X}, {ea})',
                    7: f'b4s_stu16({ea}, {X}->fcw)'}.get(reg)
        elif op == 0xDB:
            call = {0: f'b4s_x87_fild({X}, {ea}, 32)', 1: f'b4s_x87_fist({X}, {ea}, 32, 1, 1)',
                    2: f'b4s_x87_fist({X}, {ea}, 32, 0, 0)', 3: f'b4s_x87_fist({X}, {ea}, 32, 0, 1)',
                    5: f'b4s_x87_fld_m80({X}, {ea})', 7: f'b4s_x87_fst_m({X}, {ea}, 80, 1)'}.get(reg)
        elif op == 0xDD:
            call = {0: f'b4s_x87_fld_m64({X}, {ea})', 1: f'b4s_x87_fist({X}, {ea}, 64, 1, 1)',
                    2: f'b4s_x87_fst_m({X}, {ea}, 64, 0)', 3: f'b4s_x87_fst_m({X}, {ea}, 64, 1)',
                    7: f'b4s_stu16({ea}, b4s_x87_fnstsw({X}))'}.get(reg)
        elif op == 0xDF:
            call = {0: f'b4s_x87_fild({X}, {ea}, 16)', 1: f'b4s_x87_fist({X}, {ea}, 16, 1, 1)',
                    2: f'b4s_x87_fist({X}, {ea}, 16, 0, 0)', 3: f'b4s_x87_fist({X}, {ea}, 16, 0, 1)',
                    5: f'b4s_x87_fild({X}, {ea}, 64)', 7: f'b4s_x87_fist({X}, {ea}, 64, 0, 1)'}.get(reg)
        if call is None:
            raise Unsupported(f'x87 {op:02x} /{reg}')
        if (op == 0xD9 and reg in (2, 3, 6, 7)) or (op in (0xDB, 0xDD, 0xDF) and reg in (1, 2, 3, 7)):
            L.info['writes_mem'] = True
        L.emit(call + ';')
        return
    # register forms
    r = rm
    if op == 0xD8:
        if reg in ARITH:
            o, rev = ARITH[reg]
            call = f'b4s_x87_op_st({X}, {o}, {rev}, 0, {r}, 0)'
        else:
            call = f'b4s_x87_fcom_st({X}, {r}, 1, {1 if reg == 3 else 0})'
    elif op == 0xDC:
        # DC: st(i) = st(i) op st0; the /4../7 encodings are FSUBR, FSUB, FDIVR, FDIV st(i), st0
        dc = {0: (0, 0), 1: (1, 0), 4: (2, 1), 5: (2, 0), 6: (3, 1), 7: (3, 0)}
        if reg in dc:
            o, rev = dc[reg]
            call = f'b4s_x87_op_st({X}, {o}, {rev}, {r}, 0, 0)'
        else:
            call = f'b4s_x87_fcom_st({X}, {r}, 1, {1 if reg == 3 else 0})'
    elif op == 0xDE:
        de = {0: (0, 0), 1: (1, 0), 4: (2, 1), 5: (2, 0), 6: (3, 1), 7: (3, 0)}
        if reg in de:
            o, rev = de[reg]
            call = f'b4s_x87_op_st({X}, {o}, {rev}, {r}, 0, 1)'
        elif reg == 3 and r == 1:
            call = f'b4s_x87_fcom_st({X}, 1, 1, 2)'   # fcompp
    elif op == 0xD9:
        if reg == 0:
            call = f'b4s_x87_fld_st({X}, {r})'
        elif reg == 1:
            call = f'b4s_x87_fxch({X}, {r})'
        elif modrm == 0xD0:
            return   # fnop
        else:
            call = {0xE0: f'b4s_x87_unop({X}, 0)', 0xE1: f'b4s_x87_unop({X}, 1)',
                    0xE4: f'b4s_x87_fcom({X}, (B4SF80){{0, 0}}, 0, 1, 0)', 0xE8: f'b4s_x87_fldc({X}, 1)',
                    0xEE: f'b4s_x87_fldc({X}, 0)', 0xF5: f'b4s_x87_fprem({X}, 1)', 0xF8: f'b4s_x87_fprem({X}, 0)',
                    0xFA: f'b4s_x87_unop({X}, 2)', 0xFD: f'b4s_x87_fscale({X})', 0xFC: f'b4s_x87_frndint({X})',
                    0xF4: f'b4s_x87_fxtract({X})',
                    0xF6: f'b4s_x87_settop({X}, b4s_x87_top({X}) - 1)',
                    0xF7: f'b4s_x87_settop({X}, b4s_x87_top({X}) + 1)'}.get(modrm)
    elif op in (0xDA, 0xDB) and reg <= 3:   # fcmovcc
        cc = {(0xDA, 0): 'b', (0xDA, 1): 'e', (0xDA, 2): 'be', (0xDA, 3): 'p',
              (0xDB, 0): 'ae', (0xDB, 1): 'ne', (0xDB, 2): 'a', (0xDB, 3): 'np'}[(op, reg)]
        L.emit('if ', L.cond(cc), f' {{ b4s_x87_fcmov({X}, {r}); }}')
        return
    elif op == 0xDA and modrm == 0xE9:
        call = f'b4s_x87_fcom_st({X}, 1, 0, 2)'   # fucompp
    elif op == 0xDB:
        if modrm == 0xE2:
            call = f'b4s_x87_fnclex({X})'
        elif modrm == 0xE3:
            call = f'b4s_x87_fninit({X})'
        elif reg in (5, 6):   # fucomi / fcomi
            return _fcomi(L, r, reg == 6, 0)
    elif op == 0xDD:
        if reg == 0:
            call = f'{X}->ftw &= (uint8_t)~(1u << b4s_x87_phys({X}, {r}))'   # ffree
        elif reg in (2, 3):
            call = f'b4s_x87_fst_st({X}, {r}, {reg - 2})'
        elif reg in (4, 5):
            call = f'b4s_x87_fcom_st({X}, {r}, 0, {reg - 4})'   # fucom / fucomp
    elif op == 0xDF:
        if modrm == 0xE0:   # fnstsw ax
            L.emit(L.gw(RAX, 16, f'b4s_x87_fnstsw({X})'))
            return
        if reg in (5, 6):   # fucomip / fcomip
            return _fcomi(L, r, reg == 6, 1)
    if call is None:
        raise Unsupported(f'x87 {op:02x} {modrm:02x}')
    L.emit(call + ';')


def _fcomi(L, r, sig, pop):
    temps = {'zf': '((k >> 6) & 1)', 'pf': '((k >> 2) & 1)', 'cf': '(k & 1)'}
    L.emit(f'{{ unsigned k = b4s_x87_fcomi({X}, {r}, {int(sig)}, {pop}); ',
           L.produce('direct', 64, temps, defs=STATUS), ' }')
