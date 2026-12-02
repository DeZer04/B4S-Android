"""The linked boot image (BBPROBE5, tools/bbprobe link_modules.py; read like runtime/b4s/loader.c) as a code
source for the lifter: the eboot plus the natively linked system modules (libc.prx ...) at their image
offsets, the import bindings and relocations (to follow import stubs to the module functions they jump to),
and each module's own .eh_frame_hdr function table (found by scanning the module, the boot image keeps no
program headers for it).
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent.parent / 'phone'))
import jit_profile  # noqa: E402


class BootImage:
    def __init__(self, path):
        data = Path(path).read_bytes()
        if data[:8] != b'BBPROBE5':
            raise SystemExit(f'{path}: not a BBPROBE5 boot image')
        size, self.entry, ns, nr, ni, self.caps = struct.unpack_from('<6Q', data, 8)
        pos = 8 + 48 + 40
        nm, = struct.unpack_from('<Q', data, pos)
        pos += 8
        self.modules = [struct.unpack_from('<7Q', data, pos + 56 * k) for k in range(nm)]
        pos += 56 * nm
        nb, = struct.unpack_from('<Q', data, pos)
        pos += 8
        self.bindings = {}
        for k in range(nb):
            idx, addr, _ = struct.unpack_from('<3Q', data, pos + 24 * k)
            self.bindings[idx] = addr
        pos += 24 * nb
        self.segments = [struct.unpack_from('<3Q', data, pos + 24 * k) for k in range(ns)]
        pos += 24 * ns
        self.import_names = [data[pos + 128 * k:pos + 128 * (k + 1)].split(b'\0')[0].decode('ascii', 'replace')
                             for k in range(ni)]
        pos += 128 * ni
        self.relocs = {}
        for k in range(nr):
            target, kind, value, addend = struct.unpack_from('<QQqq', data, pos + 32 * k)
            self.relocs[target] = (kind, value, addend)
        pos += 32 * nr
        if len(data) - pos != size:
            raise SystemExit(f'{path}: unexpected boot image layout')
        self.mem = data[pos:]
        self.size = size

    def read(self, off, n):
        if off < 0 or off + n > self.size:
            raise ValueError(f'image offset {off:#x}+{n:#x} outside the boot image')
        return self.mem[off:off + n]

    def code_end(self, off):
        """End of the executable segment containing off (0 if none)."""
        for a, sz, fl in self.segments:
            if fl & 1 and a <= off < a + sz:
                return a + sz
        return 0

    def module_functions(self):
        """[(start, end)] from every linked module's .eh_frame_hdr (version 1, pcrel|sdata4, udata4,
        datarel|sdata4: 01 1b 03 3b), validated by parsing it."""
        out = []
        for base, msize, *_ in self.modules:
            k = base
            while True:
                k = self.mem.find(b'\x01\x1b\x03\x3b', k, base + msize)
                if k < 0:
                    break
                try:
                    funcs = jit_profile.functions(_Hdr(self, k))
                except Exception:   # noqa: BLE001  (not a real header)
                    funcs = []
                if funcs and all(base <= s <= e <= base + msize for s, e in funcs):
                    out.extend(f for f in funcs if f[1] > f[0])
                    break
                k += 1
        return sorted(set(out))

    def stub_target(self, stub, decoder=None):
        """Module function an import stub (jmp qword ptr [rip + slot]) jumps to, or None."""
        code = self.read(stub, 6)
        if code[:2] != b'\xff\x25':
            return None
        slot = stub + 6 + struct.unpack('<i', code[2:6])[0]
        r = self.relocs.get(slot)
        if not r:
            return None
        kind, value, addend = r
        if kind == 1 and (self.caps & 1) and value in self.bindings:
            return self.bindings[value] + addend
        if kind == 0:
            return value
        return None


class _Hdr:
    """The interface jit_profile.functions() needs: read() and the header's address."""

    def __init__(self, img, hdr):
        self.read = img.read
        self.eh = {'vaddr': hdr}
