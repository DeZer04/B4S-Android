package io.github.dezer04.b4s;

import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.content.pm.SigningInfo;
import android.os.Build;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.SocketException;
import java.net.SocketTimeoutException;
import java.net.URL;
import java.net.UnknownHostException;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Date;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * B4S, 2026-12-08: updates from the project's GitHub releases (after the sibling port's Updater, U3Wii-Android, same
 * author). docs/release/UPDATER.md says how to publish a release the app sees.
 *
 * <ul>
 * <li><b>The list:</b> api.github.com/repos/PotatoRecomp/B4S-Android/releases, pre-releases included (not releases/latest,
 *     which leaves them out). While the repository is private GitHub answers 404 to an app without a login: that, a 401 or
 *     403, the rate limit, no network and an unreadable answer are all "no update" without an error (one log line). The
 *     same build then works once the repository is public.</li>
 * <li><b>The versionCode rule:</b> a release is newer when the versionCode it declares is higher than this build's
 *     (BuildConfig.VERSION_CODE); versionNames are never compared. It declares it with {@code b4s-version-code: N} in its
 *     text (best in an HTML comment, which GitHub does not show), else {@code (code N)} or {@code (build N)} in its title,
 *     else {@code (code N)} in its text. A release without one is skipped. After the download the APK's own versionCode
 *     must be higher than the installed one too (checkApk).</li>
 * <li><b>The APK:</b> the release's one asset named {@code b4s-*.apk} (with several, the one ending
 *     {@code -android-arm64.apk}). Its version for the screen comes from its name ({@code b4s-<versionName>[-android-arm64].apk}).
 *     B4S, 2026-12-09: B4S Lite takes {@code b4slite-*.apk} instead (BuildConfig.APK_PREFIX), so one release carries both
 *     editions and each app sees only its own. B4S, 2026-12-10: the ARMv8.0 build (BuildConfig.CPU_V80) takes only the
 *     asset ending {@code -android-armv8.0.apk}, which the normal build never takes; a release without one has no update
 *     for it.</li>
 * <li><b>SHA-256:</b> from a {@code <apk>.sha256} asset (or SHA256SUMS), a "SHA-256: &lt;hex&gt;" line in the text, and
 *     GitHub's own digest of the asset; the download must match every one given. Without any, UpdateFlow asks first.</li>
 * <li><b>Where from:</b> the list only from api.github.com, the APK and its checksum only from a release download path on
 *     github.com and the hosts GitHub redirects those to (objects / release-assets.githubusercontent.com), all over HTTPS;
 *     redirects are followed by hand so each hop is checked. A test override (debug.b4s.update_url) allows its own origin.</li>
 * <li><b>Install:</b> the APK is downloaded to the app's cache, checked (SHA-256, package name, versionCode, the same
 *     signing key as the installed app), then handed to a PackageInstaller session; UpdateReceiver hears the result.</li>
 * </ul>
 * B4S, 2026-12-10 (agent I18N): the player's sentences are string resources (update_*, Lang); the logcat lines stay English.
 * What the last check said is kept as a code (NOTE_CODE_KEY) and worded in the launcher's language when shown (lastNote).
 */
final class Updater {
    static final String TAG = "B4S/update";
    static final String REPO = "PotatoRecomp/B4S-Android";
    static final String RELEASES_URL = "https://api.github.com/repos/" + REPO + "/releases?per_page=20";
    static final String RELEASES_PAGE = "https://github.com/" + REPO + "/releases";
    /** Testing: `adb shell setprop debug.b4s.update_url http://127.0.0.1:8765/releases.json` (docs/release/UPDATER.md). */
    static final String DEBUG_PROPERTY = "debug.b4s.update_url";
    /** Testing too: the same URL as a line of /sdcard/B4S/env.txt. */
    static final String DEBUG_ENV = "B4S_UPDATE_URL";

    /** Preferences: "Cek update otomatis" (on unless turned off), the last check, what it found. */
    static final String AUTO_KEY = "update_auto";
    private static final String CHECKED_KEY = "update_checked_at", FOUND_CODE_KEY = "update_found_code",
            FOUND_VERSION_KEY = "update_found_version", NOTE_KEY = "update_last_note";
    /**
     * B4S, 2026-12-10 (agent I18N): the last check's outcome as a code, worded when shown (lastNote): "none", "found:<label>",
     * "problem:<reason>" (REASON_*, or "http <status>"). NOTE_KEY held the words (Indonesian) before; read only without it.
     */
    private static final String NOTE_CODE_KEY = "update_note_code";
    /** Check.reason's codes (a few words for Tentang's line: reasonText). */
    static final String REASON_BLOCKED = "blocked", REASON_OFFLINE = "offline", REASON_UNREADABLE = "unreadable",
            REASON_PRIVATE = "private", REASON_RATE_LIMIT = "rate-limit", REASON_REFUSED = "refused";
    /** The quiet check runs at most this often (when the launcher opens). */
    static final long AUTO_INTERVAL_MS = 12L * 60 * 60 * 1000;

