// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.io.PrintWriter;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Random;
import java.util.Set;
import java.util.TreeMap;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.zip.CRC32;

/**
 * B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): the PC self-test of a game put together from a
 * .pkg and an extracted folder (or two folders), with made-up data only (no game data): {@link DirFs}, the folder checks
 * ({@link GamePreparer#checkFolder}: title, role, version), {@link OverlayFs} with folder layers (the update's files win,
 * folders merged once, an update folder's sce_sys taken as its PKG entries), {@link PkgIndex} version 2 read back by
 * {@link IndexCheck.Reader}, the launcher's decision table ({@link SourceLayout}) with the two old modes unchanged, and
 * {@link GamePreparer#prepareLayered} stopping on a folder of the wrong role, never writing into the folders. It leaves
 * in {@code dir} what tools/app/pkgtest/mixed_test.c checks on Linux (mixed_run.sh): the indexes (mixed-fp.idx: base
 * folder + update .pkg; mixed-pf.idx: base .pkg + update folder; mixed-ff.idx: two folders; game.idx: the two packages,
 * version 1 as before), each with expected-*.txt ("crc size kind path", kind F folder or P package), dirs-*.txt (each
 * folder's entries in index order) and sources-*.txt (B4S_PKG_FDS with {DIR} for the folder).
 *
 * <pre>  java -cp classes PkgTest mixed-selftest &lt;dir&gt;</pre>
 */
public final class MixedTest {
    private MixedTest() {}

    private static int failures;

    private static void check(boolean ok, String what) {
        if (!ok) {
            failures++;
            System.out.println("FAIL: " + what);
        }
    }

    /** The folder names: a comma and a percent sign in the base folder's (B4S_PKG_FDS's escapes). */
    static final String BASE_DIR = "base, folder 100%", UPDATE_DIR = "CUSA01159-patch";
    static final String CID = "JP0102-CUSA01159_00-BASARA4SUMERAGI0";

