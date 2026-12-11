// SPDX-License-Identifier: GPL-2.0-or-later
// PC test harness for io.github.dezer04.b4s.pkg (see README.md). Plain Java 11, no dependencies.

import io.github.dezer04.b4s.pkg.OverlayFs;
import io.github.dezer04.b4s.pkg.PkgExtractor;
import io.github.dezer04.b4s.pkg.PkgFileSystem;
import io.github.dezer04.b4s.pkg.PkgFs;
import io.github.dezer04.b4s.pkg.PkgInfo;
import io.github.dezer04.b4s.pkg.PkgInstaller;
import io.github.dezer04.b4s.pkg.PkgNode;
import io.github.dezer04.b4s.pkg.PkgReader;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.PrintWriter;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Random;
import java.util.TreeMap;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

public final class PkgTest {
    public static void main(String[] a) throws Exception {
        if (a.length == 0) {
            usage();
            return;
        }
        final String[] r = java.util.Arrays.copyOfRange(a, 1, a.length);
        switch (a[0]) {
            case "info":
                for (String f : r) info(new File(f));
                break;
            case "ls":
                try (PkgFs fs = openFs(r[0], r.length > 2 ? r[2] : null)) {
                    for (PkgNode n : fs.listDir(r.length > 1 ? r[1] : "")) {
                        System.out.printf("%s %12d %s%s%n", n.isDirectory() ? "d" : "-", n.size(), n.path(), n.isPkgEntry() ? "  [entry]" : "");
                    }
                }
                break;
            case "compression":
                compression(new File(r[0]));
                break;
            case "manifest":
                manifestDir(new File(r[0]), new File(r[1]));
                break;
            case "manifest-pkg":
                manifestPkg(new File(r[0]), r[1], r.length > 2 ? r[2] : null, r.length > 3 ? Integer.parseInt(r[3]) : 1);
                break;
            case "diff":
                System.exit(diff(new File(r[0]), new File(r[1])) == 0 ? 0 : 1);
                break;
            case "extract":
                extract(new File(r[0]), r[1], r.length > 2 && !r[2].matches("\\d+") ? r[2] : null,
                        Integer.parseInt(r[r.length - 1].matches("\\d+") ? r[r.length - 1] : "4"));
                break;
            case "install":
                install(new File(r[0]), new File(r[1]), r.length > 2 && !r[2].matches("\\d+") ? new File(r[2]) : null,
                        Integer.parseInt(r[r.length - 1].matches("\\d+") ? r[r.length - 1] : "4"));
                break;
            case "bench":
                bench(new File(r[0]), r[1], r.length > 2 ? Integer.parseInt(r[2]) : 2000);
                break;
            case "synthetic":
                io.github.dezer04.b4s.pkg.IndexCheck.synthetic(new File(r[0]), r.length > 1 ? Long.parseLong(r[1]) : 1);
                System.exit(io.github.dezer04.b4s.pkg.IndexCheck.checkSynthetic(new File(r[0])) ? 0 : 1);
                break;
            case "check":
                for (String f : r) {
                    try (FileChannel ch = new java.io.RandomAccessFile(f, "r").getChannel()) {
                        final io.github.dezer04.b4s.pkg.GamePreparer.Checked c = io.github.dezer04.b4s.pkg.GamePreparer.check(ch, new File(f).getName());
                        System.out.println(c.name + ": role " + c.role + (c.problem != null ? ", problem [" + c.kind + "] " + c.problem : ", fits")
                                + (c.info != null ? " | " + c.info : ""));
                    }
                }
                break;
            case "prepare":
                System.exit(prepare(new File(r[0]), r[1], java.util.Arrays.copyOfRange(r, 2, r.length)) ? 0 : 1);
                break;
            case "prepare-mixed": // B4S, 2026-12-11 (mixed source)
                System.exit(prepareMixed(new File(r[0]), new File(r[1]), new File(r[2]), java.util.Arrays.copyOfRange(r, 3, r.length))
                        ? 0 : 1);
                break;
            case "mixed-selftest": // B4S, 2026-12-11 (mixed source)
                System.exit(io.github.dezer04.b4s.pkg.MixedTest.selftest(new File(r[0])) ? 0 : 1);
                break;
            case "index":
                System.exit(index(new File(r[0]), java.util.Arrays.copyOfRange(r, 1, r.length)) ? 0 : 1);
                break;
            case "selftest":
                System.exit(io.github.dezer04.b4s.pkg.XtsCheck.run() ? 0 : 1);
                break;
            case "cpubench":
                cpuBench(new File(r[0]), r.length > 1 ? Integer.parseInt(r[1]) : 10);
                break;
            case "dlc-import":
                System.exit(io.github.dezer04.b4s.pkg.DlcTest.importAll(new File(r[0]), java.util.Arrays.copyOfRange(r, 1, r.length)) ? 0 : 1);
                break;
            case "dlc-compare":
                System.exit(io.github.dezer04.b4s.pkg.DlcTest.compare(new File(r[0]), new File(r[1])) ? 0 : 1);
                break;
            case "dlc-same":
                System.exit(io.github.dezer04.b4s.pkg.DlcTest.same(new File(r[0]), new File(r[1])) ? 0 : 1);
                break;
            case "dlc-selftest":
                System.exit(io.github.dezer04.b4s.pkg.DlcTest.selftest(new File(r[0])) ? 0 : 1);
                break;
            default:
                usage();
        }
    }

