/*
 * B4S-Android (GPL-2.0-or-later). Java port of parse_self, span and unpack from tools/bbprobe/prepare.py
 * (B4S-Android's open replacement for the private scripts/prepare.py of krixsan's Basara-4-Sumeragi-Native-PC,
 * written from that port's loader and linker). Same results and the same checks, so BootLinker's output is
 * byte-identical to tools/bbprobe/build_boot.py's.
 */
package io.github.dezer04.b4s.boot;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/** A fake-signed SELF or a plain ELF (eboot.bin, sce_module/*.prx) with its program segments at their file offsets. */
final class SelfFile {
    static final long SELF_MAGIC = 0x1D3D154FL;
    static final long PT_LOAD = 1, PT_DYNAMIC = 2, PT_TLS = 7;
    static final long PT_SCE_DYNLIBDATA = 0x61000000L, PT_SCE_PROCPARAM = 0x61000001L, PT_SCE_RELRO = 0x61000010L;
    /** Offsets, addresses and sizes above this are not from a PS4 executable (keeps Java's long math exact). */
    static final long LIMIT = 1L << 40;
    /** The largest ELF image this builds (eboot.bin: 24 MB). */
    private static final long MAX_ELF = 1L << 30;

    static final class Phdr {
        final int index;
        final long type, flags, offset, vaddr, filesz, memsz, align;

        Phdr(int index, long type, long flags, long offset, long vaddr, long filesz, long memsz, long align) {
            this.index = index;
            this.type = type;
            this.flags = flags;
            this.offset = offset;
            this.vaddr = vaddr;
            this.filesz = filesz;
            this.memsz = memsz;
            this.align = align;
        }
    }

    /** As named in messages ("eboot.bin", "sce_module/libc.prx"). */
    final String name;
    /** Each program header's bytes at its p_offset (the file itself for a plain ELF). */
    final byte[] elf;
    final long entry;
    final int elfType;
    final List<Phdr> ph;
    /** Program headers with file data the SELF lacks (prepare.parse_self's `missing`). */
    final List<Integer> missing;

    private SelfFile(String name, byte[] elf, long entry, int elfType, List<Phdr> ph, List<Integer> missing) {
        this.name = name;
        this.elf = elf;
        this.entry = entry;
        this.elfType = elfType;
        this.ph = ph;
        this.missing = missing;
    }

    // ---- prepare.span / unpack: little-endian reads that fail outside the data

    static void span(byte[] d, long offset, long length, String what) throws BootException {
        if (offset < 0 || length < 0 || offset > d.length || length > d.length - offset) {
            throw BootException.malformed(String.format("%s: range %#x+%#x outside %#x bytes", what, offset, length, d.length));
        }
    }

    static int u8(byte[] d, int at) {
        return d[at] & 0xff;
    }

    static int u16(byte[] d, long at, String what) throws BootException {
        span(d, at, 2, what);
        final int i = (int) at;
        return (d[i] & 0xff) | (d[i + 1] & 0xff) << 8;
    }

    static long u32(byte[] d, long at, String what) throws BootException {
        span(d, at, 4, what);
        return le32(d, (int) at) & 0xffffffffL;
    }

    static long u64(byte[] d, long at, String what) throws BootException {
        span(d, at, 8, what);
        return le64(d, (int) at);
    }

    static int le32(byte[] d, int i) {
        return (d[i] & 0xff) | (d[i + 1] & 0xff) << 8 | (d[i + 2] & 0xff) << 16 | (d[i + 3] & 0xff) << 24;
    }

    static long le64(byte[] d, int i) {
        return (le32(d, i) & 0xffffffffL) | (long) le32(d, i + 4) << 32;
    }

    static void put64(byte[] d, int i, long v) {
        for (int k = 0; k < 8; ++k) d[i + k] = (byte) (v >>> (8 * k));
    }

    /** The NUL-terminated ASCII string at {@code offset} of d[base, base + length) (prepare/link_modules spelling). */
    static String cString(byte[] d, int base, int length, long offset, String what) throws BootException {
        if (offset < 0 || offset >= length) throw BootException.malformed(what + ": string offset outside the string table");
        int end = base + (int) offset;
        final int limit = base + length;
        while (end < limit && d[end] != 0) ++end;
        if (end == limit) throw BootException.malformed(what + ": unterminated string");
        for (int i = base + (int) offset; i < end; ++i) {
            if (d[i] < 0) throw BootException.malformed(what + ": a name that is not ASCII");
        }
        return new String(d, base + (int) offset, end - base - (int) offset, StandardCharsets.US_ASCII);
    }

    static boolean isElf(byte[] d, int at) {
        return d.length >= at + 4 && d[at] == 0x7f && d[at + 1] == 'E' && d[at + 2] == 'L' && d[at + 3] == 'F';
    }

