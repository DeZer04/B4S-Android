"""Static import map for B4S-Android (Phase 0).

Lists every function the game imports and how it gets resolved:
  game-module  exported by a module the game ships in sce_module (libc.prx, libSceFios2.prx)
  pc-port-hle  its NID appears in the PC port's runtime (src/) or renderer (gpu/) source
  firmware     exported by a PS4 firmware module the PC port links as guest code
               (ulobjmgr, libSceFiber, libSceUlt, libSceAjm, libSceNgs2)
  missing      none of the above

Works on fake-signed SELF files (unencrypted segments) and plain ELF files.
Reads the PC port's source only; needs no firmware modules.

usage: python -I ps4_imports.py <game app0 dir> <pc port repo> <out dir>
"""
import base64
import collections
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

ID_CODES = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-'
# Libraries the PC port gets from the firmware modules it links as guest code.
FIRMWARE_LIBRARIES = {
    'libSceFiber': 'libSceFiber.sprx',
    'libSceUlt': 'libSceUlt.sprx',
    'libSceAjm': 'libSceAjm.sprx',
    'libSceNgs2': 'libSceNgs2.sprx',
    'libSceNgs2Custom': 'libSceNgs2.sprx',
    'ulobjmgr': 'ulobjmgr.sprx',
}
GAME_MODULES = ('libc.prx', 'libSceFios2.prx')


NID_SUFFIX = bytes.fromhex('518D64A635DED8C1E6B039B1C3E55230')


def name_to_nid(name):
    """PS4 NID: first 8 bytes of SHA-1(name + suffix), reversed, base64 with '+' and '-'."""
    digest = hashlib.sha1(name.encode() + NID_SUFFIX).digest()[:8][::-1]
    return base64.b64encode(digest, altchars=b'+-').decode().rstrip('=')


def encode_id(n):
    if n < 0x40:
        return ID_CODES[n]
    if n < 0x1000:
        return ID_CODES[(n >> 6) & 63] + ID_CODES[n & 63]
    return ID_CODES[(n >> 12) & 63] + ID_CODES[(n >> 6) & 63] + ID_CODES[n & 63]


def parse_self(data):
    """Returns (elf bytes laid out by program-header offsets, program headers)."""
    if data[:4] == b'\x7fELF':
        elf_off, entries = 0, []
    elif struct.unpack_from('<I', data, 0)[0] == 0x1D3D154F:
        count = struct.unpack_from('<H', data, 0x18)[0]
        entries = [struct.unpack_from('<4Q', data, 0x20 + i * 0x20) for i in range(count)]
        elf_off = 0x20 + count * 0x20
    else:
        raise ValueError('not a SELF or ELF file')
    phoff, = struct.unpack_from('<Q', data, elf_off + 0x20)
    phentsize, phnum = struct.unpack_from('<HH', data, elf_off + 0x36)
    ph = []
    for i in range(phnum):
        t, f, off, vaddr, _, filesz, memsz, align = struct.unpack_from('<IIQQQQQQ', data, elf_off + phoff + i * phentsize)
        ph.append(dict(index=i, type=t, flags=f, offset=off, vaddr=vaddr, filesz=filesz, memsz=memsz, align=align))
    if not entries:
        return data, ph
    elf = bytearray(max((p['offset'] + p['filesz'] for p in ph), default=0))
    for flags, file_offset, file_size, _ in entries:
        if not flags & 0x800:  # not a blocked segment: metadata only
            continue
        if flags & 0x2 or flags & 0x8:
            raise ValueError('encrypted or compressed SELF segment: needs a decrypted (fake-signed) file')
        p = ph[(flags >> 20) & 0xFFF]
        elf[p['offset']:p['offset'] + file_size] = data[file_offset:file_offset + file_size]
    return bytes(elf), ph


def load_module(path):
    elf, ph = parse_self(path.read_bytes())
    dp = next(p for p in ph if p['type'] == 2)
    dynamic = []
    for pos in range(dp['offset'], dp['offset'] + dp['filesz'], 16):
        tag, value = struct.unpack_from('<QQ', elf, pos)
        if not tag:
            break
        dynamic.append((tag, value))
    tags = dict(dynamic)
    lp = next(p for p in ph if p['type'] == 0x61000000)
    blob = elf[lp['offset']:lp['offset'] + lp['filesz']]
    strtab = blob[tags[0x61000035]:tags[0x61000035] + tags[0x61000037]]

    def string(offset):
        return strtab[offset:strtab.index(0, offset)].decode('ascii')

    libraries, modules, needed = {}, {}, []
    for tag, value in dynamic:
        if tag in (0x61000013, 0x61000015, 0x6100000D, 0x6100000F):
            name = string(value & 0xFFFFFFFF)
            (libraries if tag in (0x61000013, 0x61000015) else modules)[encode_id(value >> 48)] = name
            if tag == 0x6100000F:
                needed.append(name)
        elif tag == 1:  # DT_NEEDED: file names such as libSceFiber.prx
            needed.append(string(value))
    imports, exports = [], []
    symtab = blob[tags[0x61000039]:tags[0x61000039] + tags[0x6100003F]]
    for pos in range(0, len(symtab), 24):
        n, info, _, section, value, _ = struct.unpack_from('<IBBHQQ', symtab, pos)
        parts = string(n).split('#')
        if len(parts) != 3:
            continue
        nid, lib, mod = parts[0], libraries.get(parts[1], parts[1]), modules.get(parts[2], parts[2])
        entry = dict(nid=nid, library=lib, module=mod, type=info & 15)
        if section == 0:
            imports.append(entry)
        elif info >> 4 in (1, 2):  # global or weak definition
            exports.append(entry)
    return dict(path=path.name, imports=imports, exports=exports, needed=sorted(set(needed)),
                libraries=sorted(set(libraries.values())))