    static void usage() {
        System.out.println(String.join("\n",
                "usage:",
                "  info <pkg>...                          header, param.sfo, layout notes",
                "  ls <pkg> [path] [update.pkg]           list a folder (merged view with an update)",
                "  compression <pkg>                      which files are zlib-compressed in the PFSC image",
                "  manifest <dir> <out.txt>               sha256/size/path of every file under dir",
                "  manifest-pkg <out.txt> <pkg> [update.pkg] [threads]   same, read through the PKG file system",
                "  diff <a.txt> <b.txt>                   compare two manifests",
                "  extract <outDir> <pkg> [update.pkg] [threads]         PkgExtractor (merged when an update is given)",
                "  install <root> <base.pkg> [update.pkg] [threads]      PkgInstaller.install into <root>/<TITLE_ID>",
                "  bench <pkg> <path-in-pkg> [randomReads]                sequential + random 64 KiB reads of one file",
                "  cpubench <pkg> [passes]                 decode speed with the package in the OS cache",
                "  selftest                               batched AES-XTS vs a one-unit-at-a-time reference, and its speed",
                "  synthetic <dir> [seed]                 made-up packages + index for pkgfs_test.c (no game data), checked in Java",
                "  index <out.idx> <base.pkg> [update.pkg]  the native reader's index (PkgIndex); its Java reader vs PkgFileSystem",
                "  check <pkg>...                         GamePreparer.check: what each file is, the player's message",
                "  prepare <outDir> read|extract <base.pkg> <update.pkg> [dlc.pkg...]   GamePreparer.prepare (the launcher's step)",
                "  prepare-mixed <outDir> <base.pkg|base folder> <update.pkg|update folder> [dlc.pkg...]   GamePreparer.prepareLayered",
                "  mixed-selftest <dir>                   a .pkg with an extracted folder, layered (made-up data), and mixed_test.c's files",
                "  dlc-import <outDir> <zip|folder|pkg>...   Tambah DLC (DlcImport) into outDir/dlc, profile outDir/boot/content-dlc.bin",
                "  dlc-compare <dlcDir> <referenceDir>    every add-on folder of the reference (by label) vs dlcDir, sha256 per file",
                "  dlc-same <outDirA> <outDirB>            same labels and the same content-dlc.bin",
                "  dlc-selftest <tmpDir>                  made-up zips (no game data): zip-slip, refusals, stored/deflated, ZIP64, skips"));
    }

