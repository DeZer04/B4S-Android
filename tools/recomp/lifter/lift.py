"""Static recompiler front end: lifts the eboot's x86-64 functions to C (runtime/recomp/include/b4s_recomp.h).

    python3 -I lift.py --eboot eboot.bin --funcs all|leaf|<file of image offsets>|<a-b>|<off> --out DIR
                       [--jobs 8] [--exit-flags all|none] [--chunk-insns 30000] [--chunk-funcs 400]
                       [--emitted-scope selected|all]

Output (derived from the game: keep it out of git and out of the APK):
    DIR/chunk_NNN.c      generated functions `void g_<off>(B4SRecompCtx *c)`
    DIR/table.c          b4s_recomp_table[] (sorted by image offset) and b4s_recomp_abi
    DIR/manifest.jsonl   one JSON object per function (for the differential tests)
    DIR/coverage.md      coverage report (escapes, missing mnemonics, undecoded bytes)
    DIR/funcs.txt        image offsets of the lifted functions

The function list is the eboot's .eh_frame FDE table (tools/phone/jit_profile.py). See README.md.
"""
import argparse
import collections
import json
import multiprocessing as mp
import os
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent.parent / 'phone'))
import jit_profile  # noqa: E402
import decode  # noqa: E402
import emit  # noqa: E402

_G = {}


def _init(eboot, emitted, starts, exit_flags):
    img = jit_profile.Image(eboot)
    _G['img'] = img
    _G['dec'] = decode.Decoder(img.read)
    _G['ctx'] = emit.Context(emitted, starts, exit_flags)


def _decode_batch(funcs):
    dec = _G['dec']
    out = []
    for s, e in funcs:
        try:
            f = dec.function(s, e)
            out.append((s, f.leaf, len(f.insns)))
        except Exception:   # noqa: BLE001
            out.append((s, False, 0))
    return out


def _undecoded(f, img):
    """Bytes of the FDE range not covered by decoded instructions: (table, padding, other)."""
    covered = bytearray(f.end - f.start)
    for i in f.insns.values():
        lo, hi = max(i.a, f.start) - f.start, min(i.end, f.end) - f.start
        covered[lo:hi] = b'\1' * (hi - lo)
    table = pad = other = 0
    intab = bytearray(f.end - f.start)
    for t, n, _ in f.tables.values():
        lo, hi = max(t, f.start) - f.start, min(t + 4 * n, f.end) - f.start
        if hi > lo:
            intab[lo:hi] = b'' * (hi - lo)
    code = img.read(f.start, f.end - f.start)
    for k in range(len(covered)):
        if covered[k]:
            continue
        if intab[k]:
            table += 1
        elif code[k] in (0x90, 0xCC, 0x00, 0x66, 0x0F, 0x1F, 0x40, 0x44, 0x80, 0x84, 0x2E):
            pad += 1   # nop/int3/zero fill and multi-byte nop bytes
        else:
            other += 1
    return table, pad, other


