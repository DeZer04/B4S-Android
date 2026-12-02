/*
 * B4S-Android (GPL-2.0-or-later).
 *
 * Makes boot-linked.bin, the runtime's boot image (runtime/b4s/loader.c reads it), on the phone from the
 * player's own game folder, so no PC is needed. Java port of the PC-side generator, tools/bbprobe/build_boot.py:
 *   - tools/bbprobe/prepare.py (eboot.bin -> the BBPROBE2 boot image; B4S-Android's open replacement for the
 *     private scripts/prepare.py of the PC port, written from its loader and linker): Prepare, SelfFile;
 *   - scripts/link_modules.py of krixsan's Basara-4-Sumeragi-Native-PC (commit 9fa72fd; GPL-2.0-or-later per its
 *     LICENSE, the repository also carries an MIT LICENSE.txt), with the modules build_boot.py links
 *     (libc.prx, libSceFios2.prx): link() here and DynModule;
 *   - encode_id of tools/bbprobe/link_libc.py: DynModule.encodeId.
 * The output is byte-identical to build_boot.py's for the same game folder (tools/app/boottest/boottest.sh
 * compares them); see docs/research/boot-on-device.md.
 */
package io.github.dezer04.b4s.boot;

import java.io.BufferedOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/** boot-linked.bin (BBPROBE5) from the game folder: {@link #build(File, File, Progress)}. */
public final class BootLinker {
    public static final String TITLE_ID = "CUSA01159";
    public static final String APP_VER = "01.02";
    public static final String OUTPUT_NAME = "boot-linked.bin";

    /**
     * boot-linked.bin made from CUSA01159 v1.02 (the build every test so far ran; build/out/boot-linked.bin of
     * 2026-11-25 and build_boot.py's output of 2026-12-02 are the same file). A generated file with this hash is
     * the tested one.
     */
    public static final String EXPECTED_SHA256 = "f905f2f1aaa95ab6fca20dac3689da622047725df599a763473f9c86fb370f7e";
    public static final long EXPECTED_SIZE = 28838708L;

    /** The modules build_boot.py links, from the game's sce_module (the rest is the runtime's HLE). */
    static final String[] MODULES = {"libc.prx", "libSceFios2.prx"};

    /**
     * SHA-256 of the input files of the dump the expected hash was made from (fake-signed). Only for messages:
     * another dumper's SELF wrapper can differ and still give the expected output.
     */
    private static final String[][] KNOWN_INPUTS = {
            {"eboot.bin", "9126ac44a0ee75f7e39d5a64540538c05cdaaa21edc4eec181a86ff1b7cb1fd7"},
            {"sce_module/libc.prx", "4378b47f46f1d856824a6f971db1a0c3f41833b77f49d2fba9538f667a139166"},
            {"sce_module/libSceFios2.prx", "cb60a46ed96e9abeca71fad4bb072ed6067c3153a2cb321fbdc75385c7a5bdfe"},
    };

    private static final long PROBE_LIMIT = 512L * 1024 * 1024;
    private static final byte[] FS_LOAD = {0x64, 0x48, (byte) 0x8b, 0x04, 0x25, 0, 0, 0, 0}; // mov rax, fs:[0]

    /** Where the build is; called on the building thread. */
    public interface Progress {
        /** @param step what is being done, for the player (English); @param percent 0..100 */
        void update(String step, int percent);
    }

    /** A finished build. */
    public static final class Result {
        public final File file;
        public final long size;
        public final String sha256;
        /** The output is the known CUSA01159 v1.02 file ({@link #EXPECTED_SHA256}). */
        public final boolean verified;
        /** From sce_sys/param.sfo; null when it could not be read. */
        public final String titleId, appVersion;
        public final int imports, bindings;
        /** Imports left to the runtime's HLE (link.json's unresolved_imports), "NID#library". */
        public final List<String> unresolvedImports;
        /** When not verified: what differs from the tested dump, for the player and the log. */
        public final List<String> notes;
        public final long millis;
        /** Per stage, for the log: "read 210 ms, prepare 90 ms, ...". */
        public final String timings;