    /**
     * PkgIndex for real packages, then IndexCheck.Reader (pkgfs.c's decoding in Java, from the index alone)
     * against PkgFileSystem: every file of the update, the index's check files, and a sample of the base.
     */
    static boolean index(File out, String[] pkgs) throws Exception {
        final List<PkgFileSystem> layers = new ArrayList<>();
        final List<File> files = new ArrayList<>();
        for (String p : pkgs) {
            layers.add(PkgFileSystem.open(new File(p)));
            files.add(new File(p));
        }
        final PkgFs game = layers.size() == 1 ? layers.get(0) : new OverlayFs(layers.get(0), layers.get(1), false);
        long t0 = System.nanoTime();
        final io.github.dezer04.b4s.pkg.PkgIndex.Summary s = io.github.dezer04.b4s.pkg.PkgIndex.write(game, layers, out);
        System.out.printf("index: %s (%.0f ms)%n", s, (System.nanoTime() - t0) / 1e6);
        boolean ok = true;
        long bytes = 0;
        int compared = 0;
        t0 = System.nanoTime();
        try (io.github.dezer04.b4s.pkg.IndexCheck.Reader rd = new io.github.dezer04.b4s.pkg.IndexCheck.Reader(out, files)) {
            final Random rnd = new Random(1);
            final java.util.Set<Integer> checked = new java.util.HashSet<>();
            for (long[] c : rd.checks) checked.add((int) c[0]);
            for (int i = 0; i < rd.nodeCount(); i++) {
                if (!rd.isFile(i)) continue;
                final PkgNode n = game.stat(rd.paths.get(i));
                final boolean fromUpdate = layers.size() > 1 && n != null && ((OverlayFs) game).upper().stat(rd.paths.get(i)) == n;
                if (!(fromUpdate || checked.contains(i) || rnd.nextInt(25) == 0 || rd.size(i) < 4096 && rnd.nextInt(4) == 0)) continue;
                if (n == null || n.size() != rd.size(i)) {
                    System.out.println("MISMATCH (size or missing): " + rd.paths.get(i));
                    ok = false;
                    continue;
                }
                final byte[] a = new byte[1 << 20], b = new byte[1 << 20];
                for (long at = 0; at < n.size(); ) {
                    final int k = (int) Math.min(a.length, n.size() - at);
                    game.read(n, at, a, 0, k);
                    rd.read(i, at, b, 0, k);
                    if (!java.util.Arrays.equals(a, 0, k, b, 0, k)) {
                        System.out.println("MISMATCH (data at " + at + "): " + rd.paths.get(i));
                        ok = false;
                        break;
                    }
                    at += k;
                }
                // an odd piece through a partial block
                if (n.size() > 70000) {
                    final long at = 1 + rnd.nextInt((int) Math.min(Integer.MAX_VALUE, n.size() - 70000));
                    game.read(n, at, a, 0, 69999);
                    rd.read(i, at, b, 0, 69999);
                    if (!java.util.Arrays.equals(a, 0, 69999, b, 0, 69999)) {
                        System.out.println("MISMATCH (piece at " + at + "): " + rd.paths.get(i));
                        ok = false;
                    }
                }
                bytes += n.size();
                compared++;
            }
            for (long[] c : rd.checks) {
                final long crc = rd.crc((int) c[0]);
                System.out.printf("check %s: crc %08x %s%n", rd.paths.get((int) c[0]), crc, crc == c[1] ? "ok" : "MISMATCH " + Long.toHexString(c[1]));
                ok &= crc == c[1];
            }
        } finally {
            game.close();
            if (layers.size() > 1) for (PkgFileSystem l : layers) l.close();
        }
        System.out.printf("%s: %d files compared, %.1f MB (%.0f ms)%n", ok ? "INDEX OK" : "INDEX FAILED", compared, bytes / 1e6,
                (System.nanoTime() - t0) / 1e6);
        return ok;
    }