    public static boolean selftest(File dir) throws Exception {
        failures = 0;
        GamePreparer.deleteTree(dir);
        if (!dir.mkdirs()) throw new IOException("cannot create " + dir);
        final IndexCheck.SynPkg[] syn = IndexCheck.synthetic(dir, 1); // base.pkg, update.pkg, game.idx (version 1)
        final Random r = new Random(11);
        final File base = new File(dir, BASE_DIR), upd = new File(dir, UPDATE_DIR);
        // the base game folder (01.00): the made-up base package's files, other bytes, and a few of its own
        final Map<String, byte[]> baseFiles = new TreeMap<>(), updFiles = new TreeMap<>();
        baseFiles.put("sce_sys/param.sfo", DlcTest.sfo("CATEGORY", "gd", "APP_VER", "01.00", "CONTENT_ID", CID, "TITLE_ID", "CUSA01159",
                "TITLE", "test base"));
        baseFiles.put("sce_sys/icon0.png", bytes(r, 3000));
        baseFiles.put("sce_sys/pic1.png", bytes(r, 5000));
        baseFiles.put("eboot.bin", bytes(r, 3 * 65536 + 17));
        baseFiles.put("sce_module/libc.prx", bytes(r, 9000));
        baseFiles.put("sce_module/libSceFios2.prx", bytes(r, 7000));
        baseFiles.put("nativePS4/rom/a.arc", bytes(r, 65536));
        baseFiles.put("nativePS4/rom/B.ARC", bytes(r, 200000));
        baseFiles.put("nativePS4/rom/sub/c.arc", bytes(r, 5));
        baseFiles.put("nativePS4/sound/se.stqr", bytes(r, 123457));
        baseFiles.put("nativePS4/movie/m.mp4", bytes(r, 60000));
        baseFiles.put("nativePS4/movie/RenderTargetTexture_ps4.rtex", bytes(r, 64));
        baseFiles.put("nativePS4/empty.bin", new byte[0]);
        baseFiles.put("Zeta/last.bin", bytes(r, 70000));
        // the extracted update folder (01.02): what an extractor writes for the update, sce_sys included
        updFiles.put("sce_sys/param.sfo", DlcTest.sfo("CATEGORY", "gp", "APP_VER", "01.02", "CONTENT_ID", CID, "TITLE_ID", "CUSA01159",
                "TITLE", "test update"));
        updFiles.put("sce_sys/changeinfo/changeinfo.xml", bytes(r, 300));
        updFiles.put("sce_sys/icon0.png", bytes(r, 2900));
        updFiles.put("sce_sys/playgo-chunk.dat", bytes(r, 400));
        updFiles.put("eboot.bin", bytes(r, 2 * 32768 + 100));
        updFiles.put("nativePS4/rom/B.ARC", bytes(r, 40000));
        updFiles.put("nativePS4/rom/new/deep.arc", bytes(r, 777));
        updFiles.put("nativePS4/patch/p.arc", bytes(r, 32768 * 5));
        write(base, baseFiles);
        write(upd, updFiles);
        final Map<String, String> before = snapshot(base);
        before.putAll(snapshot(upd));

        // --- DirFs --------------------------------------------------------------------------------------------------
        try (DirFs b = DirFs.open(base, base.getName())) {
            check(b.fileCount() == baseFiles.size(), "DirFs: " + b.fileCount() + " files, " + baseFiles.size() + " written");
            for (Map.Entry<String, byte[]> e : baseFiles.entrySet()) {
                final PkgNode n = b.stat(e.getKey());
                check(n != null && !n.isDirectory() && n.size() == e.getValue().length, "DirFs: " + e.getKey());
                if (n != null) check(Arrays.equals(readAll(b, n), e.getValue()), "DirFs: bytes of " + e.getKey());
            }
            check(b.stat("NATIVEPS4/ROM/A.ARC") != null, "DirFs: a path in another case");
            check(b.info() != null && "CUSA01159".equals(b.info().titleId) && "01.00".equals(b.info().appVersion) && b.info().isGame(),
                    "DirFs: its param.sfo");
        }

        // --- the folder checks: title, role, version ---------------------------------------------------------------
        checkFolders(dir);

        // --- the decision table (GameSource.kind) ----------------------------------------------------------------
        decisions();

        // --- layered views and their indexes ---------------------------------------------------------------------
        final IndexCheck.SynPkg sb = syn[0], su = syn[1];
        // base folder + update .pkg
        try (DirFs b = DirFs.open(base, "base")) {
            final OverlayFs game = new OverlayFs(b, su, false);
            expectFrom(game, "eboot.bin", su, "fp: eboot.bin from the update .pkg");
            expectFrom(game, "nativePS4/rom/B.ARC", su, "fp: B.ARC from the update .pkg");
            expectFrom(game, "nativePS4/rom/a.arc", b, "fp: a.arc from the base folder");
            expectFrom(game, "sce_sys/param.sfo", su, "fp: param.sfo from the update");
            expectFrom(game, "sce_sys/icon0.png", b, "fp: icon0.png from the base folder");
            check(game.stat("sce_sys/param.base.sfo") == null, "fp: no param.base.sfo for a base folder");
            check(names(game, "nativePS4/rom").equals(Arrays.asList("B.ARC", "a.arc", "sub")), "fp: nativePS4/rom " + names(game, "nativePS4/rom"));
            check(names(game, "nativePS4").equals(Arrays.asList("empty.bin", "movie", "patch", "rom", "sound")),
                    "fp: nativePS4 " + names(game, "nativePS4"));
            index(dir, "fp", game, Arrays.asList(b, su), Arrays.asList(PkgIndex.Layer.folder(), su.layer),
                    Arrays.asList(base, su.file), "{DIR}/" + escape(BASE_DIR) + ",{DIR}/update.pkg");
        }
        // base .pkg + update folder
        try (DirFs u = DirFs.open(upd, "update")) {
            final OverlayFs game = new OverlayFs(sb, u, false);
            expectFrom(game, "eboot.bin", u, "pf: eboot.bin from the update folder");
            expectFrom(game, "nativePS4/rom/B.ARC", u, "pf: B.ARC from the update folder");
            expectFrom(game, "nativePS4/rom/a.arc", sb, "pf: a.arc from the base .pkg");
            expectFrom(game, "nativePS4/rom/new/deep.arc", u, "pf: a new folder of the update");
            expectFrom(game, "sce_sys/param.sfo", u, "pf: param.sfo from the update folder");
            check(game.stat("sce_sys/param.base.sfo") != null && game.stat("sce_sys/param.base.sfo").owner == sb,
                    "pf: the base .pkg's param.sfo kept as param.base.sfo");
            check(game.stat("sce_sys/changeinfo") == null && game.stat("sce_sys/playgo-chunk.dat") == null
                    && game.stat("sce_sys/icon0.png") == null, "pf: the update folder's other sce_sys files left out, as a .pkg's entries");
            check(names(game, "nativePS4/rom").equals(Arrays.asList("B.ARC", "a.arc", "new", "sub")), "pf: nativePS4/rom " + names(game, "nativePS4/rom"));
            index(dir, "pf", game, Arrays.asList(sb, u), Arrays.asList(sb.layer, PkgIndex.Layer.folder()),
                    Arrays.asList(sb.file, upd), "{DIR}/base.pkg,{DIR}/" + escape(UPDATE_DIR));
        }
        // two folders, through the public writer (PkgIndex.write's own layers and folder checks)
        try (DirFs b = DirFs.open(base, "base"); DirFs u = DirFs.open(upd, "update")) {
            final OverlayFs game = new OverlayFs(b, u, false);
            expectFrom(game, "eboot.bin", u, "ff: eboot.bin from the update folder");
            expectFrom(game, "sce_sys/icon0.png", b, "ff: icon0.png stays the base's");
            check(game.stat("sce_sys/changeinfo") == null, "ff: changeinfo left out");
            check(names(game, "nativePS4/rom").equals(Arrays.asList("B.ARC", "a.arc", "new", "sub")), "ff: nativePS4/rom");
            final File idx = new File(dir, "mixed-ff.idx");
            final PkgIndex.Summary s = PkgIndex.write(game, Arrays.asList(b, u), idx);
            System.out.println("ff index: " + s);
            check(s.folders == 2 && s.checks >= 2, "ff: two folder layers and their checks (" + s.checks + ")");
            describe(dir, "ff", idx, Arrays.asList(base, upd), game, PkgIndex.VERSION_FOLDERS,
                    "{DIR}/" + escape(BASE_DIR) + ",{DIR}/" + escape(UPDATE_DIR));
            // a layer that is neither a package nor a folder is refused by the public writer
            boolean refused = false;
            try {
                PkgIndex.write(new OverlayFs(b, su, false), Arrays.asList(b, su), new java.io.ByteArrayOutputStream());
            } catch (PkgException e) {
                refused = e.kind == PkgException.Kind.UNSUPPORTED;
            }
            check(refused, "PkgIndex.write: an unknown kind of layer refused");
        }
        // the packages alone: version 1, as before
        try (IndexCheck.Reader rd = new IndexCheck.Reader(new File(dir, "game.idx"), Arrays.asList(sb.file, su.file))) {
            check(rd.version == PkgIndex.VERSION, "game.idx: version " + rd.version);
        }
        describe(dir, "pkg", new File(dir, "game.idx"), Arrays.asList(sb.file, su.file), null, PkgIndex.VERSION,
                "{DIR}/base.pkg,{DIR}/update.pkg");
        // the plain folder mode for mixed_test.c: the base folder as /app0, read as a host folder
        try (DirFs b = DirFs.open(base, "base"); PrintWriter w = new PrintWriter(new File(dir, "expected-folder.txt"), "UTF-8")) {
            for (PkgNode n : b.allFiles()) w.printf(Locale.ROOT, "%08x %d F %s%n", crc(readAll(b, n)), n.size, n.path);
        }
        // a mod file over a folder layer's file (BB_MODS_DIR wins)
        final byte[] mod = bytes(r, 1111);
        write(new File(dir, "mods"), java.util.Collections.singletonMap("nativePS4/rom/a.arc", mod));
        Files.write(new File(dir, "mods.txt").toPath(), String.format(Locale.ROOT, "%08x %d nativePS4/rom/a.arc%n", crc(mod), mod.length)
                .getBytes(java.nio.charset.StandardCharsets.UTF_8));
        // the loader's --app0 (read mode's small files): param.sfo of the merged game
        write(new File(dir, "app0"), java.util.Collections.singletonMap("sce_sys/param.sfo", updFiles.get("sce_sys/param.sfo")));

        // --- prepareLayered: the roles checked first, nothing written into the folders ------------------------
        prepareChecks(dir, base, upd);

        final Map<String, String> after = snapshot(base);
        after.putAll(snapshot(upd));
        check(before.equals(after), "the folders are unchanged (no file written, moved or deleted)");
        System.out.println(failures == 0 ? "mixed selftest: PASS" : "mixed selftest: FAIL, " + failures + " failures");
        return failures == 0;
    }

