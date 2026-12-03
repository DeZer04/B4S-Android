#!/usr/bin/env python3
"""tools/ndraw/test/game_code.py: copies a few of the game's own functions, and the data they read, out of the
boot image into a blob. The tests in this directory map the blob at its image offsets and run that x86 code
natively on an x86-64 Linux machine, so the transcriptions in runtime/gpu/shim can be checked against it:
test_viewport.cpp (bbport_ndraw_viewport.h against 0xdc02a0), test_lcue.cpp (bbport_ndraw_lcue.h against the
Gnmx LCUE's setters and preDraw) and test_walk.cpp (bbport_ndraw_walk.h, the compare's expectations and the native
runs' PM4, against the whole executor 0xdbf170).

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
] + [
    # test_walk.cpp: the executor 0xdbf170 and its whole static call closure (113 functions: the four helpers, the
    # Gnm command-buffer methods, the Gnmx render-target and LCUE code, the GS ring setup), the data they read (no
    # pointers in it), the import stubs they call (memcpy, memset, __stack_chk_fail, sceGnmSet{Ps,Vs,Es,Hs,Ls,Gs}Shader,
    # sceGnmIsUserPaEnabled) and their GOT entries (the test fills them). Found by a capstone sweep of direct calls and
    # RIP-relative references from 0xdbf170 within the eboot's FDE bounds; overlaps with the ranges above are harmless.
    (0xdbf170, 0x690),
    (0xdc02a0, 0x86a),
    (0xdc0b10, 0x2bf),
    (0xdc0dd0, 0x12da),
    (0xee5e80, 0x72),
    (0xee5f00, 0x33),
    (0xee5fa0, 0x26),
    (0xee6000, 0xb8),
    (0xee60c0, 0xa8),
    (0xee6170, 0x277),
    (0xee63f0, 0xa8),
    (0xee6580, 0x33),
    (0xee65c0, 0x220),
    (0xee67f0, 0x25),
    (0xee6870, 0x18),
    (0xee75b0, 0x6),
    (0xee75c0, 0xb),
    (0xee7670, 0x4),
    (0xee7680, 0x4),
    (0xee7690, 0x4),
    (0xee76d0, 0x9),
    (0xee7890, 0x56),
    (0xee78f0, 0x56),
    (0xee7950, 0x6d),
    (0xee79c0, 0x8c),
    (0xee7a50, 0x57),
    (0xee7af0, 0x5d),
    (0xee7b50, 0x5d),
    (0xee7be0, 0x5f),
    (0xee7c40, 0x59),
    (0xee7ca0, 0x17c),
    (0xee7e40, 0xf6),
    (0xee7f40, 0x158),
    (0xee80e0, 0x89),
    (0xee8170, 0x5a),
    (0xee81d0, 0x56),
    (0xee8240, 0x9c),
    (0xee8310, 0xb0),
    (0xee84b0, 0x210),
    (0xee86d0, 0x4c),
    (0xee8720, 0x5c),
    (0xee8780, 0x4c),
    (0xee87d0, 0x4c),
    (0xee8820, 0xe5),
    (0xee8910, 0x62),
    (0xee8980, 0x62),
    (0xee8a00, 0x98),
    (0xee8ab0, 0x62),
    (0xee8b30, 0x5a),
    (0xee8bb0, 0x53),
    (0xee8c20, 0x5d),
    (0xee8c80, 0x117),
    (0xee8dc0, 0xad),
    (0xee8ea0, 0x8c),
    (0xee8f30, 0xd5),
    (0xee9040, 0x158),
    (0xee91b0, 0x23d),
    (0xee93f0, 0x5d),
    (0xee9470, 0x5d),
    (0xee9500, 0x59),
    (0xee9560, 0x56),
    (0xee95c0, 0x5d),
    (0xee9650, 0x5f),
    (0xee96b0, 0x62),
    (0xee9720, 0x6b),
    (0xee9790, 0x6b),
    (0xee9800, 0x6d),
    (0xeea990, 0x7),
    (0xeea9a0, 0xe),
    (0xeea9b0, 0x10),
    (0xeeaab0, 0x61),
    (0xeeb1d0, 0x14),
    (0xeeb220, 0x15),
    (0xeeb240, 0x14),
    (0xeeb290, 0x7),
    (0xeeb2a0, 0xc),
    (0xeeb630, 0x4),
    (0xeeb640, 0x3),
    (0xeeb660, 0x9),
    (0xeeb690, 0x26),
    (0xeeb6f0, 0x9),
    (0xeeb700, 0x9),
    (0xeeb720, 0x4),
    (0xeeb740, 0x4),
    (0xeeba40, 0x7),
    (0xeec770, 0x10),
    (0xeeca10, 0x92),
    (0xeed180, 0x102),
    (0xeed630, 0x1c),
    (0xeee100, 0x1a10),
    (0xeeffd0, 0xa1),
    (0xef0080, 0x11e),
    (0xf045f0, 0xa3),
    (0xf04c10, 0x17),
    (0xf04c70, 0xa4),
    (0x10611e0, 0x30),
    (0x1062c10, 0xa0),
    (0x1097ee0, 0x20),
    (0x109b430, 0x100),
    (0x110b870, 0x40),
    (0x1115200, 0x80),
    (0x11153d0, 0x20),
    (0x13fc300, 0x8),
    (0x13fc6d8, 0x18),
    (0x13fd3f0, 0x50),
    (0x1519000, 0x10),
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
