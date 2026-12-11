package io.github.dezer04.b4s;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.ParcelFileDescriptor;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

import io.github.dezer04.b4s.boot.BootLinker;
import io.github.dezer04.b4s.pkg.GamePreparer;
import io.github.dezer04.b4s.pkg.Sfo;
import io.github.dezer04.b4s.pkg.SourceLayout;

/**
 * Where the game comes from: the player's .pkg files (chosen with the system file picker, their read grants
 * kept) and how they are used (read in place or unpacked once), or, for the adb tests, a game folder
 * already in /sdcard/B4S/CUSA01159. Saved in the launcher's settings; "prepared" is the signature of the
 * files and the mode the last successful preparation ran on (GamePreparer).
 *
 * <p>B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): {@link Kind#MIXED}, one side a .pkg and the
 * other an extracted folder (or both folders): the game folder as the base game when it is not 01.02 (with the update
 * .pkg or an update folder), or the base game .pkg with an extracted update folder ("update_folder"). Read in place,
 * layered (GamePreparer.prepareLayered); the folders are never written. The decision is SourceLayout's.
 */
final class GameSource {
    enum Kind { NONE, PACKAGES, FOLDER, MIXED }

    /** B4S, 2026-12-11: the extracted update folder's setting (a path), beside "game_folder". */
    static final String UPDATE_FOLDER_KEY = "update_folder";

    /** One chosen package. */
    static final class Pkg {
        final String uri, name, role, titleId, version, contentId, title;
        final long size;

        Pkg(String uri, String name, String role, String titleId, String version, String contentId, String title, long size) {
            this.uri = uri;
            this.name = name;
            this.role = role;
            this.titleId = titleId;
            this.version = version;
            this.contentId = contentId;
            this.title = title;
            this.size = size;
        }

        JSONObject json() throws JSONException {
            return new JSONObject().put("uri", uri).put("name", name).put("role", role).put("title_id", titleId)
                    .put("version", version).put("content_id", contentId).put("title", title).put("size", size);
        }

        static Pkg from(JSONObject o) {
            return new Pkg(o.optString("uri"), o.optString("name"), o.optString("role"), o.optString("title_id"),
                    o.optString("version"), o.optString("content_id"), o.optString("title"), o.optLong("size"));
        }

        /** Opens it for reading (the picker's grant); the caller closes. */
        ParcelFileDescriptor open(Context c) throws IOException {
            try {
                final ParcelFileDescriptor pfd = c.getContentResolver().openFileDescriptor(Uri.parse(uri), "r");
                if (pfd == null) throw new IOException(Lang.t(R.string.source_error_cannot_open));
                return pfd;
            } catch (SecurityException | IllegalArgumentException e) {
                throw new IOException(Lang.t(R.string.source_error_permission_lost, name), e);
            }
        }
    }

    final List<Pkg> pkgs = new ArrayList<>();
    int mode = GamePreparer.MODE_READ;
    /** The game folder used when no .pkg is chosen (AppFiles.folderDir). */
    File folder = AppFiles.gameDir();
    /** B4S, 2026-12-11 (mixed source): the extracted 01.02 update folder the player chose, or null. */
    File updateFolder;
    /** The game folder's APP_VER (sce_sys/param.sfo), read once per load; null when it cannot be read. */
    private String folderVersion;
    private boolean folderVersionRead;
    private Boolean folderUsable;

    static GameSource load(Context c) {
        final GameSource s = new GameSource();
        final SharedPreferences p = AppFiles.prefs(c);
        s.mode = p.getInt("source_mode", GamePreparer.MODE_READ);
        s.folder = AppFiles.folderDir(c);
        final String upd = p.getString(UPDATE_FOLDER_KEY, "");
        s.updateFolder = upd.isEmpty() ? null : new File(upd);
        try {
            final JSONArray a = new JSONArray(p.getString("source_pkgs", "[]"));
            for (int i = 0; i < a.length(); i++) s.pkgs.add(Pkg.from(a.getJSONObject(i)));
        } catch (JSONException e) {
            s.pkgs.clear();
        }
        return s;
    }

