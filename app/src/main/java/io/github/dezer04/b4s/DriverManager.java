package io.github.dezer04.b4s;

import android.content.Context;
import android.os.Build;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.SocketTimeoutException;
import java.net.URL;
import java.net.UnknownHostException;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Date;
import java.util.Enumeration;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Custom GPU drivers, the way emulators' driver managers do it: AdrenoTools packages (a zip with meta.json
 * and the driver's .so) downloaded from whitebelyash/AdrenoToolsDrivers' GitHub releases (Mesa Turnip builds,
 * MIT; among them a8xx builds) or imported from a file. Each is unpacked into its own folder of
 * /sdcard/B4S/driver (meta.json kept, plus source.txt: where it came from); a plain .so put there by hand
 * keeps working. AppFiles.stageDriver copies the chosen one into the app's files for libadrenotools.
 * The settings value of a folder driver is "dir:<folder>"; of a plain .so, its file name.
 */
final class DriverManager {
    static final String RELEASES_URL = "https://api.github.com/repos/whitebelyash/AdrenoToolsDrivers/releases";
    static final String REPO_URL = "https://github.com/whitebelyash/AdrenoToolsDrivers";
    static final String DIR_PREFIX = "dir:";
    private static final long CACHE_MS = 60L * 60 * 1000;
    private static final long MAX_ZIP = 64L << 20;

    private DriverManager() {}

    /** A message for the player (in the launcher's language: Lang, B4S, 2026-12-10). */
    static final class Failure extends IOException {
        private static final long serialVersionUID = 1L;

        Failure(String message) {
            super(message);
        }
    }

    /** A zip offered by a release. */
    static final class Remote {
        final String release, tag, file, url, date;
        final long size;
        final boolean prerelease;

        Remote(String release, String tag, String file, String url, String date, long size, boolean prerelease) {
            this.release = release;
            this.tag = tag;
            this.file = file;
            this.url = url;
            this.date = date;
            this.size = size;
            this.prerelease = prerelease;
        }
    }

    /** A driver in the custom folder. */
    static final class Installed {
        /** The settings value: "dir:<folder>" or a plain .so's file name. */
        final String value;
        final String name, version, vendor, source, zip;
        final File library;

        Installed(String value, String name, String version, String vendor, String source, String zip, File library) {
            this.value = value;
            this.name = name;
            this.version = version;
            this.vendor = vendor;
            this.source = source;
            this.zip = zip;
            this.library = library;
        }

        /**
         * "Turnip v26 · Mesa 25.x (mainline-turnip-V32.zip, unduhan v26)" as the player sees it: B4S, 2026-12-10 (agent I18N)
         * source.txt's "unduhan <tag>" / "impor" (written in one fixed form, SettingsPage) in the launcher's language.
         */
        String label() {
            return label(shownSource(source));
        }

        /** The same with source.txt's own words, for device.txt and game.log (not translated). */
        String logLabel() {
            return label(source);
        }

        private String label(String from) {
            final StringBuilder s = new StringBuilder(name);
            if (!version.isEmpty()) s.append(" · ").append(version);
            if (!zip.isEmpty() || !from.isEmpty()) {
                s.append(" (").append(zip.isEmpty() ? from : zip + (from.isEmpty() ? "" : ", " + from)).append(')');
            }
            return s.toString();
        }

        private static String shownSource(String source) {
            if (source.equals("impor")) return Lang.t(R.string.driver_source_import);
            if (source.startsWith("unduhan ")) return Lang.t(R.string.driver_source_download, source.substring(8));
            return source;
        }
    }

    // --- the installed drivers -----------------------------------------------------------------------

    static List<Installed> list() {
        final List<Installed> out = new ArrayList<>();
        final File[] files = AppFiles.customDriverDir().listFiles();
        if (files == null) return out;
        for (File f : files) {
            if (f.isDirectory()) {
                final Installed d = readFolder(f);
                if (d != null) out.add(d);
            } else if (f.isFile() && f.getName().endsWith(".so")) {
                out.add(new Installed(f.getName(), f.getName(), "", "", "file .so", "", f));
            }
        }
        Collections.sort(out, (x, y) -> x.label().compareToIgnoreCase(y.label()));
        return out;
    }