    // ---- the folder checks ---------------------------------------------------------------------------------------

    private static void checkFolders(File dir) throws IOException {
        final File t = new File(dir, "roles");
        final byte[] eboot = new byte[100];
        final Object[][] cases = {
                // folder name, CATEGORY, APP_VER, TITLE_ID/CONTENT_ID game, has eboot, role asked, expected role or problem kind
                {"base0100", "gd", "01.00", "CUSA01159", true, GamePreparer.ROLE_BASE, GamePreparer.ROLE_BASE},
                {"base0100u", "gd", "01.00", "CUSA01159", true, GamePreparer.ROLE_UPDATE, GamePreparer.Problem.Kind.WRONG_TYPE},
                {"upd0102", "gp", "01.02", "CUSA01159", true, GamePreparer.ROLE_UPDATE, GamePreparer.ROLE_UPDATE},
                {"upd0102b", "gp", "01.02", "CUSA01159", true, GamePreparer.ROLE_BASE, GamePreparer.Problem.Kind.WRONG_TYPE},
                {"upd0101", "gp", "01.01", "CUSA01159", true, GamePreparer.ROLE_UPDATE, GamePreparer.Problem.Kind.WRONG_VERSION},
                {"merged0101", "gp", "01.01", "CUSA01159", true, GamePreparer.ROLE_BASE, GamePreparer.ROLE_BASE},
                {"othergame", "gd", "01.00", "CUSA00001", true, GamePreparer.ROLE_BASE, GamePreparer.Problem.Kind.WRONG_GAME},
                {"otherupd", "gp", "01.02", "CUSA00001", true, GamePreparer.ROLE_UPDATE, GamePreparer.Problem.Kind.WRONG_GAME},
                {"dlc", "ac", "01.00", "CUSA01159", false, GamePreparer.ROLE_BASE, GamePreparer.Problem.Kind.WRONG_TYPE},
                {"dlcu", "ac", "01.00", "CUSA01159", false, GamePreparer.ROLE_UPDATE, GamePreparer.Problem.Kind.WRONG_TYPE},
                {"noeboot", "gd", "01.00", "CUSA01159", false, GamePreparer.ROLE_BASE, GamePreparer.Problem.Kind.MISSING},
        };
        for (Object[] c : cases) {
            final File f = new File(t, (String) c[0]);
            final String cid = "ac".equals(c[1]) ? "JP0102-" + c[3] + "_00-DLCXBGMXXXXXX024" : "JP0102-" + c[3] + "_00-BASARA4SUMERAGI0";
            final Map<String, byte[]> files = new TreeMap<>();
            files.put("sce_sys/param.sfo", DlcTest.sfo("CATEGORY", (String) c[1], "APP_VER", (String) c[2], "CONTENT_ID", cid,
                    "TITLE_ID", (String) c[3], "TITLE", "test"));
            if ((Boolean) c[4]) files.put("eboot.bin", eboot);
            write(f, files);
            final GamePreparer.Checked k = GamePreparer.checkFolder(f, (String) c[5]);
            final String got = k.problem == null ? k.role : String.valueOf(k.kind);
            check(String.valueOf(c[6]).equals(got), "checkFolder " + c[0] + " as " + c[5] + ": " + got + " (" + k.problem + ")");
            if (k.problem != null) System.out.println("  " + c[0] + " as " + c[5] + ": " + k.problem);
        }
        final File none = new File(t, "empty");
        check(none.mkdirs() || none.isDirectory(), "mkdir");
        check(GamePreparer.checkFolder(none, GamePreparer.ROLE_UPDATE).kind == GamePreparer.Problem.Kind.MISSING, "checkFolder: no param.sfo");
        final File bad = new File(t, "badsfo");
        write(bad, java.util.Collections.singletonMap("sce_sys/param.sfo", new byte[] {1, 2, 3}));
        check(GamePreparer.checkFolder(bad, GamePreparer.ROLE_BASE).kind == GamePreparer.Problem.Kind.CORRUPT, "checkFolder: a bad param.sfo");
        GamePreparer.deleteTree(t);
    }

