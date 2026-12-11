// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;

import io.github.dezer04.b4s.boot.BootException;
import io.github.dezer04.b4s.boot.BootLinker;

/**
 * The launcher's "Siapkan game" step, without Android (tools/app/pkgtest runs it on the PC): the player's
 * .pkg files are checked (title CUSA01159, the 01.02 update, fake-signed), boot-linked.bin is made from the
 * game's eboot.bin and checked against the tested file, and the game is made playable in one of two ways:
 * <ul>
 * <li>{@link #MODE_READ}: straight from the packages. The index for the native reader (PkgIndex,
 *     runtime/b4s/pkgfs.c) and a few small files (sce_sys/param.sfo, icon0.png, the menu movie target)
 *     are written; nothing else is copied.</li>
 * <li>{@link #MODE_EXTRACT}: the merged game folder unpacked once (~30 GB) to the game folder.</li>
 * </ul>
 * Add-ons (DLC) are unpacked either way, with a content profile that declares them. Messages for the player
 * are in Indonesian ({@link Problem#getMessage()}); the log lines ({@link Listener#log}) are English.
 * See docs/research/launcher-pkg.md.
 *
 * <p>B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): {@link #prepareLayered} takes either side as
 * an extracted folder ({@link Side}): the player's base game folder (any version) with the update .pkg over it, the base
 * game .pkg with an extracted update folder over it, or both folders. The same checks (title, update exactly 01.02, the
 * packages' fake-signed check, the tested boot-linked.bin) and the read mode's index, with the folder as a layer the
 * native reader reads by path: nothing is copied out of the folder and nothing is written into it.
 */
public final class GamePreparer {
    public static final String TITLE_ID = BootLinker.TITLE_ID;
    public static final String APP_VER = BootLinker.APP_VER;
    public static final int MODE_READ = 0, MODE_EXTRACT = 1;
    /** Raised when what a preparation writes changes: a game prepared by an older app is prepared again. */
    public static final int VERSION = 1;
    public static final String ROLE_BASE = "base", ROLE_UPDATE = "update", ROLE_DLC = "dlc";
    /** The menus' movie render target (AppFiles.prepareMenuTargetMod patches a copy of it). */
    public static final String MENU_TARGET = "nativePS4/movie/RenderTargetTexture_ps4.rtex";
    /**
     * sce_sys files the read mode copies next to the index (the loader reads param.sfo, the launcher the pictures; B4S,
     * 2026-12-10, agent LAUNCHER2-ART: pic0.png too, the wizard's title background, launcher-ux section 10.4).
     */
    static final String[] SMALL_FILES = {"sce_sys/param.sfo", "sce_sys/icon0.png", "sce_sys/pic1.png", "sce_sys/pic0.png", MENU_TARGET};

    private GamePreparer() {}

    /** One chosen package: an open channel (positional reads; the caller closes it) and its display name. */
    public static final class Input {
        public final FileChannel channel;
        public final String name;

        public Input(FileChannel channel, String name) {
            this.channel = channel;
            this.name = name;
        }
    }

    /**
     * B4S, 2026-12-11 (mixed source): one side of the game, the base game or the update: a chosen package or an extracted
     * folder (read in place, never written).
     */
    public static final class Side {
        public final Input pkg;
        public final File folder;

        private Side(Input pkg, File folder) {
            this.pkg = pkg;
            this.folder = folder;
        }

        public static Side pkg(Input in) {
            return new Side(in, null);
        }

        public static Side folder(File dir) {
            return new Side(null, dir);
        }

        String name() {
            return pkg != null ? pkg.name : folder.getPath();
        }
    }

    /** Where everything goes. */
    public static final class Paths {
        /** /sdcard/B4S/boot: boot-linked.bin (and the bundled files, installed by the caller). */
        public File bootDir;
        /** Read mode: the index and the folder of small files (--app0). */
        public File indexFile, smallDir;
        /** Extract mode: the game folder (/sdcard/B4S/CUSA01159). */
        public File gameDir;
        /** Add-ons: <dlcDir>/<content id>/; the profile that declares them (made from the bundled content-nodlc.bin). */
        public File dlcDir, noDlcProfile, dlcProfile;
        /** Scratch space (read mode: eboot.bin and the modules for BootLinker, ~26 MB, deleted after). */
        public File tempDir;
    }

    /** Progress, on the preparing thread. */
    public interface Listener {
        /** @param step for the player (Indonesian); @param percent 0..100 */
        void step(String step, int percent);

        /** A line for prepare.log (English). */
        void log(String line);
    }

    /** Why the game cannot be prepared; the message is for the player (Indonesian). */
    public static final class Problem extends IOException {
        private static final long serialVersionUID = 1L;

        public enum Kind { NOT_PKG, RETAIL, CORRUPT, WRONG_GAME, WRONG_TYPE, WRONG_VERSION, MISSING, BOOT_MISMATCH, DISK_FULL, CANCELLED, IO }