    void save(Context c) {
        final JSONArray a = new JSONArray();
        try {
            for (Pkg k : pkgs) a.put(k.json());
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
        AppFiles.prefs(c).edit().putString("source_pkgs", a.toString()).putInt("source_mode", mode).apply();
    }

    Pkg role(String role) {
        for (Pkg k : pkgs) if (k.role.equals(role)) return k;
        return null;
    }

    Pkg base() {
        return role(GamePreparer.ROLE_BASE);
    }

    Pkg update() {
        return role(GamePreparer.ROLE_UPDATE);
    }

    List<Pkg> dlc() {
        final List<Pkg> out = new ArrayList<>();
        for (Pkg k : pkgs) if (k.role.equals(GamePreparer.ROLE_DLC)) out.add(k);
        return out;
    }

    /** Puts a checked package in its place: a new base or update replaces the old one, an add-on is added once. */
    void put(Pkg k) {
        for (int i = 0; i < pkgs.size(); i++) {
            final Pkg old = pkgs.get(i);
            final boolean same = !k.role.equals(GamePreparer.ROLE_DLC) ? old.role.equals(k.role)
                    : old.role.equals(GamePreparer.ROLE_DLC) && old.contentId.equals(k.contentId);
            if (same) {
                pkgs.set(i, k);
                return;
            }
        }
        pkgs.add(k);
    }

    /**
     * What the game is read from now: chosen packages first, else a game folder the adb tests pushed. B4S, 2026-12-11
     * (mixed source): or one side a .pkg and the other a folder, or both folders (SourceLayout.kind).
     */
    Kind kind() {
        final boolean usable = folderUsable();
        final SourceLayout.Kind k = SourceLayout.kind(base() != null, update() != null, !pkgs.isEmpty(), usable,
                usable ? folderVersion() : null, updateFolder != null);
        return Kind.valueOf(k.name());
    }

    /** The game folder has eboot.bin (and the app may read it); looked at once per load. */
    boolean folderUsable() {
        if (folderUsable == null) folderUsable = AppFiles.hasFileAccess() && new File(folder, "eboot.bin").isFile();
        return folderUsable;
    }

    /** B4S, 2026-12-11: the game folder's APP_VER from its sce_sys/param.sfo, or null. */
    String folderVersion() {
        if (!folderVersionRead) {
            folderVersionRead = true;
            folderVersion = appVersion(folder);
        }
        return folderVersion;
    }

    /** B4S, 2026-12-11: a folder's APP_VER (its sce_sys/param.sfo), or null. */
    static String appVersion(File dir) {
        if (dir == null) return null;
        final File sfo = new File(dir, "sce_sys/param.sfo");
        try {
            return sfo.isFile() && sfo.length() <= (1 << 20) ? Sfo.parse(Files.readAllBytes(sfo.toPath())).getString("APP_VER") : null;
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    /** B4S, 2026-12-11: the game folder is a base game (not 01.02) that no base .pkg replaces: the base side of a layered game. */
    boolean baseFolderInUse() {
        return base() == null && folderUsable() && SourceLayout.folderIsBase(folderVersion());
    }

    /** B4S, 2026-12-11: a base game is chosen, as a .pkg or a base game folder. */
    boolean hasBase() {
        return base() != null || baseFolderInUse();
    }

    /** B4S, 2026-12-11: the update is chosen, as a .pkg or an extracted folder. */
    boolean hasUpdate() {
        return update() != null || updateFolder != null;
    }

    /** B4S, 2026-12-11: the base game and the update are both chosen, each as a .pkg or a folder. */
    boolean complete() {
        return hasBase() && hasUpdate();
    }

    /** B4S, 2026-12-11: a base game folder (not 01.02) alone: the update is still to be chosen. */
    boolean folderNeedsUpdate() {
        return kind() == Kind.FOLDER && SourceLayout.folderIsBase(folderVersion());
    }

    /** B4S, 2026-12-11 (mixed source): the folders the game is read from in place (MIXED: base, then update). */
    File baseLayerFolder() {
        return kind() == Kind.MIXED && base() == null ? folder : null;
    }

    File updateLayerFolder() {
        return kind() == Kind.MIXED && update() == null ? updateFolder : null;
    }

    /** B4S, 2026-12-11: which mixed combination, for the launcher's lines ("folder game dasar + update .pkg" ...). */
    String layoutLabel() {
        if (kind() != Kind.MIXED) return "";
        final boolean baseFolder = base() == null, updFolder = update() == null;
        return Lang.t(baseFolder && updFolder ? R.string.source_layout_folder_folder : baseFolder ? R.string.source_layout_folder_pkg
                : R.string.source_layout_pkg_folder);
    }

    /**
     * B4S, 2026-12-11: one line naming the source layout, for prepare.log and game.log (B4S_GAME_SOURCE): "folder base 01.00
     * + update .pkg 01.02, layered", "base .pkg 01.00 + update .pkg 01.02, read in place", "folder 01.02 (/sdcard/...)".
     */
    String layoutForLog() {
        switch (kind()) {
            case PACKAGES: {
                final Pkg b = base(), u = update();
                return (b != null ? "base .pkg " + b.version : "no base") + " + " + (u != null ? "update .pkg " + u.version : "no update")
                        + (mode == GamePreparer.MODE_READ ? ", read in place" : ", extracted to " + AppFiles.gameDir())
                        + (dlc().isEmpty() ? "" : ", " + dlc().size() + " DLC .pkg");
            }
            case MIXED: {
                final Pkg b = base(), u = update();
                return (b != null ? "base .pkg " + b.version : "folder base " + folderVersion() + " (" + folder + ")") + " + "
                        + (u != null ? "update .pkg " + u.version : "update folder " + appVersion(updateFolder) + " (" + updateFolder + ")")
                        + ", layered" + (dlc().isEmpty() ? "" : ", " + dlc().size() + " DLC .pkg");
            }
            case FOLDER:
                return "folder " + folderVersion() + " (" + folder + ")";
            default:
                return "none chosen";
        }
    }

    /** The files and the mode, for the "prepared" marker: anything else and the game is prepared again. */
    String signature() {
        final StringBuilder s = new StringBuilder("v").append(GamePreparer.VERSION).append('|').append(mode);
        for (Pkg k : pkgs) s.append('|').append(k.role).append(':').append(k.uri).append(':').append(k.size);
        // B4S, 2026-12-11 (mixed source): a layered game's folders too (their path, param.sfo and eboot.bin): another dump
        // put in the same place is prepared again. Nothing is added for the packages and the folder modes.
        if (kind() == Kind.MIXED) {
            s.append("|mixed");
            for (File f : new File[] {baseLayerFolder(), updateLayerFolder()}) {
                if (f == null) continue;
                final File sfo = new File(f, "sce_sys/param.sfo"), eboot = new File(f, "eboot.bin");
                s.append("|folder:").append(f.getPath()).append(':').append(sfo.length()).append(':').append(sfo.lastModified())
                        .append(':').append(eboot.length()).append(':').append(eboot.lastModified());
            }
        }
        return s.toString();
    }

    void markPrepared(Context c) {
        AppFiles.prefs(c).edit().putString("prepared_sig", signature()).apply();
    }

    static void clearPrepared(Context c) {
        AppFiles.prefs(c).edit().remove("prepared_sig").apply();
    }

    /** The last preparation was for these files and this mode, and what it made is still there. */
    boolean prepared(Context c) {
        if (!signature().equals(AppFiles.prefs(c).getString("prepared_sig", null))) return false;
        if (!BootLinker.EXPECTED_SHA256.equals(BootLinker.sha256Cached(new File(AppFiles.bootDir(), BootLinker.OUTPUT_NAME)))) {
            return false;
        }
        if (mode == GamePreparer.MODE_READ || kind() == Kind.MIXED) {
            return AppFiles.pkgIndex(c).isFile() && new File(AppFiles.smallDir(c), "sce_sys/param.sfo").isFile();
        }
        return new File(AppFiles.gameDir(), "eboot.bin").isFile();
    }

    /** For device.txt and prepare.log. */
    String describeForLog(Context c) {
        final StringBuilder s = new StringBuilder();
        final Kind k = kind();
        s.append(k.name().toLowerCase(Locale.ROOT));
        if (k == Kind.PACKAGES) {
            s.append(mode == GamePreparer.MODE_READ ? ", read from the .pkg files" : ", extracted");
            s.append(prepared(c) ? ", prepared" : ", not prepared");
            for (Pkg p : pkgs) {
                s.append("; ").append(p.role).append(' ').append(p.name).append(" (").append(p.titleId).append(' ').append(p.version)
                        .append(", ").append(p.size).append(" bytes)");
            }
        } else if (k == Kind.MIXED) {
            // B4S, 2026-12-11 (mixed source)
            s.append(", layered (").append(layoutForLog()).append(')').append(prepared(c) ? ", prepared" : ", not prepared");
            for (Pkg p : pkgs) {
                s.append("; ").append(p.role).append(' ').append(p.name).append(" (").append(p.titleId).append(' ').append(p.version)
                        .append(", ").append(p.size).append(" bytes)");
            }
        } else if (k == Kind.FOLDER) {
            s.append(' ').append(folder);
            if (folderNeedsUpdate()) s.append(" (version ").append(folderVersion()).append(": the update is not chosen yet)");
        }
        return s.toString();
    }

    /**
     * B4S, 2026-12-11 (mixed source): a folder layer's path as the native reader takes it in B4S_PKG_FDS (a list split at
     * ','): ',' and '%' written %2C and %25 (runtime/b4s/pkgfs.c unescape_path).
     */
    static String sourcePath(File f) {
        return f.getAbsolutePath().replace("%", "%25").replace(",", "%2C");
    }

    static String gb(long bytes) {
        return String.format(Locale.ROOT, "%.1f GB", bytes / 1e9);
    }
}
