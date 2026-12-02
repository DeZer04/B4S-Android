"""Which guest functions the game's threads spend their CPU in, from a B4S_JIT_PROFILE report.

The runtime (b4s/cpu_fex.cpp, B4S_JIT_PROFILE=<Hz>) samples each guest thread's CPU time and writes
jitprof-<pid>.txt next to game.log: per thread, counts of guest RIPs (R), HLE imports (H) and other
host code (P). This maps the RIPs to the eboot's functions, taken from its unwind table
(.eh_frame_hdr / .eh_frame FDEs: every function of the v1.02 eboot has one, 48,537 in all), and
prints the busiest functions per thread and over all threads.

    python -I tools/phone/jit_profile.py jitprof-1234.txt [--eboot F:/PS4/CUSA01159/uroot/eboot.bin]
        [--top 25] [--names names.txt] [--thread NAME]
    python -I tools/phone/jit_profile.py --self-test [--eboot ...]

--import-names (default build/out/import_names.txt) turns NIDs into symbol names.
--names: optional "<image offset hex> <name>" lines (functions found by hand, e.g. uMovie's 0xb3b160).
Functions print as their image offset (the eboot's own vaddr, as in make_patches.py and the RE notes).
"""
import argparse
import collections
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'bbprobe'))
import prepare  # noqa: E402

PT_LOAD, PT_GNU_EH_FRAME = 1, 0x6474E550
DW_EH_PE_omit = 0xFF
DEFAULT_EBOOT = 'F:/PS4/CUSA01159/uroot/eboot.bin'
DEFAULT_NIDS = Path(__file__).resolve().parent.parent.parent / 'build' / 'out' / 'import_names.txt'


class Image:
    """The eboot's loadable segments, read by virtual address."""

    def __init__(self, path):
        elf, _, ph, _, _ = prepare.parse_self(Path(path).read_bytes())
        self.elf = elf
        self.loads = [p for p in ph if p['type'] == PT_LOAD and p['filesz']]
        self.eh = next((p for p in ph if p['type'] == PT_GNU_EH_FRAME), None)
        if not self.eh:
            raise SystemExit(f'{path}: no PT_GNU_EH_FRAME (unwind table) program header')

    def read(self, vaddr, size):
        for p in self.loads:
            if p['vaddr'] <= vaddr and vaddr + size <= p['vaddr'] + p['filesz']:
                at = p['offset'] + vaddr - p['vaddr']
                return self.elf[at:at + size]
        raise ValueError(f'vaddr {vaddr:#x}+{size:#x} not in a loaded segment')


def uleb(img, at):
    value = shift = 0
    while True:
        byte = img.read(at, 1)[0]
        at += 1
        value |= (byte & 0x7F) << shift
        shift += 7
        if not byte & 0x80:
            return value, at


def sleb(img, at):
    value = shift = 0
    while True:
        byte = img.read(at, 1)[0]
        at += 1
        value |= (byte & 0x7F) << shift
        shift += 7
        if not byte & 0x80:
            if byte & 0x40:
                value -= 1 << shift
            return value, at


def encoded(img, at, enc, datarel=0):
    """A DW_EH_PE-encoded pointer at vaddr `at`: (value, next vaddr)."""
    fmt = enc & 0x0F
    if fmt == 0x01:
        value, nxt = uleb(img, at)
    elif fmt == 0x09:
        value, nxt = sleb(img, at)
    else:
        code, size = {0x00: ('<Q', 8), 0x02: ('<H', 2), 0x03: ('<I', 4), 0x04: ('<Q', 8),
                      0x0A: ('<h', 2), 0x0B: ('<i', 4), 0x0C: ('<q', 8)}[fmt]
        value, nxt = struct.unpack(code, img.read(at, size))[0], at + size
    app = enc & 0x70
    if app == 0x10:      # pcrel
        value += at
    elif app == 0x30:    # datarel (.eh_frame_hdr)
        value += datarel
    elif app not in (0x00,):
        raise ValueError(f'pointer encoding {enc:#x} not handled')
    return value & 0xFFFFFFFFFFFFFFFF, nxt


