"""The launcher's fonts (B4S, 2026-12-10, dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §6, direction B
"Zirah Emas"): SIL OFL 1.1 families from google/fonts, subset to the characters the launcher shows, into app/src/main/res/font.

  display  Shippori Mincho B1 ExtraBold   (ofl/shipporiminchob1/ShipporiMinchoB1-ExtraBold.ttf)  titles, Main, the wordmark
  body     M PLUS 2 at 400 / 500 / 700     (ofl/mplus2/MPLUS2[wght].ttf, the variable font instanced)  everything else

    python -I tools/app/make_fonts.py --shippori <ShipporiMinchoB1-ExtraBold.ttf> --mplus <MPLUS2[wght].ttf>

Needs fontTools (pip install fonttools). The glyphs kept: Basic Latin, Latin-1, the Latin Extended-A vowels with macrons,
the punctuation, arrows, marks and shapes the texts use (› · ✓ ○ ● × ≡ ◀ ▶ ◆ …), tabular figures (tnum), and for the
display face the three kanji of the subtitle (戦国皇). Characters outside the subset fall back to the system's fonts.
The licences: app/src/main/assets/OFL-ShipporiMinchoB1.txt, OFL-MPLUS2.txt; NOTICE.md.
"""
import argparse
import io
from pathlib import Path

from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer

REPO = Path(__file__).resolve().parents[2]
OUT = REPO / 'app/src/main/res/font'

LATIN = list(range(0x20, 0x7F)) + list(range(0xA0, 0x100)) + [0x100, 0x101, 0x112, 0x113, 0x12A, 0x12B, 0x14C, 0x14D,
                                                                 0x16A, 0x16B, 0x152, 0x153, 0x160, 0x161, 0x178, 0x17D, 0x17E]
SYMBOLS = '‐–—‘’‚“”„†•…‰‹›€™←↑→↓−∞≈≠≤≥≡■□▲△▶▼◀◆◇○●★☆✓✔✕✗✦♪‖'
DISPLAY_EXTRA = '戦国皇'


def unicodes(extra=''):
    return sorted(set(LATIN) | {ord(c) for c in SYMBOLS + extra})


def subset_font(font, out, extra=''):
    opts = subset.Options()
    opts.layout_features = ['kern', 'liga', 'calt', 'tnum', 'lnum', 'case', 'locl', 'mark', 'mkmk']
    opts.name_IDs = ['*']
    opts.name_languages = ['*']
    opts.notdef_outline = True
    opts.hinting = False
    opts.desubroutinize = True
    s = subset.Subsetter(opts)
    s.populate(unicodes=unicodes(extra))
    s.subset(font)
    font.save(out)
    print(f'{out.relative_to(REPO)}: {out.stat().st_size // 1024} KB, {len(font.getGlyphOrder())} glyphs')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--shippori', required=True)
    ap.add_argument('--mplus', required=True)
    a = ap.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    subset_font(TTFont(a.shippori), OUT / 'b4s_display.ttf', DISPLAY_EXTRA)
    for weight, name in ((400, 'b4s_body.ttf'), (500, 'b4s_body_medium.ttf'), (700, 'b4s_body_bold.ttf')):
        font = instancer.instantiateVariableFont(TTFont(a.mplus), {'wght': weight}, updateFontNames=True)
        buf = io.BytesIO()
        font.save(buf)
        buf.seek(0)
        subset_font(TTFont(buf), OUT / name)


if __name__ == '__main__':
    main()
