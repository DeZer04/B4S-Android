"""x86 status flags for the lifter: bit masks, condition codes, formulas.

Flags are lazy: a flag-setting instruction ("producer") only computes what a later reader needs. Readers
(jcc/setcc/cmovcc/adc/sbb/..., and exits, which need all six flags in c->rflags) find their producers with a
per-flag reaching-definitions analysis inside the function (emit.py). A reader whose flags all come from
one cmp/sub, test/and/or/xor or ucomiss/comiss uses a direct C comparison of that producer's saved operands
(`(int32_t)a < (int32_t)b` for jl); everything else goes through one uint8_t local per flag, which every
producer reaching such a reader computes.

Undefined flags (e.g. SF/ZF after imul, all after div, OF after a multi-bit shift) are defined as 0 here
(except where a common formula is cheaper): differential tests must mask them.
"""

CF, PF, AF, ZF, SF, OF = 1, 4, 16, 64, 128, 2048
STATUS = CF | PF | AF | ZF | SF | OF
FLAGS = (CF, PF, AF, ZF, SF, OF)
NAME = {CF: 'cf', PF: 'pf', AF: 'af', ZF: 'zf', SF: 'sf', OF: 'of'}
BITPOS = {CF: 0, PF: 2, AF: 4, ZF: 6, SF: 7, OF: 11}

CC_USES = {'o': OF, 'no': OF, 'b': CF, 'ae': CF, 'e': ZF, 'ne': ZF, 'be': CF | ZF, 'a': CF | ZF,
           's': SF, 'ns': SF, 'p': PF, 'np': PF, 'l': SF | OF, 'ge': SF | OF, 'le': ZF | SF | OF,
           'g': ZF | SF | OF}
CC_ALIAS = {'z': 'e', 'nz': 'ne', 'c': 'b', 'nae': 'b', 'nb': 'ae', 'nc': 'ae', 'na': 'be', 'nbe': 'a',
            'pe': 'p', 'po': 'np', 'nge': 'l', 'nl': 'ge', 'ng': 'le', 'nle': 'g'}

STYPE = {8: 'int8_t', 16: 'int16_t', 32: 'int32_t', 64: 'int64_t'}
UTYPE = {8: 'uint8_t', 16: 'uint16_t', 32: 'uint32_t', 64: 'uint64_t'}

# kinds whose readers can use a direct comparison of saved operands, and what is saved
NICE = {'sub': ('a', 'b'), 'logic': ('r',), 'fcmp': ('a', 'b')}
# kinds whose state is c->rflags itself (pseudo producers: function entry, after a call; popfq)
IN_CTX = {'ctx'}


def cc_of(suffix):
    return CC_ALIAS.get(suffix, suffix)


def mask(w):
    return (1 << w) - 1


def trunc(w, e):
    return f'({e})' if w == 64 else f'({UTYPE[w]})({e})'


def paren1(s):
    """s with exactly one pair of outer parentheses (conditions: clang's -Wparentheses-equality)."""
    s = s.strip()
    while _outer(s):
        inner = s[1:-1].strip()
        if not _outer(inner):
            return s
        s = inner
    return f'({s})'


def _outer(s):
    if not (s.startswith('(') and s.endswith(')')):
        return False
    depth = 0
    for k, ch in enumerate(s):
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
            if depth == 0 and k != len(s) - 1:
                return False
    return True