    // ---- SourceLayout: the launcher's table ------------------------------------------------------------------------

    private static void decisions() {
        final SourceLayout.Kind P = SourceLayout.Kind.PACKAGES, F = SourceLayout.Kind.FOLDER, M = SourceLayout.Kind.MIXED,
                N = SourceLayout.Kind.NONE;
        // basePkg, updatePkg, otherPkgs, folderUsable, folderVersion, updateFolder -> kind
        final Object[][] rows = {
                // the old modes, unchanged
                {true, true, true, false, null, false, P},
                {true, true, true, true, "01.02", false, P},
                {true, true, true, true, "01.00", false, P},
                {true, true, true, false, null, true, P}, // two packages win over an update folder
                {false, false, false, true, "01.02", false, F},
                {false, false, false, true, null, false, F}, // unreadable param.sfo: as before
                {false, false, false, false, null, false, N},
                {true, false, true, false, null, false, P}, // base .pkg only: the update is asked for
                {false, true, true, false, null, false, P}, // update .pkg only, no folder
                {false, true, true, true, "01.02", false, P}, // a complete folder does not take an update .pkg
                {false, false, true, true, "01.02", false, P}, // add-on packages only (as before)
                // the new combinations
                {false, true, true, true, "01.00", false, M}, // base folder + update .pkg
                {true, false, true, false, null, true, M}, // base .pkg + update folder
                {true, false, true, true, "01.00", true, M}, // base .pkg + update folder (the folder is not used)
                {false, false, false, true, "01.00", true, M}, // two folders
                {false, false, false, true, "01.02", true, F}, // a complete folder: the update folder is not used
                {false, false, false, true, "01.00", false, F}, // a base folder alone: the update is asked for
                {false, false, false, false, null, true, N}, // an update folder alone
        };
        for (Object[] x : rows) {
            final SourceLayout.Kind k = SourceLayout.kind((Boolean) x[0], (Boolean) x[1], (Boolean) x[2], (Boolean) x[3], (String) x[4],
                    (Boolean) x[5]);
            check(k == x[6], "SourceLayout.kind" + Arrays.toString(Arrays.copyOf(x, 6)) + " = " + k + ", expected " + x[6]);
        }
        check(SourceLayout.folderIsBase("01.00") && !SourceLayout.folderIsBase("01.02") && !SourceLayout.folderIsBase(null)
                && !SourceLayout.folderIsBase(""), "SourceLayout.folderIsBase");
    }