def _lift_chunk(job):
    cid, funcs, outdir, eboot_name = job
    dec, ctx, img = _G['dec'], _G['ctx'], _G['img']
    texts = []
    manifest = []
    stats = collections.Counter()
    esc = collections.Counter()
    refs = set()
    t0 = time.time()
    for s, e in funcs:
        info = None
        err = None
        tf = time.time()
        try:
            f = dec.function(s, e)
            L = emit.FuncLifter(f, ctx)
            code = L.build()
            info = L.info
            tb, pb, ob = _undecoded(f, img)
            stats['undecoded_table_bytes'] += tb
            stats['undecoded_pad_bytes'] += pb
            stats['undecoded_other_bytes'] += ob
            if ob:
                stats['funcs_with_other_undecoded'] += 1
            leaf = f.leaf
            ninsn = len(f.insns)
            tables = len(f.tables)
        except Exception as ex:   # noqa: BLE001  (a lifter bug must not break the whole output)
            err = f'{type(ex).__name__}: {ex}'
            code = (f'void g_{s:x}(B4SRecompCtx *c)\n{{\n    /* lifter error: {err.replace("*/", "")} */\n'
                    f'    c->rip = B4S_IMG({s:#x}); b4s_recomp_escape(c, B4S_IMG({s:#x}));\n}}\n')
            leaf, ninsn, tables = False, 0, 0
            stats['lift_errors'] += 1
        texts.append(code)
        rec = {'off': f'{s:#x}', 'size': e - s, 'file': f'chunk_{cid:03d}.c', 'insns': ninsn, 'leaf': leaf,
               'lift_ms': round(1000 * (time.time() - tf), 1)}
        if info is not None:
            for t in info['calls_direct'] + info['tail_jumps']:
                if t in ctx.emitted and not (s <= t < e):
                    refs.add(t)
            escs = info['escape_insns']
            for x in escs:
                esc[x] += 1
            rec.update(escapes=info['escapes'], escape_insns=sorted(set(escs)),
                       writes_mem=info['writes_mem'], writes_stack=info['writes_stack'],
                       reads_globals=info['reads_globals'], rip_refs=info['rip_refs'],
                       calls=[f'{t:#x}' for t in sorted(set(info['calls_direct']))],
                       calls_indirect=info['calls_indirect'], calls_import=info['calls_import'],
                       tail_jumps=[f'{t:#x}' for t in sorted(set(info['tail_jumps']))],
                       jmp_indirect=info['jmp_indirect'], switches=info['switches'], tables=tables,
                       undecodable=info['bad'], locked_rmw=info['mem_rmw_lock'])
            rec['self_contained'] = (leaf and not info['tail_jumps'] and not info['jmp_indirect']
                                     and not info['escapes'] and not info['calls_import'])
            stats['funcs'] += 1
            stats['insns'] += ninsn
            if info['escapes'] == 0:
                stats['zero_escape'] += 1
                if leaf:
                    stats['zero_escape_leaf'] += 1
            if leaf:
                stats['leaf'] += 1
            stats['escape_sites'] += info['escapes']
            stats['switches'] += info['switches']
            stats['jmp_indirect'] += info['jmp_indirect']
            if rec['self_contained']:
                stats['self_contained'] = stats['self_contained'] + 1
        else:
            rec.update(escapes=1, lift_error=err, escape_insns=['(lifter error)'])
            esc['(lifter error)'] += 1
        manifest.append(rec)
    own = {s for s, _ in funcs}
    head = [f'/* generated by tools/recomp/lifter/lift.py from {eboot_name}: derived from the game code,',
            ' * never commit or distribute (build/recomp/ or ~/ag/recomp/lift/out/ only). */',
            '#include "b4s_x86_ops.h"', '']
    protos = sorted(own | refs)
    head += [f'void g_{t:x}(B4SRecompCtx *c);' for t in protos]
    head.append('')
    text = '\n'.join(head) + '\n' + '\n'.join(texts)
    path = Path(outdir) / f'chunk_{cid:03d}.c'
    path.write_text(text, encoding='utf-8')
    stats['c_bytes'] += len(text)
    stats['seconds'] += time.time() - t0
    return cid, manifest, stats, esc


def parse_funcs(spec, funcs):
    if spec in ('all', 'leaf'):
        return funcs
    by = {s: (s, e) for s, e in funcs}
    if os.path.isfile(spec):
        want = []
        for line in Path(spec).read_text().splitlines():
            line = line.split('#')[0].strip()
            if line:
                want.append(int(line.split()[0], 16))
        return [by[w] for w in want if w in by]
    if '-' in spec:
        lo, hi = (int(x, 16) for x in spec.split('-'))
        return [f for f in funcs if lo <= f[0] < hi]
    off = int(spec, 16)
    return [by[off]] if off in by else []


