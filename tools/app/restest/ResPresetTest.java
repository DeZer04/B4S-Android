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
        final String[] small = {"Mali-G57 MC2", "Adreno (TM) 610", "Adreno (TM) 618"};
        for (String g : small) {
            check(AppFiles.recommendedPreset(g) == (lite ? AppFiles.PRESET_ULTRA_LIGHT : AppFiles.PRESET_SUPER_LIGHT),
                    "suggestion for " + g + ": " + AppFiles.recommendedPreset(g));
            check(!AppFiles.recommendedShadows(g), "shadows suggested on " + g);
        }
        check(AppFiles.litePreset(AppFiles.PRESET_POTATO) == AppFiles.PRESET_POTATO
                && AppFiles.litePreset(AppFiles.PRESET_ULTRA_LIGHT) == AppFiles.PRESET_ULTRA_LIGHT
                && AppFiles.litePreset(AppFiles.PRESET_1080) == -1 && AppFiles.litePreset(AppFiles.PRESET_2K) == -1, "litePreset");
        check(AppFiles.recommendedPreset("Adreno (TM) 830") == (lite ? AppFiles.PRESET_BALANCED : 0), "Adreno 830 suggestion");
        System.out.println("suggestions: G52 MC2 -> " + AppFiles.PRESET_NAMES[AppFiles.recommendedPreset("Mali-G52 MC2")]
                + ", G57 MC2 -> " + AppFiles.PRESET_NAMES[AppFiles.recommendedPreset("Mali-G57 MC2")]
                + ", Adreno 618 -> " + AppFiles.PRESET_NAMES[AppFiles.recommendedPreset("Adreno (TM) 618")]);

        System.out.println(failures == 0 ? "OK" : failures + " FAILED");
        System.exit(failures == 0 ? 0 : 1);
    }
}