    /** The ARMv8.0 build's asset (docs/research/armv80-2026-12-10.md); this build's own marked one. */
    private static final String V80_SUFFIX = "-android-armv8.0.apk";
    private static final String APK_SUFFIX = BuildConfig.CPU_V80 ? V80_SUFFIX : "-android-arm64.apk";
    private static final Set<String> DOWNLOAD_HOSTS = new HashSet<>(Arrays.asList("github.com",
            "objects.githubusercontent.com", "release-assets.githubusercontent.com"));
    private static final Pattern RELEASE_DOWNLOAD = Pattern.compile("^/[^/]+/[^/]+/releases/download/");
    /** This edition's release asset: b4s-*.apk, B4S Lite's b4slite-*.apk (BuildConfig.APK_PREFIX: letters, digits, '-'). */
    private static final String APK_PREFIX = BuildConfig.APK_PREFIX;
    private static final Pattern APK_NAME = Pattern.compile("(?i)" + APK_PREFIX + "(.+?)(?:-android-arm64|-android-armv8\\.0)?\\.apk");
    private static final Pattern CODE_MARK = Pattern.compile("(?i)b4s-version-code\\s*[:=]\\s*(\\d{1,9})");
    private static final Pattern CODE_TITLE = Pattern.compile("(?i)\\(\\s*(?:code|build|versionCode)\\s*[:=]?\\s*(\\d{1,9})\\s*\\)");
    private static final Pattern CODE_BODY = Pattern.compile("(?i)\\(\\s*(?:code|versionCode)\\s*[:=]?\\s*(\\d{1,9})\\s*\\)");
    private static final Pattern SHA_TEXT = Pattern.compile("(?i)sha-?256[^0-9a-z\\n]{0,12}([0-9a-f]{64})(?![0-9a-f])");
    private static final Pattern HEX64 = Pattern.compile("(?i)(?<![0-9a-f])([0-9a-f]{64})(?![0-9a-f])");
    private static final int MAX_JSON = 4 << 20, MAX_REDIRECTS = 5, TIMEOUT_MS = 20000;
    private static final long MAX_APK = 1L << 30, SPACE_MARGIN = 64L << 20;

    private static String lastLogged;

    private Updater() {}

    /** One release that carries an APK for this app. */
    static final class Release {
        String tag = "", title = "", body = "", pageUrl = "", published = "";
        boolean prerelease;
        /** The versionCode it declares (the rule above); 0: none, and the release is skipped. */
        int code;
        /** "0.1.3-dev45", from the APK's name, else the tag without "v" or "dev-". */
        String version = "";
        String apkName, apkUrl;
        long size = -1;
        /** Expected SHA-256 (lowercase hex): from the release text, from GitHub's digest of the asset; null when absent. */
        String textSha256, digestSha256;
        /** The checksum asset (`<apk>.sha256`, SHA256SUMS) to read the expected hash from; null when there is none. */
        String sha256Url;

        boolean hasChecksum() {
            return textSha256 != null || digestSha256 != null || sha256Url != null;
        }

        /** "v0.1.3-dev45 (build 71)", as Tentang names the installed one. */
        String label() {
            return "v" + version + " (build " + code + ")";
        }
    }

    /** What a check found. */
    static final class Check {
        /** The releases newer than this build, newest (highest versionCode) first; empty: none. */
        final List<Release> newer = new ArrayList<>();
        /** Why the list could not be read, a sentence for "Cek Update"'s sheet; null when it was read. */
        String problem;
        /** The same as a code (REASON_*, "http 500"; reasonText words it for Tentang's line), also in the log lines. */
        String reason;

        Release best() {
            return newer.isEmpty() ? null : newer.get(0);
        }
    }

    /** A download or install that cannot go on, with the sentence the player reads. */
    static final class Failure extends IOException {
        static final int OTHER = 0, CANCELLED = 1, WRONG_KEY = 2;
        final int kind;

        Failure(String message) {
            this(OTHER, message);
        }

        Failure(int kind, String message) {
            super(message);
            this.kind = kind;
        }
    }

    /** A URL outside the allowed hosts. */
    private static final class Blocked extends IOException {
        Blocked(URL u) {
            super("host not allowed: " + u.getProtocol() + "://" + u.getHost());
        }
    }

    interface Progress {
        /** A step without a size ("Memeriksa SHA-256…"), in the launcher's language. */
        void step(String text);

        /** Bytes of the APK so far, and in all (-1: unknown). */
        void bytes(long done, long total);
    }

    // --- the check -------------------------------------------------------------------------------------------------