    /** prepare.parse_self. */
    static SelfFile parse(String name, byte[] data) throws BootException {
        final int elfOff;
        long[][] entries = new long[0][];
        if (isElf(data, 0)) {
            elfOff = 0;
        } else if (u32(data, 0, name) == SELF_MAGIC) {
            final int count = u16(data, 0x18, name);
            entries = new long[count][];
            for (int i = 0; i < count; ++i) {
                final long at = 0x20L + i * 0x20L;
                entries[i] = new long[] {u64(data, at, name), u64(data, at + 8, name), u64(data, at + 16, name),
                        u64(data, at + 24, name)};
            }
            elfOff = 0x20 + count * 0x20;
        } else {
            throw BootException.malformed(name + " is not a SELF or ELF file");
        }
        span(data, elfOff, 4, name);
        if (!isElf(data, elfOff)) throw BootException.malformed(name + ": no ELF header inside the SELF");
        final long entry = u64(data, elfOff + 0x18L, name), phoff = u64(data, elfOff + 0x20L, name);
        final int phentsize = u16(data, elfOff + 0x36L, name), phnum = u16(data, elfOff + 0x38L, name);
        final int elfType = u16(data, elfOff + 0x10L, name);
        if (phoff < 0 || phoff >= LIMIT) throw BootException.malformed(name + ": program headers outside the file");
        final List<Phdr> ph = new ArrayList<>(phnum);
        for (int i = 0; i < phnum; ++i) {
            final long at = elfOff + phoff + (long) i * phentsize;
            final Phdr p = new Phdr(i, u32(data, at, name), u32(data, at + 4, name), u64(data, at + 8, name),
                    u64(data, at + 16, name), u64(data, at + 32, name), u64(data, at + 40, name), u64(data, at + 48, name));
            if (bad(p.offset) || bad(p.vaddr) || bad(p.filesz) || bad(p.memsz)) {
                throw BootException.malformed(name + ": implausible program header " + i);
            }
            ph.add(p);
        }
        if (entries.length == 0) {
            return new SelfFile(name, data, entry, elfType, Collections.unmodifiableList(ph), Collections.<Integer>emptyList());
        }
        long size = 0;
        for (Phdr p : ph) size = Math.max(size, p.offset + p.filesz);
        if (size > MAX_ELF) throw BootException.malformed(name + ": ELF image too large");
        byte[] elf = new byte[(int) size];
        final Set<Integer> covered = new HashSet<>();
        for (long[] e : entries) {
            final long flags = e[0], fileOffset = e[1], fileSize = e[2];
            if ((flags & 0x800) == 0) continue; // metadata, not a program segment
            if ((flags & 0xA) != 0) {
                throw new BootException(BootException.Kind.ENCRYPTED, name + " is encrypted or compressed: the game must be"
                        + " dumped decrypted (fake-signed eboot.bin and sce_module files)");
            }
            final int index = (int) ((flags >>> 20) & 0xFFF);
            if (index >= ph.size()) throw BootException.malformed(name + ": SELF segment for a missing program header");
            final Phdr p = ph.get(index);
            span(data, fileOffset, fileSize, name);
            // bytearray slice assignment: grows the image when the SELF segment is longer than p_filesz.
            if (p.offset + fileSize > MAX_ELF) throw BootException.malformed(name + ": ELF image too large");
            if (p.offset + fileSize > elf.length) elf = Arrays.copyOf(elf, (int) (p.offset + fileSize));
            System.arraycopy(data, (int) fileOffset, elf, (int) p.offset, (int) fileSize);
            covered.add(p.index);
        }
        final List<Integer> missing = new ArrayList<>();
        for (Phdr p : ph) {
            if (p.filesz == 0 || covered.contains(p.index)) continue;
            boolean inside = false;
            for (Phdr q : ph) {
                if (covered.contains(q.index) && q.offset <= p.offset && p.offset + p.filesz <= q.offset + q.filesz) {
                    inside = true;
                    break;
                }
            }
            if (!inside) missing.add(p.index);
        }
        return new SelfFile(name, elf, entry, elfType, Collections.unmodifiableList(ph), missing);
    }

    private static boolean bad(long v) {
        return v < 0 || v >= LIMIT;
    }

    Phdr first(long type) {
        for (Phdr p : ph) {
            if (p.type == type) return p;
        }
        return null;
    }

    /**
     * Without reading the whole file: null when {@code f} looks usable (a plain ELF, or a SELF whose program
     * segments are neither encrypted nor compressed), else why not, for the player.
     */
    static String quickCheck(File f, String name) {
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            final byte[] head = new byte[(int) Math.min(r.length(), 0x20)];
            r.readFully(head);
            if (isElf(head, 0)) return null;
            if (head.length < 0x20 || (le32(head, 0) & 0xffffffffL) != SELF_MAGIC) return name + " is not a PS4 executable";
            final int count = (head[0x18] & 0xff) | (head[0x19] & 0xff) << 8;
            final byte[] table = new byte[(int) Math.min(count * 0x20L, Math.max(0, r.length() - 0x20))];
            r.readFully(table);
            for (int at = 0; at + 8 <= table.length; at += 0x20) {
                final long flags = le64(table, at);
                if ((flags & 0x800) != 0 && (flags & 0xA) != 0) {
                    return name + " is encrypted: the game must be dumped decrypted (fake-signed eboot.bin and modules)";
                }
            }
            return null;
        } catch (IOException e) {
            return name + " cannot be read: " + e.getMessage();
        }
    }
}
