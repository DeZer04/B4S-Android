package io.github.dezer04.b4s;

import java.util.Arrays;

/**
 * B4S, 2026-12-10 (agent RES2K, docs/research/res-2k-2026-12-10.md): the launcher's pure logic for the 1080p and 2K presets,
 * run on the PC against the app's own classes (tools/app/check_res_presets.py compiles them with stub BuildConfig/R classes
 * for both editions). Checks the preset tables, the render sizes from the file names, the shadow sizes, the wide tiers and
 * wide sizes (every older preset exactly as before this change), the flagship GPU rule on the testers' GPU names, and
 * B4S Lite's list. Exit status 1 on any failure.
 * B4S, 2026-12-10 (agent LOWEND, docs/research/lowend-2026-12-10.md): Kentang (index 9) in the tables, both editions' order
 * and the suggestions for the weak GPUs (section 6).
 * B4S, 2026-12-10 (the owner's decisions, lowend section 11 and res-2k section 15): Kentang suggested for the G57 MC1/MC2 and
 * the Adreno below 630 too, the "Batas FPS 24" hint, 2K's own GPU and RAM rule, the Mali driver rule and a saved 2K's
 * fallback, and the menu layer over 2K with Layar lebar (section 7).
 */
public final class ResPresetTest {
    private static int failures;

    private static void check(boolean ok, String what) {
        if (!ok) {
            failures++;
            System.out.println("FAIL " + what);
        }
    }

    /** RENDER_TIERS before this change (wide-tier-2026-12-10.md): the older presets' tiers must not move. */
    private static final int[][] OLD_TIERS = {{500, 280}, {640, 360}, {860, 480}, {960, 540}, {1280, 720}};

    private static int[] oldWideTier(int[] base, boolean lower) {
        if (!lower) return base;
        int[] below = base;
        for (int[] tier : OLD_TIERS) if (tier[1] < base[1]) below = tier;
        return below;
    }

    /** wideSize as it was before this change (no width cap; base >= 1080 never reached it for a preset with a file). */
    private static int[] oldWideSize(int[] base, boolean lower, int w, int h) {
        if (!AppFiles.widerThan16x9(w, h)) return null;
        final int[] tier = oldWideTier(base, lower);
        final int wide = Math.round(tier[1] * (float) w / h / 20f) * 20;
        return wide > tier[0] ? new int[] {wide, tier[1]} : null;
    }

    private static String size(int[] s) {
        return s == null ? "-" : s[0] + "x" + s[1];
    }

