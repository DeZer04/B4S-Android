// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Random;
import java.util.TreeMap;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * B4S, 2026-12-09: PkgTest's dlc-* commands, Tambah DLC (DlcImport) on the PC: an import into a scratch folder, the
 * result against an unpacked reference (sha256 per file), two imports against each other (labels, content-dlc.bin),
 * and a self-test on made-up zips (no game data).
 */
public final class DlcTest {
    private DlcTest() {}

    /** The bundled profile the DLC profile is made from (run from the repository's top folder, or -Db4s.nodlc=). */
    static File nodlc() {
        return new File(System.getProperty("b4s.nodlc", "app/src/main/assets/boot/content-nodlc.bin"));
    }

    /** dlc-import: every source into out/dlc, the profile into out/boot/content-dlc.bin. */
    public static boolean importAll(File out, String[] sources) throws Exception {
        final File dlc = new File(out, "dlc"), boot = new File(out, "boot");
        if (!boot.isDirectory() && !boot.mkdirs()) throw new IOException("no " + boot);
        final DlcImport.Report r = run(dlc, new File(out, "scratch.pkg"), sources, true);
        final GamePreparer.Paths p = paths(out);
        GamePreparer.rewriteDlcProfile(p, new GamePreparer.Listener() {
            @Override public void step(String step, int percent) {}
            @Override public void log(String line) {
                System.out.println("  log: " + line);
            }
        });
        final List<String> labels = GamePreparer.installedDlcLabels(dlc);
        System.out.println("labels in " + dlc + ": " + labels.size());
        return r.refused.isEmpty() && !r.cancelled;
    }

    static GamePreparer.Paths paths(File out) {
        final GamePreparer.Paths p = new GamePreparer.Paths();
        p.dlcDir = new File(out, "dlc");
        p.noDlcProfile = nodlc();
        p.dlcProfile = new File(new File(out, "boot"), "content-dlc.bin");
        return p;
    }

    static DlcImport.Report run(File dlc, File scratch, String[] sources, boolean verbose) throws IOException {
        final DlcImport.Report r = new DlcImport.Report();
        final String[] last = {""};
        final DlcImport.Listener l = (text, percent) -> {
            if (verbose && !text.equals(last[0])) System.out.println("  [" + percent + "%] " + text);
            last[0] = text;
        };
        final long t0 = System.nanoTime();
        for (String s : sources) {
            final File f = new File(s);
            if (f.isDirectory()) {
                DlcImport.importFolder(f, dlc, scratch, l, null, r);
            } else {
                try (FileChannel ch = FileChannel.open(f.toPath(), StandardOpenOption.READ)) {
                    if (s.toLowerCase(Locale.ROOT).endsWith(".zip")) DlcImport.importZip(ch, f.getName(), dlc, scratch, l, null, r);
                    else DlcImport.installPkg(ch, f.getName(), dlc, l, null, r);
                }
            }
        }
        final double secs = (System.nanoTime() - t0) / 1e9;
        System.out.printf(Locale.ROOT, "import: %d installed, %d skipped, %d refused%s; %.1f MB written in %.1f s%n", r.installed.size(),
                r.skipped.size(), r.refused.size(), r.cancelled ? ", CANCELLED" : "", r.bytes / 1e6, secs);
        if (verbose) {
            for (String[] s : r.skipped) System.out.println("  skipped " + s[0] + ": " + s[1]);
        }
        for (String[] s : r.refused) System.out.println("  refused " + s[0] + ": " + s[1]);
        if (scratch.exists()) System.out.println("  SCRATCH LEFT: " + scratch);
        return r;
    }

    // ---- comparisons ---------------------------------------------------------------------------------------------------

