// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

/**
 * B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): how the game is put together from what the
 * player chose, without Android (the launcher's GameSource asks it; tools/app/pkgtest checks the whole table):
 * <ul>
 * <li>{@link Kind#PACKAGES}: the base game and update .pkg (read in place or unpacked once), as before; also while only
 *     some packages are chosen and no folder completes them (the launcher asks for the rest);</li>
 * <li>{@link Kind#FOLDER}: a game folder, as before: already 01.02, or one whose version cannot be read (the
 *     preparation says why it does not fit); a base game folder with no update chosen yet stays here too (the launcher
 *     asks for the update);</li>
 * <li>{@link Kind#MIXED}: one side a .pkg and the other an extracted folder, or both folders: the base game (the base
 *     .pkg, else the game folder when it is not 01.02) with the update (the update .pkg, else the update folder) laid over
 *     it and read in place (GamePreparer.prepareLayered). A chosen .pkg wins over a folder for the same side.</li>
 * </ul>
 */
public final class SourceLayout {
    public enum Kind { NONE, PACKAGES, FOLDER, MIXED }

    private SourceLayout() {}

    /** A game folder that is a base game to lay the update over: its param.sfo names a version other than 01.02. */
    public static boolean folderIsBase(String folderVersion) {
        return folderVersion != null && !folderVersion.isEmpty() && !GamePreparer.APP_VER.equals(folderVersion);
    }

    /**
     * @param basePkg a base game .pkg is chosen; @param updatePkg an update .pkg; @param otherPkgs any other .pkg (add-ons)
     * @param folderUsable the game folder has eboot.bin (and the app may read it); @param folderVersion its APP_VER, or null
     * @param updateFolder an extracted update folder is chosen
     */
    public static Kind kind(boolean basePkg, boolean updatePkg, boolean otherPkgs, boolean folderUsable, String folderVersion,
                            boolean updateFolder) {
        if (basePkg && updatePkg) return Kind.PACKAGES;
        if (basePkg && updateFolder) return Kind.MIXED;
        if (!basePkg && (updatePkg || updateFolder) && folderUsable && folderIsBase(folderVersion)) return Kind.MIXED;
        if (basePkg || updatePkg || otherPkgs) return Kind.PACKAGES;
        return folderUsable ? Kind.FOLDER : Kind.NONE;
    }
}
