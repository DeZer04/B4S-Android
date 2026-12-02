#!/usr/bin/env python3
"""B4S nDraw: reader of a B4S_NDRAW_PASSES dump (runtime/b4s/ndraw_stats.cpp): the distinct shader passes the
game drew, each with what the offline shader work keys on (code hash + stage + InputLayout elements +
InputResourceOffsets) and the bytes behind it. Format: docs/research/ndraw-native-design.md §14.

    ndraw_passes.py <passes.bin>                   one line per pass
    ndraw_passes.py <passes.bin> --extract <dir>   also the bytes as files: per shader <stage>-<hash>.sb
                                                   (code through the OrbShdr footer) and .gnmx (the struct's
                                                   first 0x40 bytes); per pass pass<n>.txt (bindings,
                                                   layout, tables), pass<n>-iro<object>.bin, pass<n>-fetch.bin

Line format: "pass <n>: key=<k> flags=<f> frame=<f> bind=<g0>,<g1>,<g2>/<dwords> layout=<elements>
shaders=<stage>:<hash>:<code bytes>:<how>,... iro=<objects> fetch=<bytes>:<ended>:<modifier>"; stages 0 VS,
1 PS, 2 GS, 3 ES; how: token, search or missing.

Dumps hold game code: keep them out of the repository (build/ is ignored).
"""
import argparse
import struct
import sys
from pathlib import Path

STAGE = {0: 'vs', 1: 'ps', 2: 'gs', 3: 'es'}


def records(data, at, end):
    while at < end:
        tag = data[at:at + 4].decode('ascii')
        size, = struct.unpack_from('<Q', data, at + 8)
        yield tag, data[at + 16:at + 16 + size]
        at += 16 + size


def parse(path):
    data = Path(path).read_bytes()
    if data[:8] != b'B4SPASS1':
        raise SystemExit(f'{path}: not a B4S_NDRAW_PASSES dump')
    passes = []
    for tag, payload in records(data, 24, len(data)):
        if tag != 'PASS':
            raise SystemExit(f'{path}: unexpected record {tag!r}')
        p = dict(zip(('pass', 'vs_object', 'ps_object', 'gs_object', 'key', 'frame', 'flags'),
                     struct.unpack_from('<5Q2I', payload)))
        p['shaders'], p['iro'] = [], []
        for sub, body in records(payload, 48, len(payload)):
            if sub == 'BIND':
                *groups, count = struct.unpack_from('<4I', body)
                p['groups'], p['bindings'] = groups, list(struct.unpack_from(f'<{count}I', body, 16))
            elif sub == 'ILAY':
                layout, count, _ = struct.unpack_from('<Q2I', body)
                p['layout'] = layout
                p['elements'] = [struct.unpack_from('<IIBxxxI', body, 16 + 16 * i) for i in range(count)]
            elif sub == 'SHDR':
                stage, flags, shader, address, hash_, length, struct_bytes, code_bytes, _ = \
                    struct.unpack_from('<2I3Q4I', body)
                p['shaders'].append(dict(stage=stage, flags=flags, shader=shader, address=address, hash=hash_,
                                         length=length, gnmx=body[48:48 + struct_bytes],
                                         code=body[48 + struct_bytes:48 + struct_bytes + code_bytes]))
            elif sub == 'IRO ':
                obj, size, address = struct.unpack_from('<2IQ', body)
                p['iro'].append(dict(object=obj, address=address, bytes=body[16:16 + size]))
            elif sub == 'FTCH':
                address, modifier, size, ended, _ = struct.unpack_from('<Q4I', body)
                p['fetch'] = dict(address=address, modifier=modifier, ended=ended, bytes=body[24:24 + size])
            else:
                raise SystemExit(f'{path}: unexpected record {sub!r} in a pass')
        passes.append(p)
    return passes


def how(flags):
    return 'missing' if flags & 4 else 'token' if flags & 1 else 'search' if flags & 2 else '?'


def line(n, p):
    shaders = ','.join(f'{s["stage"]}:{s["hash"]:#x}:{len(s["code"])}:{how(s["flags"])}' for s in p['shaders'])
    f = p['fetch']
    return (f'pass {n}: key={p["key"]:#x} flags={p["flags"]} frame={p["frame"]} '
            f'bind={",".join(f"{g:#x}" for g in p["groups"])}/{len(p["bindings"])} layout={len(p["elements"])} '
            f'shaders={shaders} iro={",".join(str(t["object"]) for t in p["iro"])} '
            f'fetch={len(f["bytes"])}:{f["ended"]}:{f["modifier"]:#x}')


def extract(passes, out):
    out.mkdir(parents=True, exist_ok=True)
    for n, p in enumerate(passes):
        for s in p['shaders']:
            name = f'{STAGE.get(s["stage"], s["stage"])}-{s["hash"]:016x}'
            (out / f'{name}.sb').write_bytes(s['code'])
            (out / f'{name}.gnmx').write_bytes(s['gnmx'])
        for t in p['iro']:
            (out / f'pass{n}-iro{t["object"]}.bin').write_bytes(t['bytes'])
        (out / f'pass{n}-fetch.bin').write_bytes(p['fetch']['bytes'])
        text = [line(n, p), 'bindings (stage group, API slot, resource index, CB size):']
        k = 0
        for stage, g in zip(('vs/es', 'ps', 'gs'), p['groups']):
            counts = {'samplers': (g >> 8) & 0xff, 'textures': (g >> 16) & 0xff, 'cbs': g >> 24}
            for cls, c in counts.items():
                for _ in range(c):
                    w = p['bindings'][k] if k < len(p['bindings']) else 0
                    text.append(f'  {stage} {cls} slot {w & 0x3f} resource {(w >> 6) & 0x3ff} size {w >> 16}')
                    k += 1
        text.append('layout elements (stream, offset, per instance, format):')
        text += [f'  {e[0]} {e[1]:#x} {e[2]} {e[3]:#x}' for e in p['elements']]
        for s in p['shaders']:
            text.append(f'{STAGE.get(s["stage"])}: struct {s["shader"]:#x} code {s["address"]:#x} hash {s["hash"]:#x} '
                        f'length {s["length"]} dumped {len(s["code"])} ({how(s["flags"])})')
        (out / f'pass{n}.txt').write_text('\n'.join(text) + '\n')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('dump')
    ap.add_argument('--extract', type=Path)
    args = ap.parse_args()
    passes = parse(args.dump)
    for n, p in enumerate(passes):
        print(line(n, p))
    shaders = {(s['stage'], s['hash']) for p in passes for s in p['shaders']}
    print(f'ndraw_passes: {len(passes)} passes, {len(shaders)} distinct shaders')
    if args.extract:
        extract(passes, args.extract)


if __name__ == '__main__':
    sys.exit(main())