    /** Reads the release list. Never throws: a list it cannot read is a Check with `problem` set. Off the main thread. */
    static Check check(Context c) {
        final Check out = new Check();
        final String url = releasesUrl(c);
        HttpURLConnection http = null;
        try {
            http = connect(c, url, true);
            final int status = http.getResponseCode();
            if (status != HttpURLConnection.HTTP_OK) {
                quiet(out, http, status);
                logOnce("check " + url + ": HTTP " + status + ", no update (" + out.reason + ")");
                return out;
            }
            final String text = new String(readAll(http.getInputStream(), MAX_JSON), StandardCharsets.UTF_8).trim();
            // The list of releases, or one release object (a test server).
            final JSONArray list = text.startsWith("[") ? new JSONArray(text) : new JSONArray().put(new JSONObject(text));
            final List<String> skipped = new ArrayList<>();
            int apks = 0;
            for (int i = 0; i < list.length(); i++) {
                final JSONObject json = list.optJSONObject(i);
                final Release r = json != null ? parse(json) : null;
                if (r == null) continue; // a draft, or no APK
                apks++;
                if (r.code <= 0) {
                    skipped.add(r.tag);
                } else if (r.code > BuildConfig.VERSION_CODE) {
                    out.newer.add(r);
                }
            }
            out.newer.sort((x, y) -> Integer.compare(y.code, x.code));
            final Release best = out.best();
            logOnce("check " + url + ": " + list.length() + " releases, " + apks + " with an APK"
                    + (skipped.isEmpty() ? "" : ", skipped without a versionCode: " + skipped)
                    + (best != null ? "; newer: " + best.tag + " code " + best.code + " " + best.apkName
                    + (best.hasChecksum() ? "" : " (no SHA-256)") : "; none newer than code " + BuildConfig.VERSION_CODE));
        } catch (Blocked e) {
            out.problem = Lang.t(R.string.update_problem_blocked, e.getMessage());
            out.reason = REASON_BLOCKED;
            logOnce("check " + url + ": " + e.getMessage());
        } catch (UnknownHostException | SocketException | SocketTimeoutException | javax.net.ssl.SSLException e) {
            out.problem = Lang.t(R.string.update_problem_offline);
            out.reason = REASON_OFFLINE;
            logOnce("check " + url + ": offline (" + e.getClass().getSimpleName() + ")");
        } catch (IOException | JSONException | RuntimeException e) {
            out.problem = Lang.t(R.string.update_problem_unreadable);
            out.reason = REASON_UNREADABLE;
            logOnce("check " + url + ": " + e);
        } finally {
            if (http != null) http.disconnect();
        }
        return out;
    }

    /** A list GitHub did not give: private or missing repository, the rate limit, a server error. */
    private static void quiet(Check out, HttpURLConnection http, int status) {
        if (status == HttpURLConnection.HTTP_NOT_FOUND || status == HttpURLConnection.HTTP_UNAUTHORIZED) {
            out.problem = Lang.t(R.string.update_problem_private);
            out.reason = REASON_PRIVATE;
            return;
        }
        if (status == HttpURLConnection.HTTP_FORBIDDEN || status == 429) {
            final String left = http.getHeaderField("X-RateLimit-Remaining");
            final String reset = http.getHeaderField("X-RateLimit-Reset");
            if ("0".equals(left) || status == 429) {
                String at = null;
                try {
                    if (reset != null) {
                        at = new SimpleDateFormat("HH:mm", Locale.ROOT).format(new Date(Long.parseLong(reset.trim()) * 1000));
                    }
                } catch (NumberFormatException ignored) {
                    // no time then
                }
                out.problem = at == null ? Lang.t(R.string.update_problem_rate_limit) : Lang.t(R.string.update_problem_rate_limit_at, at);
                out.reason = REASON_RATE_LIMIT;
                return;
            }
            out.problem = Lang.t(R.string.update_problem_refused);
            out.reason = REASON_REFUSED;
            return;
        }
        out.problem = Lang.t(R.string.update_problem_http, status);
        out.reason = "http " + status;
    }

