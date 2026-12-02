"""Builds the difftest function list from the generated table and candidates.jsonl (README.md).

usage: python3 pick.py --candidates candidates.jsonl --table table.txt --mode leaf|all|table|list [--list FILE]
           [--skip-escapes manifest.jsonl] [--manifest manifest.jsonl]

  leaf   table functions that candidates.py calls leaves (decoded, no call / tail jump / indirect jump),
         without nondeterministic or trapping system instructions (rdtsc, cpuid, int3...)
  all    every table function (b4s_recomp_call runs callees natively; import calls are emulated)
  table  same as all, in table order
  list   the offsets of --list (first word of each line), in that order

--skip-escapes drops the functions the lifter's manifest lists with escapes (bridge mode: the runtime
aborts at an escape). --manifest gives the size (s=) of functions candidates.py does not cover (the
linked modules, which have no FDE in the eboot). Prints "<hex offset> [L] [u=<hex>] [s=<size>] [g=<hex>,...]" lines (difftest --list): L
marks a leaf (any b4s_recomp_call fails it), u the RFLAGS bits it may leave undefined, s its size in
bytes, g the globals it addresses.
"""
import argparse
import json


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--candidates', required=True)
    ap.add_argument('--table', required=True)
    ap.add_argument('--mode', default='leaf', choices=('leaf', 'all', 'table', 'list'))
    ap.add_argument('--list')
    ap.add_argument('--skip-escapes')
    ap.add_argument('--manifest')
    a = ap.parse_args()
    msize = {}
    if a.manifest:
        for line in open(a.manifest):
            m = json.loads(line)
            if 'variant' not in m:
                msize[int(str(m['off']), 16)] = m.get('size', 0)
    skip = set()
    if a.skip_escapes:
        for line in open(a.skip_escapes):
            m = json.loads(line)
            if m.get('escapes'):
                skip.add(int(str(m['off']), 16))
    facts = {}
    for line in open(a.candidates):
        f = json.loads(line)
        facts[int(f['off'], 16)] = f
    table = [int(x, 16) for x in open(a.table).read().split()]
    if a.mode == 'list':
        offs = []
        for line in open(a.list):
            w = line.split()
            if w and not w[0].startswith('#'):
                offs.append(int(w[0].removeprefix('g_'), 16))
    elif a.mode == 'table':
        offs = table
    else:
        offs = sorted(set(table))
    for off in offs:
        if off in skip:
            continue
        f = facts.get(off)
        if a.mode == 'leaf' and not (f and f['leaf'] and not f['sys'] and not f['sse4a']):
            continue
        words = [f'{off:x}']
        if f:
            if f['leaf']:
                words.append('L')
            words.append(f"u={f['uflags']:x}")
            words.append(f"s={f['size']}")
            if f.get('globals'):
                words.append('g=' + ','.join(f['globals']))
        elif msize.get(off):
            words.append(f's={msize[off]}')
        print(' '.join(words))


if __name__ == '__main__':
    main()
