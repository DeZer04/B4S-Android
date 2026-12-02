"""Converts the renderer's raw frame dumps (BB_FINAL_DUMP_TRIGGER / BB_DUMP_DIR, named
f000_final_1920x1080_bgra.raw) to PNG. Standard library only.
    usage: python raw2png.py <dump.raw> [...]   (writes <dump>.png next to each)"""
import re
import struct
import sys
import zlib


def png_chunk(kind, data):
    chunk = kind + data
    return struct.pack(">I", len(data)) + chunk + struct.pack(">I", zlib.crc32(chunk) & 0xFFFFFFFF)


def convert(path):
    m = re.search(r"_(\d+)x(\d+)_(bgra|rgba)\.raw$", path)
    if not m:
        raise SystemExit(f"{path}: name has no <w>x<h>_<bgra|rgba>")
    width, height, order = int(m.group(1)), int(m.group(2)), m.group(3)
    data = open(path, "rb").read()
    if len(data) < width * height * 4:
        raise SystemExit(f"{path}: {len(data)} bytes, expected {width * height * 4}")
    rows = bytearray()
    stride = width * 4
    for y in range(height):
        row = bytearray(data[y * stride:(y + 1) * stride])
        if order == "bgra":
            row[0::4], row[2::4] = row[2::4], row[0::4]
        row[3::4] = b"\xff" * width  # the alpha channel is not meaningful
        rows += b"\x00" + row
    png = b"\x89PNG\r\n\x1a\n"
    png += png_chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
    png += png_chunk(b"IDAT", zlib.compress(bytes(rows), 6))
    png += png_chunk(b"IEND", b"")
    out = path[:-4] + ".png"
    open(out, "wb").write(png)
    print(out)


for arg in sys.argv[1:]:
    convert(arg)