    // ---- prepareLayered ---------------------------------------------------------------------------------------------

    private static void prepareChecks(File dir, File base, File upd) throws IOException {
        final GamePreparer.Paths p = new GamePreparer.Paths();
        final File out = new File(dir, "prepare");
        p.bootDir = new File(out, "boot");
        p.indexFile = new File(out, "pkg/game.idx");
        p.smallDir = new File(out, "pkg/app0");
        p.gameDir = new File(out, "CUSA01159");
        p.dlcDir = new File(out, "dlc");
        p.noDlcProfile = new File(out, "boot/content-nodlc.bin");
        p.dlcProfile = new File(out, "boot/content-dlc.bin");
        p.tempDir = new File(out, "tmp");
        final List<String> log = new ArrayList<>();
        final GamePreparer.Listener l = new GamePreparer.Listener() {
            @Override
            public void step(String step, int percent) {
            }

            @Override
            public void log(String line) {
                log.add(line);
            }
        };
        // the folders swapped: the update folder as the base game
        GamePreparer.Problem e = prepare(GamePreparer.Side.folder(upd), GamePreparer.Side.folder(base), p, l);
        check(e != null && e.kind == GamePreparer.Problem.Kind.WRONG_TYPE, "prepareLayered: an update folder as the base game: " + e);
        // the right roles: the made-up eboot.bin is not the tested file, so it stops at boot-linked.bin, after the checks
        log.clear();
        e = prepare(GamePreparer.Side.folder(base), GamePreparer.Side.folder(upd), p, l);
        check(e != null && e.kind != GamePreparer.Problem.Kind.WRONG_TYPE && e.kind != GamePreparer.Problem.Kind.WRONG_VERSION
                && e.kind != GamePreparer.Problem.Kind.WRONG_GAME, "prepareLayered: two right folders reach boot-linked.bin: " + e);
        boolean named = false;
        for (String s : log) named |= s.startsWith("game source: folder base 01.00 + update folder 01.02, layered");
        check(named, "prepareLayered: prepare.log names the source layout " + log);
        check(!new File(p.tempDir, "boot-input").exists(), "prepareLayered: its scratch copy removed");
        System.out.println("  prepareLayered: " + (e != null ? e.getMessage() : "no problem reported"));
        GamePreparer.deleteTree(out);
    }

