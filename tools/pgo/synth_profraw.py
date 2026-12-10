#!/usr/bin/env python3
# B4S-Android (MIT): a .profraw with made-up counts, made from an instrumented libmain.so (B4S_PGO=generate) without
# running it. B4S, 2026-12-10 (docs/research/pgo-thinlto-2026-12-10.md): a TEST TOOL for the PGO build flow off the
# phone. The profile has every instrumented function with its real name and CFG hash (from the library's
# __llvm_prf_data / __llvm_prf_names sections) and the same count in every counter, so a use build made with it shows
# whether the keys match (the paths, tools/phone/pgo_collect.sh's tokens, build_native_linux.sh's mapping) and how
# many functions changed between the instrumented build's sources and the use build's (the match rate). Its counts
# mean nothing: never ship a library built with such a profile.
#   python3 -I tools/pgo/synth_profraw.py <unstripped instrumented libmain.so> <out.profraw> [--count N]
# Raw profile format version 10 (NDK r28c's clang 19; compiler-rt InstrProfData.inc / InstrProfilingWriter.c): the
# header, the data records as in the library, the counters, the names as in the library, and an empty value-profile
# record for every function with value sites (the runtime writes one for each, values or not).
import argparse
import struct
import sys

MAGIC = 0xFF6C70726F667281  # INSTR_PROF_RAW_MAGIC_64: \xff lprofr \x81
VERSION_IR = 0x0100000000000000 | 10  # VARIANT_MASK_IR_PROF | INSTR_PROF_RAW_VERSION
DATA_SIZE = 64  # NameRef, FuncHash, CounterPtr, BitmapPtr, FunctionPointer, Values, NumCounters, NumValueSites[3], NumBitmapBytes
IPVK_LAST = 2  # indirect call targets, memop sizes, vtable targets


def sections(elf):
    if elf[:4] != b'\x7fELF' or elf[4] != 2 or elf[5] != 1:
        sys.exit('not a 64-bit little-endian ELF')
    shoff, = struct.unpack_from('<Q', elf, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', elf, 0x3A)
    heads = [struct.unpack_from('<IIQQQQIIQQ', elf, shoff + i * shentsize) for i in range(shnum)]
    names = heads[shstrndx][4]
    out = []
    for h in heads:
        name = elf[names + h[0]:elf.index(b'\0', names + h[0])].decode()
        out.append({'name': name, 'type': h[1], 'addr': h[3], 'offset': h[4], 'size': h[5], 'link': h[6]})
    return out


def symbol_bytes(elf, secs, name, size):
    """The bytes of a defined symbol (from .symtab, an unstripped library), or None."""
    symtab = [s for s in secs if s['name'] == '.symtab']
    if not symtab:
        return None
    st = symtab[0]
    strs = secs[st['link']]['offset']
    for i in range(st['size'] // 24):
        nm, _info, _other, shndx, value, _size = struct.unpack_from('<IBBHQQ', elf, st['offset'] + i * 24)
        if shndx == 0 or shndx >= len(secs) or elf[strs + nm:elf.index(b'\0', strs + nm)] != name.encode():
            continue
        sec = secs[shndx]
        if sec['type'] == 8:  # SHT_NOBITS
            return None
        off = sec['offset'] + value - sec['addr']
        return elf[off:off + size]
    return None


def pad8(n):
    return (8 - n % 8) % 8


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('library')
    ap.add_argument('out')
    ap.add_argument('--count', type=int, default=1000, help='the value of every counter (default 1000)')
    a = ap.parse_args()
    elf = open(a.library, 'rb').read()
    secs = sections(elf)
    by_name = {s['name']: s for s in secs}
    for need in ('__llvm_prf_data', '__llvm_prf_cnts', '__llvm_prf_names'):
        if need not in by_name:
            sys.exit(f'{a.library}: no {need} section (not a B4S_PGO=generate build?)')
    data, cnts, names = by_name['__llvm_prf_data'], by_name['__llvm_prf_cnts'], by_name['__llvm_prf_names']
    raw_version = symbol_bytes(elf, secs, '__llvm_profile_raw_version', 8)
    version = struct.unpack('<Q', raw_version)[0] if raw_version else VERSION_IR
    if version & 0xFFFFFFFF != 10:
        sys.exit(f'raw profile version {version & 0xFFFFFFFF} (this tool writes version 10: NDK r28c)')
    if data['size'] % DATA_SIZE:
        sys.exit('__llvm_prf_data is not a whole number of records')
    records = bytearray(elf[data['offset']:data['offset'] + data['size']])
    num_data = data['size'] // DATA_SIZE
    for i in range(num_data):  # no function addresses (dynamic relocations in the file) and no value nodes
        struct.pack_into('<QQ', records, i * DATA_SIZE + 32, 0, 0)
    num_counters = cnts['size'] // 8
    names_bytes = elf[names['offset']:names['offset'] + names['size']]
    bits = by_name.get('__llvm_prf_bits')
    if bits and bits['size']:
        sys.exit('the library has MC/DC bitmaps: not handled')
    # CountersDelta is (uintptr_t)CountersBegin - (uintptr_t)DataBegin: modulo 2^64 when the counters come first.
    header = struct.pack('<16Q', MAGIC, version, 0, num_data, 0, num_counters, 0, 0, 0, len(names_bytes),
                         (cnts['addr'] - data['addr']) & 0xFFFFFFFFFFFFFFFF, 0, names['addr'], 0, 0, IPVK_LAST)
    value_data = bytearray()
    with_sites = 0
    for i in range(num_data):
        sites = struct.unpack_from('<3H', records, i * DATA_SIZE + 52)
        kinds = [(k, n) for k, n in enumerate(sites) if n]
        if not kinds:
            continue
        with_sites += 1
        body = bytearray()
        for kind, n in kinds:  # ValueProfRecord: Kind, NumValueSites, SiteCountArray[n] (all 0), padded to 8
            rec = struct.pack('<II', kind, n) + bytes(n)
            body += rec + bytes(pad8(len(rec)))
        value_data += struct.pack('<II', 8 + len(body), len(kinds)) + body
    with open(a.out, 'wb') as f:
        f.write(header)
        f.write(records)
        f.write(struct.pack('<Q', a.count) * num_counters)
        f.write(names_bytes)
        f.write(bytes(pad8(len(names_bytes))))
        f.write(value_data)
    print(f'{a.out}: {num_data} functions, {num_counters} counters (each {a.count}), names {len(names_bytes)} bytes, '
          f'{with_sites} functions with value sites; raw version {version & 0xFFFFFFFF}')


if __name__ == '__main__':
    main()