        public final Kind kind;
        /** For the log: the technical cause (English), or null. */
        public final String detail;

        public Problem(Kind kind, String message, String detail) {
            super(message);
            this.kind = kind;
            this.detail = detail;
        }
    }

    /** What a chosen file is, and whether it fits (a mismatch is not an exception: {@link #problem}). */
    public static final class Checked {
        public final String name;
        /** Null when the header could not be read. */
        public final PkgInfo info;
        /** {@link #ROLE_BASE}, {@link #ROLE_UPDATE}, {@link #ROLE_DLC}, or null. */
        public final String role;
        /** For the player (Indonesian); null: it fits. */
        public final String problem;
        public final Problem.Kind kind;

        Checked(String name, PkgInfo info, String role, String problem, Problem.Kind kind) {
            this.name = name;
            this.info = info;
            this.role = role;
            this.problem = problem;
            this.kind = kind;
        }
    }

    /** Reads a package's header (a few KB, the fPKG keys included) and says what it is. */
    public static Checked check(FileChannel ch, String name) {
        final PkgInfo info;
        try {
            info = PkgReader.open(ch, name);
        } catch (IOException e) {
            final Problem p = problem(e, null);
            return new Checked(name, null, null, p.getMessage(), p.kind);
        }
        return classify(info, name);
    }

    /** B4S, 2026-12-09: a CONTENT_ID's shape (JP0102-CUSA01159_00-DLCXBGMXXXXXX024); its last 16 characters are the label. */
    public static final String CONTENT_ID_PATTERN = "[A-Z]{2}\\d{4}-[A-Z]{4}\\d{5}_\\d{2}-[0-9A-Z]{16}";

    /**
     * B4S, 2026-12-09: what a folder with sce_sys/param.sfo is (an add-on already unpacked, DlcImport), from its param.sfo
     * and with the same checks and messages as a package ({@link #check}): TITLE_ID and the content id's title
     * CUSA01159, CATEGORY ac for an add-on, a CONTENT_ID of the usual shape (it names the add-on's folder).
     */
    public static Checked checkUnpacked(Sfo sfo, String name) {
        final String id = sfo.getString("CONTENT_ID");
        if (id == null || !id.matches(CONTENT_ID_PATTERN)) {
            return new Checked(name, null, null, id != null && !id.isEmpty()
                    ? PkgText.t("pkg_check_bad_content_id_named", "param.sfo-nya tidak berisi CONTENT_ID yang sah (%1$s).", id)
                    : PkgText.t("pkg_check_bad_content_id", "param.sfo-nya tidak berisi CONTENT_ID yang sah."), Problem.Kind.CORRUPT);
        }
        final PkgInfo info = new PkgInfo(name, 0, id, 0, 0, sfo, 0, -1, -1);
        final String titleId = sfo.getString("TITLE_ID");
        if (titleId != null && !titleId.isEmpty() && !titleId.equals(info.titleId)) {
            return new Checked(name, info, null, PkgText.t("pkg_check_id_mismatch",
                    "TITLE_ID (%1$s) dan CONTENT_ID (%2$s) di param.sfo-nya tidak cocok.", titleId, id), Problem.Kind.CORRUPT);
        }
        if (info.category == null || info.category.isEmpty()) {
            return new Checked(name, info, null, PkgText.t("pkg_check_no_category", "param.sfo-nya tidak berisi CATEGORY."),
                    Problem.Kind.WRONG_TYPE);
        }
        return classify(info, name);
    }