def cie_fde_encoding(img, cie, cache):
    """The FDE pointer encoding from a CIE's augmentation ('R'), DW_EH_PE_absptr without one."""
    if cie in cache:
        return cache[cie]
    length = struct.unpack('<I', img.read(cie, 4))[0]
    at = cie + 4 + (8 if length == 0xFFFFFFFF else 0) + 4  # length (+64-bit), CIE id
    version = img.read(at, 1)[0]
    at += 1
    aug = b''
    while (c := img.read(at, 1)) != b'\0':
        aug += c
        at += 1
    at += 1
    _, at = uleb(img, at)   # code alignment
    _, at = sleb(img, at)   # data alignment
    if version == 1:
        at += 1             # return address register
    else:
        _, at = uleb(img, at)
    enc = 0x00
    if aug.startswith(b'z'):
        _, at = uleb(img, at)  # augmentation data length
        for c in aug[1:]:
            if c == ord('R'):
                enc = img.read(at, 1)[0]
                at += 1
            elif c == ord('P'):
                penc = img.read(at, 1)[0]
                _, at = encoded(img, at + 1, penc & 0x7F)
            elif c == ord('L'):
                at += 1
            elif c in (ord('S'), ord('B')):
                pass
            else:
                break
    cache[cie] = enc
    return enc


def functions(img):
    """Sorted [(start, end)] image offsets of every function with an FDE."""
    hdr = img.eh['vaddr']
    version, ptr_enc, count_enc, table_enc = img.read(hdr, 4)
    if version != 1 or table_enc == DW_EH_PE_omit or count_enc == DW_EH_PE_omit:
        raise SystemExit('.eh_frame_hdr has no search table')
    _, at = encoded(img, hdr + 4, ptr_enc, hdr)
    count, at = encoded(img, at, count_enc, hdr)
    cies, out = {}, []
    for _ in range(count):
        start, at = encoded(img, at, table_enc, hdr)
        fde, at = encoded(img, at, table_enc, hdr)
        length = struct.unpack('<I', img.read(fde, 4))[0]
        field = fde + 4 + (8 if length == 0xFFFFFFFF else 0)
        cie = field - struct.unpack('<I', img.read(field, 4))[0]
        enc = cie_fde_encoding(img, cie, cies)
        _, nxt = encoded(img, field + 4, enc)
        size, _ = encoded(img, nxt, enc & 0x0F)   # the range: same format, no pc-relative part
        out.append((start, start + size))
    out.sort()
    return out


def import_names(path):
    """NID -> symbol from build/out/import_names.txt ("NID library symbol"); {} without the file."""
    out = {}
    if path and Path(path).is_file():
        for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
            words = line.split()
            if len(words) >= 3 and not line.startswith('#'):
                out[words[0]] = words[2]
    return out


def hle_label(name, nids):
    """"JTvBflhYazQ#libkernel#libkernel inline" -> "sceKernelWaitEventFlag inline" when the NID is known."""
    nid, _, rest = name.partition('#')
    suffix = ' inline' if name.endswith(' inline') else ''
    return nids[nid] + suffix if nid in nids else name


def read_report(path, nids=None):
    """(header dict, [thread dict]) from jitprof-<pid>.txt."""
    nids = nids or {}
    head, threads, cur = {}, [], None
    for raw in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
        line = raw.strip()
        if not line or line.startswith('#'):
            continue
        words = line.split()
        if words[0] in ('version', 'pid', 'image'):
            if words[0] == 'pid':
                head.update(pid=int(words[1]), hz=int(words[3]), seconds=float(words[5]))
            elif words[0] == 'image':
                head.update(image=int(words[1], 16), image_size=int(words[2], 16))
            continue
        if words[0] == 'thread':
            cur = dict(tid=int(words[1]), name=words[2], samples=int(words[4]), lost=int(words[6]),
                       rips=collections.Counter(), hle=collections.Counter(), host=collections.Counter())
            threads.append(cur)
            continue
        if cur is None:
            continue
        count, kind, rest = int(words[0]), words[1], line.split(None, 2)[2]
        if kind == 'R':
            cur['rips'][int(rest, 16)] += count
        elif kind == 'H':
            cur['hle'][hle_label(rest, nids)] += count
        else:
            cur['host'][rest] += count
    return head, threads


def attribute(head, threads, funcs, names):
    """Per thread: Counter of function labels for its guest samples."""
    import bisect
    starts = [f[0] for f in funcs]
    base, size = head.get('image', 0), head.get('image_size', 0)
    for t in threads:
        per = collections.Counter()
        for rip, count in t['rips'].items():
            off = rip - base
            if not base or off < 0 or (size and off >= size):
                per[f'outside the eboot ({rip:#x})'] += count   # e.g. a module's code, the stub area
                continue
            i = bisect.bisect_right(starts, off) - 1
            if i >= 0 and off < funcs[i][1]:
                label = f'{funcs[i][0]:#x}'
                per[f'{label} {names[funcs[i][0]]}' if funcs[i][0] in names else label] += count
            else:
                per[f'no FDE near {off & ~0xFFF:#x}'] += count
        t['funcs'] = per