def chunks(sel, max_insns, max_funcs, sizes):
    out, cur, n = [], [], 0
    for f in sel:
        k = sizes.get(f[0], (f[1] - f[0]) // 4)
        if cur and (n + k > max_insns or len(cur) >= max_funcs):
            out.append(cur)
            cur, n = [], 0
        cur.append(f)
        n += k
    if cur:
        out.append(cur)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--eboot', required=True)
    ap.add_argument('--funcs', default='all')
    ap.add_argument('--out', required=True)
    ap.add_argument('--jobs', type=int, default=8)
    ap.add_argument('--exit-flags', choices=('all', 'none'), default='all',
                    help='materialize all status flags in c->rflags at calls/returns (contract) or not')
    ap.add_argument('--chunk-insns', type=int, default=30000)
    ap.add_argument('--chunk-funcs', type=int, default=400)
    ap.add_argument('--emitted-scope', choices=('selected', 'all'), default='selected',
                    help="'all': direct calls use g_ for every eboot function (link with a full output)")
    a = ap.parse_args()

    t0 = time.time()
    img = jit_profile.Image(a.eboot)
    funcs = [(s, e) for s, e in jit_profile.functions(img) if e > s]
    starts = frozenset(s for s, _ in funcs)
    sel = parse_funcs(a.funcs, funcs)
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    for old in out.glob('chunk_*.c'):
        old.unlink()
    jobs = max(1, a.jobs)
    sizes = {}
    if a.funcs == 'leaf':
        with mp.Pool(jobs, _init, (a.eboot, frozenset(), starts, a.exit_flags == 'all')) as pool:
            batches = [sel[k:k + 500] for k in range(0, len(sel), 500)]
            leafs = set()
            for res in pool.imap_unordered(_decode_batch, batches):
                for s, leaf, n in res:
                    sizes[s] = n
                    if leaf:
                        leafs.add(s)
        sel = [f for f in sel if f[0] in leafs]
    emitted = frozenset(starts if a.emitted_scope == 'all' else (s for s, _ in sel))
    groups = chunks(sel, a.chunk_insns, a.chunk_funcs, sizes)
    name = Path(a.eboot).name
    manifest = []
    stats = collections.Counter()
    esc = collections.Counter()
    t1 = time.time()
    with mp.Pool(jobs, _init, (a.eboot, emitted, starts, a.exit_flags == 'all')) as pool:
        work = [(k, g, str(out), name) for k, g in enumerate(groups)]
        # big chunks first for load balance
        work.sort(key=lambda w: -sum(e - s for s, e in w[1]))
        for cid, man, st, es in pool.imap_unordered(_lift_chunk, work):
            manifest.extend(man)
            stats.update(st)
            esc.update(es)
    t2 = time.time()
    manifest.sort(key=lambda r: int(r['off'], 16))
    with open(out / 'manifest.jsonl', 'w', encoding='utf-8') as fh:
        for r in manifest:
            fh.write(json.dumps(r, separators=(',', ':')) + '\n')
    (out / 'funcs.txt').write_text(''.join(f'{r["off"]}\n' for r in manifest))
    tab = ['/* generated by tools/recomp/lifter/lift.py: derived from the game code, never distribute */',
           '#include "b4s_recomp.h"', '']
    offs = [int(r['off'], 16) for r in manifest]
    tab += [f'void g_{o:x}(B4SRecompCtx *c);' for o in offs]
    tab += ['', 'const B4SRecompEntry b4s_recomp_table[] = {']
    tab += [f'    {{{o:#x}ull, g_{o:x}}},' for o in offs]
    tab += ['    {0, 0}', '};', 'const unsigned b4s_recomp_abi = B4S_RECOMP_ABI;',
            f'const unsigned b4s_recomp_count = {len(offs)};', '']
    (out / 'table.c').write_text('\n'.join(tab), encoding='utf-8')
    report(out, a, manifest, stats, esc, t1 - t0, t2 - t1, len(groups))


def report(out, a, manifest, stats, esc, t_prep, t_lift, nchunks):
    n = len(manifest)
    lines = [f'# lifter coverage ({Path(a.eboot).name}, --funcs {a.funcs}, --exit-flags {a.exit_flags})', '']
    lines.append(f'- functions: {n}, instructions: {stats["insns"]:,}, chunks: {nchunks}, '
                 f'C: {stats["c_bytes"] / 1e6:.1f} MB')
    lines.append(f'- lift time: {t_lift:.1f} s wall ({stats["seconds"]:.0f} s CPU in workers), '
                 f'preparation {t_prep:.1f} s')
    lines.append(f'- functions with zero escapes: {stats["zero_escape"]} ({100 * stats["zero_escape"] / max(n, 1):.1f} %)'
                 f'; leaf functions: {stats["leaf"]}, of them zero escapes: {stats["zero_escape_leaf"]}')
    lines.append(f'- self-contained (leaf, no tail jump / indirect jump / import / escape): {stats["self_contained"]}')
    lines.append(f'- escape sites: {stats["escape_sites"]}; resolved switch tables: {stats["switches"]}; '
                 f'unresolved indirect jumps (runtime dispatch): {stats["jmp_indirect"]}; '
                 f'lifter errors: {stats["lift_errors"]}')
    lines.append(f'- FDE bytes not decoded: jump tables {stats["undecoded_table_bytes"]:,} B, padding '
                 f'{stats["undecoded_pad_bytes"]:,} B, other {stats["undecoded_other_bytes"]:,} B '
                 f'({stats["funcs_with_other_undecoded"]} functions)')
    lines.append('')
    lines.append('## escape reasons (instruction sites)')
    for k, v in esc.most_common(60):
        lines.append(f'- {k}: {v}')
    text = '\n'.join(lines) + '\n'
    (out / 'coverage.md').write_text(text, encoding='utf-8')
    print(text)


if __name__ == '__main__':
    main()