def formula(kind, f, t, w):
    """C expression (0/1) of flag f for a producer of `kind` with temps t (name -> C expr), width w."""
    if kind in ('ctx', 'rflags'):
        return f'(({t["r"]} >> {BITPOS[f]}) & 1)'
    if kind == 'direct':
        return t.get(NAME[f], '0')
    if kind == 'fcmp':
        a, b = t['a'], t['b']
        if f == ZF:
            return f'(!({a} < {b}) && !({a} > {b}))'
        if f == PF:
            return f'__builtin_isunordered({a}, {b})'
        if f == CF:
            return f'!({a} >= {b})'
        return '0'
    sb = w - 1
    a, b = t.get('a'), t.get('b')
    r = t.get('r')
    if r is None and kind == 'sub':
        r = trunc(w, f'{a} - {b}')
    if f == ZF:
        return f'({r} == 0)'
    if f == SF:
        return f'(({r} >> {sb}) & 1)'
    if f == PF:
        return f'b4s_pf({r})'
    if kind == 'logic':
        return '0'
    if kind in ('add', 'adc'):
        if f == CF:
            return f'({r} < {a})' if kind == 'add' else f'({r} < {a} || ({t["c"]} && {r} == {a}))'
        if f == OF:
            return f'((((({a}) ^ {r}) & (({b}) ^ {r})) >> {sb}) & 1)'
        if f == AF:
            return f'((({a} ^ {b} ^ {r}) >> 4) & 1)'
    if kind in ('sub', 'sbb'):
        if f == CF:
            return f'({a} < {b})' if kind == 'sub' else f'({a} < {b} || ({t["c"]} && {a} == {b}))'
        if f == OF:
            return f'(((({a} ^ {b}) & ({a} ^ {r})) >> {sb}) & 1)'
        if f == AF:
            return f'((({a} ^ {b} ^ {r}) >> 4) & 1)'
    if kind == 'inc':
        if f == OF:
            return f'({r} == {1 << sb:#x}ull)'
        if f == AF:
            return f'(({r} & 0xf) == 0)'
    if kind == 'dec':
        if f == OF:
            return f'({a} == {1 << sb:#x}ull)'
        if f == AF:
            return f'(({a} & 0xf) == 0)'
    if kind == 'neg':
        if f == CF:
            return f'({a} != 0)'
        if f == OF:
            return f'({a} == {1 << sb:#x}ull)'
        if f == AF:
            return f'((({a} ^ {r}) >> 4) & 1)'
    raise ValueError(f'no formula for {kind} {NAME[f]}')


def cc_generic(cc, F):
    """Condition from per-flag expressions F(flag)."""
    if cc == 'o':
        return F(OF)
    if cc == 'no':
        return f'!{F(OF)}'
    if cc == 'b':
        return F(CF)
    if cc == 'ae':
        return f'!{F(CF)}'
    if cc == 'e':
        return F(ZF)
    if cc == 'ne':
        return f'!{F(ZF)}'
    if cc == 'be':
        return f'({F(CF)} | {F(ZF)})'
    if cc == 'a':
        return f'!({F(CF)} | {F(ZF)})'
    if cc == 's':
        return F(SF)
    if cc == 'ns':
        return f'!{F(SF)}'
    if cc == 'p':
        return F(PF)
    if cc == 'np':
        return f'!{F(PF)}'
    if cc == 'l':
        return f'({F(SF)} != {F(OF)})'
    if cc == 'ge':
        return f'({F(SF)} == {F(OF)})'
    if cc == 'le':
        return f'({F(ZF)} | ({F(SF)} != {F(OF)}))'
    if cc == 'g':
        return f'(!{F(ZF)} & ({F(SF)} == {F(OF)}))'
    raise ValueError(cc)


def cc_nice(kind, cc, t, w):
    """Direct comparison for a reader whose flags all come from one NICE producer; None if not nicer."""
    if kind == 'sub':
        a, b = t['a'], t['b']
        s = STYPE[w]
        d = {'b': f'({a} < {b})', 'ae': f'({a} >= {b})', 'e': f'({a} == {b})', 'ne': f'({a} != {b})',
             'be': f'({a} <= {b})', 'a': f'({a} > {b})',
             'l': f'(({s}){a} < ({s}){b})', 'ge': f'(({s}){a} >= ({s}){b})',
             'le': f'(({s}){a} <= ({s}){b})', 'g': f'(({s}){a} > ({s}){b})',
             's': f'(({s})({a} - {b}) < 0)', 'ns': f'(({s})({a} - {b}) >= 0)'}
        return d.get(cc)
    if kind == 'logic':
        r = t['r']
        s = STYPE[w]
        d = {'e': f'({r} == 0)', 'ne': f'({r} != 0)', 's': f'(({s}){r} < 0)', 'ns': f'(({s}){r} >= 0)',
             'l': f'(({s}){r} < 0)', 'ge': f'(({s}){r} >= 0)', 'le': f'(({s}){r} <= 0)',
             'g': f'(({s}){r} > 0)', 'b': '0', 'ae': '1', 'be': f'({r} == 0)', 'a': f'({r} != 0)',
             'o': '0', 'no': '1'}
        return d.get(cc)
    if kind == 'fcmp':
        a, b = t['a'], t['b']
        d = {'a': f'({a} > {b})', 'ae': f'({a} >= {b})', 'b': f'!({a} >= {b})', 'be': f'!({a} > {b})',
             'e': f'!({a} < {b} || {a} > {b})', 'ne': f'({a} < {b} || {a} > {b})',
             'p': f'__builtin_isunordered({a}, {b})', 'np': f'!__builtin_isunordered({a}, {b})'}
        return d.get(cc)
    return None