    /** One GitHub release, or null for a draft or one without our APK. */
    static Release parse(JSONObject json) {
        if (json.optBoolean("draft", false)) return null;
        final Release r = new Release();
        r.tag = text(json, "tag_name");
        r.title = text(json, "name");
        r.body = text(json, "body");
        r.prerelease = json.optBoolean("prerelease", false);
        r.pageUrl = text(json, "html_url");
        r.published = text(json, "published_at");
        final JSONArray assets = json.optJSONArray("assets");
        final List<JSONObject> apks = new ArrayList<>();
        final Map<String, JSONObject> byName = new HashMap<>();
        for (int i = 0; assets != null && i < assets.length(); i++) {
            final JSONObject asset = assets.optJSONObject(i);
            if (asset == null) continue;
            final String state = text(asset, "state");
            if (!state.isEmpty() && !"uploaded".equals(state)) continue; // still uploading
            final String name = text(asset, "name").toLowerCase(Locale.ROOT);
            byName.put(name, asset);
            if (name.startsWith(APK_PREFIX) && name.endsWith(".apk") && name.endsWith(V80_SUFFIX) == BuildConfig.CPU_V80) apks.add(asset);
        }
        JSONObject apk = apks.size() == 1 ? apks.get(0) : null;
        if (apks.size() > 1) {
            for (JSONObject a : apks) {
                if (!text(a, "name").toLowerCase(Locale.ROOT).endsWith(APK_SUFFIX)) continue;
                if (apk != null) { // two marked ones: no way to tell
                    apk = null;
                    break;
                }
                apk = a;
            }
            if (apk == null) logOnce("release " + r.tag + ": " + apks.size() + " " + APK_PREFIX + "*.apk assets and not one " + APK_SUFFIX + ": skipped");
        }
        if (apk == null) return null;
        r.apkName = text(apk, "name");
        r.apkUrl = text(apk, "browser_download_url");
        r.size = apk.optLong("size", -1);
        final String digest = text(apk, "digest");
        if (digest.toLowerCase(Locale.ROOT).startsWith("sha256:")) r.digestSha256 = hex64(digest.substring(7));
        final String lower = r.apkName.toLowerCase(Locale.ROOT);
        final String stem = lower.substring(0, lower.length() - 4);
        for (String n : new String[] {lower + ".sha256", stem + ".sha256", lower + ".sha256sum", "sha256sums", "sha256sums.txt",
                "checksums.txt"}) {
            final JSONObject sum = byName.get(n);
            if (sum != null && !text(sum, "browser_download_url").isEmpty()) {
                r.sha256Url = text(sum, "browser_download_url");
                break;
            }
        }
        r.textSha256 = textSha256(r.body, r.apkName, r.tag);
        r.code = versionCode(r.body, r.title);
        final Matcher v = APK_NAME.matcher(r.apkName);
        r.version = v.matches() ? v.group(1) : r.tag.replaceFirst("(?i)^(v|dev-)", "");
        if (r.version.isEmpty()) r.version = r.tag;
        return r;
    }

    /** The versionCode a release declares (see the class comment), or 0. */
    static int versionCode(String body, String title) {
        for (Object[] rule : new Object[][] {{CODE_MARK, body}, {CODE_TITLE, title}, {CODE_BODY, body}}) {
            final Matcher m = ((Pattern) rule[0]).matcher((String) rule[1]);
            if (m.find()) {
                try {
                    return Integer.parseInt(m.group(1));
                } catch (NumberFormatException ignored) {
                    return 0;
                }
            }
        }
        return 0;
    }

    /**
     * The SHA-256 a release text gives ("SHA-256: hex", "sha256 `hex`", in any case): the one value, or the one on a line
     * that names the APK; null when there is none or it is not clear which.
     */
    private static String textSha256(String body, String apkName, String tag) {
        final Set<String> all = new LinkedHashSet<>(), named = new LinkedHashSet<>();
        final String apk = apkName.toLowerCase(Locale.ROOT);
        for (String line : body.split("\n")) {
            final Matcher m = SHA_TEXT.matcher(line);
            while (m.find()) {
                final String hash = m.group(1).toLowerCase(Locale.ROOT);
                all.add(hash);
                if (line.toLowerCase(Locale.ROOT).contains(apk)) named.add(hash);
            }
        }
        if (all.size() == 1) return all.iterator().next();
        if (named.size() == 1) return named.iterator().next();
        if (!all.isEmpty()) logOnce("release " + tag + ": " + all.size() + " SHA-256 values in its text, none tied to " + apkName + ": not used");
        return null;
    }

    // --- what the launcher keeps ---------------------------------------------------------------------------------------

    static boolean autoCheck(Context c) {
        return AppFiles.prefs(c).getBoolean(AUTO_KEY, true);
    }

    /**
     * "Cek update otomatis" is on and the last check is at least 12 hours old (or in the future: the clock moved). With a
     * test URL set (overrideUrl) every launcher open checks, so the quiet path can be tried without waiting.
     */
    static boolean autoDue(Context c) {
        if (!autoCheck(c)) return false;
        if (!overrideUrl(c).isEmpty()) return true;
        final long last = lastChecked(c), now = System.currentTimeMillis();
        return last <= 0 || last > now || now - last >= AUTO_INTERVAL_MS;
    }

    static long lastChecked(Context c) {
        return AppFiles.prefs(c).getLong(CHECKED_KEY, 0);
    }

    /** A check started: the next quiet one waits 12 hours, whatever it finds (an offline phone does not ask at every open). */
    static void markChecked(Context c) {
        AppFiles.prefs(c).edit().putLong(CHECKED_KEY, System.currentTimeMillis()).apply();
    }