    /** GamePreparer.prepare as the launcher runs it, into outDir/{boot,small,game,dlc,tmp} (game data: not in the repo). */
    /**
     * B4S, 2026-12-11 (mixed source): GamePreparer.prepareLayered on the PC: each side a .pkg or an extracted folder (a
     * folder is read in place, nothing is written there), into outDir as {@link #prepare} does.
     */
    static boolean prepareMixed(File out, File base, File update, String[] dlc) throws Exception {
        final io.github.dezer04.b4s.pkg.GamePreparer.Paths p = new io.github.dezer04.b4s.pkg.GamePreparer.Paths();
        p.bootDir = new File(out, "boot");
        p.indexFile = new File(out, "game.idx");
        p.smallDir = new File(out, "small");
        p.gameDir = new File(out, "game");
        p.dlcDir = new File(out, "dlc");
        p.tempDir = new File(out, "tmp");
        final File nodlc = new File("app/src/main/assets/boot/content-nodlc.bin");
        p.noDlcProfile = nodlc.isFile() ? nodlc : new File("F:/basara_work/B4S-Android/app/src/main/assets/boot/content-nodlc.bin");
        p.dlcProfile = new File(p.bootDir, "content-dlc.bin");
        final List<FileChannel> open = new ArrayList<>();
        final io.github.dezer04.b4s.pkg.GamePreparer.Side[] sides = new io.github.dezer04.b4s.pkg.GamePreparer.Side[2];
        final File[] in = {base, update};
        final List<io.github.dezer04.b4s.pkg.GamePreparer.Input> addons = new ArrayList<>();
        try {
            for (int i = 0; i < 2; i++) {
                if (in[i].isDirectory()) {
                    sides[i] = io.github.dezer04.b4s.pkg.GamePreparer.Side.folder(in[i]);
                    continue;
                }
                final FileChannel ch = new java.io.RandomAccessFile(in[i], "r").getChannel();
                open.add(ch);
                sides[i] = io.github.dezer04.b4s.pkg.GamePreparer.Side.pkg(new io.github.dezer04.b4s.pkg.GamePreparer.Input(ch, in[i].getName()));
            }
            for (String f : dlc) {
                final FileChannel ch = new java.io.RandomAccessFile(f, "r").getChannel();
                open.add(ch);
                addons.add(new io.github.dezer04.b4s.pkg.GamePreparer.Input(ch, new File(f).getName()));
            }
            final long t0 = System.nanoTime();
            final io.github.dezer04.b4s.pkg.GamePreparer.Result res = io.github.dezer04.b4s.pkg.GamePreparer.prepareLayered(sides[0], sides[1],
                    addons, p, new io.github.dezer04.b4s.pkg.GamePreparer.Listener() {
                        String last = "";

                        @Override
                        public void step(String step, int percent) {
                            if (!step.equals(last)) System.out.println("  [" + percent + "%] " + step);
                            last = step;
                        }

                        @Override
                        public void log(String line) {
                            System.out.println("  log: " + line);
                        }
                    }, null);
            System.out.printf("PREPARED: boot %s, %s, %d ms (%.0f ms with the JVM's warm-up)%n", res.bootSha256, res.index, res.millis,
                    (System.nanoTime() - t0) / 1e6);
            return true;
        } catch (io.github.dezer04.b4s.pkg.GamePreparer.Problem e) {
            System.out.println("PROBLEM [" + e.kind + "] " + e.getMessage() + (e.detail != null ? "\n  detail: " + e.detail : ""));
            return false;
        } finally {
            for (FileChannel ch : open) ch.close();
        }
    }

    static boolean prepare(File out, String mode, String[] pkgs) throws Exception {
        final io.github.dezer04.b4s.pkg.GamePreparer.Paths p = new io.github.dezer04.b4s.pkg.GamePreparer.Paths();
        p.bootDir = new File(out, "boot");
        p.indexFile = new File(out, "game.idx");
        p.smallDir = new File(out, "small");
        p.gameDir = new File(out, "game");
        p.dlcDir = new File(out, "dlc");
        p.tempDir = new File(out, "tmp");
        p.noDlcProfile = new File("F:/basara_work/B4S-Android/app/src/main/assets/boot/content-nodlc.bin");
        p.dlcProfile = new File(p.bootDir, "content-dlc.bin");
        final List<FileChannel> open = new ArrayList<>();
        final List<io.github.dezer04.b4s.pkg.GamePreparer.Input> in = new ArrayList<>();
        for (String f : pkgs) {
            final FileChannel ch = new java.io.RandomAccessFile(f, "r").getChannel();
            open.add(ch);
            in.add(new io.github.dezer04.b4s.pkg.GamePreparer.Input(ch, new File(f).getName()));
        }
        final long t0 = System.nanoTime();
        try {
            final io.github.dezer04.b4s.pkg.GamePreparer.Result res = io.github.dezer04.b4s.pkg.GamePreparer.prepare(in.get(0), in.get(1),
                    in.subList(2, in.size()), mode.equals("extract") ? io.github.dezer04.b4s.pkg.GamePreparer.MODE_EXTRACT
                            : io.github.dezer04.b4s.pkg.GamePreparer.MODE_READ, p,
                    new io.github.dezer04.b4s.pkg.GamePreparer.Listener() {
                        String last = "";

                        @Override
                        public void step(String step, int percent) {
                            if (!step.equals(last)) System.out.println("  [" + percent + "%] " + step);
                            last = step;
                        }

                        @Override
                        public void log(String line) {
                            System.out.println("  log: " + line);
                        }
                    }, null);
            System.out.printf("PREPARED: boot %s, %s, %d ms (%.0f ms with the JVM's warm-up)%n", res.bootSha256, res.index, res.millis,
                    (System.nanoTime() - t0) / 1e6);
            return true;
        } catch (io.github.dezer04.b4s.pkg.GamePreparer.Problem e) {
            System.out.println("PROBLEM [" + e.kind + "] " + e.getMessage() + (e.detail != null ? "\n  detail: " + e.detail : ""));
            return false;
        } finally {
            for (FileChannel ch : open) ch.close();
        }
    }