    /**
     * B4S, 2026-12-11 (mixed source): whether an extracted folder can be the base game ({@link #ROLE_BASE}) or the update
     * ({@link #ROLE_UPDATE}) of a layered game, from its sce_sys/param.sfo, with the packages' checks ({@link #checkUnpacked}:
     * title CUSA01159, its CONTENT_ID; an update exactly 01.02) and the role's: a base game folder (CATEGORY gd, any
     * version, or one merged with an older update) with its eboot.bin; an update folder (CATEGORY gp, APP_VER 01.02). The
     * message (for the player) does not name the folder: the caller puts its path in front.
     */
    public static Checked checkFolder(File dir, String role) {
        final String name = dir.getName();
        final File sfoFile = new File(dir, OverlayFs.PARAM_SFO);
        if (!sfoFile.isFile()) {
            return new Checked(name, null, null, PkgText.t("pkg_folder_no_sfo", "Tidak ada sce_sys/param.sfo di folder ini. Pilih "
                    + "folder hasil ekstrak yang benar (isinya sce_sys, eboot.bin ...)."), Problem.Kind.MISSING);
        }
        final Sfo sfo;
        try {
            sfo = Sfo.parse(Files.readAllBytes(sfoFile.toPath()));
        } catch (IOException e) {
            return new Checked(name, null, null, PkgText.t("pkg_folder_bad_sfo", "sce_sys/param.sfo di folder ini tidak bisa dibaca "
                    + "(%1$s).", e.getMessage()), Problem.Kind.CORRUPT);
        }
        final Checked c = checkUnpacked(sfo, name);
        if (ROLE_BASE.equals(role)) {
            // a folder merged with an older update (gp, not 01.02) is a base game here too: the 01.02 update goes over it
            final boolean olderUpdate = c.kind == Problem.Kind.WRONG_VERSION && c.info != null && c.info.isPatch();
            if (c.problem != null && !olderUpdate) return c;
            if (ROLE_DLC.equals(c.role)) {
                return new Checked(name, c.info, null, PkgText.t("pkg_folder_dlc_not_base", "Folder ini berisi DLC, bukan game "
                        + "dasar."), Problem.Kind.WRONG_TYPE);
            }
            if (ROLE_UPDATE.equals(c.role)) {
                return new Checked(name, c.info, null, PkgText.t("pkg_folder_update_not_base", "Folder ini update %1$s, bukan game "
                        + "dasar. Pilih folder ini sebagai folder update.", APP_VER), Problem.Kind.WRONG_TYPE);
            }
            if (!new File(dir, "eboot.bin").isFile()) {
                return new Checked(name, c.info, null, PkgText.t("pkg_folder_no_eboot", "Folder ini tidak berisi eboot.bin: bukan "
                        + "folder game dasar yang lengkap."), Problem.Kind.MISSING);
            }
            return new Checked(name, c.info, ROLE_BASE, null, null);
        }
        if (c.problem != null) return c;
        if (ROLE_UPDATE.equals(role) && ROLE_BASE.equals(c.role)) {
            return new Checked(name, c.info, null, PkgText.t("pkg_folder_base_not_update", "Folder ini game dasar (versi %1$s), "
                    + "bukan update %2$s.", c.info.appVersion != null ? c.info.appVersion : "?", APP_VER), Problem.Kind.WRONG_TYPE);
        }
        if (ROLE_UPDATE.equals(role) && ROLE_DLC.equals(c.role)) {
            return new Checked(name, c.info, null, PkgText.t("pkg_folder_dlc_not_update", "Folder ini berisi DLC, bukan update "
                    + "%1$s.", APP_VER), Problem.Kind.WRONG_TYPE);
        }
        return c;
    }

    /** What a package (or an unpacked folder's param.sfo) is: the role it can take, or why it does not fit. */
    private static Checked classify(PkgInfo info, String name) {
        final String title = info.title != null ? info.title : "";
        if (!TITLE_ID.equals(info.titleId)) {
            return new Checked(name, info, null, title.isEmpty()
                    ? PkgText.t("pkg_check_other_game", "Ini game lain: %1$s. Yang dibutuhkan Sengoku Basara 4 Sumeragi versi Jepang, "
                            + "%2$s.", info.titleId, TITLE_ID)
                    : PkgText.t("pkg_check_other_game_titled", "Ini game lain: %1$s (%2$s). Yang dibutuhkan Sengoku Basara 4 Sumeragi "
                            + "versi Jepang, %3$s.", info.titleId, title, TITLE_ID), Problem.Kind.WRONG_GAME);
        }
        if (info.isAddon()) return new Checked(name, info, ROLE_DLC, null, null);
        if (info.isPatch()) {
            if (!APP_VER.equals(info.appVersion)) {
                return new Checked(name, info, null, PkgText.t("pkg_check_wrong_update", "Ini update versi %1$s. Yang dibutuhkan "
                        + "update %2$s: kode native dan patch game dibuat untuk versi %2$s.", info.appVersion, APP_VER),
                        Problem.Kind.WRONG_VERSION);
            }
            return new Checked(name, info, ROLE_UPDATE, null, null);
        }
        if (info.category != null && !info.category.startsWith("gd")) {
            return new Checked(name, info, null, PkgText.t("pkg_check_unknown_type", "Jenis paket tidak dikenal (kategori %1$s).",
                    info.category), Problem.Kind.WRONG_TYPE);
        }
        return new Checked(name, info, ROLE_BASE, null, null);
    }

    /** What a preparation did, for the log and the launcher. */
    public static final class Result {
        public String bootSha256;
        public PkgIndex.Summary index;
        public long extractedBytes;
        public final List<String> dlcLabels = new ArrayList<>();
        public long millis;
    }

    /** Bytes the game folder needs unpacked (base and update merged), for the space shown before extracting. */
    public static long gameBytes(Input base, Input update) throws Problem {
        try (PkgFileSystem b = open(base); PkgFileSystem u = open(update)) {
            long total = 0;
            for (PkgNode n : new OverlayFs(b, u, false).allFiles()) total += n.size;
            return total;
        } catch (IOException e) {
            throw problem(e, null);
        }
    }