    /** The add-on's label from its sce_sys/param.sfo, or null. */
    static String label(File folder) {
        final File sfo = new File(folder, "sce_sys/param.sfo");
        try {
            final String id = sfo.isFile() ? Sfo.parse(Files.readAllBytes(sfo.toPath())).getString("CONTENT_ID") : null;
            return id != null && id.length() >= 36 ? id.substring(20, 36) : null;
        } catch (IOException e) {
            return null;
        }
    }

    static Map<String, File> byLabel(File dir) {
        final Map<String, File> m = new TreeMap<>();
        final File[] l = dir.listFiles(File::isDirectory);
        if (l != null) for (File f : l) {
            final String label = label(f);
            if (label != null) m.put(label, f);
        }
        return m;
    }

    static Map<String, File> files(File dir) {
        final Map<String, File> m = new TreeMap<>();
        walk(dir, "", m);
        return m;
    }

    private static void walk(File d, String prefix, Map<String, File> out) {
        final File[] l = d.listFiles();
        if (l == null) return;
        for (File f : l) {
            final String p = prefix.isEmpty() ? f.getName() : prefix + "/" + f.getName();
            if (f.isDirectory()) walk(f, p, out);
            else out.put(p, f);
        }
    }

    static String sha256(File f) throws Exception {
        final MessageDigest md = MessageDigest.getInstance("SHA-256");
        try (InputStream in = Files.newInputStream(f.toPath())) {
            final byte[] buf = new byte[1 << 20];
            for (int k; (k = in.read(buf)) > 0; ) md.update(buf, 0, k);
        }
        final StringBuilder s = new StringBuilder();
        for (byte b : md.digest()) s.append(String.format("%02x", b & 0xFF));
        return s.toString();
    }

    /** dlc-compare: each add-on of the reference (by label) against dlcDir, file by file (sha256); extra files listed. */
    public static boolean compare(File dlcDir, File ref) throws Exception {
        final Map<String, File> have = byLabel(dlcDir), want = byLabel(ref);
        int same = 0, files = 0, bad = 0, missing = 0, extra = 0;
        long bytes = 0;
        for (Map.Entry<String, File> e : want.entrySet()) {
            final File got = have.get(e.getKey());
            if (got == null) {
                System.out.println("MISSING add-on " + e.getKey());
                missing++;
                continue;
            }
            final Map<String, File> a = files(e.getValue()), b = files(got);
            boolean ok = true;
            for (Map.Entry<String, File> f : a.entrySet()) {
                final File g = b.get(f.getKey());
                if (g == null) {
                    System.out.println("missing " + e.getKey() + "/" + f.getKey());
                    ok = false;
                    missing++;
                } else if (g.length() != f.getValue().length() || !sha256(g).equals(sha256(f.getValue()))) {
                    System.out.println("DIFFERS " + e.getKey() + "/" + f.getKey());
                    ok = false;
                    bad++;
                } else {
                    files++;
                    bytes += g.length();
                }
            }
            for (String k : b.keySet()) {
                if (!a.containsKey(k)) {
                    System.out.println("extra " + got.getName() + "/" + k);
                    extra++;
                }
            }
            if (ok) same++;
        }
        for (String k : have.keySet()) if (!want.containsKey(k)) System.out.println("add-on not in the reference: " + k);
        System.out.printf(Locale.ROOT, "%s: %d/%d add-ons identical to the reference; %d files (%.1f MB) sha256-equal, %d differ, "
                + "%d missing, %d extra%n", same == want.size() && bad == 0 && missing == 0 ? "DLC MATCH" : "DLC MISMATCH", same,
                want.size(), files, bytes / 1e6, bad, missing, extra);
        return same == want.size() && bad == 0 && missing == 0;
    }

