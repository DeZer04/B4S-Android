"""Whether the game's main menu has 自由合戦 (Free Battle) selected, from a screenshot (tools/phone/app_bench.sh).

The main menu is a rotating list; the selected entry is drawn large in gold in one column (x 1520-1640 of a
2712x1220 screenshot). The gold pixels of that column are compared with a reference crop taken with 自由合戦
selected (build/phone-ref/menu-free-battle.png, made from a screenshot of the player's own game; not shipped).
Measured 2026-12-02: the same selection 0.96, the next entry 0.24, the gallery 0.16. Exit 0 when it matches.
    python -I menu_check.py <screenshot.png> [reference.png] [threshold=0.6]
"""
import sys

from PIL import Image

BOX = (1520, 80, 1640, 720)


def gold(image):
    small = image.convert('RGB').resize((30, 160))
    return [r > 70 and g > 70 and g - b > 35 and abs(r - g) < 45 for r, g, b in small.get_flattened_data()]


def main():
    shot = Image.open(sys.argv[1]).crop(BOX)
    ref = Image.open(sys.argv[2] if len(sys.argv) > 2 else 'F:/basara_work/B4S-Android/build/phone-ref/menu-free-battle.png')
    threshold = float(sys.argv[3]) if len(sys.argv) > 3 else 0.6
    a, b = gold(shot), gold(ref)
    union = sum(x or y for x, y in zip(a, b))
    score = sum(x and y for x, y in zip(a, b)) / union if union else 0.0
    print(f'menu match {score:.2f}')
    sys.exit(0 if score >= threshold else 1)


if __name__ == '__main__':
    main()