    /** The driver a settings value names, or null. */
    static Installed find(String value) {
        if (value == null) return null;
        if (value.startsWith(DIR_PREFIX)) {
            final String id = value.substring(DIR_PREFIX.length());
            if (id.isEmpty() || id.contains("/") || id.startsWith(".")) return null;
            return readFolder(new File(AppFiles.customDriverDir(), id));
        }
        final File f = new File(AppFiles.customDriverDir(), value);
        return f.isFile() ? new Installed(value, value, "", "", "file .so", "", f) : null;
    }

    private static Installed readFolder(File dir) {
        final String meta = AppFiles.readText(new File(dir, "meta.json"));
        if (meta == null) return null;
        try {
            final JSONObject m = new JSONObject(meta);
            final String lib = m.optString("libraryName");
            final File library = new File(dir, lib);
            if (lib.isEmpty() || lib.contains("/") || !library.isFile()) return null;
            final String src = AppFiles.readText(new File(dir, "source.txt"));
            String source = "", zip = "";
            if (src != null) {
                for (String line : src.split("\n")) {
                    if (line.startsWith("source=")) source = line.substring(7).trim();
                    if (line.startsWith("zip=")) zip = line.substring(4).trim();
                }
            }
            return new Installed(DIR_PREFIX + dir.getName(), m.optString("name", dir.getName()), m.optString("driverVersion", ""),
                    m.optString("vendor", ""), source, zip, library);
        } catch (JSONException e) {
            return null;
        }
    }

    static void delete(Installed d) {
        if (d.value.startsWith(DIR_PREFIX)) {
            io.github.dezer04.b4s.pkg.GamePreparer.deleteTree(d.library.getParentFile());
        } else {
            //noinspection ResultOfMethodCallIgnored
            d.library.delete();
        }
    }

    // --- installing from a zip -----------------------------------------------------------------------

