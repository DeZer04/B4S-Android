package io.github.dezer04.b4s;

import android.app.Application;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.util.Log;

import java.util.Locale;

import io.github.dezer04.b4s.pkg.PkgText;

/**
 * B4S, 2026-12-10 (agent I18N, docs/research/i18n-2026-12-10.md): the launcher's language. Every text the player reads is a
 * string resource: res/values/strings.xml is Bahasa Indonesia (the default: the app's text as before), res/values-en/
 * strings.xml English (tools/app/check_strings.py keeps the two in step). Pengaturan › Lanjutan › Tampilan launcher ›
 * "Bahasa / Language" (KEY): Otomatis (the phone's first language: Indonesian for in/id, English for any other),
 * Bahasa Indonesia or English.
 *
 * <p>How the language is forced. The app has no AppCompat (plain android.app.Activity, SDL's activity for the game), so:
 * <ul>
 *   <li>each activity and the game's service wrap their base context in attachBaseContext (wrap): createConfigurationContext
 *       with a configuration that sets only the locale, so orientation, size and density still follow the device (the
 *       activities take those changes themselves);</li>
 *   <li>B4SApp makes the chosen language's resources at each process's start (init), for the code without a Context of its
 *       own (AppFiles' tables, the sheets built on worker threads, CrashReport, Updater) and for the pkg package's texts
 *       (PkgText: plain Java, also run on the PC);</li>
 *   <li>a change applies at once in the launcher (LauncherActivity.setLanguage: saved, then recreate()); the game's process
 *       (the in-game menu, its notification) reads the choice when the game starts.</li>
 * </ul>
 * Android 13's per-app language (LocaleManager) is not used: Otomatis has to map every language but Indonesian to English,
 * while Android itself falls back to values/ (Indonesian) for, say, a French phone; and minSdk 30 needs this path anyway.
 *
 * <p>t() formats with Locale.ROOT, as the code did before the strings moved (1.5 GB, not 1,5 GB). Log lines are not
 * translated: where one names a setting's value it takes the Indonesian one (indonesian()), so game.log reads as before.
 *
 * <p>The saved choice: an install from before this version (preferences already there, or an update of the APK) gets
 * Bahasa Indonesia, so nothing changes for the players who have it; a new install gets Otomatis (the launcher's process
 * writes it once; the game's process only reads).
 */
public final class Lang {
    static final String KEY = "app_language";
    static final String AUTO = "auto", ID = "id", EN = "en";
    /** The choices of "Bahasa / Language" in their order, and their names (the same in both languages but Otomatis). */
    static final String[] CHOICES = {AUTO, ID, EN};
    static final int[] CHOICE_NAMES = {R.string.lang_choice_auto, R.string.lang_choice_id, R.string.lang_choice_en};

    private static final Locale INDONESIAN = Locale.forLanguageTag("id-ID");
    private static final Locale ENGLISH = Locale.ENGLISH;

    private static volatile Resources res, indonesianRes;
    private static volatile boolean english;

    private Lang() {}

    /**
     * At a process's start (B4SApp) and after a change (choose): the saved choice read, its resources made. `migrate` (the
     * launcher's process): an install without a saved choice gets one (see the class comment).
     */
    static synchronized void init(Context c, boolean migrate) {
        final Context app = c.getApplicationContext() != null ? c.getApplicationContext() : c;
        final SharedPreferences p = AppFiles.prefs(app);
        String choice = p.getString(KEY, null);
        if (choice == null) {
            choice = olderInstall(app, p) ? ID : AUTO;
            if (migrate) p.edit().putString(KEY, choice).apply();
        }
        english = resolvesToEnglish(choice);
        res = app.createConfigurationContext(only(english ? ENGLISH : INDONESIAN)).getResources();
        indonesianRes = english ? app.createConfigurationContext(only(INDONESIAN)).getResources() : res;
        final Resources r = res;
        final String pkg = r.getResourcePackageName(R.string.app_name);
        PkgText.use(key -> {
            final int id = r.getIdentifier(key, "string", pkg);
            return id != 0 ? r.getString(id) : null;
        });
        Log.i("B4S", "language: " + choice + " -> " + (english ? "en" : "id"));
    }

    /** For attachBaseContext: `base` with the chosen language's resources (only the locale overridden). */
    static Context wrap(Context base) {
        if (res == null) init(base, false);
        return base.createConfigurationContext(only(english ? ENGLISH : INDONESIAN));
    }

    /** The saved choice: AUTO, ID or EN (an unknown value reads as AUTO). */
    static String choice(Context c) {
        final String v = AppFiles.prefs(c).getString(KEY, AUTO);
        return ID.equals(v) || EN.equals(v) ? v : AUTO;
    }

    /** Saves `which` (AUTO, ID, EN) and makes its resources; the caller shows its screen again (recreate). */
    static void choose(Context c, String which) {
        AppFiles.prefs(c).edit().putString(KEY, which).commit();
        init(c, false);
    }

    /** English in force (the Otomatis choice resolved by the phone's language). */
    static boolean english() {
        return english;
    }

    /** Otomatis: the phone's first language; Indonesian ("in", or "id" on newer Java) keeps Bahasa Indonesia. */
    static boolean resolvesToEnglish(String choice) {
        if (EN.equals(choice)) return true;
        if (ID.equals(choice)) return false;
        final String phone = Resources.getSystem().getConfiguration().getLocales().get(0).getLanguage();
        return !("in".equals(phone) || "id".equals(phone));
    }

    /** A string in the language in force. */
    public static String t(int id) {
        return r().getString(id);
    }

    /** A string with values (its %1$s, %2$d ... args), formatted with Locale.ROOT (decimal point, as before). */
    public static String t(int id, Object... args) {
        return String.format(Locale.ROOT, r().getString(id), args);
    }

    /** The strings of `ids`, in order (a choice's names for Sheet.option). */
    static String[] texts(int[] ids) {
        final String[] out = new String[ids.length];
        for (int i = 0; i < ids.length; i++) out[i] = t(ids[i]);
        return out;
    }

    /** The Indonesian text whatever the language: for log lines (game.log, device.txt) that name a setting's value. */
    static String indonesian(int id) {
        final Resources r = indonesianRes;
        if (r == null) throw new IllegalStateException("Lang.init has not run in this process");
        return r.getString(id);
    }

    private static Resources r() {
        final Resources r = res;
        if (r == null) throw new IllegalStateException("Lang.init has not run in this process");
        return r;
    }

    /** A configuration that only sets the locale: everything else stays undefined, so the device's values apply. */
    private static Configuration only(Locale locale) {
        final Configuration c = new Configuration();
        c.setLocale(locale);
        return c;
    }

    /** Preferences written before (any setting, "Yang baru" seen, the GPU's name), or an APK updated over an older one. */
    private static boolean olderInstall(Context app, SharedPreferences p) {
        if (!p.getAll().isEmpty()) return true;
        try {
            final PackageInfo info = app.getPackageManager().getPackageInfo(app.getPackageName(), 0);
            return info.firstInstallTime != info.lastUpdateTime;
        } catch (Exception e) {
            return false;
        }
    }

    /** Whether this is the launcher's process (not ":game"): only it writes the migrated choice. */
    static boolean mainProcess(Context c) {
        final String name = Application.getProcessName();
        return name == null || name.equals(c.getPackageName());
    }
}