    public static void main(String[] args) {
        final boolean lite = BuildConfig.LITE;
        System.out.println("edition: " + (lite ? "B4S Lite" : "normal"));

        // 1. The tables line up and keep their old indexes.
        final int n = AppFiles.PRESET_NAMES.length;
        check(n == 10 && AppFiles.PRESET_ABOUT.length == n && AppFiles.PRESET_FILES.length == n && AppFiles.PRESET_KEYS.length == n,
                "preset tables of " + n + "/" + AppFiles.PRESET_ABOUT.length + "/" + AppFiles.PRESET_FILES.length + "/"
                        + AppFiles.PRESET_KEYS.length);
        final String[] oldFiles = {"patches-540p-shadow512.bin", "patches-540p-shadow512-mobile.bin",
                "patches-480p-shadow512-mobile-max.bin", null, "patches-720p.bin", "patches-360p-shadow512-mobile-max.bin",
                "patches-270p-shadow512-mobile-max.bin"};
        for (int i = 0; i < oldFiles.length; i++) {
            check(java.util.Objects.equals(AppFiles.PRESET_FILES[i], oldFiles[i]), "preset " + i + " file moved");
        }
        check("patches-1080p.bin".equals(AppFiles.PRESET_FILES[AppFiles.PRESET_1080]), "1080p file");
        check("patches-1440p.bin".equals(AppFiles.PRESET_FILES[AppFiles.PRESET_2K]), "2K file");
        check("1080p".equals(AppFiles.PRESET_KEYS[AppFiles.PRESET_1080]) && "2k".equals(AppFiles.PRESET_KEYS[AppFiles.PRESET_2K]),
                "env keys");
        // B4S, 2026-12-10 (agent LOWEND): Kentang after RES2K's 7 and 8 (the index is saved in the prefs).
        check(AppFiles.PRESET_1080 == 7 && AppFiles.PRESET_2K == 8 && AppFiles.PRESET_POTATO == 9, "indexes 7/8/9");
        check("patches-270p-shadow512-kentang.bin".equals(AppFiles.PRESET_FILES[AppFiles.PRESET_POTATO]), "Kentang file");
        check("kentang".equals(AppFiles.PRESET_KEYS[AppFiles.PRESET_POTATO]) && "Kentang".equals(AppFiles.PRESET_NAMES[AppFiles.PRESET_POTATO]),
                "Kentang key/name");

        // 2. The order: every preset once in the normal app; Lite lists neither 1080p nor 2K (nor shows them), but Kentang.
        final int[] order = AppFiles.PRESET_ORDER.clone();
        final int[] sorted = order.clone();
        Arrays.sort(sorted);
        if (lite) {
            check(Arrays.equals(order, new int[] {AppFiles.PRESET_BALANCED, AppFiles.PRESET_LIGHT, AppFiles.PRESET_SUPER_LIGHT,
                    AppFiles.PRESET_ULTRA_LIGHT, AppFiles.PRESET_POTATO}), "Lite order " + Arrays.toString(order));
            check(!AppFiles.litePresetShown(AppFiles.PRESET_1080) && !AppFiles.litePresetShown(AppFiles.PRESET_2K),
                    "Lite shows a high-res preset");
            check(AppFiles.litePresetShown(AppFiles.PRESET_POTATO), "Lite hides Kentang");
        } else {
            check(Arrays.equals(sorted, new int[] {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}), "order " + Arrays.toString(order));
            check(order[0] == AppFiles.PRESET_2K && order[1] == AppFiles.PRESET_1080 && order[2] == AppFiles.PRESET_HIGH,
                    "2K, 1080p, Tinggi first");
            check(order[order.length - 3] == AppFiles.PRESET_ULTRA_LIGHT && order[order.length - 2] == AppFiles.PRESET_POTATO
                    && order[order.length - 1] == AppFiles.PRESET_CUSTOM, "Ultra Ringan, Kentang, Kustom last");
        }
        check(!AppFiles.highResPreset(AppFiles.PRESET_POTATO), "Kentang counted as high-res");

        // 3. Render sizes from the names, and the shadow sizes of Kualitas bayangan Otomatis.
        final int[][] want = {{960, 540}, {960, 540}, {860, 480}, null, {1280, 720}, {640, 360}, {500, 280}, {1920, 1080},
                {2560, 1440}, {500, 280}};
        for (int i = 0; i < n; i++) {
            if (AppFiles.PRESET_FILES[i] == null) continue;
            check(Arrays.equals(AppFiles.renderSizeOf(AppFiles.PRESET_FILES[i]), want[i]),
                    AppFiles.PRESET_FILES[i] + " size " + size(AppFiles.renderSizeOf(AppFiles.PRESET_FILES[i])));
        }
        for (String name : AppFiles.PATCH_FILES) {
            final int[] s = AppFiles.renderSizeOf(name);
            System.out.println("Kustom " + (name.isEmpty() ? "(no patch)" : name) + ": " + size(s));
        }
        check(AppFiles.presetShadowSize("patches-1080p.bin") == 2048 && AppFiles.presetShadowSize("patches-1440p.bin") == 2048,
                "1080p/2K shadows 2048");
        check(AppFiles.presetShadowSize("patches-720p.bin") == 2048 && AppFiles.presetShadowSize("patches-540p-shadow512.bin") == 512,
                "older shadow sizes");
        check(AppFiles.presetShadowSize("patches-270p-shadow512-kentang.bin") == 512, "Kentang shadows 512");

        // 4. Wide tiers and wide sizes: the older presets exactly as before; the new ones printed.
        final int[][] screens = {{2712, 1220}, {2400, 1080}, {2340, 1080}, {2160, 1080}, {3088, 1440}, {3200, 1440}, {3120, 1440},
                {3168, 1440}, {2560, 1600}, {1920, 1080}, {3840, 1644}, {2772, 1240}};
        int same = 0;
        for (int i = 0; i < n; i++) {
            if (AppFiles.PRESET_FILES[i] == null) continue;
            final int[] base = AppFiles.renderSizeOf(AppFiles.PRESET_FILES[i]);
            for (boolean lower : new boolean[] {false, true}) {
                for (int[] sc : screens) {
                    final int[] now = AppFiles.wideSizeFor(base, lower, sc[0], sc[1]);
                    if (!AppFiles.highResPreset(i)) {
                        check(Arrays.equals(now, oldWideSize(base, lower, sc[0], sc[1])), AppFiles.PRESET_NAMES[i] + " wide "
                                + (lower ? "lower" : "same") + " on " + sc[0] + "x" + sc[1] + ": " + size(now) + " (was "
                                + size(oldWideSize(base, lower, sc[0], sc[1])) + ")");
                        same++;
                    } else if (sc[0] == 2712 || sc[0] == 2400 || sc[0] == 3200 || sc[0] == 3088 || sc[0] == 3840) {
                        System.out.println(AppFiles.PRESET_NAMES[i] + " wide " + (lower ? "lower" : "same ") + " on " + sc[0] + "x"
                                + sc[1] + ": " + size(now));
                    }
                    if (now != null) check(now[0] % 20 == 0 && now[1] % 20 == 0 && now[0] < 3840, "whole tiles below 3840: " + size(now));
                }
            }
        }
        System.out.println("older presets: " + same + " wide sizes as before");
        check(Arrays.equals(AppFiles.wideTier(new int[] {1920, 1080}, true), new int[] {1280, 720}), "1080p lower tier");
        check(Arrays.equals(AppFiles.wideTier(new int[] {2560, 1440}, true), new int[] {1920, 1080}), "2K lower tier");
        check(Arrays.equals(AppFiles.wideSizeFor(new int[] {2560, 1440}, false, 2712, 1220), new int[] {3200, 1440}), "2K wide X6");
        check(Arrays.equals(AppFiles.wideSizeFor(new int[] {1920, 1080}, false, 2400, 1080), new int[] {2400, 1080}), "1080p wide");

        // 5. The flagship rule on the testers' GPU names (F:\log sumeragi\tester device.txt, 2026-12-10) and a few more.
        final String[] yes = {"Adreno (TM) 740", "Adreno (TM) 750", "Adreno (TM) 825", "Adreno (TM) 829", "Adreno (TM) 830",
                "Adreno (TM) 840", "Mali-G925-Immortalis MC11", "Mali-G720-Immortalis MC12", "Immortalis-G715 MC11",
                "Mali-G925 MC12", "ANGLE ((Samsung Xclipse 960) on Vulkan 1.4.304)", "ANGLE (Samsung Xclipse 940)"};
        final String[] no = {"Adreno (TM) 710", "Adreno (TM) 720", "Adreno (TM) 730", "Adreno (TM) 735", "Adreno (TM) 810",
                "Adreno (TM) 650", "Mali-G720 MC7", "Mali-G720 MC8", "Mali-G615 MC6", "Mali-G610 MC6", "Mali-G77 MC9",
                "ANGLE ((Samsung Xclipse 540) on Vulkan 1.3.304)", "Samsung Xclipse 920", "PowerVR B-Series BXM-8-256", "", null};
        for (String g : yes) check(DeviceInfo.highResGpu(g), "flagship rule misses " + g);
        for (String g : no) check(!DeviceInfo.highResGpu(g), "flagship rule takes " + g);
        check(AppFiles.highResRuleMet("Adreno (TM) 830", 11113) && AppFiles.highResRuleMet("Adreno (TM) 830", 7416)
                && !AppFiles.highResRuleMet("Adreno (TM) 830", 5652) && AppFiles.highResRuleMet("Adreno (TM) 830", 0)
                && !AppFiles.highResRuleMet("Adreno (TM) 710", 11279), "RAM rule");
        check(AppFiles.highResPreset(AppFiles.PRESET_1080) && AppFiles.highResPreset(AppFiles.PRESET_2K)
                && !AppFiles.highResPreset(AppFiles.PRESET_HIGH), "highResPreset");

        // 6. B4S, 2026-12-10 (agent LOWEND): the suggestions for the weak GPUs (testers' names). Bifrost -> Kentang in both
        // editions; the G57 MC2 and the Adreno 6xx below 630 keep Super Ringan (Lite: Ultra Ringan); shadows off for all.
        final String[] bifrost = {"Mali-G52 MC2", "Mali-G76 MC4", "Mali-G76 MP12", "Mali-G72 MP3"};
        for (String g : bifrost) {
            check(AppFiles.recommendedPreset(g) == AppFiles.PRESET_POTATO, "suggestion for " + g + ": "
                    + AppFiles.recommendedPreset(g));
            check(!AppFiles.recommendedShadows(g), "shadows suggested on " + g);
        }
        // B4S, 2026-12-10 (owner): Kentang for the G57 MC1/MC2 and every Adreno below the 630 too, both editions.
        final String[] potato = {"Mali-G57 MC2", "Mali-G57 MC1", "Adreno (TM) 610", "Adreno (TM) 612", "Adreno (TM) 613",
                "Adreno (TM) 616", "Adreno (TM) 618", "Adreno (TM) 619", "Adreno (TM) 620"};
        for (String g : potato) {
            check(DeviceInfo.potatoGpu(g), "potatoGpu misses " + g);
            check(AppFiles.recommendedPreset(g) == AppFiles.PRESET_POTATO, "suggestion for " + g + ": "
                    + AppFiles.recommendedPreset(g));
            check(!AppFiles.recommendedShadows(g), "shadows suggested on " + g);
        }
        // The other small Malis keep Super Ringan (Lite: Ultra Ringan); the Adreno 630-729 Ringan (Lite: Super Ringan).
        final String[] small = {"Mali-G57 MC3", "Mali-G615 MC2", "Mali-G68 MC2"};
        for (String g : small) {
            check(!DeviceInfo.potatoGpu(g), "potatoGpu takes " + g);
            check(AppFiles.recommendedPreset(g) == (lite ? AppFiles.PRESET_ULTRA_LIGHT : AppFiles.PRESET_SUPER_LIGHT),
                    "suggestion for " + g + ": " + AppFiles.recommendedPreset(g));
            check(!AppFiles.recommendedShadows(g), "shadows suggested on " + g);
        }
        for (String g : new String[] {"Adreno (TM) 630", "Adreno (TM) 642L", "Adreno (TM) 710"}) {
            check(!DeviceInfo.potatoGpu(g), "potatoGpu takes " + g);
            check(AppFiles.recommendedPreset(g) == (lite ? AppFiles.PRESET_SUPER_LIGHT : AppFiles.PRESET_LIGHT),
                    "suggestion for " + g + ": " + AppFiles.recommendedPreset(g));
        }
        check(!DeviceInfo.potatoGpu("Mali-G57") && !DeviceInfo.potatoGpu("") && !DeviceInfo.potatoGpu(null)
                && !DeviceInfo.potatoGpu("PowerVR B-Series BXM-8-256"), "potatoGpu on names without a class");
        check(AppFiles.litePreset(AppFiles.PRESET_POTATO) == AppFiles.PRESET_POTATO
                && AppFiles.litePreset(AppFiles.PRESET_ULTRA_LIGHT) == AppFiles.PRESET_ULTRA_LIGHT
                && AppFiles.litePreset(AppFiles.PRESET_1080) == -1 && AppFiles.litePreset(AppFiles.PRESET_2K) == -1, "litePreset");
        check(AppFiles.recommendedPreset("Adreno (TM) 830") == (lite ? AppFiles.PRESET_BALANCED : 0), "Adreno 830 suggestion");
        System.out.println("suggestions: G52 MC2 -> " + AppFiles.PRESET_NAMES[AppFiles.recommendedPreset("Mali-G52 MC2")]
                + ", G57 MC2 -> " + AppFiles.PRESET_NAMES[AppFiles.recommendedPreset("Mali-G57 MC2")]
                + ", Adreno 618 -> " + AppFiles.PRESET_NAMES[AppFiles.recommendedPreset("Adreno (TM) 618")]);

        // 7. B4S, 2026-12-10 (owner's decisions). "Batas FPS 24": the weakest GPUs, the lock at 30, a mode 24 divides.
        final float[] x3 = {60f, 120f};
        final float[] x3all = {30f, 50f, 60f, 90f, 120f}; // POCO X3 NFC's device line: panel 30/50/60/90/120 Hz
        final float[] only60 = {60f};
        final float[] p90 = {60f, 90f};
        check(FpsLock.hint24(x3, 30, "Adreno (TM) 618") == 120f && FpsLock.hint24(x3all, 30, "Adreno (TM) 618") == 120f,
                "24 hint on the X3");
        check(FpsLock.hint24(x3all, 30, "Mali-G52 MC2") == 120f && FpsLock.hint24(x3all, 30, "Mali-G57 MC2") == 120f,
                "24 hint on G52/G57 with 120 Hz");
        check(FpsLock.hint24(only60, 30, "Adreno (TM) 618") == 0f && FpsLock.hint24(p90, 30, "Adreno (TM) 618") == 0f,
                "24 hint without a 120 Hz mode");
        check(FpsLock.hint24(x3all, 24, "Adreno (TM) 618") == 0f && FpsLock.hint24(x3all, 60, "Adreno (TM) 618") == 0f
                && FpsLock.hint24(x3all, 20, "Adreno (TM) 618") == 0f, "24 hint with a lock other than 30");
        check(FpsLock.hint24(x3all, 30, "Adreno (TM) 710") == 0f && FpsLock.hint24(x3all, 30, "Mali-G720 MC7") == 0f
                && FpsLock.hint24(x3all, 30, "") == 0f, "24 hint on other GPUs");
        check(FpsLock.periods(120f, 24) == 5 && FpsLock.evenMode(x3all, 24) == 120f, "24 at 120 Hz: 5 refreshes");

        // 8. B4S, 2026-12-10 (agent FPSRATA, docs/research/fps-rata-2026-12-10.md): "Otomatis" ladders, the same table as
        // b4s/perf_android.c auto_build prints (tools/bench/fps_rata_sim.sh ladders).
        final String[][] ladders = {
                {"60", "30", "30 > 20 @60"}, {"60", "60", "60 > 30 > 20 @60"},
                {"60,90", "30", "30 > 20 @60"}, {"60,90", "60", "60 > 45 (90 Hz) > 30 > 20 @60"},
                {"60,120", "30", "30 > 24 > 20 @120"}, {"60,120", "60", "60 > 40 > 30 > 24 > 20 @120"},
                {"60,90,120", "30", "30 > 24 > 20 @120"}, {"60,90,120", "60", "60 > 40 > 30 > 24 > 20 @120"},
                {"30,50,60,90,120", "30", "30 > 24 > 20 @120"}, {"24,30,40,60,90,120", "60", "60 > 40 > 30 > 24 > 20 @120"},
                {"30,60,90,120,144", "30", "30 > 24 > 20 @120"}, {"30,60,90,120,144", "60", "60 > 40 > 30 > 24 > 20 @120"},
                {"144", "30", "29 > 24 @144"}, {"144", "60", "48 > 36 > 29 > 24 @144"},
                {"45,60,90", "60", "60 > 45 (90 Hz) > 30 > 20 @60"}, {"45,48,50,60,90,120", "30", "30 > 24 > 20 @120"},
                {"90", "30", "30 @90"}, {"90", "60", "45 > 30 @90"},
        };
        for (String[] l : ladders) {
            final String[] parts = l[0].split(",");
            final float[] rates = new float[parts.length];
            for (int i = 0; i < parts.length; i++) rates[i] = Float.parseFloat(parts[i]);
            final int ceiling = Integer.parseInt(l[1]);
            final String got = FpsLock.autoSteps(rates, ceiling).replace(" → ", " > ") + " @" + Math.round(FpsLock.autoHome(rates, ceiling));
            check(got.equals(l[2]), "Otomatis (maks " + ceiling + ") on " + l[0] + " Hz: " + got);
        }
        check(FpsLock.autoSurfaceRate(new float[]{60f, 90f, 120f}, 30) == 120f && FpsLock.autoSurfaceRate(new float[]{60f, 90f, 120f}, 60) == 120f
                && FpsLock.autoSurfaceRate(new float[]{60f, 90f}, 30) == 30f && FpsLock.autoSurfaceRate(new float[]{60f}, 60) == 60f,
                "Otomatis: the surface asks for the ladder's mode (120), or the ceiling where the system picks it anyway");
        System.out.println("Otomatis (maks 30) on 60/90/120 Hz: " + FpsLock.autoSteps(new float[]{60f, 90f, 120f}, 30) + ", "
                + Math.round(FpsLock.autoHome(new float[]{60f, 90f, 120f}, 30)) + " Hz");

        // 2K's own rule: the 8 Gen 3 class and newer; 1080p's (highResGpu) unchanged above.
        final String[] twoKYes = {"Adreno (TM) 750", "Adreno (TM) 825", "Adreno (TM) 829", "Adreno (TM) 830", "Adreno (TM) 840",
                "Mali-G720-Immortalis MC12", "Immortalis-G720 MC12", "Mali-G925-Immortalis MC11", "Mali-G925-Immortalis MC12",
                "Mali-G925 MC12", "ANGLE ((Samsung Xclipse 960) on Vulkan 1.4.304)", "Samsung Xclipse 950"};
        final String[] twoKNo = {"Adreno (TM) 740", "Adreno (TM) 735", "Adreno (TM) 730", "Adreno (TM) 710", "Adreno (TM) 810",
                "Immortalis-G715 MC11", "Mali-G715-Immortalis MC11", "Mali-G720-Immortalis MC10", "Mali-G720 MC7",
                "Mali-G720 MC8", "Mali-G615 MC6", "ANGLE (Samsung Xclipse 940)", "Samsung Xclipse 920", "PowerVR B-Series BXM-8-256",
                "", null};
        for (String g : twoKYes) check(DeviceInfo.twoKGpu(g), "2K rule misses " + g);
        for (String g : twoKNo) check(!DeviceInfo.twoKGpu(g), "2K rule takes " + g);
        check(DeviceInfo.highResGpu("Adreno (TM) 740") && DeviceInfo.highResGpu("ANGLE (Samsung Xclipse 940)")
                && DeviceInfo.highResGpu("Immortalis-G715 MC11"), "1080p still from the 740 / Xclipse 940 / G715");
        // RAM: 2K from 10,500 MB (12 GB phones report 11,113-11,279), 1080p from 7,000.
        check(AppFiles.presetRuleMet(AppFiles.PRESET_2K, "Adreno (TM) 830", 11113)
                && AppFiles.presetRuleMet(AppFiles.PRESET_2K, "Adreno (TM) 830", 10500)
                && !AppFiles.presetRuleMet(AppFiles.PRESET_2K, "Adreno (TM) 830", 10499)
                && !AppFiles.presetRuleMet(AppFiles.PRESET_2K, "Adreno (TM) 830", 7416)
                && AppFiles.presetRuleMet(AppFiles.PRESET_2K, "Adreno (TM) 830", 0), "2K RAM rule");
        check(AppFiles.presetRuleMet(AppFiles.PRESET_1080, "Adreno (TM) 830", 7416)
                && !AppFiles.presetRuleMet(AppFiles.PRESET_1080, "Adreno (TM) 830", 5652)
                && AppFiles.presetRuleMet(AppFiles.PRESET_1080, "Adreno (TM) 740", 7416)
                && !AppFiles.presetRuleMet(AppFiles.PRESET_2K, "Adreno (TM) 740", 16000), "1080p RAM rule, 740 1080p only");
        // The Mali driver rule: 2K only with the PanVK G925 build; a saved 2K plays as 1080p otherwise.
        final String g925 = "Mali-G925-Immortalis MC11", r10 = "mali-panvk-27.0.0-devel-r10";
        check(AppFiles.twoKDriverOk(g925, "panvk-g925-v0.003") && !AppFiles.twoKDriverOk(g925, r10)
                && !AppFiles.twoKDriverOk(g925, AppFiles.DRIVER_SYSTEM) && !AppFiles.twoKDriverOk("Immortalis-G720 MC12", "system")
                && AppFiles.twoKDriverOk("Adreno (TM) 830", AppFiles.DRIVER_SYSTEM)
                && AppFiles.twoKDriverOk("Adreno (TM) 750", AppFiles.DRIVER_BUNDLED), "2K driver rule");
        check(AppFiles.savedPresetInForce(AppFiles.PRESET_2K, g925, r10) == AppFiles.PRESET_1080
                && AppFiles.savedPresetInForce(AppFiles.PRESET_2K, g925, "panvk-g925-v0.003") == AppFiles.PRESET_2K
                && AppFiles.savedPresetInForce(AppFiles.PRESET_2K, "Adreno (TM) 830", "system") == AppFiles.PRESET_2K
                && AppFiles.savedPresetInForce(AppFiles.PRESET_1080, g925, r10) == AppFiles.PRESET_1080
                && AppFiles.savedPresetInForce(AppFiles.PRESET_POTATO, g925, r10) == AppFiles.PRESET_POTATO, "saved 2K fallback");
        // The menu layer: only 2K with Layar lebar; its bytes are the --menu-res write the other presets' files carry.
        check(AppFiles.menuResLayer("patches-1440p.bin", true) && !AppFiles.menuResLayer("patches-1440p.bin", false)
                && !AppFiles.menuResLayer("patches-1080p.bin", true) && !AppFiles.menuResLayer("patches-720p.bin", true)
                && !AppFiles.menuResLayer("patches-270p-shadow512-kentang.bin", true), "menu layer");
        final java.nio.ByteBuffer m = java.nio.ByteBuffer.wrap(AppFiles.menuResPatch()).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        final byte[] magic = new byte[8];
        m.get(magic);
        check(new String(magic, java.nio.charset.StandardCharsets.US_ASCII).equals("G3PATCH2") && m.getLong() == 0x400000L
                && m.getLong() == 1 && m.getLong() == 0xd5230bL && m.getLong() == 19 && m.remaining() == 19, "menu layer bytes");

        System.out.println(failures == 0 ? "OK" : failures + " FAILED");
        System.exit(failures == 0 ? 0 : 1);
    }
}