    /** Keeps what a check found for Beranda's row and Tentang's line; a list it could not read keeps the earlier find. */
    static void remember(Context c, Check check) {
        final SharedPreferences.Editor e = AppFiles.prefs(c).edit().remove(NOTE_KEY);
        final Release best = check.best();
        if (check.problem != null) {
            e.putString(NOTE_CODE_KEY, "problem:" + check.reason);
        } else if (best != null) {
            e.putInt(FOUND_CODE_KEY, best.code).putString(FOUND_VERSION_KEY, best.version)
                    .putString(NOTE_CODE_KEY, "found:" + best.label());
        } else {
            e.remove(FOUND_CODE_KEY).remove(FOUND_VERSION_KEY).putString(NOTE_CODE_KEY, "none");
        }
        e.apply();
    }

    /** "v0.1.3-dev45 (build 71)": the newer release the last check found, until it is installed; else null. */
    static String foundVersion(Context c) {
        final SharedPreferences p = AppFiles.prefs(c);
        final int code = p.getInt(FOUND_CODE_KEY, 0);
        if (code <= BuildConfig.VERSION_CODE) return null;
        return "v" + p.getString(FOUND_VERSION_KEY, "?") + " (build " + code + ")";
    }

    /**
     * What the last check said, a few words for Tentang ("belum ada update.", "no update yet.") in the launcher's language, or
     * null before the first one. A note from before NOTE_CODE_KEY (Indonesian words) is shown only in Bahasa Indonesia.
     */
    static String lastNote(Context c) {
        final SharedPreferences p = AppFiles.prefs(c);
        final String code = p.getString(NOTE_CODE_KEY, null);
        if (code == null) return Lang.english() ? null : p.getString(NOTE_KEY, null);
        if (code.startsWith("found:")) return Lang.t(R.string.update_note_found, code.substring(6));
        if (code.startsWith("problem:")) return Lang.t(R.string.update_note_problem, reasonText(code.substring(8)));
        return Lang.t(R.string.update_note_none);
    }

    /** A Check.reason code in a few words ("tidak ada koneksi", "no connection"); "http 500" as "HTTP 500". */
    static String reasonText(String reason) {
        switch (reason) {
            case REASON_BLOCKED: return Lang.t(R.string.update_reason_blocked);
            case REASON_OFFLINE: return Lang.t(R.string.update_reason_offline);
            case REASON_UNREADABLE: return Lang.t(R.string.update_reason_unreadable);
            case REASON_PRIVATE: return Lang.t(R.string.update_reason_private);
            case REASON_RATE_LIMIT: return Lang.t(R.string.update_reason_rate_limit);
            case REASON_REFUSED: return Lang.t(R.string.update_reason_refused);
            default: return reason.toUpperCase(Locale.ROOT);
        }
    }

    // --- download, check, install -------------------------------------------------------------------------------------

    /** May the app hand APKs to the installer? If not, the player turns it on in the system's settings. */
    static boolean canInstall(Context c) {
        return c.getPackageManager().canRequestPackageInstalls();
    }

    static File cacheDir(Context c) {
        return new File(c.getCacheDir(), "update");
    }

    /** Removes what a download left behind (one stopped by the process ending). */
    static void clearCache(Context c) {
        final File[] files = cacheDir(c).listFiles();
        if (files == null) return;
        for (File f : files) {
            //noinspection ResultOfMethodCallIgnored
            f.delete();
        }
    }

