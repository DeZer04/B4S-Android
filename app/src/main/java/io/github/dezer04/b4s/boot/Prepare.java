/*
 * B4S-Android (GPL-2.0-or-later). Java port of prepare() from tools/bbprobe/prepare.py (B4S-Android's open
 * replacement for the private scripts/prepare.py of krixsan's Basara-4-Sumeragi-Native-PC, written from that
 * port's loader and linker): eboot.bin as the BBPROBE2 boot image that link_modules.py reads, kept in memory
 * here instead of going through out/boot.bin.
 */
package io.github.dezer04.b4s.boot;

import java.io.DataOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/** The eboot's flat memory image (base 0), its segments, import names and relocations (BBPROBE2's content). */
final class Prepare {
    /** Bit 0: libc.prx is linked natively by link_modules.py. */
    static final long CAPABILITIES = 1;

    final long size, entry;
    /** {address, memory size, PF flags & 7}, image-relative. */
    final List<long[]> segments = new ArrayList<>();
    /** Import symbol names as spelled in the eboot ("NID#lib#mod"). */
    final List<String> names = new ArrayList<>();
    /** {target, kind (0 image-relative, 1 function import, 2 data import), value, addend} per relocation. */
    final DynModule.LongList relocs = new DynModule.LongList();
    /** At least {@link #size} bytes (BootLinker allocates the linked image's whole length up front). */
    final byte[] image;

    private Prepare(long size, long entry, byte[] image) {
        this.size = size;
        this.entry = entry;
        this.image = image;
    }

    private static boolean loaded(SelfFile.Phdr p) {
        return (p.type == SelfFile.PT_LOAD || p.type == SelfFile.PT_SCE_RELRO) && p.memsz != 0;
    }

    /** The image size prepare() gives the eboot: the end of its last PT_LOAD/RELRO segment. */
    static long imageSize(SelfFile f) throws BootException {
        long size = -1;
        for (SelfFile.Phdr p : f.ph) {
            if (loaded(p)) size = Math.max(size, p.vaddr + p.memsz);
        }
        if (size < 0) throw BootException.malformed(f.name + ": no loadable segments");
        return size;
    }

    private static final class Sym {
        final String name;
        final int type, binding, section;
        final long value;

        Sym(String name, int type, int binding, int section, long value) {
            this.name = name;
            this.type = type;
            this.binding = binding;
            this.section = section;
            this.value = value;
        }
    }

    private static int hashes(String s) {
        int n = 0;
        for (int i = 0; i < s.length(); ++i) {
            if (s.charAt(i) == '#') ++n;
        }
        return n;
    }

