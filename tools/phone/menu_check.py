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
    python -I menu_check.py drive <screenshot> <state>   the menu step (app_bench.sh), one look at a time:
          "action=<done|right|left|touchpad|look> hold=<s> wait=<s> | <what it saw>"; <state> (JSON)
          carries the driver between looks (class Driver: settled looks, single checked presses)
    python -I menu_check.py simulate                     offline test of the driver and the old loop
          against a model of the menu at low frame rates (exit 0: the driver reached 自由合戦)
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


class Driver:
    """The menu step's decisions, one look at a time (app_bench.sh runs `drive` on each screenshot).

    A look acts only when the look before it saw the same entry: the menu has settled (at ~15 fps a
    turn is slow, and a look in the middle of one sees where it came from, or no clean menu at all).
    Every press is a single press, checked by the next settled look:
    - no move: looked at once more after a pause (a long turn can still show the old entry), then the
      next press is held longer;
    - two or more steps: the press ran into the menu's auto-repeat (at 16 fps the game steps ~3.8
      ticks a frame, so a press seen for a few frames counts as held; inferred from 20261203-t5-unlock,
      where the presses alternated right, left, right ... between 戦国創世・極 and ギャラリー), so the
      next press is shorter and the pause after it longer.
    """

    HOLD = (0.07, 0.12, 0.40)   # shortest, first, longest press (s); pad.txt is read once a frame
    STEP = 0.04
    LOOK = 1.0                  # pause before the confirming look (s)
    SETTLE = (2.5, 5.0)         # pause after a press: first, longest (s)

    def __init__(self, state=None):
        state = state or {}
        self.prev = state.get('prev')              # entry of the last look, not yet confirmed
        self.pressed = state.get('pressed')        # [entry, direction] of the last press, not yet checked
        self.rechecked = state.get('rechecked', False)
        self.hold = state.get('hold', self.HOLD[1])
        self.settle = state.get('settle', self.SETTLE[0])
        self.log = state.get('log', [])            # "entry>direction:steps" of every checked press

    def to_dict(self):
        return {'prev': self.prev, 'pressed': self.pressed, 'rechecked': self.rechecked,
                'hold': self.hold, 'settle': self.settle, 'log': self.log}

    def step(self, state, index):
        """(action, hold, wait): action is done, right, left, touchpad or look; the caller presses
        for `hold` seconds, then waits `wait` seconds before the next look."""
        if state == 'popup':
            self.prev, self.pressed, self.rechecked = None, None, False
            return 'touchpad', 0.7, 3.0
        if state != 'menu':
            self.prev = None
            return 'look', 0.0, 1.5
        if index != self.prev:
            self.prev = index
            return 'look', 0.0, self.LOOK
        # Settled on `index`: how did the last press do?
        if self.pressed is not None:
            start, direction = self.pressed
            moved = (index - start) % 6 if direction == 'right' else (start - index) % 6
            if moved == 0 and not self.rechecked:
                self.rechecked = True
                return 'look', 0.0, self.settle
            self.log.append(f'{NAMES[start]}>{direction}:{moved}')
            if moved == 0:
                self.hold = min(self.hold + self.STEP, self.HOLD[2])
            elif moved != 1:
                self.hold = max(self.hold - self.STEP, self.HOLD[0])
                self.settle = min(self.settle + 1.0, self.SETTLE[1])
            self.pressed, self.rechecked = None, False
        action = next_action(index)
        if action == 'none':
            return 'done', 0.0, 0.0
        self.pressed = [index, action]
        self.prev = None
        return action, round(self.hold, 2), self.settle


def drive(path, state_path, templates):
    """One look: classify the screenshot, step the driver kept in `state_path` (JSON), print
    "action=<a> hold=<s> wait=<s> | <what the look saw>"."""
    import json
    try:
        with open(state_path) as f:
            state = json.load(f)
    except (OSError, ValueError):
        state = None
    driver = Driver(state)
    kind, index, detail = classify(path, templates)
    action, hold, wait = driver.step(kind, index)
    with open(state_path, 'w') as f:
        json.dump(driver.to_dict(), f)
    seen = f'{kind} {index} {NAMES[index]}' if kind == 'menu' else kind
    presses = f' presses {" ".join(driver.log)}' if action == 'done' and driver.log else ''
    print(f'action={action} hold={hold} wait={wait} | {seen} {detail}{presses}')


class OldLoop:
    """app_bench.sh's loop before 2026-12-03: act on every look, 0.25 s presses, 2.5 s apart."""

    def step(self, state, index):
        if state == 'popup':
            return 'touchpad', 0.7, 3.0
        if state != 'menu':
            return 'look', 0.0, 2.0
        action = next_action(index)
        return ('done', 0.0, 0.0) if action == 'none' else (action, 0.25, 2.5)