    /**
     * Downloads the release's APK into the app's cache and checks its SHA-256 against every one the release gives.
     * Returns the file; throws Failure with a sentence for the player. Off the main thread.
     */
    static File download(Context c, Release r, Progress progress, AtomicBoolean cancel) throws IOException {
        final File dir = cacheDir(c);
        clearCache(c);
        if (!dir.isDirectory() && !dir.mkdirs()) throw new Failure(Lang.t(R.string.update_fail_temp_folder));
        if (r.size > MAX_APK) throw new Failure(Lang.t(R.string.update_fail_too_large));
        final long free = dir.getUsableSpace();
        if (r.size > 0 && free < r.size + SPACE_MARGIN) {
            throw new Failure(Lang.t(R.string.update_fail_space, mb(r.size + SPACE_MARGIN), mb(free)));
        }
        final Set<String> expected = new LinkedHashSet<>();
        if (r.sha256Url != null) {
            progress.step(Lang.t(R.string.update_step_sha_fetch));
            expected.add(fetchSha256(c, r));
        }
        if (r.textSha256 != null) expected.add(r.textSha256);
        if (r.digestSha256 != null) expected.add(r.digestSha256);
        if (expected.size() > 1) {
            logOnce("release " + r.tag + ": SHA-256 values differ: " + expected);
            throw new Failure(Lang.t(R.string.update_fail_sha_sources));
        }
        final File part = new File(dir, "b4s-update.apk.part");
        final MessageDigest sha = sha256();
        long done = 0;
        progress.step(Lang.t(R.string.update_step_connecting));
        try {
            final HttpURLConnection http;
            try {
                http = connect(c, r.apkUrl, false);
            } catch (Blocked e) {
                throw new Failure(Lang.t(R.string.update_fail_download_blocked, e.getMessage()));
            }
            try {
                final int status = http.getResponseCode();
                if (status != HttpURLConnection.HTTP_OK) throw new Failure(Lang.t(R.string.update_fail_http, status));
                final long total = r.size > 0 ? r.size : http.getContentLengthLong();
                if (total > MAX_APK) throw new Failure(Lang.t(R.string.update_fail_too_large));
                try (InputStream in = http.getInputStream(); OutputStream out = new FileOutputStream(part)) {
                    final byte[] buf = new byte[1 << 16];
                    long shown = -1;
                    for (int n; (n = in.read(buf)) > 0; ) {
                        if (cancel.get()) throw new Failure(Failure.CANCELLED, Lang.t(R.string.common_cancelled));
                        out.write(buf, 0, n);
                        sha.update(buf, 0, n);
                        done += n;
                        if (done > MAX_APK || (r.size > 0 && done > r.size)) {
                            throw new Failure(Lang.t(R.string.update_fail_larger));
                        }
                        if (shown < 0 || done - shown >= (256 << 10)) {
                            shown = done;
                            progress.bytes(done, total);
                        }
                    }
                }
                progress.bytes(done, total);
            } finally {
                http.disconnect();
            }
            if (r.size > 0 && done != r.size) throw new Failure(Lang.t(R.string.update_fail_incomplete, mb(done), mb(r.size)));
        } catch (Failure e) {
            //noinspection ResultOfMethodCallIgnored
            part.delete();
            throw e;
        } catch (UnknownHostException | SocketException | SocketTimeoutException | javax.net.ssl.SSLException e) {
            //noinspection ResultOfMethodCallIgnored
            part.delete();
            throw new Failure(Lang.t(R.string.update_fail_connection_lost));
        } catch (IOException e) {
            //noinspection ResultOfMethodCallIgnored
            part.delete();
            throw new Failure(Lang.t(R.string.update_fail_download, e.getMessage()));
        }
        progress.step(Lang.t(R.string.update_step_sha_check));
        final String got = hex(sha.digest());
        if (!expected.isEmpty() && !expected.contains(got)) {
            //noinspection ResultOfMethodCallIgnored
            part.delete();
            Log.w(TAG, "download " + r.apkName + ": sha256 " + got + ", the release says " + expected);
            throw new Failure(Lang.t(R.string.update_fail_sha_mismatch));
        }
        final File apk = new File(dir, "b4s-update.apk");
        if (!part.renameTo(apk)) {
            //noinspection ResultOfMethodCallIgnored
            part.delete();
            throw new Failure(Lang.t(R.string.update_fail_save));
        }
        Log.i(TAG, "downloaded " + r.apkName + " (" + done + " bytes) sha256 " + got
                + (expected.isEmpty() ? ", the release gives no SHA-256 (the player agreed)" : ", matches the release"));
        return apk;
    }

    /** The checksum asset's hash for the APK: the line that names it, else its only hash. */
    private static String fetchSha256(Context c, Release r) throws IOException {
        final HttpURLConnection http;
        try {
            http = connect(c, r.sha256Url, false);
        } catch (Blocked e) {
            throw new Failure(Lang.t(R.string.update_fail_sha_blocked, e.getMessage()));
        } catch (IOException e) {
            throw new Failure(Lang.t(R.string.update_fail_sha_offline));
        }
        try {
            final int status = http.getResponseCode();
            if (status != HttpURLConnection.HTTP_OK) throw new Failure(Lang.t(R.string.update_fail_sha_http, status));
            final String text = new String(readAll(http.getInputStream(), 64 << 10), StandardCharsets.UTF_8);
            final String apk = r.apkName.toLowerCase(Locale.ROOT);
            final Set<String> all = new LinkedHashSet<>();
            for (String line : text.split("\n")) {
                final Matcher m = HEX64.matcher(line);
                if (!m.find()) continue;
                final String hash = m.group(1).toLowerCase(Locale.ROOT);
                if (line.toLowerCase(Locale.ROOT).contains(apk)) return hash;
                all.add(hash);
            }
            if (all.size() == 1) return all.iterator().next();
            throw new Failure(Lang.t(R.string.update_fail_sha_unnamed, r.apkName));
        } catch (Failure e) {
            throw e;
        } catch (IOException e) {
            throw new Failure(Lang.t(R.string.update_fail_sha_offline));
        } finally {
            http.disconnect();
        }
    }

