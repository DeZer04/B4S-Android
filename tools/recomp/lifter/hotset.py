"""Pick a "hot set" of guest functions to recompile first: the busiest functions of a JIT profile
(tools/phone/jit_profile.py report, per thread) plus what they call, keeping only functions the lifter
translates without escapes.

    python3 -I hotset.py --eboot eboot.bin --manifest out/all/manifest.jsonl --out hot.txt
                         jitprof-<pid>.txt [more reports] [--top 60] [--min-share 0.005] [--depth 3]

Writes one image offset per line (with the reason as a comment) for lift.py --funcs hot.txt.
"""
import argparse
import collections
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent.parent / 'phone'))
import jit_profile  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('reports', nargs='+')
    ap.add_argument('--eboot', required=True)
    ap.add_argument('--manifest', required=True, help='manifest.jsonl of a full lift (--funcs all)')
    ap.add_argument('--out', required=True)
    ap.add_argument('--top', type=int, default=60, help='functions per thread')
    ap.add_argument('--min-share', type=float, default=0.005, help='minimum %% of a thread\'s samples')
    ap.add_argument('--depth', type=int, default=3, help='levels of direct callees to add')
    ap.add_argument('--max', type=int, default=4000, help='stop adding callees beyond this many functions')
    a = ap.parse_args()

    funcs = jit_profile.functions(jit_profile.Image(a.eboot))
    man = {}
    for line in open(a.manifest, encoding='utf-8'):
        r = json.loads(line)
        man[int(r['off'], 16)] = r

    def ok(off):
        r = man.get(off)
        return r is not None and r.get('escapes', 1) == 0 and 'lift_error' not in r

    seeds = collections.OrderedDict()
    share = collections.Counter()
    for rep in a.reports:
        head, threads = jit_profile.read_report(rep)
        jit_profile.attribute(head, threads, funcs, {})
        total = sum(t['samples'] for t in threads) or 1
        for t in threads:
            n = t['samples'] or 1
            for label, count in t['funcs'].most_common(a.top):
                if not label.startswith('0x'):
                    continue
                if 100 * count / n < a.min_share:
                    break
                off = int(label.split()[0], 16)
                share[off] += 100 * count / total
                seeds.setdefault(off, f'profile {t["name"]} {100 * count / n:.2f} %')
    chosen = collections.OrderedDict()
    skipped = []
    for off, why in seeds.items():
        if ok(off):
            chosen[off] = why
        else:
            skipped.append(off)
    frontier = list(chosen)
    for depth in range(1, a.depth + 1):
        nxt = []
        for off in frontier:
            r = man.get(off, {})
            for t in r.get('calls', []) + r.get('tail_jumps', []):
                c = int(t, 16)
                if c in chosen or c not in man or len(chosen) >= a.max:
                    continue
                if ok(c):
                    chosen[c] = f'callee (depth {depth}) of {off:#x}'
                    nxt.append(c)
        frontier = nxt
    with open(a.out, 'w', encoding='utf-8') as fh:
        fh.write(f'# hot set: {len(chosen)} functions ({len(seeds)} profile seeds, {len(skipped)} seeds with '
                 f'escapes skipped: {" ".join(hex(s) for s in skipped)})\n')
        for off, why in chosen.items():
            fh.write(f'{off:#x}  # {why}\n')
    cover = sum(share[o] for o in chosen)
    print(f'{len(chosen)} functions; profile seeds {len(seeds)}, skipped {len(skipped)}; '
          f'they hold {cover:.1f} % of all guest samples')


if __name__ == '__main__':
    main()
