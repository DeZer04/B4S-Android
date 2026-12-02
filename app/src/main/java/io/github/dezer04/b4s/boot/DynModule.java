/*
 * B4S-Android (GPL-2.0-or-later). Java port of module() from scripts/link_modules.py of krixsan's
 * Basara-4-Sumeragi-Native-PC (commit 9fa72fd; GPL-2.0-or-later per its LICENSE, the repository also carries
 * an MIT LICENSE.txt), and of encode_id from tools/bbprobe/link_libc.py (B4S-Android's open replacement for
 * that port's private scripts/link_libc.py).
 */
package io.github.dezer04.b4s.boot;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/** The dynamic linking view of one executable: tags, library/module IDs, symbols, relocations. */
final class DynModule {
    static final long DT_INIT = 12;
    static final long DT_SCE_MODULE_INFO = 0x6100000DL, DT_SCE_NEEDED_MODULE = 0x6100000FL;
    static final long DT_SCE_EXPORT_LIB = 0x61000013L, DT_SCE_IMPORT_LIB = 0x61000015L;
    static final long DT_SCE_JMPREL = 0x61000029L, DT_SCE_PLTRELSZ = 0x6100002DL;
    static final long DT_SCE_RELA = 0x6100002FL, DT_SCE_RELASZ = 0x61000031L;
    static final long DT_SCE_STRTAB = 0x61000035L, DT_SCE_STRSZ = 0x61000037L;
    static final long DT_SCE_SYMTAB = 0x61000039L, DT_SCE_SYMTABSZ = 0x6100003FL;

    /** A library or module identity: (name, version). */
    static final class Id {
        final String name;
        final int version;

        Id(String name, int version) {
            this.name = name;
            this.version = version;
        }

        @Override
        public boolean equals(Object o) {
            return o instanceof Id && ((Id) o).name.equals(name) && ((Id) o).version == version;
        }

        @Override
        public int hashCode() {
            return name.hashCode() * 31 + version;
        }
    }

    /** A symbol's identity: (NID, library identity, module identity). */
    static final class SymbolId {
        final String nid;
        final Id library, module;

        SymbolId(String nid, Id library, Id module) {
            this.nid = nid;
            this.library = library;
            this.module = module;
        }

        @Override
        public boolean equals(Object o) {
            if (!(o instanceof SymbolId)) return false;
            final SymbolId s = (SymbolId) o;
            return s.nid.equals(nid) && s.library.equals(library) && s.module.equals(module);
        }

        @Override
        public int hashCode() {
            return (nid.hashCode() * 31 + library.hashCode()) * 31 + module.hashCode();
        }
    }

    static final class Symbol {
        final String name;
        final int type, binding, section;
        final long value, size;
        final SymbolId identity;

        Symbol(String name, int type, int binding, int section, long value, long size, SymbolId identity) {
            this.name = name;
            this.type = type;
            this.binding = binding;
            this.section = section;
            this.value = value;
            this.size = size;
            this.identity = identity;
        }
    }

    final SelfFile file;
    /** The dynamic entries up to DT_NULL, in order: {tag, value}. */
    final List<long[]> dynamic = new ArrayList<>();
    /** dict(dynamic): the last value of each tag (link_modules.module). */
    final Map<Long, Long> tags = new HashMap<>();
    /** setdefault: the first value of each tag (prepare.prepare). */
    final Map<Long, Long> firstTags = new HashMap<>();
    /** PT_SCE_DYNLIBDATA within file.elf. */
    int blobOffset, blobLength;
    int stringsOffset, stringsLength;
    final Map<String, Id> libraries = new LinkedHashMap<>(), modules = new LinkedHashMap<>();
    final List<Symbol> symbols = new ArrayList<>();
    /** {target, kind, symbol index, addend} per relocation, JMPREL then RELA (link_modules.module). */
    final LongList relocs = new LongList();

    private DynModule(SelfFile file) {
        this.file = file;
    }

    // ---- link_libc.encode_id

    private static final String ID_CODES = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-";

    /** Module/library ID as spelled in symbol names ("NID#lib#mod"). */
    static String encodeId(int n) {
        if (n < 0x40) return String.valueOf(ID_CODES.charAt(n));
        if (n < 0x1000) return "" + ID_CODES.charAt((n >> 6) & 63) + ID_CODES.charAt(n & 63);
        return "" + ID_CODES.charAt((n >> 12) & 63) + ID_CODES.charAt((n >> 6) & 63) + ID_CODES.charAt(n & 63);
    }

    /** The dynamic entries of PT_DYNAMIC up to DT_NULL (prepare.prepare and link_modules.module read them alike). */
    private static void readDynamic(SelfFile f, List<long[]> out) throws BootException {
        final SelfFile.Phdr dp = f.first(SelfFile.PT_DYNAMIC);
        if (dp == null) throw BootException.malformed(f.name + ": no PT_DYNAMIC");
        for (long pos = dp.offset; pos < dp.offset + dp.filesz; pos += 16) {
            final long tag = SelfFile.u64(f.elf, pos, f.name), value = SelfFile.u64(f.elf, pos + 8, f.name);
            if (tag == 0) break;
            out.add(new long[] {tag, value});
        }
    }