    /**
     * The downloaded APK before it goes to the installer: this app's package, a higher versionCode than the installed one,
     * and the installed app's signing key (Android refuses an update signed otherwise; this says why in words).
     */
    static void checkApk(Context c, File apk, Release r) throws Failure {
        final PackageManager pm = c.getPackageManager();
        final PackageInfo info = pm.getPackageArchiveInfo(apk.getPath(), PackageManager.GET_SIGNING_CERTIFICATES);
        if (info == null) throw new Failure(Lang.t(R.string.update_fail_not_apk));
        if (!c.getPackageName().equals(info.packageName)) {
            throw new Failure(Lang.t(R.string.update_fail_other_package, info.packageName));
        }
        long installed = BuildConfig.VERSION_CODE;
        try {
            installed = pm.getPackageInfo(c.getPackageName(), 0).getLongVersionCode();
        } catch (PackageManager.NameNotFoundException ignored) {
            // BuildConfig's then
        }
        final long code = info.getLongVersionCode();
        if (code <= installed) {
            throw new Failure(Lang.t(R.string.update_fail_not_newer, code, installed));
        }
        if (code != r.code) Log.w(TAG, "release " + r.tag + " declares code " + r.code + ", its APK has " + code);
        final Boolean same = sameSigner(c, info);
        if (Boolean.FALSE.equals(same)) {
            Log.w(TAG, "release " + r.tag + ": signed with another key");
            throw new Failure(Failure.WRONG_KEY, Lang.t(R.string.update_fail_wrong_key));
        }
        if (same == null) Log.w(TAG, "release " + r.tag + ": signer not readable, the installer decides");
    }

    /** True when the APK carries the installed app's signing certificate (or its lineage does), null when unreadable. */
    private static Boolean sameSigner(Context c, PackageInfo archive) {
        try {
            final PackageInfo mine = c.getPackageManager().getPackageInfo(c.getPackageName(), PackageManager.GET_SIGNING_CERTIFICATES);
            final Signature[] ours = signers(mine.signingInfo), theirs = signers(archive.signingInfo);
            if (ours == null || theirs == null || ours.length == 0 || theirs.length == 0) return null;
            for (Signature o : ours) {
                for (Signature t : theirs) {
                    if (o.equals(t)) return true;
                }
            }
            return false;
        } catch (PackageManager.NameNotFoundException | RuntimeException e) {
            return null;
        }
    }

    private static Signature[] signers(SigningInfo s) {
        if (s == null) return null;
        return s.hasMultipleSigners() ? s.getApkContentsSigners() : s.getSigningCertificateHistory();
    }

