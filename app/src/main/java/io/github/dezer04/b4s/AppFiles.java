package io.github.dezer04.b4s;

import android.content.Context;
import android.content.SharedPreferences;
import android.os.Environment;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * Where the game's files are, the launcher's settings, and the GPU driver.
 *
 * Layout on the phone (the same folders the adb tests use, tools/phone/push_game.sh):
 * <pre>
 *   /sdcard/B4S/CUSA01159/         the game folder (eboot.bin, sce_module, sce_sys, ...; v1.02 merged): pushed
 *                                  by the adb tests, or unpacked from the player's .pkg files (Ekstrak)
 *   (the player's .pkg files)      anywhere, chosen with the system file picker (GameSource); read in place
 *                                  through the index in the app's files: files/pkg/game.idx, files/pkg/app0
 *                                  (sce_sys/param.sfo, the icon, the menu movie target: --app0)
 *   /sdcard/B4S/boot/              boot-linked.bin (made by the launcher from the player's eboot.bin) and the
 *                                  APK's bundled import_names.txt, content-nodlc.bin, patches-*.bin;
 *                                  content-dlc.bin when add-ons are installed
 *   /sdcard/B4S/dlc/<content id>/  add-ons unpacked from the player's DLC .pkg files
 *   /sdcard/B4S/user/              saves, the renderer's caches (created by the game)
 *   /sdcard/B4S/logs/game.log      the last run's log (game-prev.log the one before)
 *   /sdcard/B4S/driver/*.so        optional: another Turnip build instead of the bundled one
 *   /sdcard/B4S/env.txt            optional: KEY=VALUE lines added to the game's environment
 *   /sdcard/B4S/basara.ini         optional: the PC port's settings file (the game's working folder)
 * </pre>
 */
final class AppFiles {
    private static final String TAG = "B4S";

    static final String TITLE_ID = "CUSA01159";
    static final String PREFS = "b4s";

    /** The game's own resolution patch (tools/bbprobe/make_patches.py): file stem in boot/, "" = none. */
    // B4S: 512² shadow maps measured +33 % in battle on the Poco X6 (21.1 -> 28.0 fps at the same cap, 2026-11-30),
    // shadows look intact; first, so it is the default.
    // B4S, 2026-12-01 evening: the "scene views" writes are uBasaraGUI layout sizes, not render views (cGUI
    // scales by screen / that size), so they put enemy names and markers at twice their offset; dropped from
    // the choices except the experimental one. Same indexes as before (the saved choice keeps its meaning).
    // B4S, 2026-12-02: with 512 shadows the ground of a flooded story stage (Hanbei's dialogue) renders near
    // black; "540p" renders it (user's A/B). Labelled until the cause is found.
    // B4S, 2026-12-06: the choices of the Kustom graphics preset (PRESET_NAMES below).
    static final String[] PATCH_NAMES = {"540p + bayangan 512 (tercepat; tanah hitam di beberapa stage)", "540p + bayangan 1024",
            "540p + scene views (eksperimen: nama musuh bergeser)", "540p", "720p", "480p", "Tanpa patch (1080p)"};
    static final String[] PATCH_FILES = {"patches-540p-shadow512.bin", "patches-540p-shadow1024.bin",
            "patches-540p-views.bin", "patches-540p.bin", "patches-720p.bin", "patches-480p.bin", ""};

    /**
     * B4S, 2026-12-06 (docs/research/graphics-presets.md, which has each file's make_patches.py command): the
     * graphics presets ("preset"; the index is saved, so new ones go at the end, after Kustom). Each is one
     * bundled patch file: Kualitas is the former default (PATCH_FILES[0]); Seimbang also drops the
     * water's live reflection and motion blur's tile passes (-4 to -5 ms of the Adreno 710's ~36.5 ms frame);
     * Ringan renders 860x480 and also skips motion blur, depth of field, bokeh, bloom and god rays. Kustom is
     * the resolution choice above (PATCH_FILES), for testers. Every function these files patch has a native
     * variant in librecomp (tools/bbprobe/check_patches.py --module).
     * B4S, 2026-12-07 (agent SHADOW, docs/research/shadows-60fps-720p.md): Tinggi, index 4 (after Kustom, as the
     * index is saved) but listed first: 1280x720 with the game's own 2048² shadows (patches-720p.bin, the file the
     * Kustom "720p" choice already used), for the strongest phones.
     * B4S, 2026-12-07 (agent SUPERRINGAN, docs/research/graphics-presets.md): Super Ringan, index 5, listed after
     * Ringan: Ringan's switches at 640x360 (krixsan's 360p, whole motion blur tiles, the same below-540p fixes), for
     * Snapdragon 7xx (732G) / Helio G99 class phones. Its resolution functions have native variants from all6c-sr on.
     */
    static final String[] PRESET_NAMES = {"Kualitas", "Seimbang", "Ringan", "Kustom", "Tinggi", "Super Ringan"};
    static final String[] PRESET_ABOUT = {
            "540p, bayangan 512, semua efek (tampilan bawaan). Untuk HP kelas atas (Snapdragon 8 Gen 1 ke atas).",
            "Kualitas tanpa pantulan air langsung, motion blur sederhana. Untuk Snapdragon 7s Gen 2 (Poco X6) dan sekelasnya.",
            "Seimbang di 480p, tanpa motion blur, depth of field, bloom dan god rays. Untuk HP yang lebih lemah atau cepat panas. "
                    + "Nyalakan Penajam gambar (GSR) supaya 480p tidak terlalu buram; biayanya kecil.",
            "Pilih sendiri resolusi game dan patch-nya (untuk penguji).",
            "720p, bayangan penuh 2048 seperti di PS4, semua efek. Untuk HP paling kuat (Snapdragon 8 Gen 2 ke atas).",
            "Ringan di 360p: gambar lebih lembut (kurang tajam), tapi GPU jauh lebih ringan. Untuk HP kelas Snapdragon 7xx "
                    + "lama (mis. 732G) / Helio G99. Penajam gambar (GSR) membantu supaya tidak terlalu buram."};
    static final String[] PRESET_FILES = {"patches-540p-shadow512.bin", "patches-540p-shadow512-mobile.bin",
            "patches-480p-shadow512-mobile-max.bin", null, "patches-720p.bin", "patches-360p-shadow512-mobile-max.bin"};
    /** env.txt's B4S_PRESET values (scripted tests choose a preset without the screen). */
    static final String[] PRESET_KEYS = {"kualitas", "seimbang", "ringan", "kustom", "tinggi", "superringan"};
    static final int PRESET_BALANCED = 1, PRESET_LIGHT = 2, PRESET_CUSTOM = 3, PRESET_HIGH = 4, PRESET_SUPER_LIGHT = 5;
    /** The order the launcher lists the presets in (heaviest first, Kustom last): indexes into PRESET_NAMES. */
    static final int[] PRESET_ORDER = {PRESET_HIGH, 0, PRESET_BALANCED, PRESET_LIGHT, PRESET_SUPER_LIGHT, PRESET_CUSTOM};

    /**
     * B4S, 2026-12-07 (agent SHADOW, docs/research/shadows-60fps-720p.md): "Bayangan" ("shadows", on by default).
     * Off, the launcher lays this bundled file (make_patches.py --no-canary --shadow-size 512 --no-shadows) over the
     * preset's: the shadow units' draw and light kind become cUnit's defaults (vtable slots only), so no shadow map
     * is drawn and every surface takes the game's own no-shadow path; the unused maps stay at 512².
     */
    static final String NO_SHADOW_PATCH = "patches-noshadow.bin";

    /**
     * The surface's height (the compositor scales it to the screen for free); 0 = the screen's own;
     * -1 = the game's own render size, the surface in the game's 16:9 shape (the GPU does no scaling at
     * all: the fast present path, b4s vk_presenter.cpp). New choices go at the end: the index is saved.
     */
    static final String[] DISPLAY_NAMES = {"720p", "540p", "1080p", "Resolusi layar HP", "Sama dengan game (tercepat)"};
    static final int[] DISPLAY_LINES = {720, 540, 1080, 0, -1};
    static final int DISPLAY_GAME = 4;

    /**
     * The frame rate ("fps", the index is saved): the game's own choice per screen, or presentation capped at 30
     * (B4S_FRAME_CAP=30). B4S, 2026-12-02 (0.1.2): the cap alone; the game keeps its variable time step, so its
     * speed stays right below 30 fps. Up to 0.1.1 index 1 also set B4S_FPS30 (the game's own 30 fps mode, a fixed
     * 1/29.97 s step: slow motion on a phone that cannot hold 30, 24.7 fps = 83 % speed in a tester's log);
     * the saved 1 now means the cap only (the migration), and that mode is gameFps30's own setting.
     */
    static final String[] FPS_NAMES = {"Bawaan game (menu 60, battle 30)", "Kunci 30 FPS (batas tampilan; kecepatan game tetap normal)"};

    /**
     * B4S, 2026-12-07 (agent SHADOW, docs/research/shadows-60fps-720p.md): "Batas FPS", 30 or 60, saved in the same
     * "fps" key: 1 = 30 (the former "Kunci 30 FPS"), FPS_SAVED_60 = 60; an install that never chose and the former 0
     * ("Bawaan game", no cap) read as 30 (the owner's choice, 2026-12-07: 30 for everyone, 60 is opt-in). 60 caps presentation at 60 (B4S_FRAME_CAP=60, paced, the
     * surface at a rate 60 divides) and leaves the game's own choice per scene alone: its 60 fps mode where it picks
     * it (title, menus, the battle itself on the bench route), its 29.97 fps mode elsewhere (the battle preparation
     * and 出陣 screens).
     */
    static final String[] FPS_LIMIT_NAMES = {"30", "60 (eksperimental)"};
    static final String[] FPS_LIMIT_ABOUT = {
            "Disarankan. Tampilan dibatasi 30 FPS: lebih stabil dan lebih dingin; kecepatan game tetap normal walau FPS turun.",
            "Eksperimental, untuk HP flagship (Snapdragon 8 Gen 2 ke atas). Menu dan battle bisa sampai 60 FPS; layar persiapan "
                    + "battle tetap 30 (pilihan game sendiri). HP lebih cepat panas."};
    static final int[] FPS_LIMITS = {30, 60};
    static final int FPS_SAVED_30 = 1, FPS_SAVED_60 = 2;

    static final String DRIVER_BUNDLED = "bundled";
    static final String DRIVER_SYSTEM = "system";
    /**
     * The bundled Turnip where it is verified (Adreno 6xx/7xx: a7xx and older), the phone's own driver on
     * any other GPU, Adreno 8xx included (Mesa's a8xx support is young: 3-11 s stalls on a tester's
     * Adreno 830, 2026-12-02) and an unknown one (DeviceInfo's GPU name).
     */
    static final String DRIVER_AUTO = "auto";

    private AppFiles() {
    }

    static File dataDir() {
        return new File(Environment.getExternalStorageDirectory(), "B4S");
    }

    static File gameDir() {
        return new File(dataDir(), TITLE_ID);
    }

    static File bootDir() {
        return new File(dataDir(), "boot");
    }

    static File userDir() {
        return new File(dataDir(), "user");
    }

    static File logDir() {
        return new File(dataDir(), "logs");
    }

    static File gameLog() {
        return new File(logDir(), "game.log");
    }

    static File envFile() {
        return new File(dataDir(), "env.txt");
    }

    static File customDriverDir() {
        return new File(dataDir(), "driver");
    }

    static File dlcDir() {
        return new File(dataDir(), "dlc");
    }

    /** The content profile with the installed add-ons (GamePreparer.writeDlcProfile). */
    static File dlcProfile() {
        return new File(bootDir(), "content-dlc.bin");
    }

    /** Read mode: the native reader's index and the small files next to it (app-private: the index holds keys). */
    static File pkgDir(Context c) {
        return new File(c.getFilesDir(), "pkg");
    }

    static File pkgIndex(Context c) {
        return new File(pkgDir(c), "game.idx");
    }

    static File smallDir(Context c) {
        return new File(pkgDir(c), "app0");
    }

    /** The game's icon for the start screen (copied when the game is prepared). */
    static File iconFile(Context c) {
        return new File(pkgDir(c), "icon0.png");
    }

    /**
     * The game folder the loader gets as --app0: the small files next to the index when the game is read from
     * its .pkg files, else the game folder (unpacked, or pushed by the adb tests).
     */
    static File app0Dir(Context c) {
        final GameSource s = GameSource.load(c);
        return s.kind() == GameSource.Kind.PACKAGES && s.mode == io.github.dezer04.b4s.pkg.GamePreparer.MODE_READ
                ? smallDir(c) : gameDir();
    }

    static boolean hasFileAccess() {
        return Environment.isExternalStorageManager();
    }

    static SharedPreferences prefs(Context context) {
        // Read by the game's own process too (it starts fresh each time, so it sees the last write).
        return context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    static int patchChoice(Context c) {
        return clamp(prefs(c).getInt("patch", 0), PATCH_FILES.length);
    }

    /**
     * The saved graphics preset. Up to 0.1.2 there were none: a resolution choice other than the default then
     * stays in force as Kustom, the default one (Kualitas' file) is Kualitas.
     */
    static int presetChoice(Context c) {
        final SharedPreferences p = prefs(c);
        if (!p.contains("preset")) return patchChoice(c) != 0 ? PRESET_CUSTOM : 0;
        return clamp(p.getInt("preset", 0), PRESET_NAMES.length);
    }

    /**
     * env.txt's B4S_PRESET (kualitas, seimbang, ringan, superringan, kustom, tinggi) as an index; -1 when unset or
     * unknown. Spaces, '-' and '_' are ignored ("super-ringan" = "superringan").
     */
    static int presetFromEnv() {
        final String value = readEnvFile().get("B4S_PRESET");
        if (value == null) return -1;
        final String key = value.toLowerCase(Locale.ROOT).replaceAll("[\\s_-]", "");
        for (int i = 0; i < PRESET_KEYS.length; i++) {
            if (PRESET_KEYS[i].equals(key)) return i;
        }
        Log.w(TAG, "env.txt: unknown B4S_PRESET " + value);
        return -1;
    }

    /**
     * The preset in force: env.txt's B4S_PRESET when it names one (env.txt wins, as for the environment; the
     * phone tests set it: tools/phone/battle_bench.sh <label> 120 B4S_PRESET=seimbang), else the saved choice.
     */
    static int preset(Context c) {
        final int forced = presetFromEnv();
        return forced >= 0 ? forced : presetChoice(c);
    }

    /**
     * The preset the launcher suggests for this GPU (a hint next to the choice, and what "Setelan disarankan" on
     * Beranda applies: applyRecommended), or -1. B4S, 2026-12-07, from the phone runs and the testers' logs:
     * - a small Mali (DeviceInfo.smallMali: the Helio G99/G100's G57 MC2, 10-19 fps in battle, BC textures 5-9x
     *   their size in PanVK) and an Adreno below the 630 (the Snapdragon 720G/732G's 618 and the 6xx class, about
     *   half a 710): Super Ringan, shadows off (Poco X6 at a 60 fps limit: +28 % against Ringan);
     * - a bigger Mali (G610/G615/G710 and later) and an Adreno 630-729 (the 7s Gen 2's 710 holds 30 fps on
     *   Ringan): Ringan; shadows off on a Mali (its drivers are the least tested), on otherwise;
     * - the Adreno 730 (Snapdragon 8 Gen 1: a tester's phone throttled to 1.0-1.4 GHz): Seimbang;
     * - Adreno 740 and newer: Kualitas.
     * Other GPUs and an unknown name: none.
     */
    static int recommendedPreset(String gpu) {
        if (DeviceInfo.isMali(gpu)) return DeviceInfo.smallMali(gpu) ? PRESET_SUPER_LIGHT : PRESET_LIGHT;
        final int model = DeviceInfo.adrenoModel(gpu);
        if (model >= 600 && model < 630) return PRESET_SUPER_LIGHT;
        if (model >= 630 && model < 730) return PRESET_LIGHT;
        if (model >= 730 && model < 740) return PRESET_BALANCED;
        if (model >= 740) return 0;
        return -1;
    }

    /** B4S, 2026-12-07: Ringan and Super Ringan cap anisotropic filtering at 4x (GameActivity sets B4S_MAX_ANISO). */
    static boolean anisoCap4(Context c) {
        final int preset = preset(c);
        return preset == PRESET_LIGHT || preset == PRESET_SUPER_LIGHT;
    }

    /** Shadows in the suggested settings (recommendedPreset's notes): off on Super Ringan and on any Mali. */
    static boolean recommendedShadows(String gpu) {
        return recommendedPreset(gpu) != PRESET_SUPER_LIGHT && !DeviceInfo.isMali(gpu);
    }

    /**
     * B4S, 2026-12-07: "Setelan disarankan" (HomePage.recommendedRow), one tap for this GPU: recommendedPreset and
     * recommendedShadows, and on every phone Kualitas tekstur Otomatis, Batas FPS 30, the game's own 30 fps mode
     * off (it plays slow below 30), Mode aman off, low latency on, the picture at the game's size, no GSR and no
     * frame generation. The Helio G99 tester's logs showed what costs most when set otherwise: Mode aman (every
     * function under FEX), a 60 fps limit, the game's 30 fps mode (slow motion).
     */
    static void applyRecommended(Context c, String gpu) {
        final int preset = recommendedPreset(gpu);
        if (preset < 0) return;
        prefs(c).edit().putInt("preset", preset).putBoolean("shadows", recommendedShadows(gpu)).putInt("tex_mem", 0)
                .putInt("fps", FPS_SAVED_30).putBoolean("game_fps30", false).putBoolean("safe_mode", false)
                .putBoolean("low_latency", true).putInt("display", DISPLAY_GAME).putBoolean("gsr", false)
                .putBoolean("framegen", false).apply();
    }

    /** Whether the saved settings already are applyRecommended's (false when nothing is suggested). */
    static boolean recommendedApplied(Context c, String gpu) {
        final int preset = recommendedPreset(gpu);
        if (preset < 0) return false;
        final SharedPreferences p = prefs(c);
        return presetChoice(c) == preset && p.getBoolean("shadows", true) == recommendedShadows(gpu)
                && texMemChoice(c) == 0 && fpsLimitChoice(c) == 0 && !p.getBoolean("game_fps30", false)
                && !p.getBoolean("safe_mode", false) && p.getBoolean("low_latency", true)
                && p.getInt("display", DISPLAY_GAME) == DISPLAY_GAME && !p.getBoolean("gsr", false)
                && !p.getBoolean("framegen", false);
    }

    /** The patch file in force, a name in boot/ ("" = none): the preset's, or Kustom's resolution choice. */
    static String patchName(Context c) {
        return patchName(c, preset(c));
    }

    private static String patchName(Context c, int preset) {
        return preset == PRESET_CUSTOM ? PATCH_FILES[patchChoice(c)] : PRESET_FILES[preset];
    }

    /** For the logs (device.txt, game.log's device line): the preset and its patch file, and the shadows. */
    static String presetDescription(Context c) {
        final int forced = presetFromEnv();
        final int preset = forced >= 0 ? forced : presetChoice(c);
        final String name = patchName(c, preset);
        final int shadowsForced = shadowsFromEnv();
        return PRESET_NAMES[preset] + " (" + (name.isEmpty() ? "no patch" : name) + ")"
                + (forced >= 0 ? " from env.txt B4S_PRESET" : "")
                + (shadows(c) ? "; shadows on" : "; shadows off (+ " + NO_SHADOW_PATCH + ")")
                + (shadowsForced >= 0 ? " from env.txt B4S_SHADOWS" : "");
    }

    /** The saved "Bayangan" choice (on by default). */
    static boolean shadowsChoice(Context c) {
        return prefs(c).getBoolean("shadows", true);
    }

    /** env.txt's B4S_SHADOWS (0/off/mati, 1/on/aktif) as 0 or 1; -1 when unset or unknown. */
    static int shadowsFromEnv() {
        final String value = readEnvFile().get("B4S_SHADOWS");
        if (value == null) return -1;
        final String v = value.toLowerCase(Locale.ROOT);
        if (v.equals("0") || v.equals("off") || v.equals("mati")) return 0;
        if (v.equals("1") || v.equals("on") || v.equals("aktif")) return 1;
        Log.w(TAG, "env.txt: unknown B4S_SHADOWS " + value);
        return -1;
    }

    /**
     * Shadows drawn: env.txt's B4S_SHADOWS when it says (tools/phone/battle_bench.sh <label> 120 B4S_SHADOWS=0), else the
     * saved choice.
     */
    static boolean shadows(Context c) {
        final int forced = shadowsFromEnv();
        return forced >= 0 ? forced == 1 : shadowsChoice(c);
    }

    static int displayChoice(Context c) {
        return clamp(prefs(c).getInt("display", DISPLAY_GAME), DISPLAY_LINES.length);
    }

    /** env.txt's B4S_DISPLAY values, DISPLAY_NAMES' order (scripted tests pick the surface size without the screen). */
    static final String[] DISPLAY_KEYS = {"720", "540", "1080", "screen", "game"};

    /**
     * B4S, 2026-12-06 (docs/research/present-gsr2-pacing.md): the display choice in force: env.txt's B4S_DISPLAY (720,
     * 540, 1080, screen, game; tools/phone/battle_bench.sh <label> 120 B4S_DISPLAY=screen) when it names one, else the
     * saved choice.
     */
    static int display(Context c) {
        final String value = readEnvFile().get("B4S_DISPLAY");
        if (value != null) {
            for (int i = 0; i < DISPLAY_KEYS.length; i++) {
                if (DISPLAY_KEYS[i].equals(value.toLowerCase(Locale.ROOT))) return i;
            }
            Log.w(TAG, "env.txt: unknown B4S_DISPLAY " + value);
        }
        return displayChoice(c);
    }

    static int fpsChoice(Context c) {
        return clamp(prefs(c).getInt("fps", 0), FPS_NAMES.length);
    }

    /** The game's own 30 fps mode everywhere (B4S_FPS30, a fixed time step: slow motion below 30 fps). Off by default. */
    static boolean gameFps30(Context c) {
        return prefs(c).getBoolean("game_fps30", false);
    }

    /** Presentation capped at 30 (B4S_FRAME_CAP=30): "Batas FPS" 30, and always with the game's own 30 fps mode. */
    static boolean frameCap30(Context c) {
        return frameCap(c) == 30;
    }

    /**
     * The saved "Batas FPS" as an index into FPS_LIMITS (0 = 30, 1 = 60). B4S, 2026-12-07: an install that never chose
     * gets 30, and so does one that chose the former "Bawaan game" (no cap): 60 only when picked by name.
     */
    static int fpsLimitChoice(Context c) {
        final SharedPreferences p = prefs(c);
        if (!p.contains("fps")) return 0;
        return p.getInt("fps", FPS_SAVED_30) == FPS_SAVED_60 ? 1 : 0;
    }

    /** env.txt's B4S_FPS_LIMIT (30 or 60) as an index into FPS_LIMITS; -1 when unset or unknown. */
    static int fpsLimitFromEnv() {
        final String value = readEnvFile().get("B4S_FPS_LIMIT");
        if (value == null) return -1;
        for (int i = 0; i < FPS_LIMITS.length; i++) {
            if (String.valueOf(FPS_LIMITS[i]).equals(value.trim())) return i;
        }
        Log.w(TAG, "env.txt: unknown B4S_FPS_LIMIT " + value);
        return -1;
    }

    /** "Batas FPS" in force: env.txt's B4S_FPS_LIMIT when it names one, else the saved choice. */
    static int fpsLimit(Context c) {
        final int forced = fpsLimitFromEnv();
        return FPS_LIMITS[forced >= 0 ? forced : fpsLimitChoice(c)];
    }

    /** The frame cap the game starts with (B4S_FRAME_CAP): 30 with the game's own 30 fps mode, else "Batas FPS". */
    static int frameCap(Context c) {
        return gameFps30(c) ? 30 : fpsLimit(c);
    }

    /** For the logs (device.txt, game.log's device line): which frame rate setting is in force. */
    static String frameRateDescription(Context c) {
        if (gameFps30(c)) return "the game's own 30 fps mode (B4S_FPS30: fixed time step) + 30 fps cap";
        final String env = fpsLimitFromEnv() >= 0 ? " from env.txt B4S_FPS_LIMIT" : "";
        if (fpsLimit(c) == 30) return "30 fps cap (B4S_FRAME_CAP=30; the game's variable time step)" + env;
        return "60 fps cap (B4S_FRAME_CAP=60; the game's own 60/29.97 fps choice per scene, variable time step)" + env;
    }

    /** The menus' background movie target at the game's resolution (prepareMenuTargetMod). */
    static boolean menuTarget(Context c) {
        return prefs(c).getBoolean("menu_target", true);
    }

    /**
     * B4S, 2026-12-06 (docs/research/present-gsr2-pacing.md): "Penajam gambar" (B4S_UPSCALE=gsr), Snapdragon GSR 1 as
     * the presenter's last step: sharpens at the game's size ("Sama dengan game"), upscales and sharpens to a larger
     * surface (1080p, the screen's own). Off by default.
     */
    static boolean imageSharpener(Context c) {
        return prefs(c).getBoolean("gsr", false);
    }

    /**
     * B4S, 2026-12-06 (docs/research/present-gsr2-pacing.md): "Mode latensi rendah" (B4S_LOW_LATENCY=1, shim/b4s_pacing.h):
     * at most one frame between the game's flip and the display. On by default since 2026-12-07 (the owner: dev24 on
     * the Poco X6, flip to display 112 -> ~50 ms at the same fps); turned off it passes B4S_LOW_LATENCY=0.
     */
    static boolean lowLatency(Context c) {
        return prefs(c).getBoolean("low_latency", true);
    }

    /** B4S, 2026-12-07: "Overlay performa" (B4S_HUD=1): FPS, game speed, CPU, GPU, RAM and battery temperature in a corner. */
    static boolean hud(Context c) {
        return prefs(c).getBoolean("hud", false);
    }

    /**
     * B4S, 2026-12-07 (docs/research/mali-texture-memory.md): "Kualitas tekstur" ("tex_mem", the index is saved),
     * B4S_TEX_MEM auto / low / full. Otomatis: the low mode only where the driver keeps BC textures decompressed
     * (Mesa PanVK on Mali: 4-12x their size, the phone swaps), full elsewhere (Adreno). Rendah: large sampled
     * textures without their top mip level. env.txt's B4S_TEX_MEM wins (phone tests).
     */
    static final String[] TEX_MEM_NAMES = {"Otomatis", "Rendah", "Penuh"};
    static final String[] TEX_MEM_KEYS = {"auto", "low", "full"};
    static final String[] TEX_MEM_ABOUT = {
            "Disarankan. Rendah hanya di HP yang drivernya menyimpan tekstur tanpa kompresi (mis. Mali dengan driver "
                    + "PanVK); Penuh di Adreno.",
            "Tekstur besar dimuat satu tingkat lebih kecil: memori jauh lebih hemat dan battle lebih lancar di HP Mali / "
                    + "RAM kecil. Tekstur sedikit lebih buram kalau dilihat dari dekat.",
            "Semua tekstur ukuran asli. Paling tajam, paling boros memori."};

    static int texMemChoice(Context c) {
        return clamp(prefs(c).getInt("tex_mem", 0), TEX_MEM_KEYS.length);
    }

    /** env.txt's B4S_TEX_MEM (auto, low, full) as an index into TEX_MEM_KEYS; -1 when unset or unknown. */
    static int texMemFromEnv() {
        final String value = readEnvFile().get("B4S_TEX_MEM");
        if (value == null) return -1;
        for (int i = 0; i < TEX_MEM_KEYS.length; i++) {
            if (TEX_MEM_KEYS[i].equals(value.trim().toLowerCase(Locale.ROOT))) return i;
        }
        Log.w(TAG, "env.txt: unknown B4S_TEX_MEM " + value);
        return -1;
    }

    /** For the logs (device.txt, game.log's device line): the texture quality in force. */
    static String texMemDescription(Context c) {
        final int forced = texMemFromEnv();
        final int choice = forced >= 0 ? forced : texMemChoice(c);
        return TEX_MEM_NAMES[choice] + " (B4S_TEX_MEM=" + TEX_MEM_KEYS[choice] + (forced >= 0 ? " from env.txt)" : ")");
    }

    /** b4s/perf_android.c: lower the frame cap as the phone nears throttling. */
    static boolean thermalGovernor(Context c) {
        return prefs(c).getBoolean("thermal_gov", false);
    }

    /** Mode aman: no recompiled code (B4S_RECOMP=none): every function runs under FEX. Slower; for phones it crashes on. */
    static boolean safeMode(Context c) {
        return prefs(c).getBoolean("safe_mode", false);
    }

    /** The game's render size {width, height} with the patch file in force (1920x1080 without one). */
    static int[] gameRenderSize(Context c) {
        final String name = patchName(c);
        if (patchFile(c) == null) return new int[] {1920, 1080};
        if (name.contains("360p")) return new int[] {640, 360}; // Super Ringan (already whole 20 px tiles)
        if (name.contains("480p")) return new int[] {860, 480}; // whole 20 px motion blur tiles (make_patches.py)
        if (name.contains("540p")) return new int[] {960, 540};
        if (name.contains("720p")) return new int[] {1280, 720};
        return new int[] {1920, 1080};
    }

    static final String MENU_TARGET = "nativePS4/movie/RenderTargetTexture_ps4.rtex";

    /**
     * A copy of the game's movie render target descriptor at the game's render size, in the app's own
     * files, for the runtime's read-only BB_MODS_DIR overlay (pcport/runtime_file.c). The menus
     * (fr-bg_00, cs-bg_00, gl-bg_00) play their background movie into this 1920x1080 target, which
     * the resolution patches do not reach (tools/bbprobe/make_rtex_mod.py does the same on the PC).
     * Made from the player's own file at each start; the mods folder, or null (no patch, unreadable).
     */
    static File prepareMenuTargetMod(Context c) {
        final int[] size = gameRenderSize(c);
        if (size[1] >= 1080) return null;
        final byte[] d = new byte[16];
        try (RandomAccessFile f = new RandomAccessFile(new File(app0Dir(c), MENU_TARGET), "r")) {
            f.readFully(d);
        } catch (IOException e) {
            Log.w(TAG, "menu target: " + e);
            return null;
        }
        // MT Framework RTX header: "RTX\0", version 0x9e, then mips (6 bits), width (13), height (13).
        if (d[0] != 'R' || d[1] != 'T' || d[2] != 'X' || d[3] != 0 || (d[4] & 0xff) != 0x9e) {
            Log.w(TAG, "menu target: unexpected header");
            return null;
        }
        final int dims = (le32(d, 8) & 0x3f) | size[0] << 6 | size[1] << 19;
        for (int i = 0; i < 4; ++i) d[8 + i] = (byte) (dims >>> (8 * i));
        final File mods = new File(c.getFilesDir(), "mods");
        final File out = new File(mods, MENU_TARGET);
        try {
            final File dir = out.getParentFile();
            if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
            try (OutputStream o = new FileOutputStream(out)) {
                o.write(d);
            }
        } catch (IOException e) {
            Log.w(TAG, "menu target: " + e);
            return null;
        }
        return mods;
    }

    static boolean touchControls(Context c) {
        return prefs(c).getBoolean("touch", true);
    }

    /** Western confirm: the on-screen Cross sends Circle and the other way round (the game confirms with Circle). */
    static boolean swapConfirm(Context c) {
        return prefs(c).getBoolean("swap_confirm", false);
    }

    static boolean gpuStats(Context c) {
        return prefs(c).getBoolean("gpu_stats", false);
    }

    /** The notice before Main when little memory is free (LauncherActivity.launchChecked). On by default. */
    static boolean memoryWarning(Context c) {
        return prefs(c).getBoolean("memory_warn", true);
    }

    static String driverChoice(Context c) {
        return prefs(c).getString("driver", DRIVER_AUTO);
    }

    /**
     * The driver actually used: "auto" resolved by the GPU's name (queried here when the launcher has not
     * yet: GLES, a few ms); Turnip only on a GPU it is verified on (DeviceInfo.turnipVerified).
     */
    static String effectiveDriver(Context c) {
        final String choice = driverChoice(c);
        if (!DRIVER_AUTO.equals(choice)) return choice;
        final String gpu = DeviceInfo.gpuName(c);
        if (DeviceInfo.turnipVerified(gpu)) return DRIVER_BUNDLED;
        // B4S, 2026-12-02 (0.1.2): never the phone's own driver when it lacks Vulkan 1.3 (the renderer stops at
        // once: a Poco X6's Qualcomm driver is 1.1); on an Adreno, Turnip is the better bet then.
        if (!DeviceInfo.systemVulkanUsable(c) && DeviceInfo.isAdreno(gpu)) return DRIVER_BUNDLED;
        return DRIVER_SYSTEM;
    }

    private static int clamp(int v, int n) {
        return v < 0 || v >= n ? 0 : v;
    }

    /** The PC-built files the loader needs; missing ones by name. */
    static List<String> missingBootFiles() {
        final List<String> missing = new ArrayList<>();
        for (String name : new String[] {"boot-linked.bin", "import_names.txt"}) {
            if (!new File(bootDir(), name).isFile()) missing.add("boot/" + name);
        }
        return missing;
    }

    /**
     * The content profile: the installed add-ons (content-dlc.bin, made with them) or none declared
     * (content-nodlc.bin; the release's content.bin lists 56 the player lacks).
     */
    static File contentProfile() {
        final File dlc = dlcProfile();
        final String[] installed = dlcDir().list();
        if (dlc.isFile() && installed != null && installed.length > 0) return dlc;
        final File nodlc = new File(bootDir(), "content-nodlc.bin");
        return nodlc.isFile() ? nodlc : null;
    }

    static File patchFile(Context c) {
        final String name = patchName(c);
        final File f = name.isEmpty() ? null : new File(bootDir(), name);
        final File base = f != null && f.isFile() ? f : null;
        if (shadows(c)) return base;
        // B4S, 2026-12-07: shadows off: the preset's file with NO_SHADOW_PATCH over it, written at each start
        // (installPatchFile); without it (it could not be written) the preset's own file, shadows on.
        final File layered = layeredPatchFile(c, name);
        return layered.isFile() ? layered : base;
    }

    /** The patch file in force with NO_SHADOW_PATCH over it, in the app's own files. */
    static File layeredPatchFile(Context c, String name) {
        final String stem = name.isEmpty() ? "none" : name.endsWith(".bin") ? name.substring(0, name.length() - 4) : name;
        return new File(new File(c.getFilesDir(), "patches"), stem + "+noshadow.bin");
    }

    /**
     * B4S, 2026-12-07 (agent SHADOW): one G3PATCH2 file (the loader takes one --patches) with base's writes, then the
     * layer's; the loader applies them in order, so the layer wins where both write (the shadow map size). Checked
     * with tools/bbprobe/check_patches.py for every bundled file (docs/research/shadows-60fps-720p.md).
     */
    static void layerPatches(File base, byte[] layer, File out) throws IOException {
        final byte[] b = base != null ? readBytes(base) : null;
        for (byte[] d : new byte[][] {b, layer}) {
            if (d == null) continue;
            final String magic = d.length >= 24 ? new String(d, 0, 8, StandardCharsets.US_ASCII) : "";
            if (!magic.equals("G3PATCH2") && !magic.equals("BBPATCH2")) throw new IOException("not a patch file");
        }
        final java.nio.ByteBuffer lh = java.nio.ByteBuffer.wrap(layer, 8, 16).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        final long layerBase = lh.getLong(), layerCount = lh.getLong();
        long count = layerCount;
        if (b != null) {
            final java.nio.ByteBuffer bh = java.nio.ByteBuffer.wrap(b, 8, 16).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            if (bh.getLong() != layerBase) throw new IOException("patch files with different bases");
            count += bh.getLong();
        }
        final java.nio.ByteBuffer head = java.nio.ByteBuffer.allocate(24).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        head.put(b != null ? b : layer, 0, 8).putLong(layerBase).putLong(count);
        final File dir = out.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        try (OutputStream o = new FileOutputStream(out)) {
            o.write(head.array());
            if (b != null) o.write(b, 24, b.length - 24);
            o.write(layer, 24, layer.length - 24);
        }
    }

    private static byte[] readBytes(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            return readBytes(in);
        }
    }

    private static byte[] readBytes(InputStream in) throws IOException {
        final java.io.ByteArrayOutputStream o = new java.io.ByteArrayOutputStream();
        final byte[] buf = new byte[1 << 14];
        for (int n; (n = in.read(buf)) > 0; ) {
            o.write(buf, 0, n);
            if (o.size() > (1 << 20)) throw new IOException("patch file too large");
        }
        return o.toByteArray();
    }

    /**
     * B4S, 2026-12-06: the patch file in force, copied from the APK when boot/ lacks it. The launcher copies the
     * bundled files in the background after an update (LauncherActivity.refreshBundled) and an autostart does not
     * wait for that, so the first start with a new preset file could otherwise run without its patch (1080p).
     * Run by the game's process before anything reads the file.
     */
    static void installPatchFile(Context c) {
        final String name = patchName(c);
        final File out = new File(bootDir(), name);
        if (!name.isEmpty() && !out.isFile()) {
            try (InputStream in = c.getAssets().open(io.github.dezer04.b4s.boot.BootFiles.ASSET_DIR + "/" + name)) {
                copy(in, out);
                Log.i(TAG, "patch file copied from the APK: " + out);
            } catch (IOException e) {
                Log.w(TAG, "patch file " + name + ": " + e);
            }
        }
        // B4S, 2026-12-07: "Bayangan" off: the file in force with NO_SHADOW_PATCH (read from the APK) over it.
        final File layered = layeredPatchFile(c, name);
        if (layered.exists() && !layered.delete()) Log.w(TAG, "cannot delete " + layered);
        if (shadows(c)) return;
        if (!name.isEmpty() && !out.isFile()) {
            Log.w(TAG, "shadows off: no " + name + " to lay " + NO_SHADOW_PATCH + " over (shadows stay on)");
            return;
        }
        try (InputStream in = c.getAssets().open(io.github.dezer04.b4s.boot.BootFiles.ASSET_DIR + "/" + NO_SHADOW_PATCH)) {
            layerPatches(name.isEmpty() ? null : out, readBytes(in), layered);
            Log.i(TAG, "shadows off: " + layered + " = " + (name.isEmpty() ? "" : name + " + ") + NO_SHADOW_PATCH);
        } catch (IOException e) {
            if (layered.exists() && !layered.delete()) Log.w(TAG, "cannot delete " + layered);
            Log.w(TAG, "shadows off: " + NO_SHADOW_PATCH + " could not be laid over " + name + ": " + e + " (shadows stay on)");
        }
    }

    /** {TITLE_ID, APP_VER} from the game's param.sfo, or null when it can't be read. */
    static String[] readParamSfo() {
        final File sfo = new File(gameDir(), "sce_sys/param.sfo");
        try (RandomAccessFile f = new RandomAccessFile(sfo, "r")) {
            final int length = (int) Math.min(f.length(), 65536);
            final byte[] d = new byte[length];
            f.readFully(d);
            if (length < 20 || d[0] != 0 || d[1] != 'P' || d[2] != 'S' || d[3] != 'F') return null;
            final int keys = le32(d, 8), values = le32(d, 12), count = le32(d, 16);
            String title = null, version = null;
            for (int i = 0; i < count && 20 + i * 16 + 16 <= length; ++i) {
                final int e = 20 + i * 16;
                final int keyOffset = (d[e] & 0xff) | (d[e + 1] & 0xff) << 8;
                final int len = le32(d, e + 4), off = le32(d, e + 12);
                final String key = cString(d, keys + keyOffset);
                if (values + off + len > length) continue;
                if (key.equals("TITLE_ID")) title = cString(d, values + off);
                if (key.equals("APP_VER")) version = cString(d, values + off);
            }
            return new String[] {title, version};
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    private static int le32(byte[] d, int at) {
        return (d[at] & 0xff) | (d[at + 1] & 0xff) << 8 | (d[at + 2] & 0xff) << 16 | (d[at + 3] & 0xff) << 24;
    }

    private static String cString(byte[] d, int at) {
        int end = at;
        while (end < d.length && d[end] != 0) ++end;
        return new String(d, at, end - at, StandardCharsets.UTF_8);
    }

    /** The driver this start uses, for device.txt and game.log: what it is, its version, where it came from. */
    static String driverDescription(Context c) {
        final String used = effectiveDriver(c);
        if (DRIVER_SYSTEM.equals(used)) return "the phone's own driver (system)";
        if (DRIVER_BUNDLED.equals(used)) return "bundled Turnip (" + bundledDriverName(c) + ")";
        final DriverManager.Installed d = DriverManager.find(used);
        return d != null ? "custom: " + d.label() + (d.vendor.isEmpty() ? "" : ", vendor " + d.vendor)
                : "custom " + used + " (missing: the bundled Turnip or the system driver is used)";
    }

    /** The bundled driver's file name in the APK's assets (gpu_driver/), or null. */
    static String bundledDriverName(Context c) {
        try {
            final String[] names = c.getAssets().list("gpu_driver");
            if (names != null) {
                for (String n : names) {
                    if (n.endsWith(".so")) return n;
                }
            }
        } catch (IOException ignored) {
        }
        return null;
    }

    /**
     * The driver for this start, copied into the app's private files (libadrenotools can only dlopen
     * from there): the bundled Turnip, or a .so from /sdcard/B4S/driver by name. Null: the phone's own.
     */
    static File stageDriver(Context c) throws IOException {
        final String choice = effectiveDriver(c);
        if (DRIVER_SYSTEM.equals(choice)) return null;
        final File dir = new File(c.getFilesDir(), "gpu_driver");
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        if (DRIVER_BUNDLED.equals(choice)) {
            final String name = bundledDriverName(c);
            if (name == null) return null;
            final File out = new File(dir, name);
            // Copied again after each install of the APK (it may carry another build).
            long stamp = 0;
            try {
                stamp = c.getPackageManager().getPackageInfo(c.getPackageName(), 0).lastUpdateTime;
            } catch (android.content.pm.PackageManager.NameNotFoundException ignored) {
            }
            final File mark = new File(dir, name + ".stamp");
            if (!out.isFile() || !String.valueOf(stamp).equals(readText(mark))) {
                try (InputStream in = c.getAssets().open("gpu_driver/" + name)) {
                    copy(in, out);
                }
                writeText(mark, String.valueOf(stamp));
            }
            return out;
        }
        // A custom driver: a plain .so in /sdcard/B4S/driver, or a package's folder there (DriverManager).
        final DriverManager.Installed custom = DriverManager.find(choice);
        if (custom == null) return null;
        final File src = custom.library;
        final String id = choice.startsWith(DriverManager.DIR_PREFIX) ? choice.substring(DriverManager.DIR_PREFIX.length()) + "_" : "";
        final File out = new File(dir, "custom_" + id + src.getName());
        if (out.length() != src.length() || out.lastModified() < src.lastModified()) {
            try (InputStream in = new FileInputStream(src)) {
                copy(in, out);
            }
        }
        return out;
    }

    /** KEY=VALUE lines of /sdcard/B4S/env.txt ('#' starts a comment). */
    static Map<String, String> readEnvFile() {
        final Map<String, String> env = new LinkedHashMap<>();
        final String text = readText(envFile());
        if (text == null) return env;
        for (String line : text.split("\n")) {
            line = line.trim();
            if (line.isEmpty() || line.startsWith("#")) continue;
            final int eq = line.indexOf('=');
            if (eq <= 0) continue;
            env.put(line.substring(0, eq).trim(), line.substring(eq + 1).trim());
        }
        return env;
    }

    /** The last lines of the last run's log, for the launcher. */
    static String logTail(int lines) {
        final File log = gameLog();
        if (!log.isFile()) return null;
        try (RandomAccessFile f = new RandomAccessFile(log, "r")) {
            final long size = f.length();
            final int chunk = (int) Math.min(size, 16384);
            final byte[] d = new byte[chunk];
            f.seek(size - chunk);
            f.readFully(d);
            final String[] all = new String(d, StandardCharsets.UTF_8).split("\n");
            final StringBuilder sb = new StringBuilder();
            for (int i = Math.max(1, all.length - lines); i < all.length; ++i) sb.append(all[i]).append('\n');
            return sb.toString();
        } catch (IOException e) {
            return null;
        }
    }

    /**
     * A log the game wrote to the app's own files (fast storage, not /sdcard's FUSE: B4S_NGS2_LOG=1 writes
     * ngs2.log there) is copied next to game.log under another name at the next start, where adb and the
     * player can read it.
     */
    static void keepPrivateLog(Context c, String name, String as) {
        final File from = new File(c.getFilesDir(), name);
        if (!from.isFile()) return;
        try (InputStream in = new FileInputStream(from)) {
            copy(in, new File(logDir(), as));
        } catch (IOException e) {
            Log.w(TAG, "cannot copy " + from + ": " + e);
            return;
        }
        if (!from.delete()) Log.w(TAG, "cannot delete " + from);
    }

    /** game.log becomes game-prev.log, so a crash's log survives the next start. */
    static void rotateLog() {
        final File log = gameLog();
        if (log.isFile()) {
            final File prev = new File(logDir(), "game-prev.log");
            if (prev.exists() && !prev.delete()) Log.w(TAG, "cannot delete " + prev);
            if (!log.renameTo(prev)) Log.w(TAG, "cannot rename " + log);
        }
    }

    static String readText(File f) {
        try (InputStream in = new FileInputStream(f)) {
            final byte[] d = new byte[(int) Math.min(f.length(), 1 << 20)];
            int n = 0;
            while (n < d.length) {
                final int r = in.read(d, n, d.length - n);
                if (r < 0) break;
                n += r;
            }
            return new String(d, 0, n, StandardCharsets.UTF_8);
        } catch (IOException e) {
            return null;
        }
    }

    static void writeText(File f, String text) throws IOException {
        try (OutputStream out = new FileOutputStream(f)) {
            out.write(text.getBytes(StandardCharsets.UTF_8));
        }
    }

    private static void copy(InputStream in, File out) throws IOException {
        final File tmp = new File(out.getPath() + ".tmp");
        try (OutputStream o = new FileOutputStream(tmp)) {
            final byte[] buf = new byte[1 << 16];
            int n;
            while ((n = in.read(buf)) > 0) o.write(buf, 0, n);
        }
        if (!tmp.renameTo(out)) throw new IOException("cannot rename " + tmp + " to " + out);
    }
}