NID_RE = re.compile(r'"([A-Za-z0-9+\-]{11})(?:#[^"]*)?"')
NAME_RE = re.compile(r'\b([A-Za-z_][A-Za-z0-9_]*)\s*\)\s*;?\s*$')
# Name-keyed HLE tables use plain symbol names, e.g. {"sceVoiceQoSInit", ok_void}.
LITERAL_RE = re.compile(r'"([A-Za-z_][A-Za-z0-9_]{2,})"')


def pc_port_hle(repo):
    """NIDs the PC port handles: NID literals in its source, plus NIDs of the symbol
    names its name-keyed tables list. Value: (file, function name)."""
    found = {}
    for root in (repo / 'src', repo / 'gpu' / 'shim', repo / 'gpu' / 'shadps4' / 'core'):
        for f in root.rglob('*'):
            if f.suffix not in ('.c', '.cpp', '.h', '.inc'):
                continue
            rel = f.relative_to(repo).as_posix()
            for line in f.read_text(encoding='utf-8', errors='replace').splitlines():
                for m in NID_RE.finditer(line):
                    tail = NAME_RE.search(line)
                    found.setdefault(m.group(1), (rel, tail.group(1) if tail else ''))
                for m in LITERAL_RE.finditer(line):
                    found.setdefault(name_to_nid(m.group(1)), (rel, m.group(1)))
    names = {}
    inc = repo / 'src' / 'import_names.inc'
    for m in re.finditer(r'\{"([A-Za-z0-9+\-]{11})#[^"]*","([^"]+)"\}', inc.read_text(encoding='utf-8')):
        names[m.group(1)] = m.group(2)
    return found, names


def main(game_dir, repo, out_dir):
    game_dir, repo, out_dir = Path(game_dir), Path(repo), Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    eboot = load_module(game_dir / 'eboot.bin')
    shipped = {}
    for f in sorted((game_dir / 'sce_module').glob('*.*prx')):
        try:
            shipped[f.name] = load_module(f)
        except Exception as e:  # keep going; report it
            shipped[f.name] = dict(path=f.name, error=str(e), imports=[], exports=[], needed=[], libraries=[])
    hle, names = pc_port_hle(repo)

    linked = [shipped[m] for m in GAME_MODULES if m in shipped]
    game_exports = {}
    for m in linked:
        for e in m['exports']:
            game_exports.setdefault((e['nid'], e['library']), m['path'])
            game_exports.setdefault((e['nid'], '*'), m['path'])

    rows = []
    seen = set()
    for owner in [eboot] + linked:
        for imp in owner['imports']:
            key = (imp['nid'], imp['library'])
            if key in seen:
                continue
            seen.add(key)
            lib = imp['library']
            via_libc = lib == 'libSceLibcInternal' and (imp['nid'], '*') in game_exports
            if key in game_exports or via_libc:
                how = 'game-module'
                where = game_exports.get(key) or game_exports[(imp['nid'], '*')]
            elif imp['nid'] in hle:
                how, where = 'pc-port-hle', hle[imp['nid']][0]
            elif lib in FIRMWARE_LIBRARIES:
                how, where = 'firmware', FIRMWARE_LIBRARIES[lib]
            else:
                how, where = 'missing', ''
            name = names.get(imp['nid']) or (hle.get(imp['nid']) or ('', ''))[1]
            rows.append(dict(importer=owner['path'], library=lib, module=imp['module'], nid=imp['nid'],
                             name=name, resolution=how, where=where))

    (out_dir / 'imports.json').write_text(json.dumps(rows, indent=1), encoding='utf-8')
    by_lib = collections.defaultdict(collections.Counter)
    for r in rows:
        by_lib[r['library']][r['resolution']] += 1
    totals = collections.Counter(r['resolution'] for r in rows)

    lines = ['# B4S-Android: static import map', '',
             f'Game: `{game_dir}` · eboot needs modules: ' + ', '.join(f'`{n}`' for n in eboot['needed']), '',
             '| Shipped module | Imports | Exports | Note |', '|---|---|---|---|']
    for name, m in shipped.items():
        note = m.get('error', 'linked by the PC port' if name in GAME_MODULES else 'not linked by the PC port')
        lines.append(f"| `{name}` | {len(m['imports'])} | {len(m['exports'])} | {note} |")
    lines += ['', f'**{len(rows)} unique imports** (eboot + linked game modules): ' +
              ', '.join(f'{k} {v}' for k, v in totals.most_common()), '',
              '| Library | Total | game-module | pc-port-hle | firmware | missing |', '|---|---|---|---|---|---|']
    for lib, c in sorted(by_lib.items(), key=lambda kv: -sum(kv[1].values())):
        lines.append(f"| `{lib}` | {sum(c.values())} | {c['game-module']} | {c['pc-port-hle']} | {c['firmware']} | {c['missing']} |")
    missing = [r for r in rows if r['resolution'] == 'missing']
    if missing:
        lines += ['', '## Missing (no game module, no PC-port HLE, not firmware)', '',
                  '| Library | NID | Name | Imported by |', '|---|---|---|---|']
        lines += [f"| `{r['library']}` | `{r['nid']}` | {r['name']} | {r['importer']} |" for r in missing]
    fw = [r for r in rows if r['resolution'] == 'firmware']
    if fw:
        lines += ['', '## Imports served by firmware modules in the PC port', '',
                  '| Library | NID | Name | Imported by |', '|---|---|---|---|']
        lines += [f"| `{r['library']}` | `{r['nid']}` | {r['name']} | {r['importer']} |" for r in fw]
    (out_dir / 'import-map.md').write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print('\n'.join(lines[:40 + len(by_lib)]))


if __name__ == '__main__':
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(*sys.argv[1:])
