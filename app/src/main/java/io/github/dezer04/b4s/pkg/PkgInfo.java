// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.dezer04.b4s.pkg;

import java.util.Locale;

/** What a package is: from the PKG header and its param.sfo (plus file counts once the PFS is indexed). */
public final class PkgInfo {
    /** Content flags of the PKG header (shadPS4 pkg.h PKGContentFlag). */
    public static final int FLAG_FIRST_PATCH = 0x100000;
    public static final int FLAG_SUBSEQUENT_PATCH = 0x40000000;
    public static final int FLAG_DELTA_PATCH = 0x41000000;
    public static final int FLAG_CUMULATIVE_PATCH = 0x60000000;

    /** File name of the package (display only). */
    public final String fileName;
    /** Size of the .pkg file in bytes. */
    public final long fileSize;
    /** e.g. "JP0102-CUSA01159_00-BASARA4SUMERAGI0". */
    public final String contentId;
    /** e.g. "CUSA01159". */
    public final String titleId;
    public final int contentType;
    public final int contentFlags;
    /** param.sfo CATEGORY: "gd" game, "gp" game patch (update), "ac" additional content; null if missing. */
    public final String category;
    /** param.sfo APP_VER, e.g. "01.02"; null if missing. */
    public final String appVersion;
    /** param.sfo TITLE; null if missing. */
    public final String title;
    /** The parsed param.sfo; null if the package has none. */
    public final Sfo sfo;
    /** Size of the (encrypted, compressed) PFS image inside the package. */
    public final long pfsImageSize;
    /** Number of files in the game folder, -1 if the PFS was not indexed ({@link PkgReader#open}). */
    public final int fileCount;
    /** Bytes of all files in the game folder (the space an install needs), -1 if not indexed. */
    public final long totalBytes;

    PkgInfo(String fileName, long fileSize, String contentId, int contentType, int contentFlags, Sfo sfo,
            long pfsImageSize, int fileCount, long totalBytes) {
        this.fileName = fileName;
        this.fileSize = fileSize;
        this.contentId = contentId;
        this.titleId = contentId.length() >= 16 ? contentId.substring(7, 16) : "";
        this.contentType = contentType;
        this.contentFlags = contentFlags;
        this.sfo = sfo;
        this.category = sfo != null ? sfo.getString("CATEGORY") : null;
        this.appVersion = sfo != null ? sfo.getString("APP_VER") : null;
        this.title = sfo != null ? sfo.getString("TITLE") : null;
        this.pfsImageSize = pfsImageSize;
        this.fileCount = fileCount;
        this.totalBytes = totalBytes;
    }

    PkgInfo withCounts(int files, long bytes) {
        return new PkgInfo(fileName, fileSize, contentId, contentType, contentFlags, sfo, pfsImageSize, files, bytes);
    }

    /** An update (patch) package: param.sfo CATEGORY "gp", or a patch flag in the header. */
    public boolean isPatch() {
        if (category != null) return category.startsWith("gp");
        return (contentFlags & (FLAG_FIRST_PATCH | FLAG_SUBSEQUENT_PATCH | FLAG_CUMULATIVE_PATCH)) != 0;
    }

    /** A base game package (CATEGORY "gd"). */
    public boolean isGame() {
        return category != null ? category.startsWith("gd") : !isPatch();
    }

    /** Additional content (DLC), CATEGORY "ac". */
    public boolean isAddon() {
        return category != null && category.startsWith("ac");
    }

    @Override
    public String toString() {
        return String.format(Locale.ROOT, "%s [%s] %s %s v%s, %s, pkg %d bytes, %s files, %s bytes",
                titleId, contentId, category, title, appVersion, isPatch() ? "update" : isAddon() ? "addon" : "game",
                fileSize, fileCount < 0 ? "?" : String.valueOf(fileCount), totalBytes < 0 ? "?" : String.valueOf(totalBytes));
    }
}
