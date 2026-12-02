/*
 * B4S-Android (GPL-2.0-or-later): what the game folder and the boot folder have, and what is missing.
 */
package io.github.dezer04.b4s.boot;

import java.io.File;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/**
 * The boot files' state (BootFiles.status): can boot-linked.bin be made from the game folder, is it there
 * and the known v1.02 file, are the bundled files in place. Reads param.sfo and the executables' SELF headers;
 * hashes boot-linked.bin (29 MB) only when its ".sha256" cache is stale. Call it off the main thread.
 */
public final class BootStatus {
    public enum Linked {
        /** No boot-linked.bin: make it (BootLinker.build). */
        MISSING,
        /** The known CUSA01159 v1.02 file. */
        OK,
        /** There, but not the known file (another game version, an older generator, damaged): make it again. */
        DIFFERENT,
    }

    /** Files BootFiles.installBundled puts in the boot folder that the game needs. */
    static final String[] REQUIRED_BUNDLED = {"import_names.txt", "content-nodlc.bin"};

    /** Why boot-linked.bin cannot be made from the game folder (empty: it can), for the player. */
    public final List<String> gameProblems;
    /** Worth showing, not blocking (param.sfo unreadable). */
    public final List<String> warnings;
    /** From sce_sys/param.sfo; null when unreadable. */
    public final String titleId, appVersion;
    public final Linked linked;
    /** boot-linked.bin's SHA-256; null when it is missing or its size already differs. */
    public final String linkedSha256;
    /** Bundled files the boot folder lacks (BootFiles.installBundled copies them). */
    public final List<String> missingBundled;
    /** The resolution patches (patches-*.bin) in the boot folder, by name. */
    public final List<String> patchFiles;

    private BootStatus(List<String> gameProblems, List<String> warnings, String titleId, String appVersion, Linked linked,
            String linkedSha256, List<String> missingBundled, List<String> patchFiles) {
        this.gameProblems = Collections.unmodifiableList(gameProblems);
        this.warnings = Collections.unmodifiableList(warnings);
        this.titleId = titleId;
        this.appVersion = appVersion;
        this.linked = linked;
        this.linkedSha256 = linkedSha256;
        this.missingBundled = Collections.unmodifiableList(missingBundled);
        this.patchFiles = Collections.unmodifiableList(patchFiles);
    }

    /** BootLinker.build can run on the game folder. */
    public boolean canGenerate() {
        return gameProblems.isEmpty();
    }

    /** boot-linked.bin is missing or not the known file. */
    public boolean needsGenerate() {
        return linked != Linked.OK;
    }

    /** Everything the game needs to start is in place. */
    public boolean ready() {
        return gameProblems.isEmpty() && linked == Linked.OK && missingBundled.isEmpty();
    }

    /** A few lines for the launcher. */
    public String describe() {
        final StringBuilder sb = new StringBuilder();
        sb.append("Game: ").append(titleId != null ? titleId : "?").append(" v").append(appVersion != null ? appVersion : "?");
        for (String p : gameProblems) sb.append("\n  ").append(p);
        for (String w : warnings) sb.append("\n  ").append(w);
        sb.append("\nBoot file: ");
        switch (linked) {
            case OK:
                sb.append("ready (v").append(BootLinker.APP_VER).append(")");
                break;
            case MISSING:
                sb.append(canGenerate() ? "not made yet" : "missing, and it cannot be made from the game folder");
                break;
            default:
                sb.append("not the v").append(BootLinker.APP_VER).append(" file").append(canGenerate() ? ": make it again" : "");
        }
        if (!missingBundled.isEmpty()) sb.append("\nMissing: ").append(BootLinker.join(missingBundled));
        sb.append("\nResolution patches: ").append(patchFiles.size());
        return sb.toString();
    }

    /** BootFiles.status. */
    public static BootStatus check(File gameDir, File bootDir) {
        final List<String> problems = new ArrayList<>(), warnings = new ArrayList<>();
        String[] sfo = {null, null};
        try {
            sfo = BootLinker.checkGame(gameDir);
            if (sfo[0] == null || sfo[1] == null) {
                warnings.add("sce_sys/param.sfo could not be read: the version is checked from the generated file");
            }
            String bad = SelfFile.quickCheck(new File(gameDir, "eboot.bin"), "eboot.bin");
            if (bad != null) problems.add(bad);
            for (String m : BootLinker.MODULES) {
                bad = SelfFile.quickCheck(new File(gameDir, "sce_module/" + m), "sce_module/" + m);
                if (bad != null) problems.add(bad);
            }
        } catch (BootException e) {
            problems.add(e.getMessage());
            final File sfoFile = new File(gameDir, "sce_sys/param.sfo");
            if (sfoFile.isFile()) sfo = ParamSfo.read(sfoFile);
        }

        final File linkedFile = new File(bootDir, BootLinker.OUTPUT_NAME);
        Linked linked = Linked.MISSING;
        String sha256 = null;
        if (linkedFile.isFile()) {
            if (linkedFile.length() != BootLinker.EXPECTED_SIZE) {
                linked = Linked.DIFFERENT;
            } else {
                sha256 = BootLinker.sha256Cached(linkedFile);
                linked = BootLinker.EXPECTED_SHA256.equals(sha256) ? Linked.OK : Linked.DIFFERENT;
            }
        }

        final List<String> missing = new ArrayList<>();
        for (String n : REQUIRED_BUNDLED) {
            if (!new File(bootDir, n).isFile()) missing.add(n);
        }
        final List<String> patches = new ArrayList<>();
        final String[] names = bootDir.list();
        if (names != null) {
            Arrays.sort(names);
            for (String n : names) {
                if (n.startsWith("patches-") && n.endsWith(".bin")) patches.add(n);
            }
        }
        return new BootStatus(problems, warnings, sfo[0], sfo[1], linked, sha256, missing, patches);
    }
}