def report(head, threads, top, only=None):
    total = sum(t['samples'] for t in threads) or 1
    print(f"jitprof pid {head.get('pid')}: {head.get('seconds', 0):.0f} s at {head.get('hz')} Hz, "
          f"{total} samples ({total / max(head.get('hz', 1), 1) / max(head.get('seconds', 1), 1):.2f} "
          f"cores of guest-thread CPU), image {head.get('image', 0):#x}")
    allfuncs = collections.Counter()
    for t in threads:
        allfuncs.update(t['funcs'])
    if not only:
        print(f'\n== all guest threads: top {top} functions (% of all samples)')
        for label, count in allfuncs.most_common(top):
            print(f'{100 * count / total:6.2f} %  {label}')
    for t in sorted(threads, key=lambda t: -t['samples']):
        if only and only not in t['name']:
            continue
        n = t['samples'] or 1
        guest, hle, host = sum(t['rips'].values()), sum(t['hle'].values()), sum(t['host'].values())
        print(f"\n== {t['name']} (tid {t['tid']}): {t['samples']} samples, {100 * t['samples'] / total:.1f} % of all;"
              f" guest code {100 * guest / n:.0f} %, HLE {100 * hle / n:.0f} %, other host {100 * host / n:.0f} %"
              + (f", lost {t['lost']}" if t['lost'] else ''))
        for label, count in t['funcs'].most_common(top):
            print(f'{100 * count / n:6.2f} %  {label}')
        for what, counter in (('HLE', t['hle']), ('host', t['host'])):
            for label, count in counter.most_common(5):
                print(f'{100 * count / n:6.2f} %  [{what}] {label}')


def self_test(eboot, nids):
    funcs = functions(Image(eboot))
    print(f'{eboot}: {len(funcs)} functions with FDEs, '
          f'{sum(e - s for s, e in funcs) / 1e6:.1f} MB of code in their ranges')
    assert len(funcs) > 1000 and all(s <= e for s, e in funcs)
    zero = sum(1 for s, e in funcs if s == e)
    if zero:
        print(f'{zero} FDEs with an empty range')
    base = 0x800000000
    sized = [f for f in funcs if f[1] - f[0] >= 16]
    a, b, c = sized[100], sized[len(sized) // 2], sized[-5]
    text = ('# test\nversion 1\npid 1 hz 1000 seconds 10.0\n'
            f'image {base:#x} 0x2000000\n'
            'thread 11 main samples 1000 lost 0\n'
            f'600 R {base + a[0]:x}\n100 R {base + a[0] + (a[1] - a[0]) // 2:x}\n'
            f'200 R {base + b[0] + 1:x}\n'
            '60 H sceKernelWaitEventFlag\n7 H JTvBflhYazQ#libkernel#libkernel\n5 H Q3VBxCXhUHs#libc#libc inline\n'
            '40 P libmain.so!memcpy\n'
            'thread 12 JobThread samples 10 lost 0\n'
            f'10 R {base + c[0]:x}\n')
    with tempfile.TemporaryDirectory() as d:
        path = Path(d) / 'jitprof-1.txt'
        path.write_text(text)
        head, threads = read_report(path, nids)
    attribute(head, threads, funcs, {a[0]: 'test_a'})
    main = threads[0]['funcs']
    assert main[f'{a[0]:#x} test_a'] == 700, main
    assert main[f'{b[0]:#x}'] == 200, main
    assert threads[1]['funcs'][f'{c[0]:#x}'] == 10
    assert threads[0]['hle']['sceKernelWaitEventFlag'] == (67 if nids else 60), threads[0]['hle']
    assert threads[0]['host']['libmain.so!memcpy'] == 40
    report(head, threads, 5)
    print('\nself-test passed')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('report', nargs='?')
    ap.add_argument('--eboot', default=DEFAULT_EBOOT)
    ap.add_argument('--top', type=int, default=25)
    ap.add_argument('--names')
    ap.add_argument('--import-names', default=str(DEFAULT_NIDS), help='NID names (build/out/import_names.txt)')
    ap.add_argument('--thread', help='only threads whose name contains this')
    ap.add_argument('--self-test', action='store_true')
    a = ap.parse_args()
    if a.self_test:
        self_test(a.eboot, import_names(a.import_names))
        return
    if not a.report:
        ap.error('a jitprof-<pid>.txt report is needed')
    names = {}
    if a.names:
        for line in Path(a.names).read_text().splitlines():
            if line.strip() and not line.startswith('#'):
                off, name = line.split(None, 1)
                names[int(off, 16)] = name.strip()
    head, threads = read_report(a.report, import_names(a.import_names))
    attribute(head, threads, functions(Image(a.eboot)), names)
    report(head, threads, a.top, a.thread)


if __name__ == '__main__':
    main()
