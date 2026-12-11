package io.github.dezer04.b4s;

import android.view.View;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * B4S, 2026-12-09 (owner; docs/research/lite-edition-2026-12-09.md): B4S Lite's own launcher pieces, used only in the lite
 * flavor (BuildConfig.LITE): Lite's "Setelan disarankan" sheet (AppFiles.litePreset: one step lighter than the normal
 * app's, no shadows, 30 fps, HUD minimal), its shorter "Resolusi layar" list and the LITE pill.
 *
 * <p>B4S, 2026-12-10 (dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §7, §10): Lite's Beranda is HomePage's
 * (direction B's gold variant); its tips card is HomePage's Rekomendasi card in Lite (the driver, the suggested settings,
 * other apps and the RAM free, the 30 FPS cap), hidden with its × (TIPS_KEY) and shown again from Lanjutan.
 */
final class LiteEdition {
    /** The tips card on Beranda: shown (the default), or hidden with its ×; Pengaturan › Lanjutan › Tampilan launcher. */
    static final String TIPS_KEY = "lite_tips";
    /** "Resolusi layar" in B4S Lite, fastest first: Sama dengan game, 540p, 720p (AppFiles.liteDisplayShown). */
    static final int[] DISPLAY_ORDER = {AppFiles.DISPLAY_GAME, 1, 0};

    private LiteEdition() {}

    static boolean tipsShown(LauncherActivity a) {
        return AppFiles.prefs(a).getBoolean(TIPS_KEY, true);
    }

    /** The LITE pill on the hero (HomePage), as the badge on the app's icon: gold, dark text. */
    static TextView badge(LauncherActivity a) {
        final TextView pill = Ui.text(a, "LITE", 10.5f, Ui.ON_ACCENT);
        pill.setTypeface(Ui.BOLD);
        pill.setLetterSpacing(0.16f);
        pill.setPadding(a.dp(9), a.dp(2), a.dp(9), a.dp(2));
        pill.setBackground(Ui.box(a, Ui.ACCENT, Ui.GOLD2, Ui.RADIUS_PILL));
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        p.bottomMargin = a.dp(4);
        pill.setLayoutParams(p);
        return pill;
    }

    // --- the suggested settings (Beranda's card, Pengaturan) ---------------------------------------------------------

    private static String gpu(LauncherActivity a) {
        return AppFiles.prefs(a).getString("gpu_name", null);
    }

    /** "Super Ringan, tanpa bayangan, 30 FPS, HUD minimal" for this GPU (AppFiles.recommendedPreset), or null: none. */
    static String suggestionLine(LauncherActivity a) {
        final int preset = AppFiles.recommendedPreset(gpu(a));
        return preset < 0 ? null : Lang.t(R.string.lite_suggestion_line, AppFiles.presetName(preset));
    }

    static boolean suggestionApplied(LauncherActivity a) {
        return AppFiles.recommendedApplied(a, gpu(a));
    }

    /** What AppFiles.applyRecommended sets in B4S Lite, in a sheet; Terapkan applies it (the Rekomendasi card's Rincian). */
    static Runnable suggestionSheet(LauncherActivity a) {
        return () -> {
            final String gpu = gpu(a);
            if (gpu == null || AppFiles.recommendedPreset(gpu) < 0) return;
            a.home().recommendationSheet(gpu, Recommendation.forThisPhone(gpu));
        };
    }

    // --- Pengaturan › Grafis --------------------------------------------------------------------------------------------

    /** "Resolusi layar" in B4S Lite: DISPLAY_ORDER only (no 1080p, no screen-sized surface). */
    static View.OnClickListener displaySheet(LauncherActivity a, String about) {
        return v -> {
            final int selected = AppFiles.displayChoice(a);
            final Sheet s = new Sheet(a, Lang.t(R.string.lite_display_title), about);
            for (int i : DISPLAY_ORDER) {
                final int pick = i;
                s.option(Lang.t(AppFiles.DISPLAY_NAMES[i]), i == selected, () -> {
                    AppFiles.prefs(a).edit().putInt("display", pick).apply();
                    a.refresh();
                });
            }
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        };
    }
}
