"""Pick a "hot set" of guest functions to recompile first: the busiest functions of JIT profiles
(tools/phone/jit_profile.py reports, per thread), extra seeds (e.g. the runtime's "calls into FEX by target"
list), plus what they call, keeping only functions the lifter translates without escapes.

    python3 -I hotset.py --eboot eboot.bin --manifest out/all/manifest.jsonl --out hot.txt
                         [jitprof-<pid>.txt ...] [--seeds file] [--image boot-linked.bin]
                         [--top 60] [--min-share 0.005] [--depth 3] [--exclude 0x56060,...]

--seeds: hex image offsets (first word of each line; "0x1557090=497664" lines from game.log work too).
--image: follow calls to import stubs (manifest "imports") to the natively linked module functions they
jump to (needs a manifest made with lift.py --image, which contains the module functions).
--exclude: functions the runtime's loader patches (default: the GPU label waits 0xdbec30 0xdbed20, frame
timing 0x56060, the 60 fps limiter 0xdabe40): their native code would undo the patch.
Writes one image offset per line (with the reason as a comment) for lift.py --funcs hot.txt.
"""
import argparse
import collections
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent.parent / 'phone'))
import jit_profile  # noqa: E402

LOADER_PATCHED = '0xdbec30,0xdbed20,0x56060,0xdabe40'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('reports', nargs='*')
    ap.add_argument('--eboot', required=True)
    ap.add_argument('--manifest', required=True, help='manifest.jsonl of a full lift (--funcs all)')
    ap.add_argument('--out', required=True)
    ap.add_argument('--seeds', action='append', default=[], help='file of extra hex offsets')
    ap.add_argument('--image', help='boot-linked.bin, to follow import stubs into the linked modules')
    ap.add_argument('--top', type=int, default=60, help='functions per thread')
    ap.add_argument('--min-share', type=float, default=0.005, help='minimum %% of a thread\'s samples')
    ap.add_argument('--depth', type=int, default=3, help='levels of direct callees to add')
    ap.add_argument('--max', type=int, default=6000, help='stop adding callees beyond this many functions')
    ap.add_argument('--exclude', default=LOADER_PATCHED, help='comma-separated hex offsets never to include')
    a = ap.parse_args()

    exclude = {int(x, 16) for x in a.exclude.split(',') if x.strip()}
    man = {}
    for line in open(a.manifest, encoding='utf-8'):
        r = json.loads(line)
        man[int(r['off'], 16)] = r
    stub = {}
    if a.image:
        import image as bootimage
        img = bootimage.BootImage(a.image)
        for r in man.values():
            for t in r.get('imports', []):
                t = int(t, 16)
                if t not in stub:
                    stub[t] = img.stub_target(t)

    def ok(off):
        if off in exclude:
            return False
        r = man.get(off)
        if r is None:
            return True     # no FDE (a thunk...): lift.py decodes it; check its coverage.md
        return r.get('escapes', 1) == 0 and 'lift_error' not in r

    seeds = collections.OrderedDict()
    share = collections.Counter()
    if a.reports:
        funcs = jit_profile.functions(jit_profile.Image(a.eboot))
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
    for path in a.seeds:
        for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
            for m in re.finditer(r'0x([0-9a-fA-F]+)(?:=(\d+))?', line.split('#')[0]):
                off = int(m.group(1), 16)
                seeds.setdefault(off, f'seed {Path(path).name}' + (f' ({m.group(2)})' if m.group(2) else ''))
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
            callees = [int(t, 16) for t in r.get('calls', []) + r.get('tail_jumps', [])]
            callees += [stub[int(t, 16)] for t in r.get('imports', []) if stub.get(int(t, 16))]
            for c in callees:
                if c in chosen or c not in man or len(chosen) >= a.max:
                    continue
                if ok(c):
                    chosen[c] = f'callee (depth {depth}) of {off:#x}'
                    nxt.append(c)
        frontier = nxt
    with open(a.out, 'w', encoding='utf-8') as fh:
        fh.write(f'# hot set: {len(chosen)} functions ({len(seeds)} seeds, {len(skipped)} skipped (escapes or '
                 f'loader-patched): {" ".join(hex(s) for s in skipped)})\n')
        for off, why in chosen.items():
            fh.write(f'{off:#x}  # {why}\n')
    cover = sum(share[o] for o in chosen)
    eboot = {s for s, _ in jit_profile.functions(jit_profile.Image(a.eboot))}
    mods = sum(1 for o in chosen if o in man and o not in eboot)
    print(f'{len(chosen)} functions ({mods} in linked modules); seeds {len(seeds)}, skipped {len(skipped)}; '
          f'profile share {cover:.1f} % of all guest samples')


if __name__ == '__main__':
    main()