        Result(File file, long size, String sha256, String titleId, String appVersion, int imports, int bindings,
                List<String> unresolvedImports, List<String> notes, long millis, String timings) {
            this.file = file;
            this.size = size;
            this.sha256 = sha256;
            this.verified = EXPECTED_SHA256.equals(sha256);
            this.titleId = titleId;
            this.appVersion = appVersion;
            this.imports = imports;
            this.bindings = bindings;
            this.unresolvedImports = Collections.unmodifiableList(unresolvedImports);
            this.notes = Collections.unmodifiableList(notes);
            this.millis = millis;
            this.timings = timings;
        }
    }

    private BootLinker() {
    }

    /**
     * Makes {@code outFile} (boot-linked.bin) from {@code gameDir} (eboot.bin, sce_module/libc.prx,
     * sce_module/libSceFios2.prx, sce_sys/param.sfo of CUSA01159 v1.02, decrypted). Written to outFile.tmp
     * and renamed, so an old file stays until the new one is complete; a ".sha256" file next to it caches the
     * hash for {@link BootStatus}. Takes ~1 s on the PC and holds ~80 MB of Java heap at its peak; run it off
     * the main thread.
     *
     * @throws BootException with a message for the player: missing files, another game or version
     *         (param.sfo), encrypted files, damaged files, I/O errors. The result's {@link Result#verified}
     *         is false when the output is not the known v1.02 file (the file is kept; the caller decides).
     */
    public static Result build(File gameDir, File outFile, Progress progress) throws BootException {
        final Progress p = progress != null ? progress : new Progress() {
            @Override
            public void update(String step, int percent) {
            }
        };
        final long t0 = System.nanoTime();
        final StringBuilder timings = new StringBuilder();
        long t = t0;
        try {
            p.update("Checking the game folder", 0);
            final String[] sfo = checkGame(gameDir);
            final List<String> notes = new ArrayList<>();

            p.update("Reading eboot.bin", 5);
            final Map<String, String> inputHashes = new LinkedHashMap<>();
            final DynModule main = DynModule.parse(SelfFile.parse("eboot.bin", read(new File(gameDir, "eboot.bin"), "eboot.bin", inputHashes)));
            final List<DynModule> modules = new ArrayList<>();
            for (int i = 0; i < MODULES.length; ++i) {
                final String name = "sce_module/" + MODULES[i];
                p.update("Reading " + name, 30 + 10 * i);
                modules.add(DynModule.parse(SelfFile.parse(name, read(new File(gameDir, name), name, inputHashes))));
            }
            t = lap(timings, "read and parse", t);

            p.update("Preparing eboot.bin", 50);
            final Prepare prep = Prepare.run(main, linkedLength(Prepare.imageSize(main.file), modules));
            t = lap(timings, "prepare", t);
            p.update("Linking libc.prx and libSceFios2.prx", 60);
            final Linked linked = link(prep, main, modules);
            t = lap(timings, "link", t);

            p.update("Writing " + outFile.getName(), 75);
            final String sha256 = write(linked, outFile);
            t = lap(timings, "write", t);
            final Result r = new Result(outFile, outFile.length(), sha256, sfo[0], sfo[1], linked.names.size(),
                    linked.bindings.size(), linked.unresolved, notes, (System.nanoTime() - t0) / 1000000, timings.toString());
            if (!r.verified) {
                notes.add("The generated file is not the tested CUSA01159 v1.02 boot file (SHA-256 " + sha256 + ").");
                if (sfo[1] == null) notes.add("sce_sys/param.sfo could not be read.");
                for (String[] k : KNOWN_INPUTS) {
                    if (!k[1].equals(inputHashes.get(k[0]))) notes.add(k[0] + " differs from the tested dump.");
                }
            }
            writeHashCache(outFile, sha256);
            p.update("Done", 100);
            return r;
        } catch (OutOfMemoryError e) {
            throw new BootException(BootException.Kind.OUT_OF_MEMORY, "Not enough memory to make " + outFile.getName()
                    + " (it needs about 80 MB): close other apps and try again", e);
        } catch (IOException e) {
            throw new BootException(BootException.Kind.IO, "Cannot make " + outFile.getName() + ": " + e.getMessage(), e);
        } catch (RuntimeException e) {
            throw new BootException(BootException.Kind.MALFORMED, "The game files are not what the generator expects: " + e, e);
        }
    }

