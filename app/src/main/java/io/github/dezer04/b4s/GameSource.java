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
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

import io.github.dezer04.b4s.boot.BootLinker;
import io.github.dezer04.b4s.pkg.GamePreparer;

/**
 * Where the game comes from: the player's .pkg files (chosen with the system file picker, their read grants
 * kept) and how they are used (read in place or unpacked once), or, for the adb tests, a game folder
 * already in /sdcard/B4S/CUSA01159. Saved in the launcher's settings; "prepared" is the signature of the
 * files and the mode the last successful preparation ran on (GamePreparer).
 */
final class GameSource {
    enum Kind { NONE, PACKAGES, FOLDER }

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

    static GameSource load(Context c) {
        final GameSource s = new GameSource();
        final SharedPreferences p = AppFiles.prefs(c);
        s.mode = p.getInt("source_mode", GamePreparer.MODE_READ);
        s.folder = AppFiles.folderDir(c);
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

    /** What the game is read from now: chosen packages first, else a game folder the adb tests pushed. */
    Kind kind() {
        if (base() != null || update() != null) return Kind.PACKAGES;
        if (!pkgs.isEmpty()) return Kind.PACKAGES;
        return AppFiles.hasFileAccess() && new File(folder, "eboot.bin").isFile() ? Kind.FOLDER : Kind.NONE;
    }

    /** The files and the mode, for the "prepared" marker: anything else and the game is prepared again. */
    String signature() {
        final StringBuilder s = new StringBuilder("v").append(GamePreparer.VERSION).append('|').append(mode);
        for (Pkg k : pkgs) s.append('|').append(k.role).append(':').append(k.uri).append(':').append(k.size);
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
        if (mode == GamePreparer.MODE_READ) {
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
        } else if (k == Kind.FOLDER) {
            s.append(' ').append(folder);
        }
        return s.toString();
    }

    static String gb(long bytes) {
        return String.format(Locale.ROOT, "%.1f GB", bytes / 1e9);
    }
}