    long tag(Map<Long, Long> map, long tag) throws BootException {
        final Long v = map.get(tag);
        if (v == null) throw BootException.malformed(String.format("%s: no dynamic tag %#x", file.name, tag));
        return v;
    }

    /** blob[offset, offset + length) as an absolute range of file.elf, checked like prepare.span. */
    int[] blobSpan(long offset, long length) throws BootException {
        if (offset < 0 || length < 0 || offset > blobLength || length > blobLength - offset) {
            throw BootException.malformed(String.format("%s: range %#x+%#x outside %#x bytes", file.name, offset, length, blobLength));
        }
        return new int[] {blobOffset + (int) offset, (int) length};
    }

    /** link_modules.module's string(). */
    String string(long offset) throws BootException {
        return SelfFile.cString(file.elf, stringsOffset, stringsLength, offset, file.name);
    }

    /** link_modules.module's identity(): null for plain names (module_start), else (NID, library, module). */
    SymbolId identity(String name) throws BootException {
        final String[] parts = name.split("#", -1);
        if (parts.length != 3) return null;
        final Id library = libraries.get(parts[1]), module = modules.get(parts[2]);
        if (library == null || module == null) {
            throw BootException.malformed(file.name + ": symbol " + name + " names an unknown library or module");
        }
        return new SymbolId(parts[0], library, module);
    }

    /** link_modules.module. */
    static DynModule parse(SelfFile f) throws BootException {
        final DynModule m = new DynModule(f);
        readDynamic(f, m.dynamic);
        for (long[] d : m.dynamic) {
            m.tags.put(d[0], d[1]);
            if (!m.firstTags.containsKey(d[0])) m.firstTags.put(d[0], d[1]);
        }
        final SelfFile.Phdr lp = f.first(SelfFile.PT_SCE_DYNLIBDATA);
        if (lp == null) throw BootException.malformed(f.name + ": no PT_SCE_DYNLIBDATA");
        SelfFile.span(f.elf, lp.offset, lp.filesz, f.name);
        m.blobOffset = (int) lp.offset;
        m.blobLength = (int) lp.filesz;
        final int[] strings = m.blobSpan(m.tag(m.tags, DT_SCE_STRTAB), m.tag(m.tags, DT_SCE_STRSZ));
        m.stringsOffset = strings[0];
        m.stringsLength = strings[1];

        for (long[] d : m.dynamic) {
            final long tag = d[0], value = d[1];
            if (tag == DT_SCE_EXPORT_LIB || tag == DT_SCE_IMPORT_LIB || tag == DT_SCE_MODULE_INFO || tag == DT_SCE_NEEDED_MODULE) {
                final Map<String, Id> table = tag == DT_SCE_EXPORT_LIB || tag == DT_SCE_IMPORT_LIB ? m.libraries : m.modules;
                final String key = encodeId((int) (value >>> 48));
                final Id id = new Id(m.string(value & 0xffffffffL), (int) ((value >>> 32) & 65535));
                final Id known = table.get(key);
                if (known != null && !known.equals(id)) throw BootException.malformed(f.name + ": conflicting module/library IDs");
                table.put(key, id);
            }
        }

        final int[] symtab = m.blobSpan(m.tag(m.tags, DT_SCE_SYMTAB), m.tag(m.tags, DT_SCE_SYMTABSZ));
        final byte[] e = f.elf;
        for (int pos = 0; pos < symtab[1]; pos += 24) {
            if (pos + 24 > symtab[1]) throw BootException.malformed(f.name + ": truncated symbol table");
            final int at = symtab[0] + pos;
            final long n = SelfFile.le32(e, at) & 0xffffffffL;
            final int info = SelfFile.u8(e, at + 4);
            final int section = SelfFile.u8(e, at + 6) | SelfFile.u8(e, at + 7) << 8;
            final String name = m.string(n);
            m.symbols.add(new Symbol(name, info & 15, info >> 4, section, SelfFile.le64(e, at + 8), SelfFile.le64(e, at + 16),
                    name.isEmpty() ? null : m.identity(name)));
        }
        for (long[] t : new long[][] {{DT_SCE_JMPREL, DT_SCE_PLTRELSZ}, {DT_SCE_RELA, DT_SCE_RELASZ}}) {
            final int[] table = m.blobSpan(m.tag(m.tags, t[0]), m.tag(m.tags, t[1]));
            for (int pos = 0; pos < table[1]; pos += 24) {
                if (pos + 24 > table[1]) throw BootException.malformed(f.name + ": truncated relocation table");
                final int at = table[0] + pos;
                final long info = SelfFile.le64(e, at + 8);
                m.relocs.add(SelfFile.le64(e, at));
                m.relocs.add(info & 0xffffffffL);
                m.relocs.add(info >>> 32);
                m.relocs.add(SelfFile.le64(e, at + 16));
            }
        }
        return m;
    }

    /** A growable long[]. */
    static final class LongList {
        long[] a = new long[1024];
        int n;

        void add(long v) {
            if (n == a.length) a = java.util.Arrays.copyOf(a, n * 2);
            a[n++] = v;
        }

        long get(int i) {
            return a[i];
        }

        int size() {
            return n;
        }
    }
}