    private static long lap(StringBuilder sb, String what, long since) {
        final long now = System.nanoTime();
        if (sb.length() > 0) sb.append(", ");
        sb.append(what).append(' ').append((now - since) / 1000000).append(" ms");
        return now;
    }

    /**
     * The checks before reading the big files: the folder, eboot.bin and the modules are there, and
     * param.sfo (when readable) names CUSA01159 version 01.02. Returns {TITLE_ID, APP_VER} (nulls when the
     * file cannot be read: the output hash is the final check then).
     */
    static String[] checkGame(File gameDir) throws BootException {
        if (!gameDir.isDirectory()) {
            throw new BootException(BootException.Kind.MISSING_FILE, "The game folder " + gameDir + " is not there");
        }
        final List<String> need = new ArrayList<>();
        need.add("eboot.bin");
        for (String m : MODULES) need.add("sce_module/" + m);
        final List<String> missing = new ArrayList<>();
        for (String n : need) {
            if (!new File(gameDir, n).isFile()) missing.add(n);
        }
        if (!missing.isEmpty()) {
            throw new BootException(BootException.Kind.MISSING_FILE, "Missing from " + gameDir + ": " + join(missing)
                    + " (copy the whole game folder, with its sce_module folder)");
        }
        final String[] sfo = ParamSfo.read(new File(gameDir, "sce_sys/param.sfo"));
        if (sfo[0] != null && !TITLE_ID.equals(sfo[0])) {
            throw new BootException(BootException.Kind.WRONG_GAME, "The game folder holds " + sfo[0] + ", not " + TITLE_ID
                    + " (Sengoku Basara 4 Sumeragi)");
        }
        if (sfo[1] != null && !APP_VER.equals(sfo[1])) {
            throw new BootException(BootException.Kind.WRONG_VERSION, "The game is version " + sfo[1] + "; the port needs "
                    + APP_VER + " (merge the 01.02 update into the game folder)");
        }
        return sfo;
    }

    static String join(List<String> items) {
        final StringBuilder sb = new StringBuilder();
        for (String s : items) {
            if (sb.length() > 0) sb.append(", ");
            sb.append(s);
        }
        return sb.toString();
    }