    static PkgFs openFs(String base, String update) throws IOException {
        if (update == null) return PkgFileSystem.open(new File(base));
        final PkgFileSystem b = PkgFileSystem.open(new File(base));
        final PkgFileSystem u = PkgFileSystem.open(new File(update));
        PkgInstaller.check(b.info(), u.info(), null);
        return new OverlayFs(b, u, true);
    }

    static void info(File f) throws Exception {
        System.out.println("== " + f.getName());
        final long t0 = System.nanoTime();
        final PkgInfo quick;
        try {
            quick = PkgReader.open(f);
        } catch (Exception e) {
            System.out.println("not readable: " + e);
            return;
        }
        final long t1 = System.nanoTime();
        System.out.printf("quick (%.1f ms): %s%n", (t1 - t0) / 1e6, quick);
        if (quick.sfo != null) System.out.println("param.sfo: " + quick.sfo.values());
        try (PkgFileSystem fs = PkgFileSystem.open(f)) {
            final long t2 = System.nanoTime();
            System.out.printf("indexed (%.1f ms): %s%n", (t2 - t1) / 1e6, fs.info());
            System.out.println("inner image: " + fs.imageSize() + " bytes");
            for (String n : fs.notes()) System.out.println("note: " + n);
        } catch (Exception e) {
            System.out.println("index failed: " + e);
        }
    }

    static void compression(File f) throws Exception {
        try (PkgFileSystem fs = PkgFileSystem.open(f)) {
            final Map<String, long[]> byExt = new TreeMap<>();
            final List<String> lines = new ArrayList<>();
            long tRaw = 0, tZ = 0, tStored = 0, tSize = 0, filesZ = 0, files = 0;
            for (PkgNode n : fs.allFiles()) {
                final long[] s = fs.blockStats(n);
                String ext = n.name().contains(".") ? n.name().substring(n.name().lastIndexOf('.')).toLowerCase(Locale.ROOT) : "(none)";
                if (n.isPkgEntry()) ext = "(pkg entry)";
                final long[] e = byExt.computeIfAbsent(ext, k -> new long[6]);
                e[0]++;
                e[1] += n.size();
                e[2] += s[2];
                e[3] += s[0];
                e[4] += s[1];
                if (s[1] > 0) e[5]++;
                files++;
                tSize += n.size();
                tStored += s[2];
                tRaw += s[0];
                tZ += s[1];
                if (s[1] > 0) {
                    filesZ++;
                    lines.add(String.format(Locale.ROOT, "%12d %12d %5.1f%% %6d/%-6d %s", n.size(), s[2],
                            100.0 * s[2] / Math.max(1, n.size()), s[1], s[0] + s[1], n.path()));
                }
            }
            System.out.printf("%d files, %d bytes; %d files have zlib blocks; blocks raw %d, zlib %d (%.1f%%); stored %d bytes (%.1f%% of size)%n",
                    files, tSize, filesZ, tRaw, tZ, 100.0 * tZ / Math.max(1, tRaw + tZ), tStored, 100.0 * tStored / Math.max(1, tSize));
            System.out.println("by extension: files, bytes, stored bytes, raw blocks, zlib blocks, files with zlib");
            for (Map.Entry<String, long[]> e : byExt.entrySet()) {
                final long[] v = e.getValue();
                System.out.printf(Locale.ROOT, "  %-12s %6d %14d %14d (%5.1f%%) %8d %8d %6d%n", e.getKey(), v[0], v[1], v[2],
                        100.0 * v[2] / Math.max(1, v[1]), v[3], v[4], v[5]);
            }
            Collections.sort(lines);
            final File out = new File("compressed-files.txt");
            Files.write(out.toPath(), lines, StandardCharsets.UTF_8);
            System.out.println("per-file list (size, stored, ratio, zlib/total blocks, path): " + out.getAbsolutePath());
        }
    }

