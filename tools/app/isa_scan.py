#!/usr/bin/env python3
# B4S, 2026-12-10 (docs/research/armv80-2026-12-10.md): counts the instructions an ARMv8.0 core lacks in AArch64 ELF
# files (.so/.o/.a), for the ARMv8.0 build and the libraries the APK carries.
#   python3 -I tools/app/isa_scan.py <NDK llvm-objdump> <out.json> <file>...
# Classes by mnemonic (llvm-objdump's default aliases, which decode every extension); per class the functions they sit
# in (an unstripped file gives the names), and the calls to compiler-rt's outline atomics (__aarch64_<op><n>_<order>).
# Hint-space PAC/BTI (NOPs on ARMv8.0) are counted apart, CRC32 and Crypto too (optional in ARMv8.0, on A53/A73).
import collections, json, re, subprocess, sys

OBJDUMP, OUT, FILES = sys.argv[1], sys.argv[2], sys.argv[3:]

LSE = re.compile(r'^(casp?(a|l|al)?[bh]?|ld(add|clr|eor|set|smax|smin|umax|umin)(a|l|al)?[bh]?|swp(a|l|al)?[bh]?'
                 r'|st(add|clr|eor|set|smax|smin|umax|umin)l?[bh]?)$')
PAC_HINT = {'paciasp', 'autiasp', 'pacibsp', 'autibsp', 'paciaz', 'autiaz', 'pacibz', 'autibz', 'pacia1716', 'autia1716',
            'pacib1716', 'autib1716', 'xpaclri', 'bti', 'esb', 'psb', 'tsb', 'csdb', 'dgh', 'clrbhb'}
PAC = re.compile(r'^(pac(ia|ib|da|db|iza|izb|dza|dzb|ga)|aut(ia|ib|da|db|iza|izb|dza|dzb)|xpac[id]|bra(a|b|az|bz)|'
                 r'blra(a|b|az|bz)|reta[ab]|ereta[ab]|ldra[ab])$')
FP16_OK = {'fcvt', 'fcvtl', 'fcvtl2', 'fcvtn', 'fcvtn2', 'fcvtxn', 'fcvtxn2'}
H_OPERAND = re.compile(r'(\bh\d+\b|\.\d*h\b|\.h\[)')
GPR = re.compile(r'^\s*[wx]\d+|^\s*[wx]zr')
SVE = re.compile(r'\bz\d+\.|\bp\d+(/[zm]|\.)')
MOPS = re.compile(r'^(cpyf?[pme](wn|rn|n|t|tn|wt|rt|wtn|rtn|wtwn|wtrn|rtwn|rtrn|wt)?|setg?[pme](t|n|tn)?)$')