    private static byte[] read(File f, String name, Map<String, String> hashes) throws IOException, BootException {
        final long length = f.length();
        if (length > 256L * 1024 * 1024) throw BootException.malformed(name + " is too large for a PS4 executable");
        final byte[] data = new byte[(int) length];
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            r.readFully(data);
        }
        hashes.put(name, hex(sha256().digest(data)));
        return data;
    }

    // ---- link_modules.link

    private static final class Export {
        final long address;
        final int kind;

        Export(long address, int kind) {
            this.address = address;
            this.kind = kind;
        }
    }

    private static final class ModuleEntry {
        long base, size, init, tlsAddress, tlsMemsz, tlsFilesz, tlsModule;
    }

    private static final class Linked {
        byte[] image;
        long entry, flags, procparam;
        long[] mainTls;
        List<long[]> segments;
        List<String> names;
        DynModule.LongList relocs;
        List<ModuleEntry> table = new ArrayList<>();
        List<long[]> bindings = new ArrayList<>();
        List<String> unresolved = new ArrayList<>();
        int fsPatched;
    }

    private static long align64k(long v) {
        return (v + 65535) & ~65535L;
    }

    private static List<SelfFile.Phdr> loads(SelfFile f) {
        final List<SelfFile.Phdr> loads = new ArrayList<>();
        for (SelfFile.Phdr p : f.ph) {
            if (p.type == SelfFile.PT_LOAD || p.type == SelfFile.PT_SCE_RELRO) loads.add(p);
        }
        return loads;
    }

    private static long moduleSize(SelfFile f, List<SelfFile.Phdr> loads) throws BootException {
        if (loads.isEmpty()) throw BootException.malformed(f.name + ": no loadable segments");
        long size = 0;
        for (SelfFile.Phdr p : loads) size = Math.max(size, p.vaddr + p.memsz);
        return size;
    }

    /** len(image) at the end of link(): each module after the previous one at 64 KiB alignment. */
    private static long linkedLength(long size, List<DynModule> modules) throws BootException {
        long length = size, base = align64k(size);
        for (DynModule m : modules) {
            final long modsize = moduleSize(m.file, loads(m.file));
            if (base + modsize > PROBE_LIMIT) throw BootException.malformed("linked image exceeds probe limit");
            length = base + modsize;
            base = align64k(base + modsize);
        }
        return length;
    }

    private static boolean mapped(List<SelfFile.Phdr> loads, long address, long length) {
        if (address < 0 || address >= SelfFile.LIMIT || length < 0 || length >= SelfFile.LIMIT) return false;
        for (SelfFile.Phdr p : loads) {
            if (p.vaddr <= address && address + length <= p.vaddr + p.memsz) return true;
        }
        return false;
    }

    /** link_modules.patch_fs_loads: initial-exec `mov rax, fs:[0]` to GS (glibc owns FS on Linux). */
    private static int patchFsLoads(byte[] image, List<SelfFile.Phdr> ph, long base) {
        int patched = 0;
        for (SelfFile.Phdr p : ph) {
            if (p.type != SelfFile.PT_LOAD || (p.flags & 1) == 0) continue;
            final int start = (int) (base + p.vaddr);
            final int end = (int) Math.min(base + p.vaddr + p.filesz, image.length);
            int at = start;
            while (at + FS_LOAD.length <= end) {
                if (image[at] == FS_LOAD[0] && matches(image, at)) {
                    image[at] = 0x65;
                    ++patched;
                    at += FS_LOAD.length;
                } else {
                    ++at;
                }
            }
        }
        return patched;
    }

    private static boolean matches(byte[] image, int at) {
        for (int k = 1; k < FS_LOAD.length; ++k) {
            if (image[at + k] != FS_LOAD[k]) return false;
        }
        return true;
    }

    private static Linked link(Prepare prep, final DynModule main, List<DynModule> modules) throws BootException {
        final byte[] image = prep.image;
        final List<long[]> segments = prep.segments;
        final List<String> names = prep.names;
        final DynModule.LongList relocs = prep.relocs;

        final LinkedHashMap<DynModule.SymbolId, Integer> identities = new LinkedHashMap<>();
        for (int i = 0; i < names.size(); ++i) identities.put(main.identity(names.get(i)), i);
        final Map<DynModule.Id, String> mainLibraries = new HashMap<>(), mainModules = new HashMap<>();
        for (Map.Entry<String, DynModule.Id> e : main.libraries.entrySet()) mainLibraries.put(e.getValue(), e.getKey());
        for (Map.Entry<String, DynModule.Id> e : main.modules.entrySet()) mainModules.put(e.getValue(), e.getKey());

        final Map<DynModule.SymbolId, Export> exports = new HashMap<>();
        final Map<String, List<Export>> byNid = new HashMap<>();
        final Linked out = new Linked();
        long base = align64k(prep.size);
        out.fsPatched = patchFsLoads(image, main.file.ph, 0);
        int tlsModule = 2;
        for (DynModule m : modules) {
            final String filename = m.file.name.substring(m.file.name.lastIndexOf('/') + 1);
            final List<SelfFile.Phdr> loads = loads(m.file);
            final long modsize = moduleSize(m.file, loads);
            if (base + modsize > PROBE_LIMIT || base + modsize > image.length) {
                throw BootException.malformed("linked image exceeds probe limit");
            }
            for (SelfFile.Phdr p : loads) {
                if (p.filesz > p.memsz) throw BootException.malformed(filename + ": invalid segment size");
                SelfFile.span(m.file.elf, p.offset, p.filesz, filename);
                System.arraycopy(m.file.elf, (int) p.offset, image, (int) (base + p.vaddr), (int) p.filesz);
                segments.add(new long[] {base + p.vaddr, p.memsz, p.flags & 7});
            }
            SelfFile.Phdr tls = null;
            for (SelfFile.Phdr p : m.file.ph) {
                if (p.type == SelfFile.PT_TLS && p.memsz > 0) {
                    tls = p;
                    break;
                }
            }
            int moduleId = 0;
            if (tls != null) {
                if (tls.filesz > tls.memsz || !mapped(loads, tls.vaddr, tls.memsz)) {
                    throw BootException.malformed(filename + ": unsupported TLS layout");
                }
                moduleId = tlsModule++;
            }
            int tlsRelocations = 0;
            for (int r = 0; r < m.relocs.size(); r += 4) {
                long target = m.relocs.get(r);
                final long kind = m.relocs.get(r + 1), symid = m.relocs.get(r + 2), addend = m.relocs.get(r + 3);
                if (!mapped(loads, target, 8)) {
                    throw BootException.malformed(String.format("%s: relocation outside image %#x", filename, target));
                }
                target += base;
                if (kind == 8) {
                    reloc(relocs, target, 0, base + addend, 0);
                } else if (kind == 16) { // R_X86_64_DTPMOD64
                    final DynModule.Symbol symbol = symbol(m, symid, filename);
                    if (!symbol.name.isEmpty() || symbol.type != 3 || addend != 0 || moduleId == 0) {
                        throw BootException.malformed(filename + ": unsupported external TLS relocation");
                    }
                    SelfFile.put64(image, (int) target, moduleId);
                    ++tlsRelocations;
                } else if (kind == 1 || kind == 6 || kind == 7) {
                    final DynModule.Symbol symbol = symbol(m, symid, filename);
                    if (symbol.section != 0) {
                        if (symbol.section == 0xfff1) {
                            SelfFile.put64(image, (int) target, symbol.value + addend);
                        } else {
                            reloc(relocs, target, 0, base + symbol.value + addend, 0);
                        }
                    } else if (symbol.identity == null && symbol.binding == 2) {
                        SelfFile.put64(image, (int) target, 0); // weak undefined (module_start/stop)
                    } else {
                        final int rk = symbol.type == 1 ? 2 : 1;
                        if ((rk == 1 && addend != 0) || addend < 0 || addend >= 4096) {
                            throw BootException.malformed(filename + ": unsupported import addend");
                        }
                        reloc(relocs, target, rk, imported(symbol, filename, identities, names, mainLibraries, mainModules), addend);
                    }
                } else {
                    throw BootException.malformed(filename + ": unsupported relocation type " + kind);
                }
            }
            for (DynModule.Symbol s : m.symbols) {
                if (s.section != 0 && (s.binding == 1 || s.binding == 2) && s.identity != null && (s.type == 1 || s.type == 2)) {
                    if (!mapped(loads, s.value, Math.max(1, s.size))) {
                        throw BootException.malformed(filename + ": export outside load segments");
                    }
                    if (exports.containsKey(s.identity)) throw BootException.malformed(filename + ": ambiguous export");
                    final Export e = new Export(base + s.value, s.type == 1 ? 2 : 1);
                    exports.put(s.identity, e);
                    final String key = s.identity.nid + '\0' + s.identity.library.name;
                    List<Export> list = byNid.get(key);
                    if (list == null) byNid.put(key, list = new ArrayList<>());
                    list.add(e);
                }
            }
            out.fsPatched += patchFsLoads(image, m.file.ph, base);
            final ModuleEntry t = new ModuleEntry();
            t.base = base;
            t.size = modsize;
            final Long init = m.tags.get(DynModule.DT_INIT);
            t.init = base + (init != null ? init : 0);
            t.tlsAddress = tls != null ? base + tls.vaddr : 0;
            t.tlsMemsz = tls != null ? tls.memsz : 0;
            t.tlsFilesz = tls != null ? tls.filesz : 0;
            t.tlsModule = moduleId;
            out.table.add(t);
            base = align64k(base + modsize);
        }

        // Engine: the loader and runtime see every import as NID#library (the eboot's own library/module
        // indices stay inside the linker). Plain names stay as they are.
        final List<String> canonical = new ArrayList<>(names.size());
        for (String name : names) {
            final DynModule.SymbolId id = main.identity(name);
            canonical.add(id != null ? id.nid + "#" + id.library.name : name);
        }
        for (Map.Entry<DynModule.SymbolId, Integer> e : identities.entrySet()) {
            final DynModule.SymbolId id = e.getKey();
            final int index = e.getValue();
            Export found = exports.get(id);
            if (found == null && id != null && id.library.name.equals("libSceLibcInternal")) {
                final List<Export> candidates = byNid.get(id.nid + '\0' + "libc");
                found = candidates != null && candidates.size() == 1 ? candidates.get(0) : null;
            }
            if (found != null) {
                out.bindings.add(new long[] {index, found.address, found.kind});
            } else {
                out.unresolved.add(canonical.get(index));
            }
        }

        SelfFile.Phdr mainTls = main.file.first(SelfFile.PT_TLS);
        out.mainTls = mainTls != null ? new long[] {mainTls.vaddr, mainTls.filesz, mainTls.memsz, mainTls.align} : new long[4];
        if (mainTls != null && (mainTls.filesz > mainTls.memsz || mainTls.memsz > 1024 * 1024
                || mainTls.vaddr + mainTls.filesz > prep.size)) {
            throw BootException.malformed("unsupported eboot TLS layout");
        }
        final SelfFile.Phdr procparam = main.file.first(SelfFile.PT_SCE_PROCPARAM);
        if (procparam == null) throw BootException.malformed("eboot.bin: no PT_SCE_PROCPARAM");
        for (String n : canonical) {
            if (n.length() >= 128) throw BootException.malformed("name too long");
        }
        out.image = image;
        out.entry = prep.entry;
        out.flags = Prepare.CAPABILITIES;
        out.procparam = procparam.vaddr;
        out.segments = segments;
        out.names = canonical;
        out.relocs = relocs;
        return out;
    }

    private static DynModule.Symbol symbol(DynModule m, long symid, String filename) throws BootException {
        if (symid < 0 || symid >= m.symbols.size()) throw BootException.malformed(filename + ": relocation symbol outside the symbol table");
        return m.symbols.get((int) symid);
    }

    private static void reloc(DynModule.LongList relocs, long target, long kind, long value, long addend) {
        relocs.add(target);
        relocs.add(kind);
        relocs.add(value);
        relocs.add(addend);
    }

    /** link_modules.link's imported(): the import table index for a module's import, added when new. */
    private static int imported(DynModule.Symbol symbol, String filename, Map<DynModule.SymbolId, Integer> identities,
            List<String> names, Map<DynModule.Id, String> mainLibraries, Map<DynModule.Id, String> mainModules)
            throws BootException {
        final DynModule.SymbolId key = symbol.identity;
        Integer index = identities.get(key);
        if (index == null) {
            if (key == null) throw BootException.malformed(filename + ": unlinkable import " + symbol.name);
            // Main-program spelling when the identity matches (existing host tables use it); otherwise
            // NID#library for new libraries.
            final String lib = mainLibraries.get(key.library), mod = mainModules.get(key.module);
            final String name = lib != null && mod != null ? key.nid + "#" + lib + "#" + mod : key.nid + "#" + key.library.name;
            index = names.size();
            identities.put(key, index);
            names.add(name);
        }
        return index;
    }

    // ---- output

    /** BBPROBE5 as link_modules.link writes it; returns its SHA-256. */
    private static String write(Linked l, File outFile) throws IOException {
        final int metadata = 56 + 8 + 32 + 8 + l.table.size() * 56 + 8 + l.bindings.size() * 24 + l.segments.size() * 24
                + l.names.size() * 128 + l.relocs.size() * 8;
        final ByteBuffer b = ByteBuffer.allocate(metadata).order(ByteOrder.LITTLE_ENDIAN);
        b.put("BBPROBE5".getBytes(StandardCharsets.US_ASCII)).putLong(l.image.length).putLong(l.entry)
                .putLong(l.segments.size()).putLong(l.relocs.size() / 4).putLong(l.names.size()).putLong(l.flags);
        b.putLong(l.procparam);
        for (long v : l.mainTls) b.putLong(v);
        b.putLong(l.table.size());
        for (ModuleEntry t : l.table) {
            b.putLong(t.base).putLong(t.size).putLong(t.init).putLong(t.tlsAddress).putLong(t.tlsMemsz)
                    .putLong(t.tlsFilesz).putLong(t.tlsModule);
        }
        b.putLong(l.bindings.size());
        for (long[] x : l.bindings) b.putLong(x[0]).putLong(x[1]).putLong(x[2]);
        for (long[] s : l.segments) b.putLong(s[0]).putLong(s[1]).putLong(s[2]);
        for (String n : l.names) {
            final byte[] a = n.getBytes(StandardCharsets.US_ASCII);
            b.put(a).put(new byte[128 - a.length]);
        }
        for (int i = 0; i < l.relocs.size(); ++i) b.putLong(l.relocs.get(i));

        final MessageDigest md = sha256();
        md.update(b.array());
        md.update(l.image);
        final File dir = outFile.getAbsoluteFile().getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        final File tmp = new File(outFile.getPath() + ".tmp");
        try (FileOutputStream fos = new FileOutputStream(tmp)) {
            final OutputStream os = new BufferedOutputStream(fos, 1 << 20);
            os.write(b.array());
            os.write(l.image);
            os.flush();
            fos.getFD().sync();
        } catch (IOException e) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            throw e;
        }
        Files.move(tmp.toPath(), outFile.toPath(), StandardCopyOption.REPLACE_EXISTING);
        return hex(md.digest());
    }

    // ---- hashes

    static MessageDigest sha256() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    static String hex(byte[] d) {
        final StringBuilder sb = new StringBuilder(d.length * 2);
        for (byte x : d) sb.append(Character.forDigit((x >> 4) & 15, 16)).append(Character.forDigit(x & 15, 16));
        return sb.toString();
    }

    static String sha256(File f) throws IOException {
        final MessageDigest md = sha256();
        try (InputStream in = new FileInputStream(f)) {
            final byte[] buf = new byte[1 << 20];
            int n;
            while ((n = in.read(buf)) > 0) md.update(buf, 0, n);
        }
        return hex(md.digest());
    }

    private static File hashCache(File f) {
        return new File(f.getPath() + ".sha256");
    }

    /** "sha256 size mtime" next to the file, so status checks need not read 29 MB each time. */
    private static void writeHashCache(File f, String sha256) {
        try (OutputStream o = new FileOutputStream(hashCache(f))) {
            o.write(String.format(Locale.ROOT, "%s %d %d\n", sha256, f.length(), f.lastModified()).getBytes(StandardCharsets.US_ASCII));
        } catch (IOException ignored) {
            // Only a cache.
        }
    }

    /**
     * SHA-256 of {@code f}, from its ".sha256" cache when that matches the file's size and time, else read
     * (29 MB for boot-linked.bin) and cached. Null when the file cannot be read.
     */
    public static String sha256Cached(File f) {
        if (!f.isFile()) return null;
        final File cache = hashCache(f);
        if (cache.isFile() && cache.length() < 256) {
            try (InputStream in = new FileInputStream(cache)) {
                final byte[] d = new byte[(int) cache.length()];
                int n = 0;
                while (n < d.length) {
                    final int r = in.read(d, n, d.length - n);
                    if (r < 0) break;
                    n += r;
                }
                final String[] parts = new String(d, 0, n, StandardCharsets.US_ASCII).trim().split(" ");
                if (parts.length == 3 && parts[0].length() == 64 && Long.parseLong(parts[1]) == f.length()
                        && Long.parseLong(parts[2]) == f.lastModified()) {
                    return parts[0];
                }
            } catch (IOException | NumberFormatException ignored) {
                // Read the file instead.
            }
        }
        try {
            final String sha256 = sha256(f);
            writeHashCache(f, sha256);
            return sha256;
        } catch (IOException e) {
            return null;
        }
    }
}
