"""Open replacement for the PC port's private scripts/gen_import_names.py.

Writes out/import_names.txt ("NID library symbol" per line), which basara_pc.exe
loads with --import-names to match its name-keyed HLE tables. Names are found by
hashing every identifier-like string literal in the PC port's source with the PS4
NID formula and keeping the ones that equal an unresolved import's NID.

usage: python -I gen_import_names.py <pc port repo> <out dir>
"""
import base64
import hashlib
import json
import re
import sys
from pathlib import Path

NID_SUFFIX = bytes.fromhex('518D64A635DED8C1E6B039B1C3E55230')
LITERAL_RE = re.compile(r'"([A-Za-z_][A-Za-z0-9_]{2,})"')


def name_to_nid(name):
    digest = hashlib.sha1(name.encode() + NID_SUFFIX).digest()[:8][::-1]
    return base64.b64encode(digest, altchars=b'+-').decode().rstrip('=')


def candidate_names(repo):
    names = {}
    for root in (repo / 'src', repo / 'gpu' / 'shim', repo / 'gpu' / 'shadps4' / 'core'):
        for f in root.rglob('*'):
            if f.suffix in ('.c', '.cpp', '.h', '.inc'):
                for m in LITERAL_RE.finditer(f.read_text(encoding='utf-8', errors='replace')):
                    names.setdefault(name_to_nid(m.group(1)), m.group(1))
    return names


def main(repo, out):
    repo, out = Path(repo), Path(out)
    link = json.loads((out / 'link.json').read_text(encoding='utf-8'))
    names = candidate_names(repo)
    lines, unknown = [], 0
    for imp in link['unresolved_imports']:
        nid, _, library = imp.partition('#')
        symbol = names.get(nid)
        if symbol:
            lines.append(f'{nid} {library} {symbol}')
        else:
            unknown += 1
    (out / 'import_names.txt').write_text('# NID library symbol\n' + '\n'.join(lines) + '\n', encoding='utf-8')
    print(f'import_names.txt: {len(lines)} named, {unknown} without a name in the PC port source')


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])