    /**
     * Prepares the game (see the class comment). Runs for seconds (read mode) to many minutes (extract mode);
     * call it off the main thread. Cancelling stops between steps and inside the unpacking (unpacked files are
     * kept: the next run carries on).
     */
    public static Result prepare(Input base, Input update, List<Input> dlc, int mode, Paths p, Listener l,
                                 AtomicBoolean cancel) throws Problem {
        final long t0 = System.nanoTime();
        final Result r = new Result();
        final AtomicBoolean stop = cancel != null ? cancel : new AtomicBoolean();
        if (base == null) {
            throw new Problem(Problem.Kind.MISSING, PkgText.t("pkg_prepare_no_base", "File game dasar (base game, %1$s) belum dipilih.",
                    TITLE_ID), null);
        }
        if (update == null) {
            throw new Problem(Problem.Kind.MISSING, PkgText.t("pkg_prepare_no_update", "File update %1$s belum dipilih. Update ini "
                    + "wajib: kode native dan patch game dibuat untuk versi %1$s.", APP_VER), null);
        }
        l.step(PkgText.t("pkg_step_checking", "Memeriksa file .pkg"), 0);
        PkgFileSystem b = null, u = null;
        try {
            b = open(base);
            u = open(update);
            expect(b.info(), ROLE_BASE, base.name);
            expect(u.info(), ROLE_UPDATE, update.name);
            l.log("base: " + b.info());
            l.log("update: " + u.info());
            for (String n : u.notes()) l.log("update layout: " + n);
            final OverlayFs game = new OverlayFs(b, u, false);
            cancelled(stop);

            final File linked = new File(p.bootDir, BootLinker.OUTPUT_NAME);
            mkdirs(p.bootDir);
            final BootLinker.Result boot;
            if (mode == MODE_EXTRACT) {
                long need = 0;
                for (PkgNode n : game.allFiles()) {
                    final File have = new File(p.gameDir, n.path);
                    need += Math.max(0, n.size - (have.isFile() ? have.length() : 0));
                }
                mkdirs(p.gameDir);
                final long free = p.gameDir.getUsableSpace();
                l.log(String.format(Locale.ROOT, "extract: %.2f GB to write, %.2f GB free in %s", need / 1e9, free / 1e9, p.gameDir));
                if (need + (512L << 20) > free) throw diskFull(need + (512L << 20), free);
                final PkgExtractor.Options o = new PkgExtractor.Options();
                o.resume = true;
                r.extractedBytes = PkgExtractor.extract(game, p.gameDir, (done, total, file) ->
                        l.step(PkgText.t("pkg_step_extracting", "Mengekstrak game: %1$.1f dari %2$.1f GB", done / 1e9, total / 1e9),
                                5 + (int) (80 * done / Math.max(1, total))), stop, o);
                l.step(PkgText.t("pkg_step_boot", "Membuat boot-linked.bin"), 86);
                boot = BootLinker.build(p.gameDir, linked, bootProgress(l, 86, 8));
            } else {
                boot = bootFromGame(game, p, l, linked);
            }
            checkBoot(boot, r, l);
            cancelled(stop);

            if (mode == MODE_READ) writeIndex(game, Arrays.asList(b, u), p, l, r);
            cancelled(stop);

            unpackDlc(dlc, p, l, r, stop);

            // Hook: a shader prewarm step goes here (docs/research/launcher-pkg.md, "Later: shader prewarm").
            // TODO: build the pipeline cache from a seed list before the first start; nothing is done yet.
            l.step(PkgText.t("pkg_step_done", "Selesai"), 100);
            r.millis = (System.nanoTime() - t0) / 1000000;
            l.log("prepared in " + r.millis + " ms");
            return r;
        } catch (BootException e) {
            l.log("boot: " + e.kind + ": " + e.getMessage());
            throw bootProblem(e);
        } catch (IOException e) {
            l.log("failed: " + e);
            throw problem(e, null);
        } finally {
            closeQuietly(b);
            closeQuietly(u);
        }
    }