    // ---- manifests

    static String hex(byte[] d) {
        final StringBuilder sb = new StringBuilder();
        for (byte b : d) sb.append(String.format("%02x", b & 0xFF));
        return sb.toString();
    }

    static void manifestDir(File dir, File out) throws Exception {
        final List<File> files = new ArrayList<>();
        walk(dir, files);
        final TreeMap<String, String> lines = new TreeMap<>();
        final byte[] buf = new byte[4 << 20];
        long bytes = 0;
        final long t0 = System.nanoTime();
        final String rootPath = dir.getCanonicalPath();
        for (File f : files) {
            final MessageDigest md = MessageDigest.getInstance("SHA-256");
            try (InputStream in = new FileInputStream(f)) {
                int k;
                while ((k = in.read(buf)) > 0) {
                    md.update(buf, 0, k);
                    bytes += k;
                }
            }
            final String rel = f.getCanonicalPath().substring(rootPath.length() + 1).replace('\\', '/');
            lines.put(rel, hex(md.digest()) + "\t" + f.length() + "\t" + rel);
        }
        final double s = (System.nanoTime() - t0) / 1e9;
        try (PrintWriter pw = new PrintWriter(out, "UTF-8")) {
            for (String l : lines.values()) pw.println(l);
        }
        System.out.printf("%d files, %d bytes, %.1f s, %.1f MB/s -> %s%n", files.size(), bytes, s, bytes / 1e6 / s, out);
    }

    static void walk(File d, List<File> out) {
        final File[] l = d.listFiles();
        if (l == null) return;
        for (File f : l) {
            if (f.isDirectory()) walk(f, out);
            else out.add(f);
        }
    }

    /** Hashes every file through the PKG file system, in package order; threads > 1 hashes files in parallel. */
    static void manifestPkg(File out, String base, String update, int threads) throws Exception {
        try (PkgFs fs = openFs(base, update)) {
            final List<PkgNode> files = new ArrayList<>(fs.allFiles());
            files.sort((x, y) -> Long.compare(x.physicalOrder(), y.physicalOrder()));
            final String[] result = new String[files.size()];
            final AtomicLong bytes = new AtomicLong();
            final java.util.concurrent.atomic.AtomicInteger next = new java.util.concurrent.atomic.AtomicInteger();
            final long t0 = System.nanoTime();
            final List<Thread> ts = new ArrayList<>();
            final Throwable[] err = new Throwable[1];
            final AtomicLong lastPrint = new AtomicLong(System.nanoTime());
            for (int t = 0; t < threads; t++) {
                final Thread th = new Thread(() -> {
                    try {
                        final byte[] buf = new byte[2 << 20];
                        final MessageDigest md = MessageDigest.getInstance("SHA-256");
                        int i;
                        while ((i = next.getAndIncrement()) < files.size()) {
                            final PkgNode n = files.get(i);
                            md.reset();
                            long pos = 0;
                            int k;
                            while ((k = fs.read(n, pos, buf, 0, buf.length)) > 0) {
                                md.update(buf, 0, k);
                                pos += k;
                                final long b = bytes.addAndGet(k);
                                final long now = System.nanoTime();
                                final long lp = lastPrint.get();
                                if (now - lp > 30_000_000_000L && lastPrint.compareAndSet(lp, now)) {
                                    final double s = (now - t0) / 1e9;
                                    System.out.printf("  ... %.2f GB, %.1f MB/s, %s%n", b / 1e9, b / 1e6 / s, n.path());
                                }
                            }
                            if (pos != n.size()) throw new IOException(n.path() + ": read " + pos + " of " + n.size());
                            result[i] = hex(md.digest()) + "\t" + n.size() + "\t" + n.path();
                        }
                    } catch (Throwable e) {
                        err[0] = e;
                        next.set(Integer.MAX_VALUE / 2);
                    }
                });
                th.start();
                ts.add(th);
            }
            for (Thread th : ts) th.join();
            if (err[0] != null) throw new RuntimeException(err[0]);
            final double s = (System.nanoTime() - t0) / 1e9;
            final TreeMap<String, String> sorted = new TreeMap<>();
            for (String l : result) sorted.put(l.substring(l.lastIndexOf('\t') + 1), l);
            try (PrintWriter pw = new PrintWriter(out, "UTF-8")) {
                for (String l : sorted.values()) pw.println(l);
            }
            System.out.printf("%d files, %d bytes, %.1f s, %.1f MB/s (%d threads) -> %s%n", files.size(), bytes.get(), s,
                    bytes.get() / 1e6 / s, threads, out);
        }
    }

