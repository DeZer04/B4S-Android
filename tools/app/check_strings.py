"""The launcher's string resources (B4S, 2026-12-10, agent I18N; docs/research/i18n-2026-12-10.md), checked offline:

  1. every translatable name in res/values (Bahasa Indonesia, the default) is in res/values-en (English) and the other
     way round; a name marked translatable="false" is not in values-en (B4S Lite's own app_name must stay in force);
  2. the two texts of a name take the same format args (%1$s, %2$d, %1$.1f ...), all positional when there are several;
     a text with a % sign but no args says formatted="false";
  3. the XML as aapt2 reads it: no unescaped apostrophe or double quote, no leading/trailing or doubled spaces (aapt2
     drops or collapses them), and with --aapt2 (found in the SDK by default) aapt2 compiles and links every res folder;
  4. every R.string.<name> in the app's Java exists; every PkgText.t("<name>", "<Indonesian>", ...) in the pkg package
     names a string whose Indonesian text is the same (the PC harness shows that text); names nothing uses are listed;
  5. assets/teks and assets/teks-en hold the same pages (TextPage);
  6. the graphics presets' English names in values-en (owner, dev14).

    python -I tools/app/check_strings.py [--aapt2 <aapt2.exe>|none] [--android-jar <android.jar>] [--scan]

--scan also lists the app's string literals that still look Indonesian (heuristic: common words, outside log calls and
comments), for finding text not moved yet. Exit status 1 when a check fails (the scan only reports).
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
MAIN = REPO / 'app/src/main'
RES_DIRS = [MAIN / 'res', REPO / 'app/src/lite/res']
JAVA = MAIN / 'java'
PKG = JAVA / 'io/github/dezer04/b4s/pkg'

# B4S, 2026-12-10 (owner, dev14): the presets' names in English (values-en).
PRESET_NAMES_EN = {'opt_preset_kualitas_name': 'Quality', 'opt_preset_seimbang_name': 'Balanced',
                   'opt_preset_ringan_name': 'Light', 'opt_preset_superringan_name': 'Super Light',
                   'opt_preset_ultraringan_name': 'Ultra Light', 'opt_preset_kentang_name': 'Potato',
                   'opt_preset_tinggi_name': 'High', 'opt_preset_kustom_name': 'Custom', 'opt_preset_1080p_name': '1080p',
                   'opt_preset_2k_name': '2K (experimental)'}
FORMAT = re.compile(r'%(?:(\d+)\$)?([-#+ 0,(<]*)(\d+)?(?:\.(\d+))?([a-zA-Z%])')
errors = []
warnings = []


def err(msg):
    errors.append(msg)


def warn(msg):
    warnings.append(msg)


def unescape(raw):
    """A string resource's text as aapt2 makes it: quotes, escapes and whitespace."""
    out, quoted, i, space = [], False, 0, False
    while i < len(raw):
        ch = raw[i]
        if ch == '\\' and i + 1 < len(raw):
            nxt = raw[i + 1]
            if nxt == 'u' and i + 5 < len(raw) + 1:
                out.append(chr(int(raw[i + 2:i + 6], 16)))
                i += 6
            else:
                out.append({'n': '\n', 't': '\t'}.get(nxt, nxt))
                i += 2
            space = False
            continue
        if ch == '"':
            quoted = not quoted
            i += 1
            continue
        if not quoted and ch in ' \t\n\r':
            if not space:
                out.append(' ')
            space = True
            i += 1
            continue
        space = False
        out.append(ch)
        i += 1
    text = ''.join(out)
    return text.strip(' ') if not raw.startswith('"') else text


def element_raw(el):
    """The element's inner XML as written (entities decoded by the parser, nested tags kept as text)."""
    raw = el.text or ''
    for child in el:
        raw += ET.tostring(child, encoding='unicode')
    return raw


def read_strings(folder):
    """{name: (raw text, attrs, file)} of every strings*.xml in `folder`; duplicates reported."""
    found = {}
    for f in sorted(folder.glob('*.xml')):
        try:
            root = ET.parse(f).getroot()
        except ET.ParseError as e:
            err(f'{f.relative_to(REPO)}: not well-formed XML: {e}')
            continue
        for el in root.iter('string'):
            name = el.get('name')
            if name in found:
                err(f'{f.relative_to(REPO)}: {name} defined twice (also in {found[name][2].name})')
            found[name] = (element_raw(el), dict(el.attrib), f)
    return found