    /** prepare.prepare for main (eboot.bin), into a new image of {@code imageLength} bytes (>= imageSize). */
    static Prepare run(DynModule main, long imageLength) throws BootException {
        final SelfFile f = main.file;
        final String name = f.name;
        // SCE comment/version segments (0x6fffff00/01) are not part of a SELF; only the segments the loader
        // reads must be there.
        for (int i : f.missing) {
            final long t = f.ph.get(i).type;
            if (t == SelfFile.PT_LOAD || t == SelfFile.PT_DYNAMIC || t == SelfFile.PT_SCE_DYNLIBDATA
                    || t == SelfFile.PT_SCE_RELRO || t == SelfFile.PT_SCE_PROCPARAM) {
                throw BootException.malformed(name + ": segments without data " + f.missing);
            }
        }
        final long size = imageSize(f);
        if (imageLength < size || imageLength > Integer.MAX_VALUE - 8) throw BootException.malformed(name + ": image too large");
        final Prepare out = new Prepare(size, f.entry, new byte[(int) imageLength]);
        final byte[] image = out.image;
        for (SelfFile.Phdr p : f.ph) {
            if (!loaded(p)) continue;
            if (p.filesz > p.memsz || p.vaddr % 0x4000 != 0) throw BootException.malformed(name + ": unsupported segment " + p.index);
            SelfFile.span(f.elf, p.offset, p.filesz, name);
            System.arraycopy(f.elf, (int) p.offset, image, (int) p.vaddr, (int) p.filesz);
            out.segments.add(new long[] {p.vaddr, p.memsz, p.flags & 7});
        }

        // prepare.py keeps the first value of a repeated dynamic tag (link_modules.py the last).
        final Map<Long, Long> tags = main.firstTags;
        final int[] strings = main.blobSpan(main.tag(tags, DynModule.DT_SCE_STRTAB), main.tag(tags, DynModule.DT_SCE_STRSZ));
        final int[] symtab = main.blobSpan(main.tag(tags, DynModule.DT_SCE_SYMTAB), main.tag(tags, DynModule.DT_SCE_SYMTABSZ));
        final byte[] e = f.elf;
        final List<Sym> symbols = new ArrayList<>();
        for (int pos = 0; pos < symtab[1]; pos += 24) {
            if (pos + 24 > symtab[1]) throw BootException.malformed(name + ": truncated symbol table");
            final int at = symtab[0] + pos;
            final int info = SelfFile.u8(e, at + 4);
            symbols.add(new Sym(SelfFile.cString(e, strings[0], strings[1], SelfFile.le32(e, at) & 0xffffffffL, name),
                    info & 15, info >> 4, SelfFile.u8(e, at + 6) | SelfFile.u8(e, at + 7) << 8, SelfFile.le64(e, at + 8)));
        }

        final Map<String, Integer> index = new HashMap<>();
        for (long[] t : new long[][] {{DynModule.DT_SCE_JMPREL, DynModule.DT_SCE_PLTRELSZ},
                {DynModule.DT_SCE_RELA, DynModule.DT_SCE_RELASZ}}) {
            final int[] table = main.blobSpan(main.tag(tags, t[0]), main.tag(tags, t[1]));
            for (int pos = 0; pos < table[1]; pos += 24) {
                if (pos + 24 > table[1]) throw BootException.malformed(name + ": truncated relocation table");
                final int at = table[0] + pos;
                final long target = SelfFile.le64(e, at), info = SelfFile.le64(e, at + 8), addend = SelfFile.le64(e, at + 16);
                final long kind = info & 0xffffffffL, si = info >>> 32;
                if (si >= symbols.size()) throw BootException.malformed(name + ": relocation symbol outside the symbol table");
                final Sym symbol = symbols.get((int) si);
                if (!out.mapped(target)) throw BootException.malformed(String.format("%s: relocation outside image %#x", name, target));
                if (kind == 8) { // R_X86_64_RELATIVE
                    out.reloc(target, 0, addend, 0);
                } else if (kind == 1 || kind == 6 || kind == 7) { // R_X86_64_64, GLOB_DAT, JUMP_SLOT
                    if (symbol.section == 0xFFF1) { // absolute symbol
                        SelfFile.put64(image, (int) target, symbol.value + addend);
                    } else if (symbol.section != 0) { // defined in the eboot
                        out.reloc(target, 0, symbol.value + addend, 0);
                    } else if (hashes(symbol.name) != 2 && symbol.binding == 2) {
                        SelfFile.put64(image, (int) target, 0); // weak undefined (module_start/stop)
                    } else {
                        if (hashes(symbol.name) != 2) throw BootException.malformed(name + ": unlinkable import " + symbol.name);
                        final int rk = symbol.type == 1 ? 2 : 1;
                        if ((rk == 1 && addend != 0) || addend < 0 || addend >= 4096) {
                            throw BootException.malformed(name + ": unsupported import addend " + addend + " for " + symbol.name);
                        }
                        Integer i = index.get(symbol.name);
                        if (i == null) {
                            i = out.names.size();
                            index.put(symbol.name, i);
                            out.names.add(symbol.name);
                        }
                        out.reloc(target, rk, i, addend);
                    }
                } else {
                    throw BootException.malformed(name + ": unsupported relocation type " + kind);
                }
            }
        }
        if (out.entry < 0 || out.entry >= size) throw BootException.malformed(name + ": entry point outside image");
        for (String n : out.names) {
            if (n.length() >= 128) throw BootException.malformed(name + ": import name too long");
        }
        return out;
    }

    private boolean mapped(long address) {
        if (address < 0 || address >= SelfFile.LIMIT) return false;
        for (long[] s : segments) {
            if (s[0] <= address && address + 8 <= s[0] + s[1]) return true;
        }
        return false;
    }

    private void reloc(long target, long kind, long value, long addend) {
        relocs.add(target);
        relocs.add(kind);
        relocs.add(value);
        relocs.add(addend);
    }

    /** out/boot.bin (BBPROBE2) as prepare.py writes it: for tools/app/boottest, to compare the intermediate file. */
    void writeBootBin(OutputStream os) throws IOException {
        final ByteBuffer b = ByteBuffer.allocate(56 + segments.size() * 24 + names.size() * 128 + relocs.size() * 8)
                .order(ByteOrder.LITTLE_ENDIAN);
        b.put("BBPROBE2".getBytes(StandardCharsets.US_ASCII)).putLong(size).putLong(entry).putLong(segments.size())
                .putLong(relocs.size() / 4).putLong(names.size()).putLong(CAPABILITIES);
        for (long[] s : segments) b.putLong(s[0]).putLong(s[1]).putLong(s[2]);
        for (String n : names) {
            final byte[] a = n.getBytes(StandardCharsets.US_ASCII);
            b.put(a).put(new byte[128 - a.length]);
        }
        for (int i = 0; i < relocs.size(); ++i) b.putLong(relocs.get(i));
        final DataOutputStream d = new DataOutputStream(os);
        d.write(b.array());
        d.write(image, 0, (int) size);
        d.flush();
    }
}