    static Map<String, String[]> readManifest(File f) throws IOException {
        final Map<String, String[]> m = new TreeMap<>();
        try (BufferedReader br = Files.newBufferedReader(f.toPath(), StandardCharsets.UTF_8)) {
            String l;
            while ((l = br.readLine()) != null) {
                if (l.isEmpty()) continue;
                final String[] p = l.split("\t", 3);
                m.put(p[2], p);
            }
        }
        return m;
    }

    static int diff(File a, File b) throws IOException {
        final Map<String, String[]> ma = readManifest(a), mb = readManifest(b);
        int missing = 0, extra = 0, bad = 0, same = 0;
        long bytes = 0;
        for (Map.Entry<String, String[]> e : ma.entrySet()) {
            final String[] o = mb.get(e.getKey());
            if (o == null) {
                if (missing++ < 20) System.out.println("only in " + a.getName() + ": " + e.getKey());
            } else if (!o[0].equals(e.getValue()[0]) || !o[1].equals(e.getValue()[1])) {
                if (bad++ < 20) System.out.println("differs: " + e.getKey() + " (" + e.getValue()[1] + " vs " + o[1] + " bytes)");
            } else {
                same++;
                bytes += Long.parseLong(o[1]);
            }
        }
        for (String k : mb.keySet()) {
            if (!ma.containsKey(k) && extra++ < 20) System.out.println("only in " + b.getName() + ": " + k);
        }
        System.out.printf("%s: %d files, %s: %d files; identical %d (%d bytes), differ %d, only-left %d, only-right %d%n",
                a.getName(), ma.size(), b.getName(), mb.size(), same, bytes, bad, missing, extra);
        return bad + missing + extra;
    }

    // ---- extract / install

    static PkgFs lastFs;

    static void extract(File outDir, String pkg, String update, int threads) throws Exception {
        final PkgExtractor.Options o = new PkgExtractor.Options();
        o.threads = threads;
        try (PkgFs fs = openFs(pkg, update)) {
            final long t0 = System.nanoTime();
            final long n = PkgExtractor.extract(fs, outDir, PkgTest::progress, new AtomicBoolean(), o);
            final double s = (System.nanoTime() - t0) / 1e9;
            System.out.printf("%nextracted %d bytes in %.1f s: %.1f MB/s (%d threads)%n", n, s, n / 1e6 / s, threads);
        }
    }

    static void install(File root, File base, File update, int threads) throws Exception {
        final PkgExtractor.Options o = new PkgExtractor.Options();
        o.threads = threads;
        final long t0 = System.nanoTime();
        final File dir = PkgInstaller.install(base, update, root, "CUSA01159", PkgTest::progress, new AtomicBoolean(), o);
        final double s = (System.nanoTime() - t0) / 1e9;
        System.out.printf("%ninstalled into %s in %.1f s%n", dir, s);
        System.out.println(new String(Files.readAllBytes(PkgInstaller.markerFile(root, "CUSA01159").toPath()), StandardCharsets.UTF_8));
    }

    static long lastPrintMs;
    static final long START = System.nanoTime();