def format_args(text):
    """The format specifiers of `text`: ({position: conversion}, non-positional count, has a lone %)."""
    args, plain, lone = {}, 0, False
    for m in FORMAT.finditer(text):
        conv = m.group(5)
        if conv == '%':
            continue
        if m.group(1):
            args[int(m.group(1))] = (conv, m.group(4))
        else:
            plain += 1
    stripped = FORMAT.sub('', text.replace('%%', ''))
    if '%' in stripped:
        lone = True
    return args, plain, lone


def check_raw(name, raw, where):
    """aapt2's reading of the raw text: apostrophes and quotes escaped, no whitespace it would drop or collapse."""
    if re.search(r"(?<!\\)'", raw) and not (raw.startswith('"') and raw.endswith('"')):
        err(f'{where}: {name}: unescaped apostrophe (write \\\')')
    if re.search(r'(?<!\\)"', raw) and not (raw.startswith('"') and raw.endswith('"')):
        err(f'{where}: {name}: unescaped double quote (write \\" or use “ ”)')
    if raw != raw.strip():
        warn(f'{where}: {name}: leading or trailing whitespace (aapt2 drops it; use \\u0020)')
    if '  ' in raw.replace('\\n', '\n'):
        err(f'{where}: {name}: doubled space (aapt2 collapses it; use \\u0020)')
    if raw.startswith('@') or raw.startswith('?'):
        err(f'{where}: {name}: starts with @ or ? (write \\@ or \\?)')


def java_literal(s):
    """A Java string literal's value."""
    return bytes(s, 'utf-8').decode('unicode_escape').encode('latin-1').decode('utf-8') if '\\u' in s or '\\' in s else s


def java_concat(expr):
    """The value of "a" + "b" + ... (literals only), or None."""
    parts = re.findall(r'"((?:[^"\\]|\\.)*)"', expr)
    rest = re.sub(r'"((?:[^"\\]|\\.)*)"', '', expr).replace('+', '').strip()
    if rest:
        return None
    out = ''
    for p in parts:
        out += re.sub(r'\\(u[0-9a-fA-F]{4}|.)', lambda m: chr(int(m.group(1)[1:], 16)) if m.group(1).startswith('u')
                      else {'n': '\n', 't': '\t'}.get(m.group(1), m.group(1)), p)
    return out


def pkg_texts():
    """[(file, line, key, Indonesian text or None)] of every PkgText.t call in the pkg package."""
    calls = []
    for f in sorted(PKG.glob('*.java')):
        src = f.read_text(encoding='utf-8')
        for m in re.finditer(r'PkgText\.t\(\s*"([a-z0-9_]+)"\s*,', src):
            # the fallback: the literals up to the call's next top-level comma or closing parenthesis
            i, depth, start = m.end(), 0, m.end()
            in_str = False
            while i < len(src):
                ch = src[i]
                if in_str:
                    if ch == '\\':
                        i += 2
                        continue
                    if ch == '"':
                        in_str = False
                elif ch == '"':
                    in_str = True
                elif ch in '([{':
                    depth += 1
                elif ch in ')]}':
                    if depth == 0:
                        break
                    depth -= 1
                elif ch == ',' and depth == 0:
                    break
                i += 1
            expr = re.sub(r'//[^\n]*', '', src[start:i])
            calls.append((f, src[:m.start()].count('\n') + 1, m.group(1), java_concat(expr.strip())))
    return calls


INDONESIAN = re.compile(r'\b(tidak|dan|untuk|yang|belum|sudah|dari|atau|ini|bisa|pilih|Pilih|dulu|Tutup|Batal|Nanti|'
                        r'dengan|saat|kalau|lagi|sedang|Sedang|tanpa|Tanpa|ada|akan|harus|lebih|semua|Siapkan|Menyiapkan|'
                        r'gagal|Gagal|berhasil|terpasang|dipasang|dihapus|Hapus|Simpan|disimpan|Unduh|Buka|Kembali|Mulai|'
                        r'Lanjutkan|Coba|coba|Izinkan|Tambah|Pengaturan|Beranda|Tentang|Lanjutan|Bayangan|bayangan|layar|'
                        r'Layar|HP|tombol|Tombol|Aktif|aktif|Mati|mati|sekarang|Sekarang|terlalu|Terlalu)\b')


