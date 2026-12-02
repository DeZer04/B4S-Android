"""The game's main menu in a screenshot of the app (2712x1220, tools/phone/app_bench.sh).

The main menu is a ring of six entries. The selected one is drawn large in gold in one column (x 1530-1626);
the other five follow it in small white columns to its right, in ring order: with entry e selected the small
columns show e+1 ... e+5. Pressing right selects e+1 (verified on the 2026-12-02 screenshots).
    0 戦国創世・極   1 自由合戦   2 ギャラリー   3 各種設定   4 解説書   5 ネットバサラ屋
Landing on ネットバサラ屋 the first time opens an info page (the "popup", closed with the touchpad's 了解).

The selected entry is read from the five small columns: each is compared with a template of every entry
(white text, y 120-600, the OPTIONS button's rows left out), and the entry whose successors fit the columns
best wins. Templates: build/phone-ref/menu-slots.npz (game imagery: not in git), made with `build`.

    python -I menu_check.py <screenshot>                 exit 0 when 自由合戦 is selected (as before)
    python -I menu_check.py classify <screenshot>        one line: "<state> ... next=<action>"
          states: menu <index> <name> | popup | uncertain | other
          next: none (自由合戦), right, left, touchpad (close the popup), wait (look again)
    python -I menu_check.py build [labels]               templates from labelled screenshots
    python -I menu_check.py test [labels]                leave-one-out test: the confusion table
labels: build/phone-ref/menu-labels.txt ("<path relative to build/> <label>" per line).
"""
import os
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.normpath(os.path.join(HERE, '..', '..', 'build'))
REF = os.path.join(BUILD, 'phone-ref')
TEMPLATES = os.path.join(REF, 'menu-slots.npz')
LABELS = os.path.join(REF, 'menu-labels.txt')

NAMES = ['sengoku', 'free-battle', 'gallery', 'settings', 'manual', 'net-shop']
JAPANESE = ['戦国創世・極', '自由合戦', 'ギャラリー', '各種設定', '解説書', 'ネットバサラ屋']
TARGET = 1    # 自由合戦
NET_SHOP = 5  # landing on it may open the popup
SIZE = (2712, 1220)
BIG = (1528, 1628)                       # the selected entry's gold column
SLOTS = [1700, 1828, 1956, 2084, 2212]   # left edges of the five small columns, 60 px wide
ROWS = (120, 600)                        # text rows (clouds below)
OPTIONS_ROWS = (185, 300)                # the touch overlay's OPTIONS button over the first columns
GRID = (48, 6)                           # template cells (rows, columns)
POPUP_BOX = (620, 320, 1300, 640)        # the info page's light text panel (x0, y0, x1, y1)

# Decision thresholds (from the 2026-12-02 screenshots; `test` prints the margins they leave).
POPUP_LIGHT = 0.35       # light fraction of POPUP_BOX: popup 0.63, everything else <= 0.08
MENU_GOLD = 0.08         # gold fraction of the big column: menus 0.14-0.37, battle <= 0.05
MATCH_MIN = 0.45         # mean template correlation of the best entry
MARGIN_MIN = 0.12        # over the second best


def load(path):
    image = Image.open(path).convert('RGB')
    if image.size != SIZE:
        return None
    return np.asarray(image).astype(np.int16)


def light_fraction(a):
    x0, y0, x1, y1 = POPUP_BOX
    region = a[y0:y1, x0:x1]
    hi, lo = region.max(axis=2), region.min(axis=2)
    return float(((lo > 150) & (hi - lo < 40)).mean())


def gold_fraction(a):
    region = a[100:500, BIG[0]:BIG[1]]
    r, g, b = region[..., 0], region[..., 1], region[..., 2]
    return float(((r > 70) & (g > 70) & (g - b > 35) & (np.abs(r - g) < 45)).mean())