    private static GamePreparer.Problem prepare(GamePreparer.Side b, GamePreparer.Side u, GamePreparer.Paths p, GamePreparer.Listener l) {
        try {
            GamePreparer.prepareLayered(b, u, null, p, l, new AtomicBoolean());
            return null;
        } catch (GamePreparer.Problem e) {
            return e;
        }
    }

    // ---- the files for mixed_test.c -------------------------------------------------------------------------------

    /** The index of `game` over `layers` (their index layers `ls`), read back, and its expectations. */
    private static void index(File dir, String name, OverlayFs game, List<? extends PkgFs> layers, List<PkgIndex.Layer> ls,
                              List<File> sources, String fds) throws Exception {
        final File idx = new File(dir, "mixed-" + name + ".idx");
        final PkgIndex.Summary s;
        try (OutputStream o = new FileOutputStream(idx)) {
            s = PkgIndex.write(game, layers, ls, o);
        }
        System.out.println(name + " index: " + s);
        check(s.folders == 1, name + ": one folder layer");
        describe(dir, name, idx, sources, game, PkgIndex.VERSION_FOLDERS, fds);
    }

    /**
     * Reads the index back (IndexCheck.Reader: the folder's files by path, the packages decoded), checks every file against
     * `game` (when given), and writes expected-<name>.txt, dirs-<name>.txt and sources-<name>.txt.
     */
    private static void describe(File dir, String name, File idx, List<File> sources, PkgFs game, int version, String fds)
            throws Exception {
        try (IndexCheck.Reader rd = new IndexCheck.Reader(idx, sources);
             PrintWriter e = new PrintWriter(new File(dir, "expected-" + name + ".txt"), "UTF-8");
             PrintWriter d = new PrintWriter(new File(dir, "dirs-" + name + ".txt"), "UTF-8")) {
            check(rd.version == version, name + ": index version " + rd.version);
            final TreeMap<Integer, List<String>> kids = new TreeMap<>();
            int files = 0;
            final Set<String> seen = new HashSet<>();
            for (int i = 0; i < rd.nodeCount(); i++) {
                final String path = rd.paths.get(i);
                check(seen.add(path.toLowerCase(Locale.ROOT)), name + ": " + path + " twice in the index");
                if (i > 0) kids.computeIfAbsent(rd.parent(i), k -> new ArrayList<>()).add(path.substring(path.lastIndexOf('/') + 1));
                if (!rd.isFile(i)) {
                    kids.computeIfAbsent(i, k -> new ArrayList<>());
                    continue;
                }
                files++;
                final byte[] whole = new byte[(int) rd.size(i)];
                rd.read(i, 0, whole, 0, whole.length);
                if (game != null) {
                    final PkgNode n = game.stat(path);
                    check(n != null && Arrays.equals(readAll(game, n), whole), name + ": " + path + " read back differs");
                    check(n != null && (n.owner instanceof DirFs) == rd.inFolder(i), name + ": " + path + " in the wrong kind of layer");
                }
                e.printf(Locale.ROOT, "%08x %d %s %s%n", crc(whole), whole.length, rd.inFolder(i) ? "F" : "P", path);
            }
            for (Map.Entry<Integer, List<String>> k : kids.entrySet()) {
                d.print(rd.paths.get(k.getKey()).isEmpty() ? "." : rd.paths.get(k.getKey()));
                d.print(':');
                for (String c : k.getValue()) d.print(' ' + c);
                d.println();
            }
            if (game != null) check(files == game.allFiles().size(), name + ": " + files + " files, the view has " + game.allFiles().size());
        }
        Files.write(new File(dir, "sources-" + name + ".txt").toPath(), (fds + "\n").getBytes(java.nio.charset.StandardCharsets.UTF_8));
    }