    /** dlc-same: the two imports declare the same add-ons (labels) with the same content-dlc.bin. */
    public static boolean same(File a, File b) throws IOException {
        final List<String> la = GamePreparer.installedDlcLabels(new File(a, "dlc")), lb = GamePreparer.installedDlcLabels(new File(b, "dlc"));
        int common = 0;
        for (String s : la) if (lb.contains(s)) common++;
        final byte[] pa = Files.readAllBytes(paths(a).dlcProfile.toPath()), pb = Files.readAllBytes(paths(b).dlcProfile.toPath());
        final boolean ok = la.equals(lb) && Arrays.equals(pa, pb);
        System.out.printf(Locale.ROOT, "%s: labels %d/%d identical (%d vs %d), content-dlc.bin %s (%d bytes vs %d)%n",
                ok ? "SAME" : "NOT SAME", common, Math.max(la.size(), lb.size()), la.size(), lb.size(),
                Arrays.equals(pa, pb) ? "byte-identical" : "DIFFERENT", pa.length, pb.length);
        return ok;
    }

    // ---- self-test on made-up zips -------------------------------------------------------------------------------------

    /** A param.sfo with these string values (Sfo's format). */
    static byte[] sfo(String... kv) {
        final int n = kv.length / 2;
        final ByteArrayOutputStream keys = new ByteArrayOutputStream(), data = new ByteArrayOutputStream();
        final ByteBuffer entries = ByteBuffer.allocate(16 * n).order(ByteOrder.LITTLE_ENDIAN);
        for (int i = 0; i < n; i++) {
            final byte[] v = (kv[2 * i + 1] + "\0").getBytes(StandardCharsets.UTF_8);
            final int max = (v.length + 3) & ~3;
            entries.putShort((short) keys.size()).putShort((short) 0x0204).putInt(v.length).putInt(max).putInt(data.size());
            keys.writeBytes((kv[2 * i] + "\0").getBytes(StandardCharsets.UTF_8));
            data.writeBytes(Arrays.copyOf(v, max));
        }
        while (keys.size() % 4 != 0) keys.write(0);
        final int keyTable = 20 + 16 * n, dataTable = keyTable + keys.size();
        final ByteBuffer h = ByteBuffer.allocate(dataTable + data.size()).order(ByteOrder.LITTLE_ENDIAN);
        h.putInt(0x46535000).putInt(0x0101).putInt(keyTable).putInt(dataTable).putInt(n);
        h.put(entries.array()).put(keys.toByteArray()).put(data.toByteArray());
        return h.array();
    }

    static byte[] addon(String cid) {
        return sfo("CATEGORY", "ac", "CONTENT_ID", cid, "TITLE_ID", cid.substring(7, 16), "TITLE", "test");
    }

    static void put(ZipOutputStream z, String name, byte[] data, boolean stored) throws IOException {
        final ZipEntry e = new ZipEntry(name);
        if (stored) {
            e.setMethod(ZipEntry.STORED);
            e.setSize(data.length);
            e.setCompressedSize(data.length);
            final CRC32 c = new CRC32();
            c.update(data);
            e.setCrc(c.getValue());
        }
        z.putNextEntry(e);
        z.write(data);
        z.closeEntry();
    }

    static boolean check(boolean ok, String what) {
        System.out.println((ok ? "  ok   " : "  FAIL ") + what);
        return ok;
    }

    static boolean refusedHas(DlcImport.Report r, String name, String text) {
        for (String[] s : r.refused) if (s[0].equals(name) && s[1].contains(text)) return true;
        return false;
    }

    static boolean noPartFiles(File dir) {
        for (String k : files(dir).keySet()) if (k.endsWith(DlcImport.PART)) return false;
        return true;
    }