def classify(m, ops):
    if LSE.match(m):
        return 'LSE (v8.1)'
    if m in ('sqrdmlah', 'sqrdmlsh'):
        return 'RDM (v8.1)'
    if m.startswith('ldlar') or m.startswith('stllr'):
        return 'LOR (v8.1)'
    if m in ('ldapr', 'ldaprb', 'ldaprh'):
        return 'RCpc LDAPR (v8.3)'
    if m.startswith('ldapur') or m.startswith('stlur'):
        return 'RCpc2 (v8.4)'
    if m in ('sdot', 'udot'):
        return 'DotProd (v8.2 opt)'
    if m in ('usdot', 'sudot', 'smmla', 'ummla', 'usmmla'):
        return 'I8MM (v8.6)'
    if m.startswith('bf') and m not in ('bfi', 'bfm', 'bfxil', 'bfc'):
        return 'BF16 (v8.6)'
    if m in ('fjcvtzs', 'fcmla', 'fcadd'):
        return 'v8.3 JSCVT/FCMA'
    if PAC.match(m):
        return 'PAC non-hint (v8.3)'
    if m in PAC_HINT:
        return 'hint space (NOP on v8.0)'
    if m in ('cfinv', 'rmif', 'setf8', 'setf16'):
        return 'FlagM (v8.4)'
    if m in ('axflag', 'xaflag') or re.match(r'^frint(32|64)[xz]$', m) or m == 'sb':
        return 'v8.5'
    if m in ('irg', 'gmi', 'stg', 'stzg', 'st2g', 'stz2g', 'ldg', 'stgp', 'subp', 'subps', 'addg', 'subg', 'ldgm', 'stgm', 'stzgm'):
        return 'MTE (v8.5)'
    if m in ('ld64b', 'st64b', 'st64bv', 'st64bv0', 'wfet', 'wfit'):
        return 'v8.7'
    if MOPS.match(m):
        return 'MOPS (v8.8)'
    if m in ('abs', 'cnt', 'ctz', 'smax', 'smin', 'umax', 'umin') and GPR.match(ops):
        return 'CSSC (v8.9)'
    if m in ('mrs', 'msr') and re.search(r'\b(rndr|rndrrs)\b', ops):
        return 'RNG (v8.5)'
    if m in ('msr',) and re.search(r'\b(pan|uao|dit|ssbs|tco)\b', ops):
        return 'system v8.1+'
    if m == 'dc' and re.search(r'\bcvadp|cvap\b', ops):
        return 'DCPoP (v8.2)'
    if m in ('eor3', 'bcax', 'rax1', 'xar') or m.startswith('sha512') or m.startswith('sm3') or m.startswith('sm4'):
        return 'SHA3/SHA512/SM (v8.2 opt)'
    if (m.startswith('f') or m in ('scvtf', 'ucvtf')) and m not in FP16_OK and H_OPERAND.search(ops):
        return 'FP16 arith (v8.2 opt)' if not m.startswith(('fmlal', 'fmlsl')) else 'FHM (v8.2 opt)'
    if SVE.search(ops):
        return 'SVE'
    if re.match(r'^crc32c?[bhwx]$', m):
        return 'CRC32 (opt v8.0, on A53/A73)'
    if m in ('aese', 'aesd', 'aesmc', 'aesimc') or m.startswith('sha1') or m.startswith('sha256') or (
            m in ('pmull', 'pmull2') and '.1q' in ops):
        return 'Crypto (opt v8.0)'
    return None


SYM = re.compile(r'^[0-9a-f]+ <(.+)>:$')
INSN = re.compile(r'^\s*[0-9a-f]+:\s+(\S+)\s*(.*)$')
CALL_HELPER = re.compile(r'<(__aarch64_[a-z]+\d+_[a-z_]+)>')

result = {}
for path in FILES:
    counts = collections.Counter()
    where = collections.defaultdict(collections.Counter)
    helpers = collections.Counter()
    helper_callers = collections.Counter()
    total = unknown = 0
    fn = '?'
    proc = subprocess.Popen([OBJDUMP, '-d', '--no-show-raw-insn', path], stdout=subprocess.PIPE, text=True,
                            errors='replace', bufsize=1 << 20)
    for line in proc.stdout:
        if line.startswith(('0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f')):
            s = SYM.match(line.rstrip('\n'))
            if s:
                fn = s.group(1)
                continue
        mi = INSN.match(line)
        if not mi:
            continue
        m, ops = mi.group(1), mi.group(2)
        if m.startswith('<unknown>') or m == '<unknown>':
            unknown += 1
            continue
        if m.startswith('.'):  # .word etc. (data marked by $d)
            continue
        total += 1
        if m == 'bl' or m == 'b':
            h = CALL_HELPER.search(ops)
            if h:
                helpers[h.group(1)] += 1
                helper_callers[fn] += 1
        c = classify(m, ops)
        if c:
            counts[c] += 1
            where[c][fn] += 1
    proc.wait()
    result[path] = {
        'instructions': total, 'unknown': unknown, 'classes': dict(counts),
        'functions': {c: dict(where[c].most_common()) for c in where},
        'functions_count': {c: len(where[c]) for c in where},
        'outline_helper_calls': dict(helpers), 'outline_helper_call_sites': sum(helpers.values()),
        'functions_calling_helpers': len(helper_callers),
        'top_helper_callers': dict(helper_callers.most_common(30)),
    }
    print(path, total, dict(counts), 'helper calls', sum(helpers.values()), flush=True)
json.dump(result, open(OUT, 'w'), indent=1)
