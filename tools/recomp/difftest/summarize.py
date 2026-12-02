"""Turns difftest JSON lines into the text report the lifter works from (README.md).

usage: python3 summarize.py results.jsonl [--candidates candidates.jsonl] [--image boot-linked.bin]
           [--out-dir DIR] [--tag TAG] [--seeds N] [--bin difftest] [--manifest lifter.jsonl]

Failures are grouped by the class set of their first failing seed (e.g. "flags:CF gpr:rax"). Each group
shows the mnemonics that best separate its functions from the passing ones and a minimal reproducer: its
smallest function with the failing seed, the differences, the inputs, the command that re-runs exactly that
case, (with --image and capstone) the function's disassembly and (with --manifest, whose "file" names the
chunk) its generated C. Contains game code: keep it on the test host.
"""
import argparse
import collections
import datetime
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
NAN = {'xmm-nan', 'mem-nan'}
NOTES = {
    'nan': 'only NaN results differ (which operand\'s NaN propagates, quieting, the sign of the default NaN '
           '0xFFC00000): x86 returns the first source operand\'s NaN; C a+b/a*b leaves the order to the compiler',
    'fault-differs': 'both sides faulted at different places (or one did not): an address computed differently',
    'gen-fault': 'only the generated code faulted: a wrong address or a load the original does not do',
    'native-fault-only': 'the original faulted, the generated code did not: a load or store was dropped or moved',
    'unexpected-call': 'a leaf called b4s_recomp_call',
    'import-args': 'an import was called with other arguments',
}


def load_disasm(image, facts):
    try:
        import capstone
        sys.path.insert(0, str(HERE))
        from disasm import image_reader
    except ImportError:
        return None, None
    read = image_reader(image)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)

    def listing(off):
        size = facts.get(off, {}).get('size', 128)
        return [f'{i.address:8x}  {i.mnemonic} {i.op_str}' for i in md.disasm(read(off, size), off)]

    def mnemonics(off):
        size = facts.get(off, {}).get('size', 128)
        return {m for _, _, m, _ in md.disasm_lite(read(off, size), off)}

    return listing, mnemonics


