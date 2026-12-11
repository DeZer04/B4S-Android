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
    // B4S, 2026-12-10 (agent I18N): the names on screen are string resources (Lang.t), as every table of names below.
    static final int[] PATCH_NAMES = {R.string.opt_patch_540p_shadow512, R.string.opt_patch_540p_shadow1024,
            R.string.opt_patch_540p_views, R.string.opt_patch_540p, R.string.opt_patch_720p, R.string.opt_patch_480p,
            R.string.opt_patch_none};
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
     * B4S, 2026-12-08 (agent MALI46, docs/research/mali-lowend-2026-12-08.md §2): Ultra Ringan, index 6, listed after
     * Super Ringan: Super Ringan's switches at 500x280 (make_patches.py --resolution 270p: whole 20 px motion blur
     * tiles, 16:9 within 0.5 %), 61 % of 360p's pixels, for the Bifrost Malis (G52, G76) at 3-10 fps. Its three
     * sRender setup functions have no 500x280 variant in librecomp and run under FEX, once at start.
     * B4S, 2026-12-10 (agent RES2K, docs/research/res-2k-2026-12-10.md): 1080p (index 7) and 2K (eksperimen) (index 8),
     * listed first, for flagship GPUs only (presetOffered; never in B4S Lite): the game's own 1920x1080 (patches-1080p.bin:
     * the fixes every preset has, no render size writes) and 2560x1440 (patches-1440p.bin, krixsan's 1440p without his
     * no-op icon writes and the Garlic heap the module cannot apply). Both keep every effect and, with Kualitas bayangan
     * Otomatis, the game's 2048² shadows (presetShadowSize: no "shadow512" in the names). 2K always presents at the game's
     * size (surfaceFollowsGame).
     * B4S, 2026-12-10 (owner's decisions, res-2k-2026-12-10.md §15): 2K only on the 8 Gen 3 class with a 12 GB phone
     * (presetOffered: DeviceInfo.twoKGpu, TWO_K_MIN_RAM_MB), never on a Mali without the PanVK G925 driver (a saved 2K plays
     * as 1080p there: savedPresetInForce); patches-1440p.bin leaves the menu's 3D scene texture at its own 1920x1080 (no
     * --menu-res), and with Layar lebar MENU_RES_PATCH sizes it to the wide frame (patchLayers).
     */
    // B4S, 2026-12-10 (agent LOWEND, docs/research/lowend-2026-12-10.md): Kentang, index 9 (after RES2K's 7 and 8, as the
    // index is saved), listed after Ultra Ringan: Ultra Ringan's file with the effects culled at 30 m, their detail halved,
    // the stage overlay planes not drawn and the stage models' LOD distances x0.35; shadows always off (shadows()), and the
    // renderer's pass-merging upload switches (GameActivity, potato()). In B4S Lite too.
    static final String[] PRESET_NAMES = {"Kualitas", "Seimbang", "Ringan", "Kustom", "Tinggi", "Super Ringan", "Ultra Ringan",
            "1080p", "2K (eksperimen)", "Kentang"};
    /**
     * B4S, 2026-12-10 (agent I18N, docs/research/i18n-2026-12-10.md): PRESET_NAMES as the launcher shows them (presetName), in
     * the language in force. The names stay the same in English (they are what env.txt, game.log, the guide and the testers
     * use) but for 2K's "(eksperimen)"; each English line under a name (PRESET_ABOUT) starts with what the name means.
     * PRESET_NAMES itself stays the logs' and the PC test's name.
     */
    static final int[] PRESET_LABELS = {R.string.opt_preset_kualitas_name, R.string.opt_preset_seimbang_name,
            R.string.opt_preset_ringan_name, R.string.opt_preset_kustom_name, R.string.opt_preset_tinggi_name,
            R.string.opt_preset_superringan_name, R.string.opt_preset_ultraringan_name, R.string.opt_preset_1080p_name,
            R.string.opt_preset_2k_name, R.string.opt_preset_kentang_name};
    /** What each preset does (presetAbout); PRESET_ABOUT_GSR's sentence after it outside B4S Lite (0: none). */
    static final int[] PRESET_ABOUT = {R.string.opt_preset_kualitas_about, R.string.opt_preset_seimbang_about,
            R.string.opt_preset_ringan_about, R.string.opt_preset_kustom_about, R.string.opt_preset_tinggi_about,
            R.string.opt_preset_superringan_about, R.string.opt_preset_ultraringan_about, R.string.opt_preset_1080p_about,
            R.string.opt_preset_2k_about, R.string.opt_preset_kentang_about};
    static final int[] PRESET_ABOUT_GSR = {0, 0, R.string.opt_preset_ringan_about_gsr, 0, 0,
            R.string.opt_preset_superringan_about_gsr, R.string.opt_preset_ultraringan_about_gsr, 0, 0, 0};

    /** A preset's name on screen (PRESET_LABELS). */
    static String presetName(int preset) {
        return Lang.t(PRESET_LABELS[preset]);
    }

    /** A preset's line in the launcher's language, with the "Penajam gambar" hint outside B4S Lite (PRESET_ABOUT_GSR). */
    static String presetAbout(int preset) {
        final String about = Lang.t(PRESET_ABOUT[preset]);
        return BuildConfig.LITE || PRESET_ABOUT_GSR[preset] == 0 ? about : about + " " + Lang.t(PRESET_ABOUT_GSR[preset]);
    }
    // B4S, 2026-12-09: B4S Lite has no "Penajam gambar" (imageSharpener), so its texts above do not point at it.
    // B4S, 2026-12-08 (1.0): the presets below Kualitas keep the water's live reflection at a quarter of the screen
    // (--water-reflection-quarter) instead of none: without it the stages whose water has no static map drew it black
    // (testers, Seimbang and lighter since dev21; Kualitas in dev48). Kualitas is back to the half-screen reflection.
    static final String[] PRESET_FILES = {"patches-540p-shadow512.bin", "patches-540p-shadow512-mobile.bin",
            "patches-480p-shadow512-mobile-max.bin", null, "patches-720p.bin", "patches-360p-shadow512-mobile-max.bin",
            "patches-270p-shadow512-mobile-max.bin", "patches-1080p.bin", "patches-1440p.bin", "patches-270p-shadow512-kentang.bin"};
    /** env.txt's B4S_PRESET values (scripted tests choose a preset without the screen); "1440p" is read as "2k" too. */
    static final String[] PRESET_KEYS = {"kualitas", "seimbang", "ringan", "kustom", "tinggi", "superringan", "ultraringan",
            "1080p", "2k", "kentang"};
    static final int PRESET_BALANCED = 1, PRESET_LIGHT = 2, PRESET_CUSTOM = 3, PRESET_HIGH = 4, PRESET_SUPER_LIGHT = 5,
            PRESET_ULTRA_LIGHT = 6, PRESET_1080 = 7, PRESET_2K = 8, PRESET_POTATO = 9;
    /**
     * B4S, 2026-12-09 (docs/research/lite-edition-2026-12-09.md, B6): the preset and "Bayangan" until the player picks
     * one: Kualitas with shadows, and in B4S Lite (BuildConfig.LITE) Super Ringan without them.
     */
    static final int PRESET_DEFAULT = BuildConfig.LITE ? PRESET_SUPER_LIGHT : 0;
    static final boolean SHADOWS_DEFAULT = !BuildConfig.LITE;
    /**
     * The order the launcher lists the presets in (heaviest first, Kustom last): indexes into PRESET_NAMES.
     * B4S, 2026-12-09: B4S Lite lists only the four light ones (litePresetShown); a saved Tinggi, Kualitas or Kustom reads
     * as PRESET_DEFAULT there (presetChoice).
     * B4S, 2026-12-10 (agent RES2K): 2K and 1080p first, shown only where presetOffered says (presetListed); not in Lite.
     * B4S, 2026-12-10 (agent LOWEND): Kentang after Ultra Ringan, in both editions.
     */
    static final int[] PRESET_ORDER = BuildConfig.LITE ? new int[] {PRESET_BALANCED, PRESET_LIGHT, PRESET_SUPER_LIGHT,
            PRESET_ULTRA_LIGHT, PRESET_POTATO} : new int[] {PRESET_2K, PRESET_1080, PRESET_HIGH, 0, PRESET_BALANCED, PRESET_LIGHT,
            PRESET_SUPER_LIGHT, PRESET_ULTRA_LIGHT, PRESET_POTATO, PRESET_CUSTOM};

    /** B4S, 2026-12-09: whether B4S Lite offers `preset` (Seimbang, Ringan, Super Ringan, Ultra Ringan; 2026-12-10 Kentang). */
    static boolean litePresetShown(int preset) {
        return preset == PRESET_BALANCED || preset == PRESET_LIGHT || preset == PRESET_SUPER_LIGHT || preset == PRESET_ULTRA_LIGHT
                || preset == PRESET_POTATO;
    }

    /** B4S, 2026-12-10 (agent LOWEND): the Kentang preset in force (env.txt's B4S_PRESET=kentang included). */
    static boolean potato(Context c) {
        return preset(c) == PRESET_POTATO;
    }

    // --- B4S, 2026-12-10 (agent RES2K, docs/research/res-2k-2026-12-10.md): 1080p and 2K for flagship GPUs ----------------

    /** The presets above the 720p Tinggi: 1080p and 2K (eksperimen). */
    static boolean highResPreset(int preset) {
        return preset == PRESET_1080 || preset == PRESET_2K;
    }

    /** Pengaturan › Lanjutan: list 1080p and 2K on any GPU (off by default; the normal edition only). */
    static final String HIGH_RES_ANY_KEY = "hires_any_gpu";
    /** The RAM 1080p asks for: an "8 GB" phone reports about 7.3-7.7 GB to Android (testers' device.txt). */
    static final long HIGH_RES_MIN_RAM_MB = 7000;
    /**
     * B4S, 2026-12-10 (owner): the RAM 2K asks for, a 12 GB phone: ActivityManager reports 11,113-11,279 MB on the testers'
     * and the Poco X6's 12 GB phones, a 10 GB phone about 9,400.
     */
    static final long TWO_K_MIN_RAM_MB = 10500;

    static boolean highResAnyGpu(Context c) {
        return !BuildConfig.LITE && prefs(c).getBoolean(HIGH_RES_ANY_KEY, false);
    }

    /**
     * Whether the preset sheet lists `preset` (1080p or 2K): never in B4S Lite; else its GPU and RAM rule (presetRuleMet),
     * or the Lanjutan switch (highResAnyGpu). A saved 1080p stays in force and listed either way (presetListed): the rule
     * only decides what is offered. B4S, 2026-12-10 (owner): 2K never on a Mali whose driver is not the PanVK G925 build
     * (twoKDriverOk), the switch on or not; a saved 2K reads as 1080p there (presetChoice).
     */
    static boolean presetOffered(Context c, int preset) {
        if (!highResPreset(preset)) return !BuildConfig.LITE || litePresetShown(preset);
        if (BuildConfig.LITE) return false;
        final String gpu = prefs(c).getString("gpu_name", "");
        if (preset == PRESET_2K && DeviceInfo.isArmGpu(gpu) && !twoKDriverOk(gpu, effectiveDriver(c))) return false;
        return highResAnyGpu(c) || presetRuleMet(preset, gpu, DeviceInfo.ramMb(c));
    }

    /** presetOffered's GPU and RAM rule without the switch (pure, for the logs and the PC test): 1080p and 2K each their own. */
    static boolean presetRuleMet(int preset, String gpu, long ramMb) {
        if (preset == PRESET_2K) return DeviceInfo.twoKGpu(gpu) && (ramMb <= 0 || ramMb >= TWO_K_MIN_RAM_MB);
        return highResRuleMet(gpu, ramMb);
    }

    /** 1080p's rule: DeviceInfo.highResGpu with at least HIGH_RES_MIN_RAM_MB (unknown RAM passes). */
    static boolean highResRuleMet(String gpu, long ramMb) {
        return DeviceInfo.highResGpu(gpu) && (ramMb <= 0 || ramMb >= HIGH_RES_MIN_RAM_MB);
    }

    /**
     * B4S, 2026-12-10 (owner): 2K on an Arm GPU only with the PanVK G925 build (maliSurfaceSafeDriver), the one driver proven
     * at a full-size surface: with any other Mali driver the 1080-line surface cap turns 2K into 1440 lines shown at 1080, the
     * full cost for no sharpness. Every other GPU: true.
     */
    static boolean twoKDriverOk(String gpu, String driver) {
        return !DeviceInfo.isArmGpu(gpu) || maliSurfaceSafeDriver(driver);
    }

    /**
     * B4S, 2026-12-10 (owner): the saved preset as it is played: a saved 2K on a Mali without the G925 driver is 1080p
     * (twoKDriverOk); the saved value itself is kept, so 2K comes back with that driver. Pure (the PC test).
     */
    static int savedPresetInForce(int saved, String gpu, String driver) {
        return saved == PRESET_2K && !twoKDriverOk(gpu, driver) ? PRESET_1080 : saved;
    }

    /** The preset sheet lists `preset`: every preset of PRESET_ORDER, 1080p and 2K only when offered or chosen now. */
    static boolean presetListed(Context c, int preset, int selected) {
        return !highResPreset(preset) || preset == selected || presetOffered(c, preset);
    }

    /** For device.txt and game.log: whether 1080p and 2K are offered here and why. */
    static String highResDescription(Context c) {
        final String gpu = prefs(c).getString("gpu_name", "");
        final long ram = DeviceInfo.ramMb(c);
        if (BuildConfig.LITE) return "1080p/2K not offered (B4S Lite)";
        final String driver = DeviceInfo.isArmGpu(gpu) ? effectiveDriver(c) : "";
        return "1080p " + (presetOffered(c, PRESET_1080) ? "offered" : "not offered") + " (GPU rule "
                + (DeviceInfo.highResGpu(gpu) ? "met" : "not met") + ", RAM " + ram + " MB"
                + (ram > 0 && ram < HIGH_RES_MIN_RAM_MB ? " under " + HIGH_RES_MIN_RAM_MB : "") + "), 2K "
                + (presetOffered(c, PRESET_2K) ? "offered" : "not offered") + " (GPU rule " + (DeviceInfo.twoKGpu(gpu) ? "met" : "not met")
                + ", RAM " + ram + " MB" + (ram > 0 && ram < TWO_K_MIN_RAM_MB ? " under " + TWO_K_MIN_RAM_MB : "")
                + (twoKDriverOk(gpu, driver) ? "" : "; Mali driver " + driver + " is not the PanVK G925 build") + ")"
                + (highResAnyGpu(c) ? "; Lanjutan switch on" : "");
    }

    /**
     * 2K presents at the game's own size ("2K must present at a matching surface"): the surface follows the game whatever
     * "Resolusi layar" says, as "Sama dengan game" does (GameActivity.surfaceSize), and on a Mali the 1080-line cap still
     * applies unless the driver is the G925 one or env.txt says B4S_MALI_SURFACE=native. True for a render of more than
     * 1080 lines (2K, its wide sizes).
     */
    static boolean surfaceFollowsGame(Context c) {
        return gameRenderSize(c)[1] > 1080;
    }

    /** The "Resolusi layar" lines in force (DISPLAY_LINES, env.txt's B4S_DISPLAY), -1 (the game's size) with surfaceFollowsGame. */
    static int surfaceLines(Context c) {
        return surfaceFollowsGame(c) ? -1 : DISPLAY_LINES[display(c)];
    }

    /**
     * B4S, 2026-12-07 (agent SHADOW, docs/research/shadows-60fps-720p.md): "Bayangan" ("shadows", on by default).
     * Off, the launcher lays this bundled file (make_patches.py --no-canary --shadow-size 512 --no-shadows) over the
     * preset's: the shadow units' draw and light kind become cUnit's defaults (vtable slots only), so no shadow map
     * is drawn and every surface takes the game's own no-shadow path; the unused maps stay at 512².
     */
    static final String NO_SHADOW_PATCH = "patches-noshadow.bin";

    /**
     * B4S, 2026-12-07 (agent CHEAT, docs/research/cheats.md): "Cheat" (Lanjutan, off by default). On, the launcher lays this
     * bundled file (tools/bbprobe/make_cheats.py: the hooks and code caves of the three cheats) over the preset's, after
     * NO_SHADOW_PATCH, and B4S_CHEATS names the cheats switched on (CHEAT_KEYS, the "cheat_<key>" choices): the runtime
     * writes them into the caves' flag bytes (b4s/loader.c), and the in-game menu (Insert or L3+R3) switches them while
     * playing. Off, the patch file in force is the one without it, byte for byte.
     * B4S, 2026-12-07 (dev42): the file is laid over every preset, the switch off too, with every cheat off at the start, so
     * the in-game menu's "Cheat" tab (the on-screen MENU button) always has them; "Cheat" picks which ones start on. A
     * Poco X6 battle with and without the file ran at the same speed (26.2 vs 25.5 fps, within run-to-run noise).
     */
    static final String CHEAT_PATCH = "patches-cheats.bin";
    /**
     * B4S, 2026-12-11 (docs/research/cheat-invincible-2026-12-11.md): + "invincible", "Kebal": hits and drains do not lower
     * the players' life in battle (the file's caves on the units' virtual SetLife and on AddLife, flag 3; a switch, as 1 Hit
     * Kill); the game's own settings of a life (story, rules) still apply. Every cheat that acts on a unit acts in battle
     * only (the game's own "mission running" byte).
     */
    static final String[] CHEAT_KEYS = {"onehit", "basara", "drive", "invincible"};
    static final int CHEAT_INVINCIBLE = 3;
    /**
     * B4S, 2026-12-09 (docs/research/cheats.md "Trigger"): the BASARA and Sengoku Drive cheats take a mode, CHEAT_MODES:
     * Mati, Unlimited (the gauge always full, as before) or Trigger (the gauge drains as the game does and fills again on
     * an event: a defeated enemy for BASARA, a hit given or taken for Sengoku Drive). 1 Hit Kill stays one switch.
     */
    static final int[] CHEAT_NAMES = {R.string.opt_cheat_onehit_name, R.string.opt_cheat_basara_name, R.string.opt_cheat_drive_name,
            R.string.opt_cheat_invincible_name};
    static final boolean[] CHEAT_HAS_MODES = {false, true, true, false};
    static final int CHEAT_OFF = 0, CHEAT_UNLIMITED = 1, CHEAT_TRIGGER = 2;
    static final int[] CHEAT_MODES = {R.string.opt_cheat_mode_off, R.string.opt_cheat_mode_unlimited, R.string.opt_cheat_mode_trigger};
    static final int[] CHEAT_ABOUT = {R.string.opt_cheat_onehit_about, R.string.opt_cheat_basara_about, R.string.opt_cheat_drive_about,
            R.string.opt_cheat_invincible_about};
    /** What each mode does (CHEAT_MODES' order), for the cheats with modes. */
    static final int[][] CHEAT_MODE_ABOUT = {
            null,
            {R.string.opt_cheat_basara_mode_off_about, R.string.opt_cheat_basara_mode_unlimited_about,
                    R.string.opt_cheat_basara_mode_trigger_about},
            {R.string.opt_cheat_drive_mode_off_about, R.string.opt_cheat_drive_mode_unlimited_about,
                    R.string.opt_cheat_drive_mode_trigger_about},
            null};

    /**
     * B4S, 2026-12-09 (docs/research/lite-edition-2026-12-09.md part A): "HUD minimal". This bundled file
     * (make_patches.py --lite-hud) is laid over every preset after CHEAT_PATCH, so the in-game menu can switch it at any
     * time; B4S_LITE_HUD (liteHudAtStart) sets it at the start. On, the battle's dialog box with portraits, battle reports,
     * "achieved" messages and the notices (level up, new skill, item, money, stat up, gate open) are not drawn; names and
     * HP bars over heads, the general's bar, the player's gauges, kills, combo, minimap, missions and tutorials stay.
     */
    static final String LITE_HUD_PATCH = "patches-litehud.bin";
    static final String LITE_HUD_KEY = "lite_hud";
    static final int LITE_HUD_ABOUT = R.string.opt_hud_minimal_about;
    /** The switch's default, from the edition's flavor (app/build.gradle): off in the normal app, on in B4S Lite. */
    static final boolean HUD_MINIMAL_DEFAULT = BuildConfig.HUD_MINIMAL_DEFAULT;

    /**
     * The surface's height (the compositor scales it to the screen for free); 0 = the screen's own;
     * -1 = the game's own render size, the surface in the game's 16:9 shape (the GPU does no scaling at
     * all: the fast present path, b4s vk_presenter.cpp). New choices go at the end: the index is saved.
     */
    static final int[] DISPLAY_NAMES = {R.string.opt_display_720p, R.string.opt_display_540p, R.string.opt_display_1080p,
            R.string.opt_display_screen, R.string.opt_display_game};
    static final int[] DISPLAY_LINES = {720, 540, 1080, 0, -1};
    static final int DISPLAY_GAME = 4;

    /**
     * The frame rate ("fps", the index is saved): the game's own choice per screen, or presentation capped at 30
     * (B4S_FRAME_CAP=30). B4S, 2026-12-02 (0.1.2): the cap alone; the game keeps its variable time step, so its
     * speed stays right below 30 fps. Up to 0.1.1 index 1 also set B4S_FPS30 (the game's own 30 fps mode, a fixed
     * 1/29.97 s step: slow motion on a phone that cannot hold 30, 24.7 fps = 83 % speed in a tester's log);
     * the saved 1 now means the cap only (the migration), and that mode is gameFps30's own setting.
     */
    static final int[] FPS_NAMES = {R.string.opt_fps_game, R.string.opt_fps_lock30};

    /**
     * B4S, 2026-12-07 (agent SHADOW, docs/research/shadows-60fps-720p.md): "Batas FPS", 30 or 60, saved in the "fps" key:
     * 1 = 30 (the former "Kunci 30 FPS"), FPS_SAVED_60 = 60; an install that never chose and the former 0 ("Bawaan
     * game", no cap) read as 30 (the owner's choice, 2026-12-07: 30 for everyone, 60 is opt-in). A cap leaves the game's
     * own choice per scene alone: its 60 fps mode where it picks it (title, menus, the battle itself on the bench
     * route), its 29.97 fps mode elsewhere (the battle preparation and 出陣 screens).
     * B4S, 2026-12-09 (custom FPS lock, FpsLock, docs/research/fps-lock-2026-12-09.md): any whole number from 15 to 60 in
     * FPS_LOCK_KEY; "fps" is still written (2 for 60, else 1) for an older APK, and read when FPS_LOCK_KEY is absent.
     */
    static final int FPS_SAVED_30 = 1, FPS_SAVED_60 = 2;
    static final String FPS_LOCK_KEY = "fps_lock";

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

    /** B4S, 2026-12-09: /sdcard/B4S, B4S Lite's /sdcard/B4S-Lite (BuildConfig.DATA_DIR, the edition's flavor). */
    static File dataDir() {
        return new File(Environment.getExternalStorageDirectory(), BuildConfig.DATA_DIR);
    }

    static File gameDir() {
        return new File(dataDir(), TITLE_ID);
    }

    /**
     * B4S, 2026-12-08: the game folder the game is played from when no .pkg is chosen: one the player picked (an
     * unpacked dump, e.g. a .zip's CUSA01159 folder left where it was extracted; "Pilih Folder Game"), else gameDir().
     * gameDir() stays the extract target, so "Hapus Folder Hasil Ekstrak" never touches the player's own folder.
     */
    static File folderDir(Context c) {
        final String p = prefs(c).getString("game_folder", "");
        return p.isEmpty() ? gameDir() : new File(p);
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

    /**
     * B4S, 2026-12-08: the PC port's settings file, where Pengaturan › Kontrol › Tombol gamepad writes its pad.<input>=
     * lines (GamepadButtons); the runtime reads them at the start through BB_CONFIG (GameActivity.prepareEnvironment).
     */
    static File configFile() {
        return new File(dataDir(), "basara.ini");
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
        if (s.kind() == GameSource.Kind.FOLDER) return folderDir(c);
        if (s.kind() == GameSource.Kind.MIXED) return smallDir(c); // B4S, 2026-12-11 (mixed source): read mode's small files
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

    /**
     * B4S, 2026-12-08: the same preferences, read again from the file when the other process wrote it since (the
     * launcher and the game each keep a copy; a write from a stale copy would put the other's changes back). The
     * in-game menu's touch settings write from the game's process, the launcher's Pengaturan from its own.
     */
    @SuppressWarnings("deprecation")
    static SharedPreferences freshPrefs(Context context) {
        return context.getSharedPreferences(PREFS, Context.MODE_MULTI_PROCESS);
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
        // B4S, 2026-12-09: B4S Lite: a preset it does not show (Tinggi, Kualitas, Kustom; none saved) is its default.
        if (BuildConfig.LITE) {
            final int saved = p.getInt("preset", -1);
            return litePresetShown(saved) ? saved : PRESET_DEFAULT;
        }
        if (!p.contains("preset")) return patchChoice(c) != 0 ? PRESET_CUSTOM : PRESET_DEFAULT;
        // B4S, 2026-12-10 (owner): a saved 2K on a Mali without the PanVK G925 driver plays as 1080p (twoKBlocked says why).
        final int saved = clamp(p.getInt("preset", 0), PRESET_NAMES.length);
        final String gpu = p.getString("gpu_name", "");
        return saved == PRESET_2K && DeviceInfo.isArmGpu(gpu) ? savedPresetInForce(saved, gpu, effectiveDriver(c)) : saved;
    }

    /**
     * B4S, 2026-12-10 (owner): why a saved 2K plays as 1080p here, for the logs and the preset row, or null when it does not
     * (not saved, env.txt's B4S_PRESET in force, or the driver allows it).
     */
    static String twoKBlocked(Context c) {
        if (BuildConfig.LITE || presetFromEnv() >= 0) return null;
        final SharedPreferences p = prefs(c);
        if (!p.contains("preset") || p.getInt("preset", 0) != PRESET_2K) return null;
        final String gpu = p.getString("gpu_name", "");
        if (!DeviceInfo.isArmGpu(gpu)) return null;
        final String driver = effectiveDriver(c);
        if (twoKDriverOk(gpu, driver)) return null;
        return "2K saved, 1080p in force: on a Mali 2K needs the PanVK G925 driver (driver in use: " + driver + ")";
    }

    /**
     * env.txt's B4S_PRESET (kualitas, seimbang, ringan, superringan, kustom, tinggi; ultraringan, 1080p, 2k, kentang:
     * PRESET_KEYS) as an index; -1 when unset or unknown. Spaces, '-' and '_' are ignored ("super-ringan" = "superringan").
     */
    static int presetFromEnv() {
        final String value = readEnvFile().get("B4S_PRESET");
        if (value == null) return -1;
        final String key = value.toLowerCase(Locale.ROOT).replaceAll("[\\s_-]", "");
        if (key.equals("1440p")) return PRESET_2K; // B4S, 2026-12-10 (agent RES2K): the 2K preset by its size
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
     *   B4S, 2026-12-10 (owner): Kentang for the G57 MC1/MC2, the Adreno below the 630 and the Bifrost Malis
     *   (DeviceInfo.potatoGpu), in B4S Lite too; the other small Malis keep Super Ringan;
     * - a 5th-generation Mali with 6 cores or more (DeviceInfo.bigNewMali: G720, G925; B4S, 2026-12-08): Seimbang,
     *   shadows on (a Mali-G720 MC7 held 30 fps with shadows up to Kualitas);
     * - a bigger Mali (G610/G615/G710 and later) and an Adreno 630-729 (the 7s Gen 2's 710 holds 30 fps on
     *   Ringan): Ringan; shadows off on these Malis (their drivers are the least tested), on otherwise;
     * - the Adreno 730 (Snapdragon 8 Gen 1: a tester's phone throttled to 1.0-1.4 GHz): Seimbang;
     * - Adreno 740 and newer: Kualitas.
     * Other GPUs and an unknown name: none.
     * B4S, 2026-12-09: B4S Lite suggests one step lighter (litePreset).
     */
    static int recommendedPreset(String gpu) {
        final int preset = normalRecommendedPreset(gpu);
        return BuildConfig.LITE ? litePreset(preset) : preset;
    }

    /**
     * B4S, 2026-12-09 (owner): B4S Lite's suggestion from the normal app's (normalRecommendedPreset), one step lighter and
     * only among the presets Lite shows (PRESET_ORDER):
     *   normal Tinggi, Kualitas  -> Seimbang      (Kualitas is hidden in Lite; Tinggi is never suggested)
     *   normal Seimbang          -> Ringan        (Adreno 730; Mali-G720/G925 with 6+ cores)
     *   normal Ringan            -> Super Ringan  (Adreno 630-729; Mali-G610/G615/G710 and other big Malis)
     *   normal Super Ringan      -> Ultra Ringan  (small Malis other than the G57 MC1/MC2, e.g. a G57 MC3, G615 MC2)
     *   normal Ultra Ringan      -> Ultra Ringan
     *   normal Kentang           -> Kentang       (B4S, 2026-12-10: Bifrost Malis, the G57 MC1/MC2, Adreno below 630)
     *   none (-1)                -> none          (Xclipse, other GPUs, an unknown name)
     */
    static int litePreset(int normal) {
        switch (normal) {
            case PRESET_HIGH:
            case 0: // Kualitas
                return PRESET_BALANCED;
            case PRESET_BALANCED:
                return PRESET_LIGHT;
            case PRESET_LIGHT:
                return PRESET_SUPER_LIGHT;
            case PRESET_SUPER_LIGHT:
            case PRESET_ULTRA_LIGHT:
                return PRESET_ULTRA_LIGHT;
            case PRESET_POTATO:
                return PRESET_POTATO;
            default:
                return -1;
        }
    }

    /** The normal app's suggestion for this GPU (recommendedPreset's notes), or -1: Recommendation's table (dev14). */
    private static int normalRecommendedPreset(String gpu) {
        return Recommendation.normalPreset(gpu);
    }

    /** B4S, 2026-12-07: Ringan, Super Ringan and Ultra Ringan (and Kentang) cap anisotropic filtering at 4x (GameActivity sets B4S_MAX_ANISO). */
    static boolean anisoCap4(Context c) {
        final int preset = preset(c);
        return preset == PRESET_LIGHT || preset == PRESET_SUPER_LIGHT || preset == PRESET_ULTRA_LIGHT || preset == PRESET_POTATO;
    }

    /** Shadows in the suggested settings (recommendedPreset's notes): off on (Ultra/Super) Ringan's lightest and on a Mali older than bigNewMali. */
    static boolean recommendedShadows(String gpu) {
        // B4S, 2026-12-09: B4S Lite suggests no shadows on any GPU. B4S, 2026-12-10 (dev14): Recommendation's table.
        return Recommendation.shadows(gpu, recommendedPreset(gpu));
    }

    /**
     * B4S, 2026-12-07: "Setelan disarankan" (HomePage.recommendedRow), one tap for this GPU: recommendedPreset and
     * recommendedShadows, and on every phone Kualitas tekstur Otomatis, Batas FPS 30, the game's own 30 fps mode
     * off (it plays slow below 30), Mode aman off, low latency on, the picture at the game's size, no GSR and no
     * frame generation. The Helio G99 tester's logs showed what costs most when set otherwise: Mode aman (every
     * function under FEX), a 60 fps limit, the game's 30 fps mode (slow motion).
     * B4S, 2026-12-09: in B4S Lite the same with its own preset (litePreset), no shadows, and HUD minimal on; nothing it
     * hides is turned on (no GSR, no frame generation, the surface at the game's size).
     */
    static void applyRecommended(Context c, String gpu) {
        final int preset = recommendedPreset(gpu);
        if (preset < 0) return;
        if (BuildConfig.LITE) prefs(c).edit().putBoolean(LITE_HUD_KEY, true).apply();
        prefs(c).edit().putInt(SHADOW_QUALITY_KEY, 0).apply(); // B4S, 2026-12-09: Kualitas bayangan Otomatis (the preset's)
        prefs(c).edit().putInt("preset", preset).putBoolean("shadows", recommendedShadows(gpu)).putInt("tex_mem", 0)
                .putInt("fps", FPS_SAVED_30).putInt(FPS_LOCK_KEY, 30).putBoolean(FPS_AUTO_KEY, false)
                .putBoolean("game_fps30", false).putBoolean("safe_mode", false)
                .putBoolean("low_latency", true).putInt("display", DISPLAY_GAME).putBoolean("gsr", false)
                .putBoolean("framegen", false).apply();
    }

    /** Whether the saved settings already are applyRecommended's (false when nothing is suggested). */
    static boolean recommendedApplied(Context c, String gpu) {
        final int preset = recommendedPreset(gpu);
        if (preset < 0) return false;
        if (BuildConfig.LITE && !liteHud(c)) return false; // B4S, 2026-12-09: Lite's suggestion has HUD minimal on
        if (shadowQualityChoice(c) != 0) return false; // B4S, 2026-12-09: and Kualitas bayangan Otomatis
        final SharedPreferences p = prefs(c);
        return presetChoice(c) == preset && p.getBoolean("shadows", SHADOWS_DEFAULT) == recommendedShadows(gpu)
                && texMemChoice(c) == 0 && fpsLockSaved(c) == 30 && !p.getBoolean(FPS_AUTO_KEY, false)
                && !p.getBoolean("game_fps30", false)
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
                + (shadowsForced >= 0 ? " from env.txt B4S_SHADOWS" : "")
                + shadowQualityDescription(c) // B4S, 2026-12-09 (agent SHADOWRES): "Kualitas bayangan"
                + wideDescription(c)
                // B4S, 2026-12-10 (agent RES2K): whether this phone is offered 1080p/2K, with either in force
                + (highResPreset(preset) ? "; " + highResDescription(c) : "")
                // B4S, 2026-12-10 (owner): a saved 2K played as 1080p on a Mali without the G925 driver, and why
                + (twoKBlocked(c) != null ? "; " + twoKBlocked(c) : "");
    }

    /**
     * B4S, 2026-12-08: "; wide 1060x480 (Layar lebar)" when the wide layer is in force, else "". B4S, 2026-12-10: with the
     * tier it starts from and who chose it: "(Layar lebar; tier lower, Resolusi layar lebar Lebih ringan: one tier below the
     * preset's 960x540)", "(Layar lebar; tier lower from env.txt B4S_WIDE_TIER: ...)".
     */
    static String wideDescription(Context c) {
        final int[] wide = wideSize(c);
        if (wide == null) return "";
        final int[] base = baseRenderSize(c);
        return "; wide " + wide[0] + "x" + wide[1] + " (Layar lebar" + (wideFromEnv() >= 0 ? ", env.txt B4S_WIDE" : "")
                + "; tier " + (wideTierLower(c) ? "lower" : "same") + (wideTierFromEnv() >= 0 ? " from env.txt B4S_WIDE_TIER"
                        : ", Resolusi layar lebar " + Lang.indonesian(WIDE_TIER_NAMES[wideTierChoice(c)]))
                + (wide[1] < base[1] ? ": one tier below the preset's " + base[0] + "x" + base[1] : ": the preset's height") + ")";
    }

    /** The saved "Bayangan" choice (on by default; off in B4S Lite: SHADOWS_DEFAULT). */
    static boolean shadowsChoice(Context c) {
        return prefs(c).getBoolean("shadows", SHADOWS_DEFAULT);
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
        // B4S, 2026-12-10 (agent LOWEND): Kentang draws no shadows whatever "Bayangan" says (env.txt still wins, for tests).
        return forced >= 0 ? forced == 1 : shadowsChoice(c) && !potato(c);
    }

    /**
     * B4S, 2026-12-09 (agent SHADOWRES, docs/research/shadow-quality-2026-12-09.md): "Kualitas bayangan" ("shadow_size", the
     * index is saved), the side of the shadow maps: Otomatis (the preset's own: Tinggi 2048, the others 512), Rendah 512,
     * Sedang 1024, Tinggi 2048 (the game's own, as on PS4). The app lays its layer (shadowPatch) over the preset's file when
     * the size differs from the preset's; never with "Bayangan" off (NO_SHADOW_PATCH keeps the unused maps at 512).
     * env.txt's B4S_SHADOW_SIZE (512, 1024, 2048, auto) wins (phone tests). GPU cost on the Poco X6 (Adreno 710): the
     * casters take ~2.5 ms at 512, ~4 ms at 1024 (estimated), ~11 ms at 2048 (measured).
     */
    static final int[] SHADOW_QUALITY_NAMES = {R.string.opt_shadow_quality_auto, R.string.opt_shadow_quality_low,
            R.string.opt_shadow_quality_medium, R.string.opt_shadow_quality_high};
    static final int[] SHADOW_QUALITY_SIZES = {0, 512, 1024, 2048};
    static final int[] SHADOW_QUALITY_ABOUT = {R.string.opt_shadow_quality_auto_about, R.string.opt_shadow_quality_low_about,
            R.string.opt_shadow_quality_medium_about, R.string.opt_shadow_quality_high_about};
    static final String SHADOW_QUALITY_KEY = "shadow_size";
    /** The layer's name, "patches-shadow1024.bin" or "patches-shadow512-bias.bin"; shadowPatch makes its bytes. */
    static final String SHADOW_PATCH_PREFIX = "patches-shadow";
    /**
     * The casters' bias times 2048/size with a smaller map (make_patches.py --shadow-bias-scale both). B4S, 2026-12-11
     * (docs/research/shadow-smooth-2026-12-11.md): on by default for 512 and 1024. The game's bias values are tuned for
     * 2048 texels; at 512 they are a quarter of a texel and lit surfaces shadow themselves (acne: dark, crawling patches on
     * the ground, in the water reflection too; the 512 black ground of story events). B4S_SHADOW_BIAS=off gives the game's
     * bias back (phone A/B: detached shadows at the characters' feet would mean too much).
     */
    static final boolean SHADOW_BIAS_DEFAULT = true;

    static int shadowQualityChoice(Context c) {
        return clamp(prefs(c).getInt(SHADOW_QUALITY_KEY, 0), SHADOW_QUALITY_SIZES.length);
    }

    /** env.txt's B4S_SHADOW_SIZE: 512, 1024 or 2048, 0 for auto/otomatis; -1 when unset or unknown. */
    static int shadowSizeFromEnv() {
        final String value = readEnvFile().get("B4S_SHADOW_SIZE");
        if (value == null) return -1;
        final String v = value.trim().toLowerCase(Locale.ROOT);
        if (v.equals("auto") || v.equals("otomatis") || v.equals("0")) return 0;
        for (int size : SHADOW_QUALITY_SIZES) if (size > 0 && v.equals(String.valueOf(size))) return size;
        Log.w(TAG, "env.txt: unknown B4S_SHADOW_SIZE " + value);
        return -1;
    }

    /** A patch file's shadow map side, from its name: "shadow512" 512, "shadow1024" 1024, else the game's 2048. */
    static int presetShadowSize(String patchName) {
        if (patchName.contains("shadow512")) return 512;
        if (patchName.contains("shadow1024")) return 1024;
        return 2048;
    }

    /** The shadow map side in force with shadows on: env.txt's B4S_SHADOW_SIZE, else the choice; Otomatis the preset's. */
    static int shadowSize(Context c) {
        final int forced = shadowSizeFromEnv();
        final int size = forced >= 0 ? forced : SHADOW_QUALITY_SIZES[shadowQualityChoice(c)];
        return size > 0 ? size : presetShadowSize(patchName(c));
    }

    /** env.txt's B4S_SHADOW_BIAS (0/off/mati, 1/on/aktif) as 0 or 1; -1 when unset or unknown. */
    static int shadowBiasFromEnv() {
        final String value = readEnvFile().get("B4S_SHADOW_BIAS");
        if (value == null) return -1;
        final String v = value.trim().toLowerCase(Locale.ROOT);
        if (v.equals("0") || v.equals("off") || v.equals("mati")) return 0;
        if (v.equals("1") || v.equals("on") || v.equals("aktif")) return 1;
        Log.w(TAG, "env.txt: unknown B4S_SHADOW_BIAS " + value);
        return -1;
    }

    /** The casters' bias scaled in the layer: a map smaller than 2048 and B4S_SHADOW_BIAS (else SHADOW_BIAS_DEFAULT). */
    static boolean shadowBias(Context c) {
        final int forced = shadowBiasFromEnv();
        return shadowSize(c) < 2048 && (forced >= 0 ? forced == 1 : SHADOW_BIAS_DEFAULT);
    }

    /** The "Kualitas bayangan" layer for patchLayers, or null: shadows off, or the preset's own size without the bias. */
    static String shadowLayer(Context c) {
        if (!shadows(c)) return null;
        final int size = shadowSize(c);
        final boolean bias = shadowBias(c);
        if (size == presetShadowSize(patchName(c)) && !bias) return null;
        return SHADOW_PATCH_PREFIX + size + (bias ? "-bias" : "") + ".bin";
    }

    /** For the logs (game.log's device line, device.txt): "; shadow maps 1024x1024 (Kualitas bayangan Sedang, ...)". */
    static String shadowQualityDescription(Context c) {
        final int forced = shadowSizeFromEnv();
        final String chosen = forced >= 0 ? (forced == 0 ? "auto" : String.valueOf(forced)) + " from env.txt B4S_SHADOW_SIZE"
                : Lang.indonesian(SHADOW_QUALITY_NAMES[shadowQualityChoice(c)]);
        if (!shadows(c)) return "; Kualitas bayangan " + chosen + " not applied (shadows off)";
        final int size = shadowSize(c);
        final String layer = shadowLayer(c);
        final int biasForced = shadowBiasFromEnv();
        return "; shadow maps " + size + "x" + size + " (Kualitas bayangan " + chosen
                + (layer == null ? ", the preset's own" : ", + " + layer)
                + (shadowBias(c) ? "; caster bias x" + 2048 / size : size < 2048 ? "; caster bias as the game's" : "")
                + (biasForced >= 0 && size < 2048 ? " from env.txt B4S_SHADOW_BIAS" : "") + ")";
    }

    /**
     * The "Kualitas bayangan" layer (G3PATCH2): make_patches.py --shadow-layer --shadow-size <size> [--shadow-bias-scale
     * both], byte for byte (tools/app/check_shadow_layer.py). uShadow's mMapSize (+0xac): the constructor's default
     * (0xb48a12, the imm32 of mov [r12+0xac], 0x800) and the setter (0xb4a151: mov esi, size; nop in place of the rounding
     * to 32, so a property copy keeps the size); at 2048 the game's own bytes there, over a 512 preset. With `bias` (512,
     * 1024) the casters' constant block (0xb4b21a, 41 B): depth and slope bias times 2048/size from a read-only (k, k)
     * constant of the eboot (0x109702c for 4, 0x1066130 for 2). The module has a lift of each resulting function (the 512
     * and 1024 variants of the constructor, the setter and 0xb4b0d0, the originals at 2048): all native.
     */
    static byte[] shadowPatch(int size, boolean bias) {
        if (size != 512 && size != 1024 && size != 2048) throw new IllegalArgumentException("shadow map size " + size);
        final boolean scaled = bias && size < 2048;
        final java.nio.ByteBuffer b = java.nio.ByteBuffer.allocate(256).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        b.put("G3PATCH2".getBytes(StandardCharsets.US_ASCII)).putLong(0x400000L).putLong(scaled ? 3 : 2);
        b.putLong(0xb48a12L).putLong(4).putInt(size);
        b.putLong(0xb4a151L).putLong(6);
        if (size == 2048) b.put(hex("83c61f83e6e0")); // add esi, 0x1f; and esi, -32 (the game's own)
        else b.put((byte) 0xbe).putInt(size).put((byte) 0x90); // mov esi, size; nop
        if (scaled) {
            final long code = 0xb4b21aL, constant = size == 512 ? 0x109702cL : 0x1066130L;
            b.putLong(code).putLong(41);
            b.put(hex("c4c17b1086ec000000c5f85905")).putInt((int) (constant - (code + 17))); // vmovsd; vmulps xmm0, [rip+K]
            b.put(hex("c5fb1100c4c17a1086fc000000c5fa114008660f1f440000")); // vmovsd [rax]; alpha threshold as before; nop
        }
        return java.util.Arrays.copyOf(b.array(), b.position());
    }

    /** B4S, 2026-12-08: the saved "Layar lebar" choice (off by default). */
    static boolean wideChoice(Context c) {
        return prefs(c).getBoolean("widescreen", false);
    }

    /** env.txt's B4S_WIDE (0/off/mati, 1/on/aktif) as 0 or 1; -1 when unset or unknown. */
    static int wideFromEnv() {
        final String value = readEnvFile().get("B4S_WIDE");
        if (value == null) return -1;
        final String v = value.toLowerCase(Locale.ROOT);
        if (v.equals("0") || v.equals("off") || v.equals("mati")) return 0;
        if (v.equals("1") || v.equals("on") || v.equals("aktif")) return 1;
        Log.w(TAG, "env.txt: unknown B4S_WIDE " + value);
        return -1;
    }

    /** "Layar lebar" switched on: env.txt's B4S_WIDE when it says, else the saved choice (wideSize: whether it applies here). */
    static boolean wideOn(Context c) {
        final int forced = wideFromEnv();
        return forced >= 0 ? forced == 1 : wideChoice(c);
    }

    /**
     * B4S, 2026-12-10 (docs/research/wide-tier-2026-12-10.md, plan 1.2 Q4): the presets' 16:9 render sizes, lowest first
     * (baseRenderSize's). Layar lebar starts from one of them: the preset's own, or with wideTierLower the one below it.
     */
    // B4S, 2026-12-10 (agent RES2K): 1080 and 1440 lines for the 1080p and 2K presets (2K Lebih ringan: 1080 lines wide,
    // 1080p Lebih ringan: 720). The tiers below 720 are unchanged, so every older preset gets the same tier as before.
    static final int[][] RENDER_TIERS = {{500, 280}, {640, 360}, {860, 480}, {960, 540}, {1280, 720}, {1920, 1080},
            {2560, 1440}};
    /**
     * Layar lebar one tier lower ("lebar setara"): the wide frame at about the pixels of the preset's 16:9 one (2712x1220,
     * Kualitas/Seimbang: 1060x480, -2 % against 960x540, instead of 1200x540, +25 %). Off: the owner keeps the preset's
     * height as the default (2026-12-10); the phone A/B (X7 Pro, Seimbang + Layar lebar) uses env.txt's B4S_WIDE_TIER.
     * B4S, 2026-12-10 (owner): Pengaturan › Grafis › "Resolusi layar lebar" under Layar lebar, both editions, saved as an
     * index under WIDE_TIER_KEY: Sesuai preset (the default, this constant) or Lebih ringan. env.txt's B4S_WIDE_TIER wins.
     */
    static final boolean WIDE_TIER_LOWER_DEFAULT = false;
    static final String WIDE_TIER_KEY = "wide_tier";
    static final int[] WIDE_TIER_NAMES = {R.string.opt_wide_tier_preset, R.string.opt_wide_tier_lower};
    static final int[] WIDE_TIER_ABOUT = {R.string.opt_wide_tier_preset_about, R.string.opt_wide_tier_lower_about};

    /** The saved "Resolusi layar lebar" choice: 0 Sesuai preset, 1 Lebih ringan. */
    static int wideTierChoice(Context c) {
        return clamp(prefs(c).getInt(WIDE_TIER_KEY, WIDE_TIER_LOWER_DEFAULT ? 1 : 0), WIDE_TIER_NAMES.length);
    }

    /** env.txt's B4S_WIDE_TIER (same/sama, lower/bawah) as 0 or 1; -1 when unset or unknown. */
    static int wideTierFromEnv() {
        final String value = readEnvFile().get("B4S_WIDE_TIER");
        if (value == null) return -1;
        final String v = value.trim().toLowerCase(Locale.ROOT);
        if (v.equals("same") || v.equals("sama")) return 0;
        if (v.equals("lower") || v.equals("bawah")) return 1;
        Log.w(TAG, "env.txt: unknown B4S_WIDE_TIER " + value);
        return -1;
    }

    /** Layar lebar from the tier below the preset's: env.txt's B4S_WIDE_TIER when it says, else the saved choice. */
    static boolean wideTierLower(Context c) {
        final int forced = wideTierFromEnv();
        return forced >= 0 ? forced == 1 : wideTierChoice(c) == 1;
    }

    /** The 16:9 size Layar lebar starts from: `base`, or with `lower` the tier below it (Ultra Ringan's has none). */
    static int[] wideTier(int[] base, boolean lower) {
        if (!lower) return base;
        int[] below = base;
        for (int[] tier : RENDER_TIERS) if (tier[1] < base[1]) below = tier;
        return below;
    }

    /**
     * B4S, 2026-12-08 (docs/research/widescreen-2026-12-08.md §11): the wide render size for this screen when "Layar lebar"
     * is on (env.txt's B4S_WIDE wins), else null. The height stays the preset's; the width follows the screen's shape,
     * rounded to whole 20 px motion blur tiles: Poco X6 (2712x1220) at 480 lines gives 1060x480. The game's cameras take
     * their aspect from the render size with a vertical field of view, so a wider size is Hor+ (more at the sides, nothing
     * stretched). Null on a screen no wider than 16:9 (tablets: the feature switches itself off), for Kustom and without a
     * patch file (no known size to start from).
     * B4S, 2026-12-10 (plan 1.2 Q4): with B4S_WIDE_TIER=lower the height is the tier below the preset's (wideTier): Seimbang
     * 1060x480 on the X6, not 1200x540. Every other wide write follows W x H at run time (widePatch), so the HUD and the
     * centred menus map as at any other wide size; a screen too narrow to widen that tier gets the preset's 16:9 frame.
     * B4S, 2026-12-10 (owner): the tier is "Resolusi layar lebar" (wideTierLower) unless env.txt says.
     */
    static int[] wideSize(Context c) {
        return wideSize(c, wideTierLower(c));
    }

    /** wideSize at the preset's tier or, `lower`, the one below it, whatever is chosen (the choice's sheet shows both). */
    static int[] wideSize(Context c, boolean lower) {
        if (!wideOn(c)) return null;
        final int[] base = baseRenderSize(c);
        // B4S, 2026-12-10 (agent RES2K): was `base[1] >= 1080` (no patch file: Kustom's "Tanpa patch"). The 1080p and 2K
        // presets have files with the fixes the layer needs under it (the HUD projection's, make_patches.py --resolution
        // 1080p), so only Kustom and a preset without a file stay out.
        if (preset(c) == PRESET_CUSTOM || patchName(c).isEmpty()) return null;
        final int[] screen = screenSides(c);
        return wideSizeFor(base, lower, screen[0], screen[1]);
    }

    /** wideSize for a preset's 16:9 size `base` on a `w` x `h` screen (pure: the PC test runs it), or null. */
    static int[] wideSizeFor(int[] base, boolean lower, int w, int h) {
        if (!widerThan16x9(w, h)) return null;
        final int[] tier = wideTier(base, lower);
        final int wide = Math.min(Math.round(tier[1] * (float) w / h / 20f) * 20, WIDE_MAX_WIDTH);
        return wide > tier[0] ? new int[] {wide, tier[1]} : null;
    }

    /**
     * B4S, 2026-12-10 (agent RES2K): the widest wide frame, in whole 20 px tiles under 3840. From 3840 on uGUIIcon's
     * integer scale (x W / 1920, make_patches.py ICON_INTEGER_SCALE_FROM) doubles the icons; no phone gets near (1440 lines
     * on a 21:9 screen: 3360).
     */
    static final int WIDE_MAX_WIDTH = 3820;

    /** The screen's {long side, short side} in pixels (the largest window), {0, 0} when Android does not say. */
    static int[] screenSides(Context c) {
        try {
            final android.graphics.Rect r = c.getSystemService(android.view.WindowManager.class).getMaximumWindowMetrics().getBounds();
            return new int[] {Math.max(r.width(), r.height()), Math.min(r.width(), r.height())};
        } catch (RuntimeException e) {
            Log.w(TAG, "screen size: " + e);
            return new int[] {0, 0};
        }
    }

    /** A screen of `longSide` x `shortSide` clearly wider than 16:9 (Layar lebar's and Isi layar's test; tablets are not). */
    static boolean widerThan16x9(int longSide, int shortSide) {
        return longSide > 0 && shortSide > 0 && longSide * 9 > shortSide * 16 + shortSide / 10;
    }

    // --- B4S, 2026-12-09 (docs/research/fit-stretch-2026-12-09.md): "Isi layar" --------------------------------------------

    /** Pengaturan › Grafis › Isi layar, saved as an index under FIT_KEY. Pas: the 16:9 picture with black bars at the sides. */
    static final int[] FIT_NAMES = {R.string.opt_fit_bars, R.string.opt_fit_stretch};
    static final int[] FIT_ABOUT = {R.string.opt_fit_bars_about, R.string.opt_fit_stretch_about};
    static final int FIT_BARS = 0, FIT_STRETCH = 1;
    static final String FIT_KEY = "fit_mode";
    /** Why "Regang penuh" is not in force although chosen (stretchBlock): it applies, Layar lebar is on, a 16:9 screen. */
    static final int STRETCH_OK = 0, STRETCH_WIDE = 1, STRETCH_NARROW = 2;

    static int fitChoice(Context c) {
        return clamp(prefs(c).getInt(FIT_KEY, FIT_BARS), FIT_NAMES.length);
    }

    /** env.txt's B4S_FIT (stretch/regang/1, fit/pas/bars/0) as FIT_STRETCH or FIT_BARS; -1 when unset or unknown. */
    static int fitFromEnv() {
        final String value = readEnvFile().get("B4S_FIT");
        if (value == null) return -1;
        final String v = value.toLowerCase(Locale.ROOT);
        if (v.equals("stretch") || v.equals("regang") || v.equals("1")) return FIT_STRETCH;
        if (v.equals("fit") || v.equals("pas") || v.equals("bars") || v.equals("0")) return FIT_BARS;
        Log.w(TAG, "env.txt: unknown B4S_FIT " + value);
        return -1;
    }

    /** The choice in force: env.txt's B4S_FIT when it says (phone tests), else the saved one. */
    static int fit(Context c) {
        final int forced = fitFromEnv();
        return forced >= 0 ? forced : fitChoice(c);
    }

    /**
     * Whether "Regang penuh" can apply here: not while Layar lebar is in force (the frame already has the screen's shape,
     * nothing to stretch) and not on a screen no wider than 16:9 (no bars to fill; a tablet would be squeezed).
     */
    static int stretchBlock(Context c) {
        if (wideSize(c) != null) return STRETCH_WIDE;
        final int[] screen = screenSides(c);
        return widerThan16x9(screen[0], screen[1]) ? STRETCH_OK : STRETCH_NARROW;
    }

    /** "Regang penuh" in force (GameActivity.surfaceSize): chosen (or env.txt) and not blocked. */
    static boolean stretch(Context c) {
        return fit(c) == FIT_STRETCH && stretchBlock(c) == STRETCH_OK;
    }

    /** For the logs (game.log's device line, device.txt): "stretch (Regang penuh)" or "bars (Pas)", and why. */
    static String fitDescription(Context c) {
        final boolean chosen = fit(c) == FIT_STRETCH;
        final int block = chosen ? stretchBlock(c) : STRETCH_OK;
        return (chosen && block == STRETCH_OK ? "stretch (Regang penuh)" : "bars (Pas)")
                + (fitFromEnv() >= 0 ? " from env.txt B4S_FIT" : "")
                + (block == STRETCH_WIDE ? ", stretch chosen but off: Layar lebar in force"
                        : block == STRETCH_NARROW ? ", stretch chosen but off: screen not wider than 16:9" : "");
    }

    /**
     * B4S, 2026-12-08: the "Layar lebar" layer (G3PATCH2, 13 writes since 2026-12-11; make_patches.py --resolution WxH
     * --gui-uniform --hud-proj-viewport --gui-center --hor-plus-motion-camera, minus what every preset file already has),
     * laid over the preset's file:
     * - the render size: the 8 writes of krixsan's resolution patch (sRender +0xb8/+0xbc, +0xc0/+0xc4 and the two
     *   (H << 32) | W immediates);
     * - --gui-uniform: GUI modes 3/4 at min(sx, sy) in place of krixsan's unclamp (HUD shapes kept, anchored to the
     *   corners);
     * - --hud-proj-viewport (2026-12-11, splitscreen-gauges-2026-12-11.md): the world-to-HUD projection 0x1d8bc0 in each
     *   viewport's own design space at that uniform scale (enemy names and HP bars over their owners, in 2-player split
     *   screen too; until then a 1080 * W / H float at 0x1063e4c, right for the full screen only, put them at half their
     *   x in each half);
     * - --hor-plus-motion-camera: uMotionCamera's horizontal-FOV mode keeps the 16:9 vertical field (cutscenes not cut);
     * - --gui-center (2026-12-09, widescreen-2026-12-08.md §14): the menus (title, main menu, character select,
     *   preparation...), 16:9 layouts anchored LeftTop, in the middle of the screen instead of its left 16:9 part.
     * Bytes from tools/bbprobe/make_patches.py --wide-layer on v1.02 (the same bytes for every size:
     * tools/app/check_wide_layer.py). Only the 8 render size writes depend on W x H; the code bytes of the per-frame GUI
     * scale, HUD projection and motion camera functions and of the anchor points do not, so one module variant each runs
     * them natively on every phone. The HUD projection's variant g_1d8bc0_p91579c9b is in the modules of 2026-12-11
     * (v8.2 LDAPR 16c8326d, ARMv8.0 29c84551; splitscreen-gauges-2026-12-11.md section 10): with an older module that
     * function runs under FEX for every gauge every frame (right, slower), so the APK carries these modules. The GUI scale
     * and motion camera variants came with the module of 2026-12-08 (widescreen-fex-2026-12-08.md), the anchor points with
     * 2026-12-09's (build/recomp-widemenu; an older module keeps the old anchors there). The three sRender setup functions
     * with the size writes run once at start, under FEX (no module can hold every size).
     */
    static byte[] widePatch(int w, int h) {
        final java.nio.ByteBuffer b = java.nio.ByteBuffer.allocate(1024).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        b.put("G3PATCH2".getBytes(StandardCharsets.US_ASCII)).putLong(0x400000L).putLong(13);
        final java.util.function.BiConsumer<Long, byte[]> put = (off, data) -> b.putLong(off).putLong(data.length).put(data);
        final byte[] wb = java.nio.ByteBuffer.allocate(4).order(java.nio.ByteOrder.LITTLE_ENDIAN).putInt(w).array();
        final byte[] hb = java.nio.ByteBuffer.allocate(4).order(java.nio.ByteOrder.LITTLE_ENDIAN).putInt(h).array();
        final byte[] pair = java.nio.ByteBuffer.allocate(8).order(java.nio.ByteOrder.LITTLE_ENDIAN).putInt(w).putInt(h).array();
        put.accept(0xdbc322L, wb);
        put.accept(0xdbc32dL, hb);
        put.accept(0xdbc362L, pair);
        put.accept(0xdbcbebL, pair);
        put.accept(0xdbd21dL, wb);
        put.accept(0xdbd227L, hb);
        put.accept(0xdbd28aL, wb);
        put.accept(0xdbd294L, hb);
        put.accept(0xaea909L, hex("c57828c4c5f828ecc57828cac57828d2c57828dac57828e2c5f828fac5f828da0f1f840000000000"));
        // B4S, 2026-12-11 (--hud-proj-viewport, splitscreen-gauges-2026-12-11.md): 0x1d8f35..0x1d8f6f of the HUD projection,
        // the design space Wv/s x Hv/s of the viewport's own region at s = max(min(Wv/1920, Hv/1080), FLT_EPSILON), in
        // place of krixsan's 1920x1080 clamp and 1.1.1-dev's 1080 * W / H slot (no slot, no size: the projection's own
        // constants at 0x10b4c98).
        put.accept(0x1d8f35L, hex("c5f970e344c5e1fae4c5f85be4c5d85e2d4ebded00c5f970f5b4c5d05df6c4e279183d3cbded00c5c85ff7" +
                "c5d85ee6c5d812ccc5f970dcff6690"));
        put.accept(0xb3954cL, hex("c5fa1005f4a85200c4c17a590ec4c17a110ec4c17a594614c4c17a11461490909090909090909090909090"));
        put.accept(0x1063e48L, hex("398ee33f"));
        // B4S, 2026-12-09 (--gui-center, widescreen-2026-12-08.md section 14): cGUI's anchor points 0xaec2d0 rewritten in
        // place: LeftTop at the left edge of the 16:9 layout centred on the screen (the menus' n_LeftTop roots), the other
        // eight points as before; uGUIHud and uGUICannonGauge keep the screen's left edge (the battle HUD as before).
        put.accept(0xaec2d0L, hex(
                "8b068b4e088b5604448b460c29c14129d0c5f22ac8c5ea2ad1c5e22adac4c15a2ae0b80000003fc5f96ec0c5ea59e8c5" +
                "f258edc5da59f0c5e258f6c5c057ff488d059af086004839077444488d050e9d86004839077438488b87000100004885" +
                "c0742c8b888400000085c97e22c53a2a8080000000c5322ac9c4413a5ec1c53a59c4c4416a5cc0c53a59c0c5ba5fffc5" +
                "f258d2c5e258e4c5f258ff48c787d001000000000000c5fa11bfd8010000c5fa119fdc010000c5fa11afe0010000c5fa" +
                "119fe4010000c5fa1197e8010000c5fa119fec010000c5fa118ff0010000c5fa11b7f4010000c5fa11aff8010000c5fa" +
                "11b7fc010000c5fa119700020000c5fa11b704020000c5fa118f08020000c5fa11a70c020000c5fa11af10020000c5fa" +
                "11a714020000c5fa119718020000c5fa11a71c020000c3cccccccccccccccccccccccccccccccccccccccccccccccccc"));
        return java.util.Arrays.copyOf(b.array(), b.position());
    }

    private static byte[] hex(String s) {
        final byte[] out = new byte[s.length() / 2];
        for (int i = 0; i < out.length; i++) out[i] = (byte) Integer.parseInt(s.substring(2 * i, 2 * i + 2), 16);
        return out;
    }

    /** B4S, 2026-12-07 (agent CHEAT): the saved "Cheat" switch (off by default): CHEAT_PATCH laid over the preset. */
    static boolean cheats(Context c) {
        return prefs(c).getBoolean("cheats", false);
    }

    /** One cheat's saved choice (CHEAT_KEYS[k], off by default): its flag at the start, under the "Cheat" switch. */
    static boolean cheat(Context c, int k) {
        return cheatMode(c, k) != CHEAT_OFF;
    }

    /**
     * B4S, 2026-12-09: one cheat's saved mode (CHEAT_OFF, CHEAT_UNLIMITED or, for CHEAT_HAS_MODES, CHEAT_TRIGGER):
     * "cheat_<key>_mode", or before it was saved the older switch "cheat_<key>" (on = Unlimited).
     */
    static int cheatMode(Context c, int k) {
        final SharedPreferences p = prefs(c);
        final boolean on = p.getBoolean("cheat_" + CHEAT_KEYS[k], false);
        if (!CHEAT_HAS_MODES[k]) return on ? CHEAT_UNLIMITED : CHEAT_OFF;
        final int mode = p.getInt("cheat_" + CHEAT_KEYS[k] + "_mode", on ? CHEAT_UNLIMITED : CHEAT_OFF);
        return mode >= CHEAT_OFF && mode <= CHEAT_TRIGGER ? mode : CHEAT_OFF;
    }

    static void setCheatMode(Context c, int k, int mode) {
        final SharedPreferences.Editor e = prefs(c).edit().putBoolean("cheat_" + CHEAT_KEYS[k], mode != CHEAT_OFF);
        if (CHEAT_HAS_MODES[k]) e.putInt("cheat_" + CHEAT_KEYS[k] + "_mode", mode);
        e.apply();
    }

    /**
     * B4S_CHEATS: the cheats switched on, "onehit,basara,drive,invincible" in CHEAT_KEYS' order (B4S, 2026-12-09:
     * "basara_trigger", "drive_trigger" for Trigger); "none" without one.
     */
    static String cheatList(Context c) {
        final StringBuilder s = new StringBuilder();
        for (int k = 0; k < CHEAT_KEYS.length; k++) {
            final int mode = cheatMode(c, k);
            if (mode == CHEAT_OFF) continue;
            s.append(s.length() > 0 ? "," : "").append(CHEAT_KEYS[k]).append(mode == CHEAT_TRIGGER ? "_trigger" : "");
        }
        return s.length() > 0 ? s.toString() : "none";
    }

    /** Whether CHEAT_PATCH is in the patch file in force (the layered file written; since dev42 with the switch off too). */
    static boolean cheatsInForce(Context c) {
        final List<String> layers = patchLayers(c);
        return layeredPatchFile(c, patchName(c), layers).isFile();
    }

    /** For game.log's device line: the cheats and whether their file is in force. */
    static String cheatDescription(Context c) {
        if (!cheatsInForce(c)) return CHEAT_PATCH + " could not be laid over the preset (no cheats in the menu)";
        final String list = cheats(c) ? cheatList(c) : "none";
        return CHEAT_PATCH + " in force; at the start: " + (list.equals("none") ? "none on" : list)
                + (cheats(c) ? "" : " (the launcher's switch is off)") + " (B4S_CHEATS; switchable in the in-game menu)";
    }

    /** B4S_CHEATS for the loader: the chosen cheats with the launcher's "Cheat" switch on, none with it off. */
    static String cheatsAtStart(Context c) {
        return cheats(c) ? cheatList(c) : "none";
    }

    /** B4S, 2026-12-09: the saved "HUD minimal" switch (LITE_HUD_PATCH's flag at the start; HUD_MINIMAL_DEFAULT until set). */
    static boolean liteHud(Context c) {
        return prefs(c).getBoolean(LITE_HUD_KEY, HUD_MINIMAL_DEFAULT);
    }

    /** B4S_LITE_HUD for the loader (b4s/loader.c setup_lite_hud): what the switch hides at the start. */
    static String liteHudAtStart(Context c) {
        return liteHud(c) ? "dialog,notice" : "none";
    }

    static int displayChoice(Context c) {
        // B4S, 2026-12-09: B4S Lite: a saved surface it does not show (1080p, Resolusi layar HP) is "Sama dengan game".
        if (BuildConfig.LITE) {
            final int saved = prefs(c).getInt("display", DISPLAY_GAME);
            return liteDisplayShown(saved) ? saved : DISPLAY_GAME;
        }
        return clamp(prefs(c).getInt("display", DISPLAY_GAME), DISPLAY_LINES.length);
    }

    /** B4S, 2026-12-09: whether B4S Lite lists this "Resolusi layar" choice (LiteEdition.DISPLAY_ORDER: no 1080p, no screen's own). */
    static boolean liteDisplayShown(int display) {
        return display == DISPLAY_GAME || display == 1 || display == 0;
    }

    /** B4S, 2026-12-09: Orientasi launcher (LauncherActivity.applyOrientation); the index is saved. The game is always landscape. */
    static final int[] LAUNCHER_ORIENTATION_NAMES = {R.string.opt_launcher_orientation_follow,
            R.string.opt_launcher_orientation_landscape, R.string.opt_launcher_orientation_portrait};
    static final int LAUNCHER_FOLLOW = 0, LAUNCHER_LANDSCAPE = 1, LAUNCHER_PORTRAIT = 2;

    static int launcherOrientation(Context c) {
        return clamp(prefs(c).getInt("launcher_orientation", LAUNCHER_FOLLOW), LAUNCHER_ORIENTATION_NAMES.length);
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

    /** B4S, 2026-12-09: the most lines a Mali's surface gets (GameActivity.applyDisplayResolution; b4s_mali_surface.h). */
    static final int MALI_SURFACE_MAX_LINES = 1080;

    /**
     * B4S, 2026-12-09 (docs/research/mali-0x88-native-surface-2026-12-09.md): env.txt's B4S_MALI_SURFACE=native (off, 0,
     * mati) lets a Mali's surface take the screen's own size again, as before (the A/B; JimVulkan r10 lost the device with
     * kbase 0x88 in every such session). Unset or anything else: a fixed surface of at most 1080 lines on a Mali.
     */
    static boolean maliNativeSurface(Context c) {
        final String value = readEnvFile().get("B4S_MALI_SURFACE");
        if (value == null) return maliSurfaceSafeDriver(effectiveDriver(c));
        final String v = value.toLowerCase(Locale.ROOT);
        return v.equals("native") || v.equals("off") || v.equals("0") || v.equals("mati");
    }

    /**
     * B4S, 2026-12-09: adesyaefull's PanVK G925 build keeps the screen's size without env.txt: a Dimensity 9500 tester ran it
     * 74 and 63 minutes at "Resolusi layar HP" with no kbase 0x88 (that loss is JimVulkan r10's).
     */
    static boolean maliSurfaceSafeDriver(String driver) {
        return driver != null && driver.toLowerCase(Locale.ROOT).contains("g925");
    }

    /** B4S, 2026-12-09: JimVulkan's mali-panvk r10 (its folder mali-panvk-27.0.0-devel-r10), the driver behind kbase 0x88. */
    static boolean jimVulkanR10(String driver) {
        return driver != null && driver.toLowerCase(Locale.ROOT).contains("mali-panvk-27.0.0-devel-r10");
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
     * B4S, 2026-12-09 (custom FPS lock): the saved "Batas FPS", FpsLock.MIN..MAX. Before FPS_LOCK_KEY existed, "fps" 2 was
     * 60 and anything else (or nothing: an install that never chose, the former "Bawaan game") 30.
     */
    static int fpsLockSaved(Context c) {
        final SharedPreferences p = prefs(c);
        if (p.contains(FPS_LOCK_KEY)) return FpsLock.clamp(p.getInt(FPS_LOCK_KEY, FpsLock.DEFAULT));
        return p.contains("fps") && p.getInt("fps", FPS_SAVED_30) == FPS_SAVED_60 ? 60 : FpsLock.DEFAULT;
    }

    /** Saves lock `fps` (clamped); "fps" too, for an older APK (2 = 60, else 1 = 30). A fixed lock: Otomatis off. */
    static void setFpsLock(Context c, int fps) {
        final int lock = FpsLock.clamp(fps);
        prefs(c).edit().putInt(FPS_LOCK_KEY, lock).putInt("fps", lock >= 60 ? FPS_SAVED_60 : FPS_SAVED_30)
                .putBoolean(FPS_AUTO_KEY, false).apply();
    }

    /**
     * B4S, 2026-12-10 (agent FPSRATA, docs/research/fps-rata-2026-12-10.md): "Otomatis (paling rata)", B4S_FPS_AUTO=1: the
     * cap moves along the panel's even rates (FpsLock.autoLadder) under a ceiling, saved as the lock (FPS_LOCK_KEY, 30 or
     * 60), so an older APK reads a plain 30 or 60 lock.
     */
    static final String FPS_AUTO_KEY = "fps_auto";

    static boolean fpsAutoSaved(Context c) {
        return prefs(c).getBoolean(FPS_AUTO_KEY, false);
    }

    /** Saves "Otomatis (maks `ceiling`)" (30 or 60). */
    static void setFpsAuto(Context c, int ceiling) {
        final int lock = ceiling >= 60 ? 60 : 30;
        prefs(c).edit().putInt(FPS_LOCK_KEY, lock).putInt("fps", lock >= 60 ? FPS_SAVED_60 : FPS_SAVED_30)
                .putBoolean(FPS_AUTO_KEY, true).apply();
    }

    /** env.txt's B4S_FPS_AUTO: 1 or 0 when it says so, -1 when unset. */
    static int fpsAutoFromEnv() {
        final String value = readEnvFile().get("B4S_FPS_AUTO");
        if (value == null) return -1;
        return "1".equals(value.trim()) ? 1 : 0;
    }

    /**
     * Otomatis in force at the start: env.txt's B4S_FPS_AUTO wins over the saved choice; never with the game's own 30 fps
     * mode (it keeps 30, AppFiles.frameCap). Its ceiling is the lock in force (fpsLimit).
     */
    static boolean fpsAuto(Context c) {
        if (gameFps30(c)) return false;
        final int env = fpsAutoFromEnv();
        return env >= 0 ? env == 1 : fpsAutoSaved(c);
    }

    /** env.txt's B4S_FPS_LIMIT: any whole number FpsLock.MIN..MAX (B4S, 2026-12-09; was 30 or 60); -1 when unset or not one. */
    static int fpsLimitFromEnv() {
        final String value = readEnvFile().get("B4S_FPS_LIMIT");
        if (value == null) return -1;
        try {
            final int fps = Integer.parseInt(value.trim());
            if (fps >= FpsLock.MIN && fps <= FpsLock.MAX) return fps;
        } catch (NumberFormatException ignored) {
            // logged below
        }
        Log.w(TAG, "env.txt: B4S_FPS_LIMIT " + value + " is not a whole number from " + FpsLock.MIN + " to " + FpsLock.MAX);
        return -1;
    }

    /** "Batas FPS" in force: env.txt's B4S_FPS_LIMIT when it names one, else the saved lock. */
    static int fpsLimit(Context c) {
        final int forced = fpsLimitFromEnv();
        return forced >= 0 ? forced : fpsLockSaved(c);
    }

    /**
     * The frame cap the game starts with (B4S_FRAME_CAP): "Batas FPS", or 30 with the game's own 30 fps mode. B4S,
     * 2026-12-09: that mode keeps 30 whatever the lock, so it never runs under a lower cap from the launcher (its speed
     * holds there too, docs/research/fps-lock-2026-12-09.md §3, but the owner wants no such pair without a warning: the
     * row and the in-game menu say the lock is not used). env.txt's B4S_FRAME_CAP still wins (tests).
     */
    static int frameCap(Context c) {
        return gameFps30(c) ? 30 : fpsLimit(c);
    }

    /** The phone's refresh rates (Display.getSupportedModes at the current mode's size; all sizes when none match), or none. */
    static float[] panelRates(Context c) {
        try {
            final android.hardware.display.DisplayManager dm = c.getSystemService(android.hardware.display.DisplayManager.class);
            final android.view.Display d = dm != null ? dm.getDisplay(android.view.Display.DEFAULT_DISPLAY) : null;
            if (d == null) return new float[0];
            final android.view.Display.Mode now = d.getMode();
            final android.view.Display.Mode[] modes = d.getSupportedModes();
            final float[] same = new float[modes.length], any = new float[modes.length];
            int n = 0;
            for (int i = 0; i < modes.length; i++) {
                any[i] = modes[i].getRefreshRate();
                if (modes[i].getPhysicalWidth() == now.getPhysicalWidth() && modes[i].getPhysicalHeight() == now.getPhysicalHeight()) {
                    same[n++] = modes[i].getRefreshRate();
                }
            }
            return FpsLock.distinct(n > 0 ? java.util.Arrays.copyOf(same, n) : any);
        } catch (RuntimeException e) {
            Log.w(TAG, "display modes: " + e);
            return new float[0];
        }
    }

    /** The display's refresh rate now (Hz), 0 when unknown. */
    static float panelRateNow(Context c) {
        try {
            final android.hardware.display.DisplayManager dm = c.getSystemService(android.hardware.display.DisplayManager.class);
            final android.view.Display d = dm != null ? dm.getDisplay(android.view.Display.DEFAULT_DISPLAY) : null;
            return d != null ? d.getRefreshRate() : 0f;
        } catch (RuntimeException e) {
            return 0f;
        }
    }

    /** For the logs (device.txt, game.log's device line): which frame rate setting is in force and what it asks of the panel. */
    static String frameRateDescription(Context c) {
        final int cap = frameCap(c);
        final StringBuilder s = new StringBuilder();
        if (gameFps30(c)) {
            s.append("the game's own 30 fps mode (B4S_FPS30: its 29.97 fps limiter, variable time step) + 30 fps cap");
            if (fpsLimit(c) != 30) s.append(" (lock ").append(fpsLimit(c)).append(" not used with that mode)");
        } else if (fpsAuto(c)) { // B4S, 2026-12-10 (agent FPSRATA)
            s.append(cap).append(" fps lock as the ceiling of ").append(FpsLock.autoDescription(panelRates(c), cap))
                    .append(" (B4S_FRAME_CAP=").append(cap).append(" at the start; the game's own 60/29.97 fps choice per scene, ")
                    .append("variable time step)");
            if (fpsAutoFromEnv() >= 0) s.append(" from env.txt B4S_FPS_AUTO");
            final Map<String, String> env = readEnvFile();
            if (env.containsKey("B4S_FRAME_CAP")) s.append("; env.txt B4S_FRAME_CAP=").append(env.get("B4S_FRAME_CAP")).append(" wins");
            if (env.containsKey("B4S_FRAME_RATE")) s.append("; env.txt B4S_FRAME_RATE=").append(env.get("B4S_FRAME_RATE")).append(" wins");
            return s.toString();
        } else {
            final int lock = fpsLimit(c);
            final boolean preset = java.util.Arrays.binarySearch(FpsLock.PRESETS, lock) >= 0;
            s.append(lock).append(" fps lock (B4S_FRAME_CAP=").append(lock).append(preset ? ", preset" : ", custom")
                    .append("; the game's own 60/29.97 fps choice per scene, variable time step)");
            if (fpsLimitFromEnv() >= 0) s.append(" from env.txt B4S_FPS_LIMIT");
        }
        s.append("; ").append(FpsLock.panelDescription(panelRates(c), cap));
        final Map<String, String> env = readEnvFile();
        if (env.containsKey("B4S_FRAME_CAP")) s.append("; env.txt B4S_FRAME_CAP=").append(env.get("B4S_FRAME_CAP")).append(" wins");
        if (env.containsKey("B4S_FRAME_RATE")) s.append("; env.txt B4S_FRAME_RATE=").append(env.get("B4S_FRAME_RATE")).append(" wins");
        return s.toString();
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
        if (BuildConfig.LITE) return false; // B4S, 2026-12-09: B4S Lite has no GSR (env.txt's B4S_UPSCALE still works for tests)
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

    /**
     * B4S, 2026-12-10 (agent INPUTLAT, docs/research/input-latency-2026-12-10.md): the parts of "Mode latensi rendah" this GPU
     * leaves out (B4S_LOW_LATENCY_OFF): "swapchain" (minimum images, MAILBOX) on a Mali older than the G720 MC6, whatever the
     * driver: the hangs entering battles came with that part on PanVK, and on the vendor drivers (malisx2, the phone's own) it
     * is untried; the other parts (flip hold, BB_FRAMES_AHEAD 1, no display-time hold) apply on every GPU.
     */
    static String lowLatencyPartsOff(String gpu) {
        return DeviceInfo.isMali(gpu) && !DeviceInfo.bigNewMali(gpu) ? "swapchain" : "";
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
    static final int[] TEX_MEM_NAMES = {R.string.opt_tex_mem_auto, R.string.opt_tex_mem_low, R.string.opt_tex_mem_full};
    static final String[] TEX_MEM_KEYS = {"auto", "low", "full"};
    static final int[] TEX_MEM_ABOUT = {R.string.opt_tex_mem_auto_about, R.string.opt_tex_mem_low_about, R.string.opt_tex_mem_full_about};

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
        return Lang.indonesian(TEX_MEM_NAMES[choice]) + " (B4S_TEX_MEM=" + TEX_MEM_KEYS[choice] + (forced >= 0 ? " from env.txt)" : ")");
    }

    /**
     * b4s/perf_android.c: lower the frame cap as the phone nears throttling ("Turunkan FPS saat HP panas"). B4S, 2026-12-11
     * (tester, POCO F4 Adreno 650, 1.1.1-dev14): the runtime has it on by default on an Adreno 6xx (a6xx-13min-2026-12-08.md),
     * and the launcher only ever passed B4S_THERMAL_GOV=1, so the switch showed off there while the cap stepped 30 -> 24 -> 20,
     * and turning it off did nothing. Until the player touches it, the switch now shows the runtime's default
     * (thermalGovernorDefault), and GameActivity passes 1 or 0. env.txt's B4S_THERMAL_GOV still wins.
     */
    static boolean thermalGovernor(Context c) {
        final SharedPreferences p = prefs(c);
        return p.getBoolean("thermal_gov", thermalGovernorDefault(p.getString("gpu_name", "")));
    }

    /** The runtime's own default (perf_android.c monitor_main: KGSL chip 6.x.x.x): on with an Adreno 600-699, off elsewhere. */
    static boolean thermalGovernorDefault(String gpu) {
        final int model = DeviceInfo.adrenoModel(gpu);
        return model >= 600 && model < 700;
    }

    /**
     * env.txt's B4S_THERMAL_GOV as the runtime reads it (perf_android.c env_on): 1 when it starts with 1, 0 for any other
     * value, the runtime's own default for an empty one (thermalGovernorDefault); -1 when env.txt has no such line.
     */
    static int thermalGovernorFromEnv(Context c) {
        final String value = readEnvFile().get("B4S_THERMAL_GOV");
        if (value == null) return -1;
        if (value.isEmpty()) return thermalGovernorDefault(prefs(c).getString("gpu_name", "")) ? 1 : 0;
        return value.startsWith("1") ? 1 : 0;
    }

    /** For the logs (device.txt, game.log's device line): the governor in force and who decided. */
    static String thermalGovernorDescription(Context c) {
        final boolean on = thermalGovernor(c);
        final String who = prefs(c).contains("thermal_gov") ? "player" : on ? "default on an Adreno 6xx" : "default off on this GPU";
        final int forced = thermalGovernorFromEnv(c);
        if (forced < 0) return (on ? "on" : "off") + " (" + who + "; B4S_THERMAL_GOV=" + (on ? "1" : "0") + ")";
        return (forced == 1 ? "on" : "off") + " (env.txt B4S_THERMAL_GOV=" + readEnvFile().get("B4S_THERMAL_GOV")
                + " wins; the launcher's switch: " + (on ? "on" : "off") + ", " + who + ")";
    }

    /** Mode aman: no recompiled code (B4S_RECOMP=none): every function runs under FEX. Slower; for phones it crashes on. */
    static boolean safeMode(Context c) {
        return prefs(c).getBoolean("safe_mode", false);
    }

    /**
     * The game's render size {width, height} with the patch file in force (1920x1080 without one). B4S, 2026-12-08: with
     * "Layar lebar" the wide size (wideSize), which the "wide" patch layer sets (patchLayers).
     */
    static int[] gameRenderSize(Context c) {
        final int[] base = baseRenderSize(c);
        final int[] wide = wideSize(c);
        return wide != null ? wide : base;
    }

    /** The preset's own (16:9) render size, from its patch file's name. */
    static int[] baseRenderSize(Context c) {
        final String name = patchName(c);
        // B4S, 2026-12-08 (dev48.1): from the name only. dev48 asked patchFile here, whose patchLayers asks wideSize, which
        // asked this again: an endless recursion (each step reading env.txt) that froze Pengaturan and the game's start.
        // A named preset file is copied from the APK at the start (installPatchFile), so its size follows the name.
        return renderSizeOf(name);
    }

    /** A patch file's 16:9 render size from its name ("" = none: the game's 1920x1080). Pure: the PC test runs it. */
    static int[] renderSizeOf(String name) {
        if (name.isEmpty()) return new int[] {1920, 1080};
        if (name.contains("1440p")) return new int[] {2560, 1440}; // B4S, 2026-12-10: 2K (make_patches.py --resolution 1440p)
        if (name.contains("1080p")) return new int[] {1920, 1080}; // B4S, 2026-12-10: 1080p (the game's own size)
        if (name.contains("270p")) return new int[] {500, 280}; // Ultra Ringan (make_patches.py --resolution 270p)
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
        // B4S, 2026-12-10 (agent RES2K): 1080p, 2K and their wide sizes keep the game's own 1920x1080 target (the rtex
        // loader only halves a target larger than the screen); the menu draws it into its 16:9 layout, scaled.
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

    /**
     * B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" (Pengaturan › Kontrol, the in-game menu's Kontrol), off by
     * default. On, the on-screen controls play TWO_PLAYER_TOUCH_KEY's player (1, the default, or 2) and one gamepad the other
     * (runtime/pcport/runtime_pad.c touch_port, passed as B4S_TOUCH_PORT); the controls stay on screen while a pad is used.
     */
    static final String TWO_PLAYER_KEY = "two_player_touch", TWO_PLAYER_TOUCH_KEY = "two_player_touch_player";

    static boolean twoPlayer(Context c) {
        return prefs(c).getBoolean(TWO_PLAYER_KEY, false);
    }

    /** The player the on-screen controls play in "2 pemain": 1 or 2. */
    static int twoPlayerTouch(Context c) {
        return prefs(c).getInt(TWO_PLAYER_TOUCH_KEY, 1) == 2 ? 2 : 1;
    }

    /** B4S_TOUCH_PORT as the setting has it: 0 off, else the user the on-screen controls play (1 or 2). */
    static int touchPort(Context c) {
        return twoPlayer(c) ? twoPlayerTouch(c) : 0;
    }

    /** env.txt's B4S_TOUCH_PORT as the runtime reads it (1 or 2; anything else is off), or -1 without the line. */
    static int touchPortFromEnv() {
        final String value = readEnvFile().get("B4S_TOUCH_PORT");
        if (value == null) return -1;
        final String v = value.trim();
        return v.equals("1") ? 1 : v.equals("2") ? 2 : 0;
    }

    /** For game.log's device line: "2 players (touch + gamepad): off", or the users of each input. */
    static String twoPlayerDescription(int touchPort, boolean fromEnv) {
        final String what = touchPort == 0 ? "off" : "on: on-screen controls -> Player " + touchPort + " (user " + touchPort
                + "), gamepad -> Player " + (3 - touchPort) + " (user " + (3 - touchPort) + ")";
        return what + (fromEnv ? " (env.txt B4S_TOUCH_PORT)" : "");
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
        final List<String> layers = patchLayers(c);
        if (layers.isEmpty()) return base;
        // B4S, 2026-12-07: shadows off: the preset's file with NO_SHADOW_PATCH over it, written at each start
        // (installPatchFile); without it (it could not be written) the preset's own file, shadows on.
        // B4S, 2026-12-07 (agent CHEAT): the same with CHEAT_PATCH after it when the "Cheat" switch is on.
        final File layered = layeredPatchFile(c, name, layers);
        return layered.isFile() ? layered : base;
    }

    /**
     * B4S, 2026-12-07 (agent CHEAT): the bundled files laid over the preset's, in this order: NO_SHADOW_PATCH when
     * "Bayangan" is off, then CHEAT_PATCH (since dev42 always: the in-game menu's cheats; they start off unless "Cheat"
     * picks them).
     * B4S, 2026-12-09 (agent SHADOWRES): with "Bayangan" on, the "Kualitas bayangan" layer (shadowLayer) in its place.
     */
    static List<String> patchLayers(Context c) {
        final List<String> layers = new ArrayList<>();
        if (!shadows(c)) layers.add(NO_SHADOW_PATCH);
        // B4S, 2026-12-09 (agent SHADOWRES): "Kualitas bayangan", made by the app (shadowPatch), right after the preset's file.
        final String shadowLayer = shadowLayer(c);
        if (shadowLayer != null) layers.add(shadowLayer);
        // B4S, 2026-12-08: "Layar lebar": the wide layer, made by the app for this screen (widePatch), not an asset.
        final int[] wide = wideSize(c);
        if (wide != null) layers.add(WIDE_PATCH_PREFIX + wide[0] + "x" + wide[1] + ".bin");
        // B4S, 2026-12-10 (owner): 2K's file leaves the menus' scene texture at 1920x1080; with Layar lebar it follows the
        // wide frame again (menuResLayer), as on every other preset.
        if (menuResLayer(patchName(c), wide != null)) layers.add(MENU_RES_PATCH);
        layers.add(CHEAT_PATCH);
        layers.add(LITE_HUD_PATCH); // B4S, 2026-12-09: "HUD minimal", always (the in-game menu switches it)
        return layers;
    }

    /** B4S, 2026-12-08: the name of the "Layar lebar" layer ("patches-wide-1060x480.bin"); widePatch makes its bytes. */
    static final String WIDE_PATCH_PREFIX = "patches-wide-";

    /**
     * B4S, 2026-12-10 (owner's 2K decisions, docs/research/res-2k-2026-12-10.md §15): the --menu-res write as a layer
     * (menuResPatch). patches-1440p.bin is made without --menu-res, so 2K's title, main menu and character select draw their
     * 3D background into the game's own 1920x1080 scene texture (1.78x fewer pixels than at 2560x1440; at 16:9 the plane
     * that shows it scales it to the screen). With "Layar lebar" that 16:9 texture would be stretched over the wide frame,
     * so this layer goes over 2K's wide stack: the texture follows the render size there, as on every preset whose file has
     * --menu-res (all the others). Made by the app, like the wide and shadow layers.
     */
    static final String MENU_RES_PATCH = "patches-menures.bin";

    /** The 2K file with Layar lebar takes MENU_RES_PATCH (pure: the PC test). */
    static boolean menuResLayer(String presetFile, boolean wide) {
        return wide && PRESET_FILES[PRESET_2K].equals(presetFile);
    }

    /**
     * MENU_RES_PATCH's bytes: make_patches.py --menu-res-layer (tools/app/check_wide_layer.py compares the two): at 0xd5230b
     * in rSceneTexture's load (0xd522b0), "cmp dword [rbx+0x10c], 1920; jne <keep the size>; mov rax, [rip+sRender]", the
     * same 19 bytes every other preset file has (menu-resolution.md). 0xd522b0 has its native variant from all6c-menu on.
     */
    static byte[] menuResPatch() {
        final java.nio.ByteBuffer b = java.nio.ByteBuffer.allocate(64).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        b.put("G3PATCH2".getBytes(StandardCharsets.US_ASCII)).putLong(0x400000L).putLong(1);
        final byte[] code = hex("81bb0c010000800700007550488b05f2f97c00");
        b.putLong(0xd5230bL).putLong(code.length).put(code);
        return java.util.Arrays.copyOf(b.array(), b.position());
    }

    /** A layer's bytes: the wide layer from widePatch, the others from the APK's boot assets. */
    private static byte[] layerBytes(Context c, String layer) throws IOException {
        if (layer.startsWith(WIDE_PATCH_PREFIX)) {
            final String[] wh = stemOf(layer).substring(WIDE_PATCH_PREFIX.length()).split("x");
            return widePatch(Integer.parseInt(wh[0]), Integer.parseInt(wh[1]));
        }
        if (layer.equals(MENU_RES_PATCH)) return menuResPatch(); // B4S, 2026-12-10: 2K with Layar lebar
        if (layer.startsWith(SHADOW_PATCH_PREFIX)) { // B4S, 2026-12-09: "patches-shadow1024.bin", "patches-shadow512-bias.bin"
            final String spec = stemOf(layer).substring(SHADOW_PATCH_PREFIX.length());
            return shadowPatch(Integer.parseInt(spec.replace("-bias", "")), spec.endsWith("-bias"));
        }
        try (InputStream in = c.getAssets().open(io.github.dezer04.b4s.boot.BootFiles.ASSET_DIR + "/" + layer)) {
            return readBytes(in);
        }
    }

    /**
     * The patch file in force with the layers over it, in the app's own files: "<preset>+noshadow.bin" as before, and
     * "+cheats" after it with the cheats ("patches-" and ".bin" of each layer's name dropped).
     */
    static File layeredPatchFile(Context c, String name, List<String> layers) {
        final StringBuilder stem = new StringBuilder(name.isEmpty() ? "none" : stemOf(name));
        for (String layer : layers) stem.append('+').append(stemOf(layer).replaceFirst("^patches-", ""));
        return new File(new File(c.getFilesDir(), "patches"), stem + ".bin");
    }

    private static String stemOf(String name) {
        return name.endsWith(".bin") ? name.substring(0, name.length() - 4) : name;
    }

    /**
     * B4S, 2026-12-07 (agent SHADOW): one G3PATCH2 file (the loader takes one --patches) with base's writes, then the
     * layer's; the loader applies them in order, so the layer wins where both write (the shadow map size). Checked
     * with tools/bbprobe/check_patches.py for every bundled file (docs/research/shadows-60fps-720p.md).
     * B4S, 2026-12-07 (agent CHEAT): any number of layers, each one's writes after the ones before it (the cheats after
     * the shadows: their writes overlap no bundled file's, make_cheats.py checks). One layer gives the bytes as before.
     */
    static void layerPatches(File base, byte[][] layers, File out) throws IOException {
        final byte[] b = base != null ? readBytes(base) : null;
        final List<byte[]> files = new ArrayList<>();
        if (b != null) files.add(b);
        for (byte[] layer : layers) files.add(layer);
        if (files.isEmpty() || layers.length == 0) throw new IOException("no patch layer");
        long patchBase = 0, count = 0;
        for (int i = 0; i < files.size(); i++) {
            final byte[] d = files.get(i);
            final String magic = d.length >= 24 ? new String(d, 0, 8, StandardCharsets.US_ASCII) : "";
            if (!magic.equals("G3PATCH2") && !magic.equals("BBPATCH2")) throw new IOException("not a patch file");
            final java.nio.ByteBuffer h = java.nio.ByteBuffer.wrap(d, 8, 16).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            final long fileBase = h.getLong();
            if (i > 0 && fileBase != patchBase) throw new IOException("patch files with different bases");
            patchBase = fileBase;
            count += h.getLong();
        }
        final java.nio.ByteBuffer head = java.nio.ByteBuffer.allocate(24).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        head.put(files.get(0), 0, 8).putLong(patchBase).putLong(count);
        final File dir = out.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        try (OutputStream o = new FileOutputStream(out)) {
            o.write(head.array());
            for (byte[] d : files) o.write(d, 24, d.length - 24);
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
        // B4S, 2026-12-07 (agent CHEAT): and CHEAT_PATCH after it with "Cheat" on (patchLayers).
        final List<String> layers = patchLayers(c);
        if (layers.isEmpty()) return;
        final File layered = layeredPatchFile(c, name, layers);
        if (layered.exists() && !layered.delete()) Log.w(TAG, "cannot delete " + layered);
        if (!name.isEmpty() && !out.isFile()) {
            Log.w(TAG, "patch layers " + layers + ": no " + name + " to lay them over (shadows stay on, no cheats)");
            return;
        }
        try {
            final byte[][] data = new byte[layers.size()][];
            for (int i = 0; i < data.length; i++) data[i] = layerBytes(c, layers.get(i));
            layerPatches(name.isEmpty() ? null : out, data, layered);
            Log.i(TAG, "patch layers: " + layered + " = " + (name.isEmpty() ? "" : name + " + ") + String.join(" + ", layers));
        } catch (IOException e) {
            if (layered.exists() && !layered.delete()) Log.w(TAG, "cannot delete " + layered);
            Log.w(TAG, "patch layers " + layers + " could not be laid over " + name + ": " + e + " (shadows stay on, no cheats)");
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
        return d != null ? "custom: " + d.logLabel() + (d.vendor.isEmpty() ? "" : ", vendor " + d.vendor)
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