    /**
     * B4S, 2026-12-11 (mixed source): {@link #prepare}'s read mode with either side an extracted folder (see the class
     * comment): the base game ({@code base}: a base .pkg or a base game folder) with the update ({@code update}: the 01.02
     * .pkg or an extracted 01.02 update folder) laid over it as {@link OverlayFs} lays two packages; boot-linked.bin from
     * the merged eboot.bin, checked against the tested file; the native reader's index with the folder as a layer and the
     * small files next to it; the add-ons as always. Nothing is unpacked from the game and nothing is written into a folder.
     */
    public static Result prepareLayered(Side base, Side update, List<Input> dlc, Paths p, Listener l, AtomicBoolean cancel)
            throws Problem {
        final long t0 = System.nanoTime();
        final Result r = new Result();
        final AtomicBoolean stop = cancel != null ? cancel : new AtomicBoolean();
        if (base == null) {
            throw new Problem(Problem.Kind.MISSING, PkgText.t("pkg_prepare_no_base", "File game dasar (base game, %1$s) belum dipilih.",
                    TITLE_ID), null);
        }
        if (update == null) {
            throw new Problem(Problem.Kind.MISSING, PkgText.t("pkg_prepare_no_update", "File update %1$s belum dipilih. Update ini "
                    + "wajib: kode native dan patch game dibuat untuk versi %1$s.", APP_VER), null);
        }
        l.step(PkgText.t("pkg_step_checking_layers", "Memeriksa game dasar dan update"), 0);
        PkgFs b = null, u = null;
        try {
            b = openSide(base, ROLE_BASE, l);
            u = openSide(update, ROLE_UPDATE, l);
            l.log("layers: " + side(base, b, ROLE_BASE) + " + " + side(update, u, ROLE_UPDATE) + ", layered"); // as opened
            final OverlayFs game = new OverlayFs(b, u, false);
            cancelled(stop);
            final File linked = new File(p.bootDir, BootLinker.OUTPUT_NAME);
            mkdirs(p.bootDir);
            checkBoot(bootFromGame(game, p, l, linked), r, l);
            cancelled(stop);
            writeIndex(game, Arrays.asList(b, u), p, l, r);
            cancelled(stop);
            unpackDlc(dlc, p, l, r, stop);
            l.step(PkgText.t("pkg_step_done", "Selesai"), 100);
            r.millis = (System.nanoTime() - t0) / 1000000;
            l.log("prepared in " + r.millis + " ms");
            return r;
        } catch (BootException e) {
            l.log("boot: " + e.kind + ": " + e.getMessage());
            throw bootProblem(e);
        } catch (IOException e) {
            l.log("failed: " + e);
            throw problem(e, null);
        } finally {
            closeQuietly(b);
            closeQuietly(u);
        }
    }

    /** B4S, 2026-12-11: one side opened and checked for its role: a package (fake-signed, title, version) or a folder. */
    private static PkgFs openSide(Side s, String role, Listener l) throws IOException {
        if (s.pkg != null) {
            final PkgFileSystem fs = open(s.pkg);
            try {
                expect(fs.info(), role, s.pkg.name);
            } catch (Problem e) {
                closeQuietly(fs);
                throw e;
            }
            l.log(role + ": " + fs.info());
            for (String n : fs.notes()) l.log(role + " layout: " + n);
            return fs;
        }
        final Checked c = checkFolder(s.folder, role);
        if (c.problem != null) throw new Problem(c.kind, s.folder.getPath() + ": " + c.problem, null);
        final DirFs fs = DirFs.open(s.folder, s.folder.getName());
        l.log(role + ": " + fs);
        return fs;
    }

    /** B4S, 2026-12-11: "folder base 01.00", "base .pkg 01.00", "update .pkg 01.02", "update folder 01.02" (prepare.log). */
    private static String side(Side s, PkgFs fs, String role) {
        final PkgInfo i = fs instanceof PkgFileSystem ? ((PkgFileSystem) fs).info() : fs instanceof DirFs ? ((DirFs) fs).info() : null;
        final String v = i != null && i.appVersion != null ? i.appVersion : "?";
        if (s.pkg != null) return role + " .pkg " + v;
        return ROLE_BASE.equals(role) ? "folder base " + v : "update folder " + v;
    }

    /** The read mode's boot-linked.bin: eboot.bin, the two modules and param.sfo of the merged game, linked in tempDir. */
    private static BootLinker.Result bootFromGame(PkgFs game, Paths p, Listener l, File linked) throws IOException, BootException {
        final File src = new File(p.tempDir, "boot-input");
        deleteTree(src);
        for (String f : new String[] {"eboot.bin", "sce_module/libc.prx", "sce_module/libSceFios2.prx", "sce_sys/param.sfo"}) {
            copyOut(game, f, new File(src, f), true);
        }
        l.step(PkgText.t("pkg_step_boot", "Membuat boot-linked.bin"), 10);
        try {
            return BootLinker.build(src, linked, bootProgress(l, 10, 40));
        } finally {
            deleteTree(src);
        }
    }