    static synchronized void progress(long done, long total, String file) {
        final long now = (System.nanoTime() - START) / 1_000_000;
        if (done != total && now - lastPrintMs < 15000) return;
        lastPrintMs = now;
        System.out.printf("  %.2f / %.2f GB (%.1f%%) %.1f MB/s %s%n", done / 1e9, total / 1e9, 100.0 * done / Math.max(1, total),
                done / 1e3 / Math.max(1, now), file == null ? "" : file);
    }

    // ---- benchmarks

    static void bench(File pkg, String path, int randomReads) throws Exception {
        try (PkgFileSystem fs = PkgFileSystem.open(pkg)) {
            final PkgNode n = fs.stat(path);
            if (n == null || n.isDirectory()) throw new IOException("no file " + path);
            final long[] st = fs.blockStats(n);
            System.out.printf("%s: %d bytes, %d raw + %d zlib blocks%n", path, n.size(), st[0], st[1]);
            final byte[] buf = new byte[2 << 20];
            for (int pass = 1; pass <= 2; pass++) {
                long pos = 0;
                final long t0 = System.nanoTime();
                int k;
                while ((k = fs.read(n, pos, buf, 0, buf.length)) > 0) pos += k;
                final double s = (System.nanoTime() - t0) / 1e9;
                System.out.printf("sequential pass %d (2 MiB reads): %.1f MB/s%s%n", pass, pos / 1e6 / s,
                        pass == 1 ? " (cold: disk)" : " (warm if it fits the OS cache)");
            }
            final Random rnd = new Random(1);
            final byte[] b64 = new byte[64 << 10];
            for (int threads : new int[] {1, 4}) {
                final AtomicLong total = new AtomicLong();
                final List<Thread> ts = new ArrayList<>();
                final long t0 = System.nanoTime();
                for (int t = 0; t < threads; t++) {
                    final long seed = rnd.nextLong();
                    final Thread th = new Thread(() -> {
                        final Random r = new Random(seed);
                        final byte[] b = new byte[64 << 10];
                        try {
                            for (int i = 0; i < randomReads / threads; i++) {
                                final long p = (long) (r.nextDouble() * (n.size() - b.length));
                                total.addAndGet(fs.read(n, p, b, 0, b.length));
                            }
                        } catch (IOException e) {
                            throw new RuntimeException(e);
                        }
                    });
                    th.start();
                    ts.add(th);
                }
                for (Thread th : ts) th.join();
                final double s = (System.nanoTime() - t0) / 1e9;
                System.out.printf("random 64 KiB reads at any offset, %d thread(s): %d reads, %.1f MB/s, %.0f reads/s%n",
                        threads, randomReads, total.get() / 1e6 / s, randomReads / s);
            }
            // aligned random reads (whole blocks, bypass the cache)
            final long t0 = System.nanoTime();
            long tot = 0;
            for (int i = 0; i < randomReads; i++) {
                final long p = ((long) (rnd.nextDouble() * (n.size() / 65536 - 1))) * 65536;
                tot += fs.read(n, p, b64, 0, b64.length);
            }
            final double s = (System.nanoTime() - t0) / 1e9;
            System.out.printf("random 64 KiB reads at block boundaries, 1 thread: %.1f MB/s, %.0f reads/s%n", tot / 1e6 / s, randomReads / s);
        }
    }

    /** Decode speed without the disk: reads the whole package several times (it must fit the OS cache). */
    static void cpuBench(File pkg, int passes) throws Exception {
        try (PkgFileSystem fs = PkgFileSystem.open(pkg)) {
            final List<PkgNode> files = fs.allFiles();
            final byte[] buf = new byte[2 << 20];
            for (int pass = 0; pass <= passes; pass++) {
                long bytes = 0;
                final long t0 = System.nanoTime();
                for (PkgNode n : files) {
                    long pos = 0;
                    int k;
                    while ((k = fs.read(n, pos, buf, 0, buf.length)) > 0) pos += k;
                    bytes += pos;
                }
                final double s = (System.nanoTime() - t0) / 1e9;
                if (pass == 0 || pass == passes) {
                    System.out.printf("pass %d: %d bytes, %.1f MB/s%s%n", pass, bytes, bytes / 1e6 / s, pass == 0 ? " (warm-up)" : "");
                }
            }
        }
    }
}
