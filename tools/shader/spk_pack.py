#!/usr/bin/env python3
"""GCN shader pack from the game's shader packages (offline shader translation, docs/research/shader-offline.md).

The PS4 build keeps its shaders in nativePS4/sa/PS4/*.arc: ARC v7 archives with one zlib-compressed
rShaderPackage entry (type hash 0x02358e1a, magic "SPK\\0"). Each program record holds an sce::Shader::Binary
("Shdr") block and the GCN code, which starts with `s_mov_b32 vcc_hi, <n>` (0xBEEB03FF) and is followed by
the "OrbShdr" footer at code + (n + 1) * 8 bytes (AmdGpu::BinaryInfo, runtime/gpu/shadps4/video_core/amdgpu/
regs_shader.h). The renderer keys every program by the footer's 64-bit shader_hash and translates
`length` bytes of code, so the pack holds exactly that.

    python3 -I tools/shader/spk_pack.py --out gcn_shaders.bin [--index index.json] <dir or .arc files>

Output: the renderer's "BBGCN002" pack (PipelineCache::PrebuildFromRecipe, BB_GCN_SHADERS):
"BBGCN002", u32 count, u32 0, count x {u64 hash, u32 offset, u32 bytes, u32 type, u32 0}, code.
type = the footer's shader type (6 = geometry copy shader, kept apart by the renderer). Derived from the
game: write it to build/ or the player's device, never to git or the APK.
"""
import argparse
import collections
import json
import struct
import sys
import time
import zlib
from pathlib import Path

ARC_MAGIC = b'ARC\0'
SPK_TYPE = 0x02358e1a          # rShaderPackage
SPK_MAGIC = b'SPK\0'
VCC_HI = 0xBEEB03FF            # s_mov_b32 vcc_hi, literal
ORB = b'OrbShdr'
TYPE_NAMES = {0: 'ps', 1: 'vs', 2: 'gs', 3: 'es', 4: 'hs', 5: 'ls', 6: 'gs-copy', 7: 'cs'}   # footer type


def arc_entries(data):
    """[(name, type hash, compressed size, size, offset)] of an ARC v7 archive."""
    if data[:4] != ARC_MAGIC:
        raise ValueError('not an ARC archive')
    version, count = struct.unpack_from('<HH', data, 4)
    if version != 7:
        raise ValueError(f'ARC version {version}')
    out = []
    for k in range(count):
        e = 8 + 0x50 * k
        name = data[e:e + 64].split(b'\0')[0].decode('ascii', 'replace')
        th, csize, size_flags, off = struct.unpack_from('<4I', data, e + 64)
        out.append((name, th, csize, size_flags & 0x1fffffff, off))
    return out


def footer(spk, pos):
    """(hash, type, length, footer offset) of the program whose code starts at pos, or None."""
    if pos + 8 > len(spk):
        return None
    tok, n = struct.unpack_from('<II', spk, pos)
    if tok != VCC_HI:
        return None
    f = pos + (n + 1) * 8
    if f + 32 > len(spk) or spk[f:f + 7] != ORB:
        return None
    bits, = struct.unpack_from('<I', spk, f + 8)
    ftype = (bits >> 2) & 0xf
    length = bits >> 8
    h, = struct.unpack_from('<Q', spk, f + 16)
    if length == 0 or length % 4 or pos + length > len(spk):
        return None
    return h, ftype, length, f


def programs(spk):
    """Every program in a decompressed rShaderPackage: [(code offset, hash, type, length)]."""
    out = []
    tok = struct.pack('<I', VCC_HI)
    k = spk.find(tok)
    while k >= 0:
        if k % 4 == 0:
            r = footer(spk, k)
            if r:
                out.append((k, r[0], r[1], r[2]))
        k = spk.find(tok, k + 1)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('inputs', nargs='+', help='shader-package .arc files or a directory of them')
    ap.add_argument('--out', required=True, help='BBGCN002 pack to write')
    ap.add_argument('--index', help='also write a JSON index (per hash: type, bytes, packages)')
    a = ap.parse_args()
    files = []
    for x in a.inputs:
        p = Path(x)
        files += sorted(p.glob('*.arc')) if p.is_dir() else [p]
    t0 = time.time()
    code = {}                     # hash -> (type, bytes)
    where = collections.defaultdict(list)
    per_pkg = {}
    records = collisions = raw_bytes = 0
    for path in files:
        data = path.read_bytes()
        stats = collections.Counter()
        for name, th, csize, size, off in arc_entries(data):
            if th != SPK_TYPE:
                continue
            spk = zlib.decompress(data[off:off + csize])
            raw_bytes += len(spk)
            if spk[:4] != SPK_MAGIC:
                print(f'{path.name}: {name}: not an SPK', file=sys.stderr)
                continue
            nvs, nps, ngs = struct.unpack_from('<HHH', spk, 0xc)
            stats.update(vs_hdr=nvs, ps_hdr=nps, gs_hdr=ngs)
            for pos, h, ftype, length in programs(spk):
                body = spk[pos:pos + length]
                records += 1
                stats[TYPE_NAMES.get(ftype, f't{ftype}')] += 1
                key = (h, ftype == 6)   # a geometry shader and its copy shader share the hash
                old = code.get(key)
                if old is None:
                    code[key] = (ftype, body)
                elif old[1] != body:
                    collisions += 1
                if not where[key] or where[key][-1] != path.stem:
                    where[key].append(path.stem)
        per_pkg[path.stem] = dict(stats)
    # pack
    keys = sorted(code)
    head = bytearray(b'BBGCN002' + struct.pack('<II', len(keys), 0))
    off = 16 + 24 * len(keys)
    off += (-off) % 16
    blobs = bytearray()
    for key in keys:
        ftype, body = code[key]
        head += struct.pack('<QIIII', key[0], off + len(blobs), len(body), ftype, 0)
        blobs += body
        blobs += b'\0' * ((-len(blobs)) % 16)
    head += b'\0' * ((-len(head)) % 16)
    out = Path(a.out)
    out.write_bytes(bytes(head) + bytes(blobs))
    by_type = collections.Counter(TYPE_NAMES.get(code[k][0], code[k][0]) for k in keys)
    total = sum(len(code[k][1]) for k in keys)
    print(f'{len(files)} packages, {raw_bytes / 1e6:.1f} MB decompressed, {records} program records, '
          f'{len(keys)} unique programs ({dict(by_type)}), {total / 1e6:.1f} MB of GCN code, '
          f'{collisions} hash collisions with different code; {time.time() - t0:.1f} s')
    print(f'pack: {out} ({out.stat().st_size / 1e6:.1f} MB)')
    if a.index:
        Path(a.index).write_text(json.dumps({
            'packages': per_pkg,
            'programs': {f'{k[0]:#018x}' + ('-copy' if k[1] else ''): [TYPE_NAMES.get(code[k][0]), len(code[k][1]),
                                                                       where[k]] for k in keys}}))


if __name__ == '__main__':
    main()