    /**
     * Hands the checked APK to a PackageInstaller session and commits it; UpdateReceiver hears the result (the system's
     * confirmation first). The cache file is removed either way. Off the main thread.
     */
    static void install(Context c, File apk) throws IOException {
        final PackageInstaller installer = c.getPackageManager().getPackageInstaller();
        final PackageInstaller.SessionParams params = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        params.setAppPackageName(c.getPackageName());
        params.setSize(apk.length());
        params.setInstallReason(PackageManager.INSTALL_REASON_USER);
        if (Build.VERSION.SDK_INT >= 31) {
            // When this app is the installer of record, Android 12+ may skip the confirmation; otherwise it asks.
            params.setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_NOT_REQUIRED);
        }
        final int id = installer.createSession(params);
        boolean committed = false;
        try (PackageInstaller.Session session = installer.openSession(id)) {
            try (InputStream in = new FileInputStream(apk); OutputStream out = session.openWrite("base.apk", 0, apk.length())) {
                final byte[] buf = new byte[1 << 16];
                for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
                session.fsync(out);
            }
            final Intent result = new Intent(c, UpdateReceiver.class);
            final PendingIntent sender = PendingIntent.getBroadcast(c, id, result,
                    PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_MUTABLE);
            session.commit(sender.getIntentSender());
            committed = true;
            Log.i(TAG, "install session " + id + " committed (" + apk.length() + " bytes)");
        } finally {
            if (!committed) {
                try {
                    installer.abandonSession(id);
                } catch (RuntimeException ignored) {
                    // already gone
                }
            }
            //noinspection ResultOfMethodCallIgnored
            apk.delete();
        }
    }

    // --- the network -----------------------------------------------------------------------------------------------------

    /** The release list's address: the test override when one is set, else GitHub's. */
    static String releasesUrl(Context c) {
        final String override = overrideUrl(c);
        return override.isEmpty() ? RELEASES_URL : override;
    }

    /**
     * The test server's URL (docs/release/UPDATER.md): `adb shell setprop debug.b4s.update_url URL`, else a line
     * B4S_UPDATE_URL=URL in /sdcard/B4S/env.txt; "" when neither is set. Its origin is then allowed for the list and the
     * downloads. The installer still takes only an APK signed with this app's key (checkApk says so first).
     */
    static String overrideUrl(Context c) {
        String value = systemProperty(DEBUG_PROPERTY);
        if (value.isEmpty() && AppFiles.hasFileAccess()) {
            final String env = AppFiles.readEnvFile().get(DEBUG_ENV);
            if (env != null) value = env.trim();
        }
        final String lower = value.toLowerCase(Locale.ROOT);
        return lower.startsWith("http://") || lower.startsWith("https://") ? value : "";
    }

    private static String systemProperty(String name) {
        try {
            final Object value = Class.forName("android.os.SystemProperties").getMethod("get", String.class).invoke(null, name);
            return value instanceof String ? ((String) value).trim() : "";
        } catch (ReflectiveOperationException | RuntimeException e) {
            return "";
        }
    }

    /**
     * Opens `url`, following redirects by hand so that every hop is checked: the list (api) only from api.github.com, a
     * download first from a release download path on github.com, then github.com or GitHub's download hosts; HTTPS only.
     * The test override's own origin is allowed for both.
     */
    private static HttpURLConnection connect(Context c, String url, boolean api) throws IOException {
        final String override = overrideUrl(c);
        final URL origin = override.isEmpty() ? null : new URL(override);
        String next = url;
        for (int hop = 0; hop <= MAX_REDIRECTS; hop++) {
            final URL u = new URL(next);
            if (!allowed(u, api, hop == 0, origin)) throw new Blocked(u);
            final HttpURLConnection http = (HttpURLConnection) u.openConnection();
            http.setInstanceFollowRedirects(false);
            http.setConnectTimeout(TIMEOUT_MS);
            http.setReadTimeout(TIMEOUT_MS);
            http.setRequestProperty("User-Agent", "B4S-Android-Updater/" + BuildConfig.VERSION_NAME);
            http.setRequestProperty("Accept", api ? "application/vnd.github+json" : "*/*");
            if (api) http.setRequestProperty("X-GitHub-Api-Version", "2022-11-28");
            final int status;
            try {
                status = http.getResponseCode();
            } catch (IOException e) {
                http.disconnect();
                throw e;
            }
            if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
                final String location = http.getHeaderField("Location");
                http.disconnect();
                if (location == null) throw new IOException("redirect without Location");
                next = new URL(u, location).toString();
                continue;
            }
            return http;
        }
        throw new IOException("too many redirects");
    }

    private static boolean allowed(URL u, boolean api, boolean first, URL origin) {
        if (origin != null && sameOrigin(u, origin)) return true;
        if (!"https".equalsIgnoreCase(u.getProtocol())) return false;
        if (u.getPort() != -1 && u.getPort() != 443) return false;
        final String host = u.getHost().toLowerCase(Locale.ROOT);
        if (api) return host.equals("api.github.com");
        if (first) return host.equals("github.com") && RELEASE_DOWNLOAD.matcher(u.getPath()).find();
        return DOWNLOAD_HOSTS.contains(host);
    }

    private static boolean sameOrigin(URL a, URL b) {
        return a.getProtocol().equalsIgnoreCase(b.getProtocol()) && a.getHost().equalsIgnoreCase(b.getHost())
                && (a.getPort() == -1 ? a.getDefaultPort() : a.getPort()) == (b.getPort() == -1 ? b.getDefaultPort() : b.getPort());
    }

    // --- pieces ----------------------------------------------------------------------------------------------------------

    /** One line in logcat, not again while it stays the same (the quiet check repeats every 12 hours). */
    static synchronized void logOnce(String line) {
        if (line.equals(lastLogged)) return;
        lastLogged = line;
        Log.i(TAG, line);
    }

    /** A JSON string field, "" when absent or null (Android's optString gives "null" for a JSON null). */
    private static String text(JSONObject json, String key) {
        return json.isNull(key) ? "" : json.optString(key, "");
    }

    private static String hex64(String value) {
        final String v = value.trim().toLowerCase(Locale.ROOT);
        return v.matches("[0-9a-f]{64}") ? v : null;
    }

    private static byte[] readAll(InputStream in, int limit) throws IOException {
        try (InputStream stream = in) {
            final ByteArrayOutputStream out = new ByteArrayOutputStream();
            final byte[] buf = new byte[1 << 15];
            for (int n; (n = stream.read(buf)) > 0; ) {
                out.write(buf, 0, n);
                if (out.size() > limit) throw new IOException("answer larger than " + limit + " bytes");
            }
            return out.toByteArray();
        }
    }

    private static MessageDigest sha256() throws IOException {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IOException("SHA-256 unavailable");
        }
    }

    static String hex(byte[] bytes) {
        final StringBuilder s = new StringBuilder(bytes.length * 2);
        for (byte b : bytes) s.append(Character.forDigit((b >> 4) & 0xF, 16)).append(Character.forDigit(b & 0xF, 16));
        return s.toString();
    }

    static String mb(long bytes) {
        return String.format(Locale.ROOT, "%d MB", Math.max(0, (bytes + (1 << 19)) >> 20));
    }
}