    /** dlc-selftest: made-up add-ons (no game data) in zips and folders, into tmp. */
    public static boolean selftest(File tmp) throws Exception {
        GamePreparer.deleteTree(tmp);
        if (!tmp.mkdirs()) throw new IOException("no " + tmp);
        boolean ok = true;
        final Random rnd = new Random(7);
        final byte[] dlcp = new byte[300000];
        for (int i = 0; i < dlcp.length; i++) dlcp[i] = (byte) (rnd.nextInt(4) == 0 ? rnd.nextInt() : i / 97);
        final byte[] icon = new byte[5000];
        rnd.nextBytes(icon);
        final String good = "JP0102-CUSA01159_00-TESTXXXXXXXXX001", top = "JP0102-CUSA01159_00-TESTXXXXXXXXX002";

        System.out.println("safePath:");
        ok &= check("a/b".equals(DlcImport.safePath("a\\b")) && "a/b".equals(DlcImport.safePath("./a//b/")), "separators and . dropped");
        for (String bad : new String[] {"../x", "a/../../x", "/etc/x", "\\x", "C:/x", "c:x", "a/..", "", "a\0b"}) {
            ok &= check(DlcImport.safePath(bad) == null, "refused: " + bad.replace("\0", "\\0"));
        }

        // A: one good add-on (deflated with data descriptors, a stored file), refusals, names that leave the folder, junk.
        final File zipA = new File(tmp, "a.zip");
        try (ZipOutputStream z = new ZipOutputStream(new FileOutputStream(zipA))) {
            put(z, "pack/GOOD1/sce_sys/icon0.png", icon, true);
            put(z, "pack/GOOD1/data.dlcp", dlcp, false);
            put(z, "pack/GOOD1/sce_sys/param.sfo", addon(good), false);
            put(z, "pack/WRONGGAME/sce_sys/param.sfo", addon("UP0001-CUSA00001_00-OTHERGAMEXXXX001"), false);
            put(z, "pack/WRONGGAME/x.dlcp", new byte[10], false);
            put(z, "pack/GAMEFOLDER/sce_sys/param.sfo", sfo("CATEGORY", "gd", "CONTENT_ID", "JP0102-CUSA01159_00-BASARA4SUMERAGI0",
                    "TITLE_ID", "CUSA01159"), false);
            put(z, "pack/NOCID/sce_sys/param.sfo", sfo("CATEGORY", "ac", "TITLE_ID", "CUSA01159"), false);
            put(z, "pack/BADSFO/sce_sys/param.sfo", new byte[] {1, 2, 3}, false);
            put(z, "pack/fake.pkg", new byte[4096], false);
            put(z, "../evil.txt", new byte[] {'x'}, false);
            put(z, "pack/GOOD1/../../evil2.txt", new byte[] {'x'}, false);
            put(z, "/abs.txt", new byte[] {'x'}, false);
            put(z, "junk/readme.txt", new byte[] {'x'}, false);
        }
        final File outA = new File(tmp, "outA"), dlcA = new File(outA, "dlc");
        System.out.println("zip A:");
        DlcImport.Report r = run(dlcA, new File(outA, "scratch.pkg"), new String[] {zipA.getPath()}, false);
        final File g1 = new File(dlcA, good);
        ok &= check(r.installed.size() == 1 && r.installed.get(0)[1].equals(good), "GOOD1 installed as " + good);
        ok &= check(Arrays.equals(Files.readAllBytes(new File(g1, "data.dlcp").toPath()), dlcp)
                && Arrays.equals(Files.readAllBytes(new File(g1, "sce_sys/icon0.png").toPath()), icon)
                && Arrays.equals(Files.readAllBytes(new File(g1, "sce_sys/param.sfo").toPath()), addon(good)), "GOOD1's files byte-identical");
        ok &= check(files(g1).size() == 3, "GOOD1 holds only its 3 files");
        ok &= check(refusedHas(r, "WRONGGAME", "game lain"), "WRONGGAME refused (other game)");
        ok &= check(refusedHas(r, "GAMEFOLDER", "Bukan DLC"), "GAMEFOLDER refused (not an add-on)");
        ok &= check(refusedHas(r, "NOCID", "CONTENT_ID"), "NOCID refused (no content id)");
        ok &= check(refusedHas(r, "BADSFO", "param.sfo"), "BADSFO refused (bad param.sfo)");
        ok &= check(refusedHas(r, "fake.pkg", ".pkg"), "fake.pkg refused (not a package)");
        ok &= check(refusedHas(r, "a.zip", "3 file dilewati"), "3 names leaving the folder reported");
        ok &= check(!new File(tmp, "evil.txt").exists() && !new File(outA, "evil.txt").exists() && !new File(dlcA, "evil2.txt").exists()
                && !new File(outA, "evil2.txt").exists() && !new File("/abs.txt").exists(), "nothing written outside");
        ok &= check(byLabel(dlcA).size() == 1 && dlcA.list().length == 1, "only GOOD1's folder in dlc");
        ok &= check(noPartFiles(outA) && !new File(outA, "scratch.pkg").exists(), "no temporary files left");

        System.out.println("zip A again:");
        r = run(dlcA, new File(outA, "scratch.pkg"), new String[] {zipA.getPath()}, false);
        ok &= check(r.installed.isEmpty() && r.skipped.size() == 1 && r.skipped.get(0)[1].contains("Sudah terpasang"), "GOOD1 skipped");
        new File(g1, "data.dlcp").delete();
        r = run(dlcA, new File(outA, "scratch.pkg"), new String[] {zipA.getPath()}, false);
        ok &= check(r.installed.size() == 1 && r.bytes == dlcp.length, "a missing file is written again, alone");

        // B: an add-on at the zip's top, every entry stored; C: more than 65535 entries (ZIP64 end record).
        final File zipB = new File(tmp, "b.zip");
        try (ZipOutputStream z = new ZipOutputStream(new FileOutputStream(zipB))) {
            put(z, "sce_sys/param.sfo", addon(top), true);
            put(z, "x.dlcp", dlcp, true);
        }
        final File zipC = new File(tmp, "c.zip");
        try (ZipOutputStream z = new ZipOutputStream(new FileOutputStream(zipC))) {
            z.setLevel(1);
            for (int i = 0; i < 70000; i++) put(z, "junk/" + i, new byte[] {(byte) i}, false);
            put(z, "big/GOOD3/sce_sys/param.sfo", addon("JP0102-CUSA01159_00-TESTXXXXXXXXX003"), false);
            put(z, "big/GOOD3/g.dlcp", dlcp, false);
        }
        System.out.println("zips B and C:");
        final File outB = new File(tmp, "outB"), dlcB = new File(outB, "dlc");
        r = run(dlcB, new File(outB, "scratch.pkg"), new String[] {zipB.getPath(), zipC.getPath(), zipB.getPath()}, false);
        ok &= check(r.installed.size() == 2 && new File(dlcB, top + "/x.dlcp").length() == dlcp.length
                && new File(dlcB, "JP0102-CUSA01159_00-TESTXXXXXXXXX003/g.dlcp").length() == dlcp.length, "top-level and ZIP64 add-ons installed");
        ok &= check(r.skipped.size() == 1 && r.skipped.get(0)[1].contains("bagian lain"), "the same add-on twice: written once");

        // D: a CRC error in GOOD1's data: refused, and no half folder left.
        final byte[] bytes = Files.readAllBytes(zipA.toPath());
        final File zipD = new File(tmp, "d.zip");
        final int at = indexOf(bytes, "pack/GOOD1/data.dlcp".getBytes(StandardCharsets.US_ASCII)) + 40;
        bytes[at] ^= 0x55;
        Files.write(zipD.toPath(), bytes);
        System.out.println("zip D (damaged), truncated zip, folder:");
        final File outD = new File(tmp, "outD"), dlcD = new File(outD, "dlc");
        r = run(dlcD, new File(outD, "scratch.pkg"), new String[] {zipD.getPath()}, false);
        ok &= check(r.installed.isEmpty() && refusedHas(r, "GOOD1", "Gagal disalin") && !new File(dlcD, good).exists(),
                "damaged entry refused, its folder removed");
        final byte[] stored = Files.readAllBytes(zipA.toPath());
        final int iconAt = indexOf(stored, "pack/GOOD1/sce_sys/icon0.png".getBytes(StandardCharsets.US_ASCII)) + 28 + 100;
        stored[iconAt] ^= 0x55;
        final File zipS = new File(tmp, "s.zip");
        Files.write(zipS.toPath(), stored);
        r = run(dlcD, new File(outD, "scratch.pkg"), new String[] {zipS.getPath()}, false);
        ok &= check(r.installed.isEmpty() && refusedHas(r, "GOOD1", "CRC") && !new File(dlcD, good).exists(),
                "a stored entry with a wrong CRC refused, its folder removed");
        final File zipT = new File(tmp, "t.zip");
        Files.write(zipT.toPath(), Arrays.copyOf(bytes, bytes.length / 2));
        r = run(dlcD, new File(outD, "scratch.pkg"), new String[] {zipT.getPath()}, false);
        ok &= check(refusedHas(r, "t.zip", "Bukan file .zip"), "a truncated zip refused");

        // E: a folder: add-ons below it, the dlc folder inside it left out.
        final File src = new File(tmp, "src");
        writeFile(new File(src, "DLC/ONE/sce_sys/param.sfo"), addon(good));
        writeFile(new File(src, "DLC/ONE/data.dlcp"), dlcp);
        writeFile(new File(src, "DLC/ONE/sce_sys/icon0.png"), icon);
        writeFile(new File(src, "notes.txt"), new byte[] {'x'});
        final File outE = new File(src, "B4S"), dlcE = new File(outE, "dlc");
        writeFile(new File(dlcE, "JP0102-CUSA01159_00-TESTXXXXXXXXX009/sce_sys/param.sfo"), addon("JP0102-CUSA01159_00-TESTXXXXXXXXX009"));
        r = run(dlcE, new File(tmp, "scratch.pkg"), new String[] {src.getPath()}, false);
        ok &= check(r.installed.size() == 1 && r.refused.isEmpty() && r.skipped.isEmpty(), "folder: one add-on, the dlc folder left out");
        ok &= check(Arrays.equals(Files.readAllBytes(new File(dlcE, good + "/data.dlcp").toPath()), dlcp)
                && files(new File(dlcE, good)).size() == 3, "folder add-on byte-identical");

        // F: the profile from what was installed.
        final GamePreparer.Paths p = paths(outB);
        if (!new File(outB, "boot").mkdirs()) throw new IOException("no boot");
        GamePreparer.rewriteDlcProfile(p, new GamePreparer.Listener() {
            @Override public void step(String step, int percent) {}
            @Override public void log(String line) {}
        });
        final byte[] prof = Files.readAllBytes(p.dlcProfile.toPath());
        ok &= check(prof.length == 32 + 40 && (prof[28] & 0xFF) == 2
                && new String(prof, 32, 16, StandardCharsets.US_ASCII).equals("TESTXXXXXXXXX002")
                && new String(prof, 52, 16, StandardCharsets.US_ASCII).equals("TESTXXXXXXXXX003"), "content-dlc.bin declares the two");

        System.out.println(ok ? "DLC SELFTEST PASS" : "DLC SELFTEST FAILED");
        GamePreparer.deleteTree(tmp);
        return ok;
    }

    private static void writeFile(File f, byte[] data) throws IOException {
        if (!f.getParentFile().isDirectory() && !f.getParentFile().mkdirs()) throw new IOException("no " + f.getParentFile());
        Files.write(f.toPath(), data);
    }

    private static int indexOf(byte[] hay, byte[] needle) {
        outer:
        for (int i = 0; i + needle.length <= hay.length; i++) {
            for (int j = 0; j < needle.length; j++) if (hay[i + j] != needle[j]) continue outer;
            return i;
        }
        return -1;
    }
}