def scan():
    """String literals in the app's Java that look Indonesian, outside log calls and comments (a heuristic)."""
    hits = []
    for f in sorted(JAVA.rglob('*.java')):
        if 'org/libsdl' in f.as_posix():
            continue
        in_block = False
        for n, line in enumerate(f.read_text(encoding='utf-8').splitlines(), 1):
            code = line
            if in_block:
                if '*/' not in code:
                    continue
                code = code.split('*/', 1)[1]
                in_block = False
            code = re.sub(r'/\*.*?\*/', '', code)
            if '/*' in code:
                code = code.split('/*', 1)[0]
                in_block = True
            code = re.sub(r'(?<!:)//.*$', '', code) if '"' not in code.split('//')[0] or code.count('"') % 2 == 0 else code
            if re.search(r'\bLog\.[diwev]\(|b4sLog\(|\blog\(|\.log\(|Exception\(\s*"[^"]*"\s*\+?\s*e\b|PkgText\.t\(', code):
                continue
            for lit in re.findall(r'"((?:[^"\\]|\\.)*)"', code):
                if INDONESIAN.search(lit):
                    hits.append(f'{f.relative_to(REPO)}:{n}: "{lit[:90]}"')
    return hits


def run_aapt2(aapt2, android_jar):
    """aapt2 compile of every res folder, then a link of main (+ lite) against android.jar."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        flats = []
        for k, res in enumerate(RES_DIRS):
            if not res.is_dir():
                continue
            out = tmp / f'res{k}.zip'
            r = subprocess.run([aapt2, 'compile', '--dir', str(res), '-o', str(out)], capture_output=True, text=True)
            if r.returncode:
                err(f'aapt2 compile {res.relative_to(REPO)}:\n{r.stdout}{r.stderr}')
                return
            flats.append(out)
        manifest = tmp / 'AndroidManifest.xml'
        manifest.write_text('<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="io.github.dezer04.b4s">'
                            '<application android:label="@string/app_name"/></manifest>', encoding='utf-8')
        cmd = [aapt2, 'link', '-I', android_jar, '--manifest', str(manifest), '-o', str(tmp / 'out.apk'),
               '--java', str(tmp / 'gen'), '--auto-add-overlay', str(flats[0])]
        for extra in flats[1:]:
            cmd += ['-R', str(extra)]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            err(f'aapt2 link:\n{r.stdout}{r.stderr}')
            return
        if r.stderr.strip():
            warn(f'aapt2 link: {r.stderr.strip()}')
        print(f'aapt2: {len(flats)} res folders compiled and linked ({Path(aapt2).parent.name})')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sdk = [Path(s) for s in (os.environ.get('ANDROID_HOME'), 'F:/android-sdk') if s]
    tools = sorted((p for s in sdk for p in s.glob('build-tools/*/aapt2*')), reverse=True)
    ap.add_argument('--aapt2', default=str(tools[0]) if tools else 'none')
    jars = [s / 'platforms/android-35/android.jar' for s in sdk]
    ap.add_argument('--android-jar', default=str(next((j for j in jars if j.is_file()), jars[-1])))
    ap.add_argument('--scan', action='store_true')
    a = ap.parse_args()

    base = read_strings(MAIN / 'res/values')
    en = read_strings(MAIN / 'res/values-en')
    for name, (raw, attrs, f) in base.items():
        check_raw(name, raw, f.relative_to(REPO))
    for name, (raw, attrs, f) in en.items():
        check_raw(name, raw, f.relative_to(REPO))

    # 1. the same names in both languages
    translatable = {n for n, (_, attrs, _) in base.items() if attrs.get('translatable') != 'false'}
    for n in sorted(translatable - en.keys()):
        err(f'values-en lacks {n}')
    for n in sorted(en.keys() - base.keys()):
        err(f'values-en has {n}, values does not')
    for n in sorted((en.keys() & base.keys()) - translatable):
        err(f'values-en has {n}, which values marks translatable="false"')

    # 2. format args
    for n in sorted(base.keys()):
        raw, attrs, f = base[n]
        texts = [('values', raw, attrs)] + ([('values-en', en[n][0], en[n][1])] if n in en else [])
        seen = []
        for where, text, at in texts:
            args, plain, lone = format_args(text)
            if at.get('formatted') == 'false':  # a plain text with a % sign: never formatted (Lang.t without args)
                seen.append({})
                continue
            if plain and (plain > 1 or args):
                err(f'{where}: {n}: several args must all be positional (%1$s, %2$s)')
            if plain:
                args = {1: 's'}
            if lone:
                err(f'{where}: {n}: a % that is no format arg: write %% (with args) or formatted="false" (without)')
            if args and sorted(args) != list(range(1, len(args) + 1)):
                err(f'{where}: {n}: args {sorted(args)} are not %1$ .. %{len(args)}$')
            seen.append(args)
        if len(seen) == 2 and seen[0] != seen[1]:
            err(f'{n}: format args differ: values {seen[0]} / values-en {seen[1]}')
        if len(texts) == 2 and (texts[0][2].get('formatted') == 'false') != (texts[1][2].get('formatted') == 'false'):
            err(f'{n}: formatted="false" in one language only')

    # 4. the names the code uses
    used = set()
    for f in JAVA.rglob('*.java'):
        src = f.read_text(encoding='utf-8')
        for m in re.finditer(r'(?<![\w.])R\.string\.(\w+)', src):
            used.add(m.group(1))
            if m.group(1) not in base:
                err(f'{f.relative_to(REPO)}: R.string.{m.group(1)} is not in values/strings*.xml')
    for f, line, key, text in pkg_texts():
        used.add(key)
        where = f'{f.relative_to(REPO)}:{line}'
        if key not in base:
            err(f'{where}: PkgText "{key}" is not in values/strings*.xml')
        elif text is None:
            err(f'{where}: PkgText "{key}": the Indonesian fallback must be string literals')
        elif unescape(base[key][0]) != text:
            err(f'{where}: PkgText "{key}": the Indonesian fallback differs from values/:\n    java: {text!r}\n    xml:  {unescape(base[key][0])!r}')
    manifest = (MAIN / 'AndroidManifest.xml').read_text(encoding='utf-8')
    used |= set(re.findall(r'@string/(\w+)', manifest))
    unused = sorted(set(base) - used)
    if unused:
        warn(f'{len(unused)} names nothing uses: ' + ', '.join(unused))

    # 6. B4S, 2026-12-10 (owner, dev14): the graphics presets' English names (values-en); the Indonesian ones stay in values
    # and in the logs (AppFiles.PRESET_NAMES, Lang.indonesian).
    for name, want in PRESET_NAMES_EN.items():
        got = unescape(en[name][0]) if name in en else None
        if got != want:
            err(f'values-en: {name} is {got!r}, the English preset name is {want!r}')

    # 5. the pages
    teks = {p.name for p in (MAIN / 'assets/teks').glob('*.txt')}
    teks_en = {p.name for p in (MAIN / 'assets/teks-en').glob('*.txt')} if (MAIN / 'assets/teks-en').is_dir() else set()
    if teks != teks_en:
        err(f'assets/teks {sorted(teks)} and assets/teks-en {sorted(teks_en)} differ')

    # 3. aapt2
    if a.aapt2 != 'none' and Path(a.aapt2).is_file():
        run_aapt2(a.aapt2, a.android_jar)
    else:
        warn('aapt2 not found: resources not compiled (--aapt2)')

    for w in warnings:
        print('warning:', w)
    for e in errors:
        print('ERROR:', e)
    print(f'strings: {len(base)} in values ({len(translatable)} translatable), {len(en)} in values-en; '
          f'{len(used & set(base))} used by the code')
    if a.scan:
        hits = scan()
        print(f'scan: {len(hits)} literals that look Indonesian')
        for h in hits:
            print('  ' + h)
    print('OK' if not errors else f'FAILED ({len(errors)})')
    sys.exit(1 if errors else 0)


if __name__ == '__main__':
    main()