def generated_c(out_dir, chunk, off, limit=120):
    """The lines of g_<off> in out_dir/chunk, or []."""
    try:
        text = (Path(out_dir) / chunk).read_text(errors='replace').splitlines()
    except OSError:
        return []
    head = f'void g_{off:x}(B4SRecompCtx *c)'
    for i, line in enumerate(text):
        if line.startswith(head) and not line.rstrip().endswith(';'):
            body = []
            for line2 in text[i:]:
                body.append(line2)
                if line2.startswith('}') or len(body) >= limit:
                    break
            return body
    return []


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('results')
    ap.add_argument('--candidates')
    ap.add_argument('--image')
    ap.add_argument('--out-dir', default='?')
    ap.add_argument('--tag', default='?')
    ap.add_argument('--seeds', default='?')
    ap.add_argument('--bin', default='difftest')
    ap.add_argument('--manifest')
    ap.add_argument('--examples', type=int, default=40)
    a = ap.parse_args()

    rows = [json.loads(line) for line in open(a.results) if line.strip()]
    facts = {}
    if a.candidates:
        for line in open(a.candidates):
            f = json.loads(line)
            facts[int(f['off'], 16)] = f
    listing = mnemonics = None
    if a.image:
        listing, mnemonics = load_disasm(a.image, facts)
    chunk_of = {}
    if a.manifest:
        for line in open(a.manifest):
            m = json.loads(line)
            if m.get('file'):
                chunk_of[int(str(m['off']), 16)] = m['file']

    st = collections.Counter(r['status'] for r in rows)
    npass = st['pass'] + st['pass-escape']
    judged = npass + st['fail']
    out = []
    p = out.append
    p(f'B4S difftest report: {a.tag}  ({datetime.datetime.now():%Y-%m-%d %H:%M})')
    p(f'lift out: {a.out_dir}; seeds per function: {a.seeds}; harness: tools/recomp/difftest/README.md')
    p(f"tested {len(rows)}: pass {npass} (of which pass-escape {st['pass-escape']}), FAIL {st['fail']}, "
      f"n/a {st['na']}, escape {st['escape']}, crash {st['crash']}, nolift {st['nolift']}"
      + (f", skip {st['skip']}" if st['skip'] else ''))
    if judged:
        p(f'pass rate of judged functions (pass / (pass + fail)): {100.0 * npass / judged:.1f} %')
    leaf = [r for r in rows if r.get('leaf')]
    if leaf and len(leaf) != len(rows):
        ls = collections.Counter(r['status'] for r in leaf)
        p(f"  leaves: {len(leaf)}: pass {ls['pass'] + ls['pass-escape']}, FAIL {ls['fail']}, n/a {ls['na']}, "
          f"crash {ls['crash']}")

    fc, nc, sc = collections.Counter(), collections.Counter(), collections.Counter()
    for r in rows:
        for k in r.get('fail_classes', {}):
            fc[k] += 1
        for k, v in r.get('na_reasons', {}).items():
            nc[k] += v
        for k in r.get('soft', {}):
            sc[k] += 1
    p('')
    p('fail classes (functions): ' + (', '.join(f'{k} {v}' for k, v in fc.most_common()) or '-'))
    p('n/a reasons (seeds): ' + (', '.join(f'{k} {v}' for k, v in nc.most_common()) or '-'))
    p('soft differences, not failures (functions): ' + (', '.join(f'{k} {v}' for k, v in sc.most_common()) or '-'))
    p('  af: AF differs; flags-undef: a flag the function may leave undefined differs; stack-dead: bytes below')
    p('  the entry rsp (the callee\'s dead frame) differ')

    fails = [r for r in rows if r['status'] == 'fail']
    groups = collections.defaultdict(list)
    for r in fails:
        d = r.get('details') or [{}]
        # register numbers do not separate causes: xmm3 and xmm7 failing alike are one group
        key = ' '.join(sorted({re.sub(r'^(xmm|ymmhi)\d+$', r'\1*', c) for c in d[0].get('classes', '?').split()}))
        groups[key].append(r)
    mn = {}
    if mnemonics:
        for r in rows:
            if r['status'] in ('pass', 'pass-escape', 'fail'):
                off = int(r['fn'], 16)
                try:
                    mn[off] = mnemonics(off)
                except Exception:  # noqa: BLE001 (report anyway)
                    pass
    passing = [int(r['fn'], 16) for r in rows if r['status'] in ('pass', 'pass-escape')]
    pass_count = collections.Counter(m for off in passing for m in mn.get(off, ()))

    def size(r):
        f = facts.get(int(r['fn'], 16), {})
        return f.get('insns', 10 ** 6), f.get('size', 10 ** 6)

    if groups:
        p('')
        p('== failure groups (by the first failing seed\'s classes; reproducer = smallest function) ==')
    for gi, (key, rs) in enumerate(sorted(groups.items(), key=lambda kv: -len(kv[1])), 1):
        rs.sort(key=size)
        p('')
        p(f'[G{gi}] {key}: {len(rs)} functions')
        classes = set(key.split())
        note = NOTES['nan'] if classes <= NAN else next((NOTES[c] for c in classes if c in NOTES), None)
        if note:
            p(f'  note: {note}')
        if mn:
            gc = collections.Counter(m for r in rs for m in mn.get(int(r['fn'], 16), ()))
            score = []
            for m, c in gc.items():
                share = c / len(rs)
                rate = c / (c + pass_count[m])
                if share >= 0.3:
                    score.append((rate * share, m, share, rate))
            score.sort(reverse=True)
            if score:
                p('  suspect mnemonics (share of this group / fail rate among tested functions using it): ' +
                  ', '.join(f'{m} {100 * s:.0f}%/{100 * fr:.0f}%' for _, m, s, fr in score[:8]))
        r = rs[0]
        d = r['details'][0] if r.get('details') else {}
        f = facts.get(int(r['fn'], 16), {})
        p(f"  reproducer: {r['fn']} ({f.get('insns', '?')} insns, {f.get('size', '?')} bytes), seed {d.get('seed')}, "
          f"failing seeds {r['fail']}/{r['pass'] + r['fail'] + r['na'] + r['escape']}")
        p(f"    rerun: {a.bin} --image <boot-linked.bin> --fn {r['fn']} --seed {d.get('seed')} --verbose --no-fork")
        for x in d.get('diffs', []):
            p(f'    diff: {x}')
        if d.get('in'):
            p(f"    in: {d['in']}")
        if listing:
            try:
                for line in listing(int(r['fn'], 16))[:60]:
                    p(f'    | {line}')
            except Exception as e:  # noqa: BLE001
                p(f'    (no disassembly: {e})')
        off = int(r['fn'], 16)
        if off in chunk_of:
            body = generated_c(a.out_dir, chunk_of[off], off)
            if body:
                p(f'    generated ({chunk_of[off]}):')
                for line in body:
                    p(f'    C {line}')
        others = [x['fn'] for x in rs[1:a.examples + 1]]
        if others:
            p(f"  more: {' '.join(others)}{' ...' if len(rs) > a.examples + 1 else ''}")

    crashes = [r for r in rows if r['status'] == 'crash']
    if crashes:
        p('')
        p('== crashes (the child process died: generated code corrupted the harness, or a timeout) ==')
        for r in crashes[:100]:
            p(f"  {r['fn']} seed {r.get('seed')}: {r.get('why')}")
    esc = [r for r in rows if r['status'] in ('escape', 'pass-escape')]
    if esc:
        p('')
        p(f'== functions that reached b4s_recomp_escape: {len(esc)} ==')
        p('  ' + ' '.join(r['fn'] for r in esc[:200]))
    if a.manifest:
        p('')
        p(f'manifest: {a.manifest}')
    print('\n'.join(out))


if __name__ == '__main__':
    main()
