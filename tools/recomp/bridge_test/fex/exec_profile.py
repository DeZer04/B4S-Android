"""Where the arm64 instructions of a fex_harness scenario go: reads qemu's `-d exec` log (one line per executed
instruction with -one-insn-per-tb) on stdin, counts instructions per symbol of the static binary (`llvm-nm -n`
output in argv[1]); addresses outside it are FEX's JIT code ("JIT code"). Writes `count<TAB>symbol` lines.
Run twice (n1, n2 iterations) and subtract to get the per-iteration profile (run_fex.sh profile)."""
import bisect
import collections
import re
import sys

syms = []
for line in open(sys.argv[1]):
    parts = line.split()
    if len(parts) >= 3 and parts[1] in 'tTwW':
        syms.append((int(parts[0], 16), parts[2]))
syms.sort()
starts = [s[0] for s in syms]
lo, hi = (syms[0][0], syms[-1][0] + 0x10000) if syms else (0, 0)
pcs = collections.Counter()
pat = re.compile(r'^Trace \d+: 0x[0-9a-f]+ \[[0-9a-f]+/([0-9a-f]+)/')
for line in sys.stdin:
    m = pat.match(line)
    if m:
        pcs[int(m.group(1), 16)] += 1
out = collections.Counter()
for pc, n in pcs.items():
    if lo <= pc < hi:
        i = bisect.bisect_right(starts, pc) - 1
        out[syms[i][1] if i >= 0 else '?'] += n
    else:
        out['JIT code'] += n
for name, n in out.items():
    print(f'{n}\t{name}')