    /** B4S_PKG_FDS's escapes for a folder's path (GameSource.sourcePath). */
    static String escape(String s) {
        return s.replace("%", "%25").replace(",", "%2C");
    }

    private static void expectFrom(PkgFs game, String path, PkgFs owner, String what) {
        final PkgNode n = game.stat(path);
        check(n != null && n.owner == owner, what + (n == null ? ": missing" : ""));
    }

    private static List<String> names(PkgFs fs, String dir) {
        final List<String> out = new ArrayList<>();
        for (PkgNode n : fs.listDir(dir)) out.add(n.name());
        return out;
    }

    private static byte[] readAll(PkgFs fs, PkgNode n) throws IOException {
        final byte[] b = new byte[(int) n.size()];
        int at = 0;
        while (at < b.length) {
            final int k = fs.read(n, at, b, at, Math.min(70001, b.length - at));
            if (k <= 0) throw new IOException(n.path() + ": short read");
            at += k;
        }
        return b;
    }

    private static byte[] bytes(Random r, int n) {
        final byte[] b = new byte[n];
        r.nextBytes(b);
        return b;
    }

    private static long crc(byte[] b) {
        final CRC32 c = new CRC32();
        c.update(b);
        return c.getValue();
    }

    private static void write(File root, Map<String, byte[]> files) throws IOException {
        for (Map.Entry<String, byte[]> e : files.entrySet()) {
            final File f = new File(root, e.getKey());
            if (!f.getParentFile().isDirectory() && !f.getParentFile().mkdirs()) throw new IOException("cannot create " + f.getParentFile());
            Files.write(f.toPath(), e.getValue());
        }
    }

    /** Every file below `root`: its size, time and SHA-256 (to see that nothing was written). */
    private static Map<String, String> snapshot(File root) throws Exception {
        final Map<String, String> out = new TreeMap<>();
        final List<File> todo = new ArrayList<>();
        todo.add(root);
        while (!todo.isEmpty()) {
            final File f = todo.remove(todo.size() - 1);
            final File[] kids = f.listFiles();
            if (kids == null) continue;
            for (File k : kids) {
                if (k.isDirectory()) {
                    todo.add(k);
                    out.put(k.getPath() + "/", "dir");
                    continue;
                }
                final byte[] h = MessageDigest.getInstance("SHA-256").digest(Files.readAllBytes(k.toPath()));
                out.put(k.getPath(), k.length() + " " + k.lastModified() + " " + new java.math.BigInteger(1, h).toString(16));
            }
        }
        return out;
    }
}