# Menus to simulate: frame time (s), its spread, auto-repeat delay (ticks), adb latency (s) of each run.
SCENARIOS = {
    '10-33 fps': lambda r: (r.uniform(0.030, 0.105), 0.3, r.uniform(12, 30), r.uniform(0.0, 0.12)),
    '16 fps or less': lambda r: (r.uniform(0.055, 0.105), 0.3, r.uniform(12, 30), r.uniform(0.0, 0.12)),
    # 20261203-t5-unlock: ~63 ms frames, every 0.25 s press seen for 5 frames (Stall lines between the
    # pad file's press and release in game.log) and moving two entries; the passing arms saw 2-4.
    't5-unlock': lambda r: (r.uniform(0.060, 0.068), 0.08, r.uniform(15.5, 19), r.uniform(0.06, 0.10)),
}


def simulate_run(rng, policy, scenario):
    """One menu step against a model of the game's menu: (ended on 自由合戦, seconds).

    The model (inferred, not measured): pad.txt is read once a frame; the game steps min(4, frame*60)
    ticks a frame (perf log: "step 3.79, limit 4" at 16 fps) and repeats a held direction after `delay`
    ticks, then every `rate` ticks; a turn takes a while, and a look during it sees the old entry, the
    next one, or no clean menu; a settled look is misread now and then; landing on ネットバサラ屋 the
    first time may open its info page."""
    frame, spread, delay, latency = SCENARIOS[scenario](rng)
    rate = rng.uniform(4, 10)
    turn = rng.uniform(0.4, 1.5) * max(1.0, frame / 0.033) ** 0.5
    look_cost = rng.uniform(1.0, 2.5)           # screencap, classify, the alive and focus checks
    misread = rng.uniform(0.0, 0.03)
    selected = 0 if rng.random() < 0.7 else rng.randrange(6)   # the menu opens on 戦国創世・極 (inferred)
    popup_pending = rng.random() < 0.5
    popup, turning_until, path = False, -1.0, [selected]
    t = 0.0
    while t < 150.0:
        t += look_cost
        if popup:
            kind, index = 'popup', None
        elif t < turning_until:
            u = rng.random()
            if u < 0.5:
                kind, index = 'menu', path[0]
            elif u < 0.7:
                kind, index = 'menu', path[min(1, len(path) - 1)]
            else:
                kind, index = 'uncertain', None
        elif rng.random() < misread:
            kind, index = 'menu', rng.randrange(6)
        else:
            kind, index = 'menu', selected
        action, hold, wait = policy.step(kind, index)
        if action == 'done':
            return selected == TARGET and t <= 150.0, t
        if action == 'touchpad':
            popup = False
            t += 0.3
        elif action in ('right', 'left'):
            f = frame * rng.uniform(1 - spread, 1 + spread)
            seen = int((hold + latency) / f + rng.random())
            ticks = seen * min(4.0, f * 60)
            steps = 0 if seen == 0 else 1 + (0 if ticks < delay else 1 + int((ticks - delay) / rate))
            if steps and not popup:
                sign = 1 if action == 'right' else -1
                path = [(selected + sign * k) % 6 for k in range(steps + 1)]
                selected = path[-1]
                turning_until = t + hold + turn * steps
                if selected == NET_SHOP and popup_pending:
                    popup, popup_pending = True, False
            t += 0.3                             # the adb shell around the press
        t += hold + wait
    return False, t


def simulate(runs=5000, seed=1):
    """The offline test: the old loop and the driver over the same random menus."""
    import random
    ok = True
    for scenario in SCENARIOS:
        for name, make in (('old loop', OldLoop), ('driver', Driver)):
            rng = random.Random(seed)
            results = [simulate_run(rng, make(), scenario) for _ in range(runs)]
            good = sorted(t for r, t in results if r)
            wrong = sum(1 for r, t in results if not r and t < 150.0)
            times = f'median {good[len(good) // 2]:.0f} s, worst {good[-1]:.0f} s' if good else 'never'
            print(f'{scenario:15s} {name:9s}: {len(good)} of {runs} reach free-battle in 150 s ({times}); '
                  f'{wrong} stopped on another entry')
            if name == 'driver':
                ok = ok and len(good) >= runs * 0.995
    return ok


def main():
    args = sys.argv[1:]
    if args and args[0] == 'drive':
        drive(args[1], args[2], load_templates())
        return
    if args and args[0] == 'simulate':
        sys.exit(0 if simulate() else 1)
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
