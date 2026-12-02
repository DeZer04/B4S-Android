"""Writes a smaller copy of the movie render target descriptor for the runtime's BB_MODS_DIR overlay
(experiment, 2026-11-30): nativePS4/movie/RenderTargetTexture_ps4.rtex is the 1920x1080 target that
uMovie plays the menu background movies (fr-bg_00, cs-bg_00, gl-bg_00) into. The resolution patches
reach every 1920x1080 constant in the game's code, so this file is one of the data-defined 1080p
targets left in the main menu (profile 2026-11-25: ~36 ms of its ~66 ms of GPU in 1080p passes).

The 16-byte MT Framework RTX header: "RTX\\0", version 0x9e, then a dword with mip count (6 bits),
width (13 bits) and height (13 bits).

    python tools/bbprobe/make_rtex_mod.py <game dir> <mods dir> [--size 960x540]

Phone: push <mods dir> to /sdcard/B4S/mods and add BB_MODS_DIR=/sdcard/B4S/mods to env.txt.
"""
import argparse
import struct
from pathlib import Path

RTEX = 'nativePS4/movie/RenderTargetTexture_ps4.rtex'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game')
    ap.add_argument('mods')
    ap.add_argument('--size', default='960x540')
    a = ap.parse_args()

    w, h = (int(v) for v in a.size.lower().split('x'))
    data = bytearray((Path(a.game) / RTEX).read_bytes())
    if data[:4] != b'RTX\0' or data[4] != 0x9e or len(data) < 12:
        raise SystemExit('unexpected RTX header')
    d, = struct.unpack_from('<I', data, 8)
    old = ((d >> 6) & 0x1fff, (d >> 19) & 0x1fff)
    struct.pack_into('<I', data, 8, (d & 0x3f) | w << 6 | h << 19)
    out = Path(a.mods) / RTEX
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(data)
    print(f'{out}: {old[0]}x{old[1]} -> {w}x{h}')


if __name__ == '__main__':
    main()
