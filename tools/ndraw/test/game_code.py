#!/usr/bin/env python3
"""tools/ndraw/test/game_code.py: copies a few of the game's own functions, and the data they read, out of the
boot image into a blob. The tests in this directory map the blob at its image offsets and run that x86 code
natively on an x86-64 Linux machine, so the transcriptions in runtime/gpu/shim can be checked against it:
test_viewport.cpp (bbport_ndraw_viewport.h against 0xdc02a0) and test_lcue.cpp (bbport_ndraw_lcue.h against the
Gnmx LCUE's setters and preDraw).

usage: game_code.py <boot-linked.bin> <out.blob>
Blob: b"B4SCODE1", u32 count, then per range u64 image offset, u64 size and the bytes (kind-0 relocations
applied as image offsets). The blob is game code: keep it under build/ or on the build host, never in the repo.
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'recomp' / 'lifter'))
from image import BootImage  # noqa: E402

RANGES = [
    (0xdc02a0, 0x5d0),   # the RT-set helper (its render-target calls are not reached with empty slots)
    (0xdc0870, 0x29a),   # the viewports
    (0xee7ca0, 0x17c),   # Gnm: hardware screen offset, guard band clip and discard adjust
    (0xee91b0, 0x23d),   # Gnm: viewport, scissor, PA_CL_VTE_CNTL
    (0xeeaab0, 0x61),    # PA_CL_VTE_CNTL init and setter
    (0x110b870, 0x40),   # their float constants
    (0x13fc300, 8),      # the __stack_chk_guard GOT entry (the test points it at its own guard)
    (0x1519000, 0x10),   # the zero rect
    # the Gnmx LCUE (test_lcue.cpp): preDraw 0xeee100 and the shader and resource setters up to 0xeefb10,
    (0xeee100, 0x1a10),
    (0xee9040, 0x158),   # user-data pointer 0xee9040 and region 0xee90e0
    (0xee5fa0, 0x26),    # the CB V# (embedded constants)
    (0xee5e80, 0x72),    # the VB V# (InputLayout elements)
    (0xee8820, 0xe5),    # the sceGnmSetPsShader / sceGnmSetVsShader thunks
    (0xee80e0, 0x89),    # the code prefetch (DMA_DATA)
    (0xee84b0, 0x210),   # SPI_PS_INPUT_CNTL_0.. with its jump table at 0xee8640
    (0xf045f0, 0xa3),    # the PS input table
    (0x11153d0, 0x10),   # the user-data base register per stage
    (0x10611e0, 0x30),   # import stubs: memcpy 0x10611e0, __stack_chk_fail 0x1061200
    (0x1062c10, 0x20),   # sceGnmSetPsShader 0x1062c10, sceGnmSetVsShader 0x1062c20
    (0x13fc6d8, 0x18),   # their GOT entries (the test fills them): 0x13fc6d8, 0x13fc6e8
    (0x13fd3f0, 0x10),   # 0x13fd3f0, 0x13fd3f8
]


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    img = BootImage(sys.argv[1])
    mem = bytearray(img.mem)
    for target, (kind, value, _addend) in img.relocs.items():
        if kind == 0 and target + 8 <= len(mem):
            struct.pack_into('<Q', mem, target, value)
    out = bytearray(b'B4SCODE1' + struct.pack('<I', len(RANGES)))
    for offset, size in RANGES:
        out += struct.pack('<QQ', offset, size) + mem[offset:offset + size]
    Path(sys.argv[2]).write_bytes(out)
    print(f'game_code: {len(RANGES)} ranges, {sum(s for _, s in RANGES)} bytes -> {sys.argv[2]}')


if __name__ == '__main__':
    main()