    /** boot-linked.bin in the result and the log; not the tested file: the preparation stops. */
    private static void checkBoot(BootLinker.Result boot, Result r, Listener l) throws Problem {
        r.bootSha256 = boot.sha256;
        l.log("boot-linked.bin: " + boot.size + " bytes, sha256 " + boot.sha256 + (boot.verified ? " (the tested v1.02 file)" : "")
                + ", " + boot.timings);
        if (!boot.verified) {
            for (String n : boot.notes) l.log("boot: " + n);
            throw new Problem(Problem.Kind.BOOT_MISMATCH, PkgText.t("pkg_problem_boot_mismatch", "boot-linked.bin yang dibuat "
                    + "dari game ini tidak sama dengan file versi %1$s yang sudah diuji (SHA-256 %2$s…). Biasanya eboot.bin di "
                    + "update-nya sudah diubah (mod) atau rusak. Pakai update %1$s yang asli (fPKG).", APP_VER,
                    boot.sha256.substring(0, 16)), String.join("; ", boot.notes));
        }
    }

    /** The read mode's index of the layers (packages, B4S, 2026-12-11: or folders) and the small files next to it. */
    private static void writeIndex(PkgFs game, List<? extends PkgFs> layers, Paths p, Listener l, Result r) throws IOException {
        l.step(PkgText.t("pkg_step_index", "Membuat indeks file game"), 55);
        r.index = PkgIndex.write(game, layers, p.indexFile);
        l.log("index: " + r.index);
        deleteTree(p.smallDir);
        for (String f : SMALL_FILES) copyOut(game, f, new File(p.smallDir, f), false);
    }

    /** Add-ons: unpacked whatever the mode (small next to the game), declared in a content profile. */
    private static void unpackDlc(List<Input> dlc, Paths p, Listener l, Result r, AtomicBoolean stop) throws IOException {
        mkdirs(p.dlcDir);
        for (int i = 0; dlc != null && i < dlc.size(); i++) {
            final Input d = dlc.get(i);
            l.step(PkgText.t("pkg_step_dlc", "Menyiapkan DLC %1$d dari %2$d", i + 1, dlc.size()), 70 + 20 * i / dlc.size());
            try (PkgFileSystem fs = open(d)) {
                expect(fs.info(), ROLE_DLC, d.name);
                final String id = fs.info().contentId;
                final File out = new File(p.dlcDir, id);
                final PkgExtractor.Options o = new PkgExtractor.Options();
                o.resume = true;
                final long bytes = PkgExtractor.extract(fs, out, null, stop, o);
                r.dlcLabels.add(id.length() >= 36 ? id.substring(20, 36) : id);
                l.log("dlc: " + fs.info() + " -> " + out + " (" + bytes + " bytes)");
            }
        }
        // B4S, 2026-12-08: the profile declares every add-on unpacked in dlcDir, the ones a .zip brought in
        // (LauncherActivity.importDlcZips) too, not only this preparation's packages.
        writeDlcProfile(p, installedDlcLabels(p.dlcDir), l);
    }

    private static PkgFileSystem open(Input in) throws IOException {
        return PkgFileSystem.open(in.channel, in.name, 64);
    }

    private static void expect(PkgInfo info, String role, String name) throws Problem {
        final Checked c = checkInfo(info, name);
        if (c.problem != null) throw new Problem(c.kind, name + ": " + c.problem, null);
        if (!role.equals(c.role)) {
            throw new Problem(Problem.Kind.WRONG_TYPE, ROLE_BASE.equals(role)
                    ? PkgText.t("pkg_expect_not_base", "%1$s bukan game dasar (base game).", name)
                    : ROLE_UPDATE.equals(role) ? PkgText.t("pkg_expect_not_update", "%1$s bukan update %2$s.", name, APP_VER)
                    : PkgText.t("pkg_expect_not_dlc", "%1$s bukan DLC.", name), null);
        }
    }

    private static Checked checkInfo(PkgInfo info, String name) {
        if (!TITLE_ID.equals(info.titleId)) {
            return new Checked(name, info, null, PkgText.t("pkg_expect_other_game", "ini game lain (%1$s).", info.titleId),
                    Problem.Kind.WRONG_GAME);
        }
        if (info.isAddon()) return new Checked(name, info, ROLE_DLC, null, null);
        if (info.isPatch()) {
            return APP_VER.equals(info.appVersion) ? new Checked(name, info, ROLE_UPDATE, null, null)
                    : new Checked(name, info, null, PkgText.t("pkg_expect_wrong_update", "update versi %1$s, yang dibutuhkan %2$s.",
                    info.appVersion, APP_VER), Problem.Kind.WRONG_VERSION);
        }
        return new Checked(name, info, ROLE_BASE, null, null);
    }

    private static BootLinker.Progress bootProgress(Listener l, int from, int span) {
        return (step, percent) -> l.step(PkgText.t("pkg_step_boot", "Membuat boot-linked.bin"), from + span * percent / 100);
    }