def slot_features(a):
    """Occupancy of white text per cell, one vector per small column."""
    r, g, b = a[..., 0], a[..., 1], a[..., 2]
    white = (r > 170) & (g > 170) & (b > 170) & (np.abs(r - b) < 60)
    white[OPTIONS_ROWS[0]:OPTIONS_ROWS[1], :] = False
    out = []
    rows = ROWS[1] - ROWS[0]
    for x in SLOTS:
        cell = white[ROWS[0]:ROWS[1], x:x + 60].astype(np.float32)
        cell = cell.reshape(GRID[0], rows // GRID[0], GRID[1], 60 // GRID[1]).mean(axis=(1, 3))
        out.append(cell.ravel())
    return out


def correlation(a, b):
    a = a - a.mean()
    b = b - b.mean()
    den = float(np.sqrt((a * a).sum() * (b * b).sum()))
    return float((a * b).sum()) / den if den > 0 else 0.0


def entry_scores(features, templates):
    """For each entry e: how well the columns show e+1 ... e+5 (mean correlation)."""
    scores = []
    for e in range(6):
        scores.append(sum(correlation(features[k], templates[(e + 1 + k) % 6]) for k in range(5)) / 5)
    return scores


def next_action(index):
    """Toward 自由合戦 one press at a time, not over ネットバサラ屋 (its popup) when avoidable."""
    if index == TARGET:
        return 'none'
    right = (TARGET - index) % 6
    left = (index - TARGET) % 6
    passes_shop_right = any((index + i) % 6 == NET_SHOP for i in range(1, right))
    passes_shop_left = any((index - i) % 6 == NET_SHOP for i in range(1, left))
    if passes_shop_right and not passes_shop_left:
        return 'left'
    if passes_shop_left and not passes_shop_right:
        return 'right'
    return 'right' if right <= left else 'left'


def classify(path, templates):
    """(state, index or None, detail)."""
    a = load(path)
    if a is None:
        return 'other', None, 'not a 2712x1220 landscape screenshot'
    light = light_fraction(a)
    if light >= POPUP_LIGHT:
        return 'popup', None, f'light {light:.2f}'
    gold = gold_fraction(a)
    if gold < MENU_GOLD:
        return 'other', None, f'gold {gold:.2f}'
    scores = entry_scores(slot_features(a), templates)
    order = sorted(range(6), key=lambda e: scores[e], reverse=True)
    best, second = order[0], order[1]
    margin = scores[best] - scores[second]
    detail = f'score {scores[best]:.2f} margin {margin:.2f} gold {gold:.2f}'
    if scores[best] < MATCH_MIN or margin < MARGIN_MIN:
        # A gold column without the main menu's entries: a submenu (the gallery's), or a moment of
        # the menu's rotation.
        return 'uncertain', best, detail
    return 'menu', best, detail


def read_labels(path):
    rows = []
    for line in open(path, encoding='utf-8'):
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        rel, label = line.rsplit(None, 1)
        rows.append((os.path.join(BUILD, rel), label))
    return rows


def build_templates(rows):
    """Mean features of each entry over every small column it appears in."""
    sums = [np.zeros(GRID[0] * GRID[1], np.float64) for _ in range(6)]
    counts = [0] * 6
    for path, label in rows:
        if label not in NAMES:
            continue
        a = load(path)
        if a is None:
            continue
        selected = NAMES.index(label)
        for k, feature in enumerate(slot_features(a)):
            entry = (selected + 1 + k) % 6
            sums[entry] += feature
            counts[entry] += 1
    if 0 in counts:
        raise SystemExit(f'no example of {NAMES[counts.index(0)]} in a small column')
    return [s / c for s, c in zip(sums, counts)], counts


def load_templates():
    data = np.load(TEMPLATES)
    return [data[name] for name in NAMES]


def save_references(rows, templates, counts):
    os.makedirs(REF, exist_ok=True)
    np.savez(TEMPLATES, **{name: t for name, t in zip(NAMES, templates)})
    # Pictures of the references, to look at: the templates, and the selected column of each entry
    # that has a screenshot with it selected (none of 解説書 so far: its small columns stand for it).
    for name, t in zip(NAMES, templates):
        cells = (t.reshape(GRID) * 255).clip(0, 255).astype(np.uint8)
        Image.fromarray(cells).resize((GRID[1] * 10, GRID[0] * 10), Image.NEAREST).save(
            os.path.join(REF, f'menu-slot-{name}.png'))
    for path, label in rows:
        if label in NAMES and not os.path.exists(os.path.join(REF, f'menu-selected-{label}.png')):
            image = Image.open(path).convert('RGB')
            if image.size == SIZE:
                image.crop((BIG[0], 80, BIG[1], 720)).save(
                    os.path.join(REF, f'menu-selected-{label}.png'))
        if label == 'popup' and not os.path.exists(os.path.join(REF, 'menu-popup.png')):
            image = Image.open(path).convert('RGB')
            image.crop(POPUP_BOX).save(os.path.join(REF, 'menu-popup.png'))
    print('templates from', ', '.join(f'{n} {c}' for n, c in zip(NAMES, counts)), '->', TEMPLATES)


def expected(label):
    return label if label in ('popup', 'other') else 'menu'


def test(rows):
    """Leave-one-out: each screenshot classified with templates built without it."""
    classes = NAMES + ['popup', 'other']
    table = {(t, p): 0 for t in classes for p in classes + ['uncertain']}
    failures = []
    for i, (path, label) in enumerate(rows):
        templates, _ = build_templates(rows[:i] + rows[i + 1:])
        state, index, detail = classify(path, templates)
        predicted = NAMES[index] if state == 'menu' else state
        table[(label, predicted)] += 1
        # "uncertain" is right for a screen that is not the main menu: the route waits on it.
        if predicted != label and not (label == 'other' and predicted == 'uncertain'):
            failures.append(f'{os.path.relpath(path, BUILD)}: {label} -> {predicted} ({detail})')
        print(f'{label:12s} {predicted:12s} {detail:40s} {os.path.relpath(path, BUILD)}')
    print('\nconfusion (rows: truth, columns: classified as)')
    header = ''.join(f'{c[:9]:>10s}' for c in classes + ['uncertain'])
    print(f'{"":12s}{header}')
    for t in classes:
        if any(table[(t, p)] for p in classes + ['uncertain']):
            print(f'{t:12s}' + ''.join(f'{table[(t, p)]:10d}' for p in classes + ['uncertain']))
    print(f'\n{len(rows) - len(failures)} of {len(rows)} right')
    for f in failures:
        print('WRONG', f)
    return not failures


def main():
    args = sys.argv[1:]
    if args and args[0] == 'build':
        rows = read_labels(args[1] if len(args) > 1 else LABELS)
        templates, counts = build_templates(rows)
        save_references(rows, templates, counts)
        return
    if args and args[0] == 'test':
        sys.exit(0 if test(read_labels(args[1] if len(args) > 1 else LABELS)) else 1)
    if args and args[0] == 'classify':
        state, index, detail = classify(args[1], load_templates())
        if state == 'menu':
            print(f'menu {index} {NAMES[index]} {detail} next={next_action(index)}')
        elif state == 'popup':
            print(f'popup {detail} next=touchpad')
        else:
            print(f'{state} {detail} next=wait')
        return
    if args:
        # The old use: exit 0 when 自由合戦 is selected.
        state, index, detail = classify(args[0], load_templates())
        print(f'{state} {NAMES[index] if index is not None else "-"} {detail}')
        sys.exit(0 if state == 'menu' and index == TARGET else 1)
    print(__doc__)
    sys.exit(2)


if __name__ == '__main__':
    main()