    /**
     * Checks an AdrenoTools zip (meta.json with a libraryName that is in the zip; minApi not above this
     * phone's Android) and unpacks its top-level files into the custom folder's <zip name>/ (replacing one of
     * the same name), with source.txt. Returns the installed driver.
     */
    static Installed install(File zip, String zipName, String source) throws IOException {
        if (zip.length() > MAX_ZIP) throw new Failure(Lang.t(R.string.driver_error_too_big_size, GameSource.gb(zip.length())));
        final JSONObject meta;
        try (ZipFile z = new ZipFile(zip)) {
            final ZipEntry m = z.getEntry("meta.json");
            if (m == null) throw new Failure(Lang.t(R.string.driver_error_no_meta));
            try (InputStream in = z.getInputStream(m)) {
                meta = new JSONObject(new String(readAll(in, 1 << 20), StandardCharsets.UTF_8));
            } catch (JSONException e) {
                throw new Failure(Lang.t(R.string.driver_error_bad_meta));
            }
            final String lib = meta.optString("libraryName");
            if (lib.isEmpty() || lib.contains("/") || lib.contains("\\") || !lib.endsWith(".so") || z.getEntry(lib) == null) {
                throw new Failure(Lang.t(R.string.driver_error_missing_library, lib));
            }
            final int minApi = meta.optInt("minApi", 0);
            if (minApi > Build.VERSION.SDK_INT) {
                throw new Failure(Lang.t(R.string.driver_error_api, minApi, Build.VERSION.SDK_INT));
            }
            String id = zipName.replaceAll("(?i)\\.zip$", "").replaceAll("[^A-Za-z0-9._-]", "_");
            if (id.isEmpty() || id.startsWith(".")) id = "driver_" + id;
            final File root = AppFiles.customDriverDir();
            final File dir = new File(root, id), tmp = new File(root, "." + id + ".tmp");
            io.github.dezer04.b4s.pkg.GamePreparer.deleteTree(tmp);
            if (!tmp.mkdirs()) throw new Failure(Lang.t(R.string.driver_error_mkdir, tmp));
            for (Enumeration<? extends ZipEntry> e = z.entries(); e.hasMoreElements(); ) {
                final ZipEntry entry = e.nextElement();
                final String n = entry.getName();
                // Top-level files only: no folders, no paths out of the driver's folder.
                if (entry.isDirectory() || n.contains("/") || n.contains("\\") || n.startsWith(".") || n.isEmpty()) continue;
                try (InputStream in = z.getInputStream(entry); OutputStream o = new FileOutputStream(new File(tmp, n))) {
                    final byte[] buf = new byte[1 << 16];
                    long total = 0;
                    for (int k; (k = in.read(buf)) > 0; ) {
                        total += k;
                        if (total > MAX_ZIP) throw new Failure(Lang.t(R.string.driver_error_content_too_big));
                        o.write(buf, 0, k);
                    }
                }
            }
            AppFiles.writeText(new File(tmp, "source.txt"), "source=" + source + "\nzip=" + zipName + "\ninstalled="
                    + new SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.ROOT).format(new Date()) + "\n");
            io.github.dezer04.b4s.pkg.GamePreparer.deleteTree(dir);
            if (!tmp.renameTo(dir)) throw new Failure(Lang.t(R.string.driver_error_move, dir));
            final Installed d = readFolder(dir);
            if (d == null) throw new Failure(Lang.t(R.string.driver_error_reread));
            return d;
        } catch (java.util.zip.ZipException e) {
            throw new Failure(Lang.t(R.string.driver_error_not_zip));
        }
    }

    // --- drivers the testers' phones showed working ----------------------------------------------------

    /**
     * B4S, 2026-12-07: direct links to the Mali (PanVK) builds that ran the game on the testers' phones, for the top of
     * "Unduh driver" (Adreno phones keep the bundled Turnip and the Turnip list below). Only builds with a public
     * download are listed; each entry's release text says where it was seen working.
     * - JimVulkan mali-panvk r10 (Mesa 27.0.0-devel, MIT): the only one that showed a picture on a Mali-G615 (Helio
     *   G100, MediaTek); menus on a Mali-G76 (Exynos 9820). Its notes fix MediaTek's black screen and swapchain
     *   ErrorInvalidExternalHandle. On a Mali-G57 it drew garbage, so it is not offered below the G6xx except Bifrost.
     * PanVK faux123 v1.1.9 (G57, G52) has no public download that could be checked: imported from a file.
     */
    /**
     * The Adreno models TurnipZ v0.5.0's device table names (Mesa 27.0.0-devel git-052b2a04bc): FD605-FD690, FD702-FD750
     * with the 704, 722 and 753 names, and the 810, 829, 830 and 840. Not the 825 (POCO F7) or the 732.
     */
    static boolean turnipZKnows(int adreno) {
        switch (adreno) {
            case 702: case 704: case 710: case 720: case 722: case 725: case 730: case 735: case 740: case 750: case 753:
            case 810: case 829: case 830: case 840:
                return true;
            default:
                return adreno >= 600 && adreno < 700;
        }
    }

    private static Remote turnipZ(String why) {
        return new Remote(Lang.t(R.string.driver_rec_turnipz, why), "turnipz-v0.5.0",
                "TurnipZ-0.5.0.zip", "https://github.com/AlexSanz0902/turnip-sd865-z/releases/download/v0.5.0/TurnipZ-0.5.0.zip",
                "2026-11-30", 2986440, false);
    }

    static List<Remote> recommended(String gpu) {
        final List<Remote> out = new ArrayList<>();
        // B4S, 2026-12-08: Adreno 8xx (Snapdragon 8s Gen 4's 825 in the POCO F7, the 8 Elite's 830): the bundled Turnip is
        // not verified there, so StevenMXZ's Turnip Gen8 builds (Mesa, MIT) go first. V37 ran a tester's Xiaomi 15 (8 Elite,
        // Android 17) on dev45 without a crash, battle 29 fps at a 30 cap; V39 is the newest (Mesa 27.0, Vulkan 1.4.367).
        if (DeviceInfo.adrenoModel(gpu) >= 800) {
            // B4S, 2026-12-08: on the POCO F7's 825, V39 stalled the GPU in three tester sessions (dev47, dev48.1: "SUBMITTED
            // WORK NOT FINISHED", then device lost). 2026-12-09: the Xiaomi 15's 830 lost the device on V39 too (1.0.1, a stage
            // load), so V37 goes first on every Adreno 8xx (it supports the 810-840, 829 included) and V39 says so.
            out.add(new Remote(Lang.t(R.string.driver_rec_gen8_v37, gpu),
                    "turnip-gen8-v37", "Turnip_Gen8_V37.zip",
                    "https://github.com/StevenMXZ/Adreno-Tools-Drivers/releases/download/v37/Turnip_Gen8_V37.zip",
                    "2026-09-30", 2767183, false));
            out.add(new Remote(Lang.t(R.string.driver_rec_gen8_v39), "turnip-gen8-v39",
                    "Turnip_Gen8_V39.zip", "https://github.com/StevenMXZ/Adreno-Tools-Drivers/releases/download/v39/Turnip_Gen8_V39.zip",
                    "2026-11-07", 2668050, false));
            if (turnipZKnows(DeviceInfo.adrenoModel(gpu))) out.add(turnipZ(Lang.t(R.string.driver_rec_try, gpu)));
            return out;
        }
        // B4S, 2026-12-08: TurnipZ (AlexSanz0902/turnip-sd865-z, Mesa-based). Its builds are tuned for the Adreno 650 and,
        // since v0.5.0, the 740. It ran a tester's POCO F4 (Adreno 650) 21 and 34 minutes without a crash (dev35 Kualitas
        // 28 fps, dev40 Seimbang 26 fps). The bundled Turnip lost the device there after 6-30 minutes, and on a realme GT
        // Master (642L) in its first minutes of an Ultimate battle. Offered on every GPU its device table names (owner,
        // 2026-12-08: the 7xx too, e.g. the POCO X6's 710).
        final int adreno = DeviceInfo.adrenoModel(gpu);
        if (turnipZKnows(adreno)) {
            out.add(turnipZ(Lang.t(adreno == 650 ? R.string.driver_rec_tested : R.string.driver_rec_try, gpu)));
            return out;
        }
        // B4S, 2026-12-09: Xclipse: JimVulkan's RADV port (MIT). A Galaxy S26 (Xclipse 960) played Tinggi at 60 fps on it.
        if (DeviceInfo.isXclipse(gpu)) {
            out.add(new Remote(Lang.t(R.string.driver_rec_xclipse), "radv-xclipse-v1.9.0",
                    "radv-xclipse-27.0.0-devel-cc87fdf.zip",
                    "https://github.com/JimVulkan/radv-xclipse/releases/download/v1.9.0/radv-xclipse-27.0.0-devel-cc87fdf.zip",
                    "2026-11-11", 4396585, false));
            return out;
        }
        if (!DeviceInfo.isMali(gpu)) return out;
        final int model = DeviceInfo.maliModel(gpu);
        // B4S, 2026-12-09: Mali-G925 (Dimensity 9500): adesyaefull's G925 build ran a tester's phone for hours without a
        // stall or a lost device (dev38-dev47); JimVulkan r10 lost the device in 12 s on Kualitas and froze at the title.
        if (model == 925) {
            out.add(new Remote(Lang.t(R.string.driver_rec_g925, gpu), "panvk-g925-v0.0.3",
                    "PanVK-Kbase-Android-g925-v13-csf-v0.0.3-Mesa-27.0.0-devel-eed0ec65125.zip",
                    "https://github.com/adesyaefull/panvk-kbase-android-g925-release/releases/download/v0.0.3-csf-20261206/"
                            + "PanVK-Kbase-Android-g925-v13-csf-v0.0.3-Mesa-27.0.0-devel-eed0ec65125.zip",
                    "2026-12-06", 4791184, false));
        }
        final boolean jim = model >= 600 || DeviceInfo.bifrostMali(gpu);
        if (jim) {
            out.add(new Remote(Lang.t(model >= 600 ? R.string.driver_rec_jim : R.string.driver_rec_jim_bifrost, gpu),
                    "jimvulkan-r10", "mali-panvk-27.0.0-devel-r10.zip",
                    "https://github.com/JimVulkan/mali-panvk/releases/download/v1.6.0/mali-panvk-27.0.0-devel-r10.zip",
                    "2026-11-04", 0, false));
        }
        return out;
    }

    // --- the releases on GitHub ------------------------------------------------------------------------

    /** The zips of every release, newest first; from a copy of under an hour unless `fresh`. */
    static List<Remote> releases(Context c, boolean fresh) throws IOException {
        final File cache = new File(c.getCacheDir(), "driver-releases.json");
        String json = null;
        if (!fresh && cache.isFile() && System.currentTimeMillis() - cache.lastModified() < CACHE_MS) {
            json = AppFiles.readText(cache);
        }
        if (json == null) {
            json = fetch(RELEASES_URL);
            AppFiles.writeText(cache, json);
        }
        final List<Remote> out = new ArrayList<>();
        try {
            final JSONArray rs = new JSONArray(json);
            for (int i = 0; i < rs.length(); i++) {
                final JSONObject r = rs.getJSONObject(i);
                if (r.optBoolean("draft")) continue;
                final String name = r.optString("name", r.optString("tag_name"));
                final String date = r.optString("published_at", "");
                final JSONArray assets = r.optJSONArray("assets");
                for (int k = 0; assets != null && k < assets.length(); k++) {
                    final JSONObject a = assets.getJSONObject(k);
                    final String file = a.optString("name");
                    if (!file.toLowerCase(Locale.ROOT).endsWith(".zip")) continue;
                    out.add(new Remote(name, r.optString("tag_name"), file, a.optString("browser_download_url"),
                            date.length() >= 10 ? date.substring(0, 10) : date, a.optLong("size"), r.optBoolean("prerelease")));
                }
            }
        } catch (JSONException e) {
            //noinspection ResultOfMethodCallIgnored
            cache.delete();
            throw new Failure(Lang.t(R.string.driver_error_list));
        }
        return out;
    }

    private static String fetch(String url) throws IOException {
        final HttpURLConnection http = open(url);
        try {
            final int code = http.getResponseCode();
            if (code == 403 || code == 429) {
                final String left = http.getHeaderField("X-RateLimit-Remaining");
                final String reset = http.getHeaderField("X-RateLimit-Reset");
                if ("0".equals(left) && reset != null) {
                    final String at = new SimpleDateFormat("HH:mm", Locale.ROOT).format(new Date(Long.parseLong(reset) * 1000));
                    throw new Failure(Lang.t(R.string.driver_error_rate_limit, at));
                }
                throw new Failure(Lang.t(R.string.driver_error_refused, code));
            }
            if (code != 200) throw new Failure(Lang.t(R.string.driver_error_http, code));
            try (InputStream in = http.getInputStream()) {
                return new String(readAll(in, 8 << 20), StandardCharsets.UTF_8);
            }
        } catch (UnknownHostException | SocketTimeoutException | java.net.ConnectException e) {
            throw new Failure(Lang.t(R.string.driver_error_offline));
        } finally {
            http.disconnect();
        }
    }

    /** Progress of a download: bytes so far and in all (-1 unknown). */
    interface Progress {
        void update(long done, long total);
    }

    /** Downloads a release zip into `out`; stops early when `cancel` is set (the file is removed then). */
    static void download(Remote r, File out, Progress p, AtomicBoolean cancel) throws IOException {
        final HttpURLConnection http;
        try {
            http = open(r.url);
        } catch (UnknownHostException | SocketTimeoutException | java.net.ConnectException e) {
            throw new Failure(Lang.t(R.string.driver_error_offline));
        }
        try {
            final int code = http.getResponseCode();
            if (code != 200) throw new Failure(Lang.t(R.string.driver_error_download_http, code));
            final long total = http.getContentLengthLong();
            if (total > MAX_ZIP) throw new Failure(Lang.t(R.string.driver_error_too_big));
            try (InputStream in = http.getInputStream(); OutputStream o = new FileOutputStream(out)) {
                final byte[] buf = new byte[1 << 16];
                long done = 0;
                for (int k; (k = in.read(buf)) > 0; ) {
                    if (cancel.get()) throw new Failure(Lang.t(R.string.common_cancelled));
                    o.write(buf, 0, k);
                    done += k;
                    if (done > MAX_ZIP) throw new Failure(Lang.t(R.string.driver_error_too_big));
                    p.update(done, total);
                }
            }
        } catch (UnknownHostException | SocketTimeoutException | java.net.ConnectException e) {
            //noinspection ResultOfMethodCallIgnored
            out.delete();
            throw new Failure(Lang.t(R.string.driver_error_connection_lost));
        } catch (IOException e) {
            //noinspection ResultOfMethodCallIgnored
            out.delete();
            throw e instanceof Failure ? e : new Failure(Lang.t(R.string.driver_error_download, e.getMessage()));
        } finally {
            http.disconnect();
        }
    }

    private static HttpURLConnection open(String url) throws IOException {
        final HttpURLConnection http = (HttpURLConnection) new URL(url).openConnection();
        http.setConnectTimeout(15000);
        http.setReadTimeout(30000);
        http.setInstanceFollowRedirects(true);
        http.setRequestProperty("User-Agent", "B4S-Android/" + BuildConfig.VERSION_NAME);
        http.setRequestProperty("Accept", url.startsWith("https://api.github.com/") ? "application/vnd.github+json" : "*/*");
        return http;
    }

    private static byte[] readAll(InputStream in, int limit) throws IOException {
        final java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
        final byte[] buf = new byte[1 << 16];
        for (int k; (k = in.read(buf)) > 0; ) {
            out.write(buf, 0, k);
            if (out.size() > limit) throw new Failure(Lang.t(R.string.driver_error_response_too_big));
        }
        return out.toByteArray();
    }
}