    /** A file of the merged game to disk (folders made); optional ones may be missing. */
    private static void copyOut(PkgFs game, String path, File out, boolean required) throws IOException {
        final PkgNode n = game.stat(path);
        if (n == null || n.isDirectory()) {
            if (required) {
                throw new Problem(Problem.Kind.CORRUPT, PkgText.t("pkg_problem_missing_in_game", "%1$s tidak ada di dalam game. File "
                        + ".pkg-nya tidak lengkap.", path), null);
            }
            return;
        }
        mkdirs(out.getParentFile());
        try (InputStream in = game.openStream(n); OutputStream o = new FileOutputStream(out)) {
            final byte[] buf = new byte[1 << 20];
            int k;
            while ((k = in.read(buf)) > 0) o.write(buf, 0, k);
        }
    }

    /**
     * B4S, 2026-12-08: the add-ons unpacked in dlcDir, as their 16-character labels: from the folder's name when it is
     * a content id (PkgExtractor's <content id>/ folders), else from its sce_sys/param.sfo. Sorted, so the profile
     * does not change with the folder listing's order.
     */
    public static List<String> installedDlcLabels(File dlcDir) {
        final List<String> labels = new ArrayList<>();
        final File[] folders = dlcDir != null ? dlcDir.listFiles(File::isDirectory) : null;
        if (folders == null) return labels;
        for (File f : folders) {
            String id = f.getName();
            if (!id.matches(CONTENT_ID_PATTERN)) {
                id = null;
                final File sfo = new File(f, "sce_sys/param.sfo");
                try {
                    if (sfo.isFile()) id = Sfo.parse(Files.readAllBytes(sfo.toPath())).getString("CONTENT_ID");
                } catch (IOException ignored) {
                    // not an add-on folder
                }
            }
            if (id != null && id.length() >= 36 && !labels.contains(id.substring(20, 36))) labels.add(id.substring(20, 36));
        }
        Collections.sort(labels);
        return labels;
    }

    /** B4S, 2026-12-08: the content profile again from what dlcDir holds (after a .zip import or a removal). */
    public static void rewriteDlcProfile(Paths p, Listener l) throws IOException {
        writeDlcProfile(p, installedDlcLabels(p.dlcDir), l);
    }

    /**
     * The content profile with the add-ons (BBCONT02: the bundled content-nodlc.bin's six values, the count
     * in the last, then 20 bytes per add-on: its 16-character label, 4 zero bytes; runtime/b4s/loader.c).
     * Without add-ons the old profile is removed (the game uses content-nodlc.bin).
     */
    static void writeDlcProfile(Paths p, List<String> labels, Listener l) throws IOException {
        if (labels.isEmpty()) {
            if (p.dlcProfile.exists() && !p.dlcProfile.delete()) {
                throw new Problem(Problem.Kind.IO, PkgText.t("pkg_problem_delete_failed", "Tidak bisa menghapus %1$s", p.dlcProfile), null);
            }
            return;
        }
        final byte[] head = Files.readAllBytes(p.noDlcProfile.toPath());
        if (head.length < 32 || !new String(head, 0, 8, StandardCharsets.US_ASCII).equals("BBCONT02")) {
            throw new Problem(Problem.Kind.IO, PkgText.t("pkg_problem_nodlc_invalid", "content-nodlc.bin tidak valid."), null);
        }
        final byte[] out = Arrays.copyOf(head, 32 + 20 * labels.size());
        final int n = labels.size();
        out[28] = (byte) n;
        out[29] = (byte) (n >>> 8);
        out[30] = 0;
        out[31] = 0;
        for (int i = 0; i < n; i++) {
            final byte[] label = labels.get(i).getBytes(StandardCharsets.US_ASCII);
            System.arraycopy(label, 0, out, 32 + 20 * i, Math.min(16, label.length));
        }
        try (OutputStream o = new FileOutputStream(p.dlcProfile)) {
            o.write(out);
        }
        l.log("content profile: " + n + " add-on(s) " + labels + " -> " + p.dlcProfile);
    }

    private static Problem diskFull(long need, long free) {
        return new Problem(Problem.Kind.DISK_FULL, PkgText.t("pkg_problem_disk_full_extract", "Ruang penyimpanan tidak cukup: butuh "
                + "%1$.1f GB, tersedia %2$.1f GB. Kosongkan ruang, atau pakai mode Baca langsung dari .pkg (tidak perlu ruang "
                + "tambahan).", need / 1e9, free / 1e9), null);
    }

    /**
     * A package error as a message for the player (B4S, 2026-12-10, agent I18N: in the launcher's language, PkgText); `name`
     * goes before it as "<name>: ".
     */
    public static Problem problem(IOException e, String name) {
        if (e instanceof Problem) return (Problem) e;
        final String who = name != null ? name + ": " : "";
        if (e instanceof PkgException) {
            final PkgException pe = (PkgException) e;
            switch (pe.kind) {
                case NOT_PKG:
                    return new Problem(Problem.Kind.NOT_PKG, who + (String.valueOf(e.getMessage()).contains("PS3")
                            ? PkgText.t("pkg_problem_ps3", "ini .pkg PS3/PS Vita, bukan PS4.")
                            : PkgText.t("pkg_problem_not_pkg", "bukan file .pkg PS4.")), e.getMessage());
                case NOT_FAKE:
                    return new Problem(Problem.Kind.RETAIL, who + PkgText.t("pkg_problem_retail", "PKG ini terenkripsi (PKG "
                            + "retail/asli PSN), jadi tidak bisa dibaca. Pakai PKG fake-signed (fPKG) dari game milikmu sendiri."),
                            e.getMessage());
                case CORRUPT:
                    return new Problem(Problem.Kind.CORRUPT, who + PkgText.t("pkg_problem_corrupt", "file rusak atau belum selesai "
                            + "diunduh/disalin. Salin ulang file .pkg-nya."), e.getMessage());
                case DISK_FULL:
                    return new Problem(Problem.Kind.DISK_FULL, who + PkgText.t("pkg_problem_disk_full", "ruang penyimpanan penuh."),
                            e.getMessage());
                case CANCELLED:
                    return new Problem(Problem.Kind.CANCELLED, PkgText.t("pkg_cancelled", "Dibatalkan."), null);
                case UNSUPPORTED:
                    return new Problem(Problem.Kind.CORRUPT, who + PkgText.t("pkg_problem_unknown_contents", "isi .pkg ini tidak "
                            + "dikenali (%1$s).", e.getMessage()), e.getMessage());
                default:
                    break;
            }
        }
        return new Problem(Problem.Kind.IO, who + PkgText.t("pkg_problem_io", "gagal membaca atau menulis file: %1$s", e.getMessage()),
                String.valueOf(e));
    }

    private static Problem bootProblem(BootException e) {
        switch (e.kind) {
            case OUT_OF_MEMORY:
                return new Problem(Problem.Kind.IO, PkgText.t("pkg_boot_out_of_memory", "Memori tidak cukup untuk membuat "
                        + "boot-linked.bin (butuh ~80 MB). Tutup aplikasi lain lalu coba lagi."), e.getMessage());
            case ENCRYPTED:
                return new Problem(Problem.Kind.RETAIL, PkgText.t("pkg_boot_encrypted", "eboot.bin di dalam .pkg masih terenkripsi. "
                        + "Pakai fPKG dari dump yang sudah didekripsi."), e.getMessage());
            case WRONG_VERSION:
                return new Problem(Problem.Kind.WRONG_VERSION, PkgText.t("pkg_boot_wrong_version", "Versi game bukan %1$s. Pilih "
                        + "update %1$s.", APP_VER), e.getMessage());
            case WRONG_GAME:
                return new Problem(Problem.Kind.WRONG_GAME, PkgText.t("pkg_boot_wrong_game", "Ini bukan %1$s.", TITLE_ID), e.getMessage());
            case MISSING_FILE:
                return new Problem(Problem.Kind.CORRUPT, PkgText.t("pkg_boot_missing_file", "File game tidak lengkap: %1$s",
                        e.getMessage()), e.getMessage());
            case IO:
                return new Problem(Problem.Kind.IO, PkgText.t("pkg_boot_io", "Gagal menulis boot-linked.bin: %1$s", e.getMessage()),
                        e.getMessage());
            default:
                return new Problem(Problem.Kind.CORRUPT, PkgText.t("pkg_boot_malformed", "File game tidak seperti yang diharapkan: %1$s",
                        e.getMessage()), e.getMessage());
        }
    }

    private static void cancelled(AtomicBoolean stop) throws Problem {
        if (stop.get()) throw new Problem(Problem.Kind.CANCELLED, PkgText.t("pkg_cancelled", "Dibatalkan."), null);
    }

    private static void mkdirs(File d) throws Problem {
        if (d != null && !d.isDirectory() && !d.mkdirs() && !d.isDirectory()) {
            throw new Problem(Problem.Kind.IO, PkgText.t("pkg_problem_mkdir", "Tidak bisa membuat folder %1$s.", d), null);
        }
    }

    /** Deletes a folder and everything in it (no-op when missing). */
    public static void deleteTree(File f) {
        if (f == null || !f.exists()) return;
        final File[] kids = f.isDirectory() ? f.listFiles() : null;
        if (kids != null) for (File k : kids) deleteTree(k);
        //noinspection ResultOfMethodCallIgnored
        f.delete();
    }

    private static void closeQuietly(PkgFs fs) {
        if (fs == null) return;
        try {
            fs.close();
        } catch (IOException ignored) {
            // read-only
        }
    }

    /** The package roles in a list of checked files: the first base, the first update, every add-on. */
    public static List<Checked> usable(List<Checked> all) {
        final List<Checked> out = new ArrayList<>();
        for (Checked c : all) if (c.problem == null && c.role != null) out.add(c);
        return Collections.unmodifiableList(out);
    }
}
