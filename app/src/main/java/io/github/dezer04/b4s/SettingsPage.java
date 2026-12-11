package io.github.dezer04.b4s;

import android.graphics.Typeface;
import android.text.InputType;
import android.view.Gravity;
import android.view.View;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/**
 * Pengaturan's rows: the game's settings the launcher sets before each start (GameActivity turns them into
 * the loader's arguments and the native side's environment), the GPU driver, the game's files (GamePage), and
 * Lanjutan: Mode aman, "Kirim log", the device info, env.txt (the expert override: its lines come last and win).
 * B4S, 2026-12-06 (docs/research/launcher-relayout.md): drawn one section at a time into SettingsMenu's frame,
 * each row a card as in the sibling port's menu; the builders, keys and sheets are the ones of the single list
 * before, so every setting keeps its saved value.
 */
final class SettingsPage {
    private final LauncherActivity a;
    private final LinearLayout card;
    /** Data game's list of the chosen .pkg files and their buttons (the former Game tab). */
    private final GamePage gamePage;
    /** The section drawn (SettingsMenu.GRAPHICS, ...). */
    private int section = SettingsMenu.GRAPHICS;
    /** B4S SAVE: Data game's Save data group (backup, import, reset). */
    private final SaveManager saves;

    SettingsPage(LauncherActivity activity) {
        a = activity;
        card = new LinearLayout(a);
        card.setOrientation(LinearLayout.VERTICAL);
        gamePage = new GamePage(a);
        saves = new SaveManager(a, this::refresh);
    }

    View view() {
        return card;
    }

    /** For the picker's answer (LauncherActivity.onActivityResult). */
    SaveManager saves() {
        return saves;
    }

    /** Draws section `which` (SettingsMenu). */
    void show(int which) {
        section = which;
        refresh();
    }

    void refresh() {
        card.removeAllViews();
        switch (section) {
            case SettingsMenu.PERFORMANCE:
                performanceRows();
                break;
            case SettingsMenu.CONTROLS:
                controlRows();
                break;
            case SettingsMenu.DRIVER:
                driverRows();
                break;
            case SettingsMenu.DATA:
                gameDataRows();
                break;
            case SettingsMenu.ADVANCED:
                advancedRows();
                break;
            case SettingsMenu.DIAGNOSTICS: // B4S, 2026-12-10 (dev14)
                diagnosticRows();
                break;
            case SettingsMenu.BASIC: // B4S, 2026-12-10 (dev14): Dasar's list
                basicRows();
                break;
            default:
                graphicsRows();
        }
    }

    private void graphicsRows() {
        group(Lang.t(R.string.set_gfx_group_preset));
        card.addView(presetChoice());
        // B4S, 2026-12-09: B4S Lite's suggested settings for this GPU (LiteEdition; Beranda has them in its tips card).
        if (BuildConfig.LITE) liteSuggestionRow();
        if (AppFiles.presetChoice(a) == AppFiles.PRESET_CUSTOM) {
            card.addView(choice(Lang.t(R.string.set_gfx_resolution_title), Lang.t(R.string.set_gfx_resolution_about),
                    Lang.texts(AppFiles.PATCH_NAMES), "patch", AppFiles.patchChoice(a)));
        }
        // B4S, 2026-12-07 (agent SHADOW, docs/research/shadows-60fps-720p.md): AppFiles.NO_SHADOW_PATCH over any preset.
        card.addView(shadowsToggle());
        card.addView(shadowQualityChoice()); // B4S, 2026-12-09 (agent SHADOWRES): AppFiles.shadowPatch over any preset
        card.addView(wideToggle());
        // B4S, 2026-12-10 (owner, plan 1.2 Q4): the wide frame's height, only while Layar lebar is switched on.
        if (AppFiles.wideOn(a)) card.addView(wideTierChoice());
        // B4S, 2026-12-09 (docs/research/lite-edition-2026-12-09.md): AppFiles.LITE_HUD_PATCH's flag at the start.
        card.addView(toggle(Lang.t(R.string.set_gfx_hud_title), Lang.t(AppFiles.LITE_HUD_ABOUT)
                + "\n" + Lang.t(R.string.set_gfx_hud_ingame), AppFiles.LITE_HUD_KEY, AppFiles.liteHud(a)));
        group(Lang.t(R.string.set_gfx_group_image));
        if (BuildConfig.LITE) { // B4S, 2026-12-09: B4S Lite lists no 1080p and no screen-sized surface (LiteEdition.displaySheet)
            final String about = Lang.t(R.string.set_gfx_display_about)
                    + envLine("B4S_DISPLAY", Lang.t(AppFiles.DISPLAY_NAMES[AppFiles.display(a)]));
            final LinearLayout display = row(Lang.t(R.string.set_gfx_display_title),
                    Lang.t(AppFiles.DISPLAY_NAMES[AppFiles.displayChoice(a)]), about);
            display.setOnClickListener(LiteEdition.displaySheet(a, about));
            card.addView(display);
        } else {
            card.addView(choice(Lang.t(R.string.set_gfx_display_title), Lang.t(R.string.set_gfx_display_about)
                    + envLine("B4S_DISPLAY", Lang.t(AppFiles.DISPLAY_NAMES[AppFiles.display(a)]))
                    // B4S, 2026-12-10 (agent RES2K): 2K presents at the game's size (AppFiles.surfaceFollowsGame)
                    + (AppFiles.surfaceFollowsGame(a) ? "\n" + Lang.t(R.string.set_gfx_display_2k) : ""),
                    Lang.texts(AppFiles.DISPLAY_NAMES), "display", AppFiles.displayChoice(a)));
        }
        // B4S, 2026-12-09 (docs/research/fit-stretch-2026-12-09.md): Pas or Regang penuh, both editions.
        card.addView(fitChoice());
        // B4S, 2026-12-06: Snapdragon GSR 1 as the last step (B4S_UPSCALE=gsr; docs/research/present-gsr2-pacing.md).
        if (!BuildConfig.LITE) { // B4S, 2026-12-09: not in B4S Lite (AppFiles.imageSharpener)
            card.addView(toggle(Lang.t(R.string.set_gfx_gsr_title), Lang.t(R.string.set_gfx_gsr_about), "gsr",
                    AppFiles.imageSharpener(a)));
        }
        card.addView(toggle(Lang.t(R.string.set_gfx_menu_movie_title), Lang.t(R.string.set_gfx_menu_movie_about), "menu_target",
                AppFiles.menuTarget(a)));
        card.addView(texMemChoice());
        if (!BuildConfig.LITE) { // B4S, 2026-12-09: B4S Lite is for weak phones: no frame generation (FrameGenSetting.on)
            group(Lang.t(R.string.set_gfx_group_framegen));
            card.addView(frameGenToggle());
            card.addView(button(Lang.t(R.string.set_gfx_framegen_import), FrameGenSetting.status(a), Ui.PLAIN, this::frameGenDll));
        }
    }

    private void performanceRows() {
        group(Lang.t(R.string.set_perf_group_frame_rate));
        // B4S, 2026-12-07 (agent SHADOW): "Batas FPS" 30 / 60. B4S, 2026-12-09: the custom lock (FpsLock, AppFiles.FPS_LOCK_KEY).
        card.addView(fpsLockChoice());
        // B4S, 2026-12-02 (0.1.2): the game's own 30 fps mode, apart from the cap (AppFiles.FPS_NAMES).
        card.addView(toggle(Lang.t(R.string.set_perf_fps30_title), Lang.t(R.string.set_perf_fps30_about), "game_fps30",
                AppFiles.gameFps30(a)));
        // B4S, 2026-12-06: B4S_LOW_LATENCY=1 (shim/b4s_pacing.h; docs/research/present-gsr2-pacing.md).
        card.addView(toggle(Lang.t(R.string.set_perf_low_latency_title), Lang.t(R.string.set_perf_low_latency_about), "low_latency",
                AppFiles.lowLatency(a)));
        // B4S, 2026-12-07: B4S_HUD=1 (b4s/perf_android.c, gpu/shim/bbport_overlay.cpp).
        card.addView(toggle(Lang.t(R.string.set_perf_overlay_title), Lang.t(R.string.set_perf_overlay_about), "hud", AppFiles.hud(a)));
        group(Lang.t(R.string.set_perf_group_heat));
        // B4S, 2026-12-09 (custom FPS lock): the steps are whole refresh periods (b4s/perf_android.c gov_down, FpsLock mirror).
        // B4S, 2026-12-11 (tester, POCO F4 Adreno 650): on by default on an Adreno 6xx, as in the runtime (AppFiles.thermalGovernor),
        // and the row says so; env.txt's B4S_THERMAL_GOV wins, and the row says that too.
        final int governorEnv = AppFiles.thermalGovernorFromEnv(a);
        final String thermalAbout = governorAbout()
                + (AppFiles.thermalGovernorDefault(AppFiles.prefs(a).getString("gpu_name", ""))
                        ? "\n" + Lang.t(R.string.set_perf_thermal_default_a6xx) : "")
                + (governorEnv >= 0 ? envText("B4S_THERMAL_GOV", Lang.t(governorEnv == 1 ? R.string.set_on : R.string.set_off)) : "");
        card.addView(toggle(Lang.t(R.string.set_perf_thermal_title), thermalAbout, "thermal_gov", AppFiles.thermalGovernor(a)));
        card.addView(toggle(Lang.t(R.string.set_perf_memory_warn_title), Lang.t(R.string.set_perf_memory_warn_about), "memory_warn",
                AppFiles.memoryWarning(a)));
        // The system's sustained performance mode is an env.txt test only (B4S_SUSTAINED=1, GameActivity.onCreate).
        if ("1".equals(AppFiles.readEnvFile().get("B4S_SUSTAINED"))) {
            envNote(Lang.t(R.string.set_perf_env_sustained));
        }
    }

    private void controlRows() {
        group(Lang.t(R.string.set_ctrl_group_touch));
        card.addView(toggle(Lang.t(R.string.set_ctrl_touch_title), Lang.t(R.string.set_ctrl_touch_about), "touch",
                AppFiles.touchControls(a)));
        card.addView(toggle(Lang.t(R.string.set_ctrl_swap_title), Lang.t(R.string.set_ctrl_swap_about), "swap_confirm",
                AppFiles.swapConfirm(a)));
        // B4S, 2026-12-08 (quick win 1, TouchLayout.OPACITY_KEY, SCALE_KEY, HAPTICS_KEY): every control's look; the in-game
        // menu's Kontrol changes them while playing, and a game in the background takes them when it comes back.
        card.addView(percentSlider(Lang.t(R.string.set_ctrl_opacity_title), Lang.t(R.string.set_ctrl_opacity_about,
                TouchLayout.OPACITY_DEFAULT), 0, 100, TouchLayout.opacity(a), TouchLayout.OPACITY_KEY));
        card.addView(percentSlider(Lang.t(R.string.set_ctrl_scale_title), Lang.t(R.string.set_ctrl_scale_about),
                TouchLayout.SCALE_MIN, TouchLayout.SCALE_MAX, TouchLayout.scale(a), TouchLayout.SCALE_KEY));
        card.addView(toggle(Lang.t(R.string.set_ctrl_haptics_title), Lang.t(R.string.set_ctrl_haptics_about), TouchLayout.HAPTICS_KEY,
                TouchLayout.haptics(a)));
        card.addView(toggle(Lang.t(R.string.set_ctrl_camera_title), Lang.t(R.string.set_ctrl_camera_about), TouchLayout.CAMERA_KEY,
                TouchLayout.cameraSwipe(a)));
        // B4S, 2026-12-11 (docs/research/next-features-2026-12-11.md, feature 1): the left stick under the thumb.
        card.addView(toggle(Lang.t(R.string.set_ctrl_float_title), Lang.t(R.string.set_ctrl_float_about), TouchLayout.FLOAT_KEY,
                TouchLayout.floatStick(a)));
        // B4S, 2026-12-07: LayoutEditorActivity, the saved layout in TouchLayout.KEY.
        final int changed = TouchLayout.load(a).changed();
        card.addView(button(Lang.t(R.string.set_ctrl_layout_title), Lang.t(R.string.set_ctrl_layout_about) + " " + (changed > 0
                ? Lang.t(R.string.set_ctrl_layout_changed, changed) : Lang.t(R.string.set_ctrl_layout_default)), Ui.PLAIN,
                a::editTouchLayout));
        note(Lang.t(R.string.set_ctrl_ingame_note));
        // B4S, 2026-12-08 (quick win 3): the gamepad's buttons (GamepadButtons: pad.* lines in basara.ini, read at the start)
        // and how a second player joins (runtime_pad.c: ports 2-4 join by pressing; Back/Select is the touchpad).
        group(Lang.t(R.string.set_ctrl_group_gamepad));
        card.addView(button(Lang.t(R.string.set_ctrl_pad_title), (AppFiles.hasFileAccess() ? GamepadButtons.summary()
                : Lang.t(R.string.set_ctrl_pad_no_access)) + "\n" + Lang.t(R.string.set_next_start), Ui.PLAIN,
                () -> new GamepadButtons(a, this::refresh).show()));
        info(Lang.t(R.string.set_ctrl_player2_title), Lang.t(R.string.set_ctrl_player2_about));
        // B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" (AppFiles.TWO_PLAYER_KEY; runtime_pad.c touch_port), off by
        // default, and the player the on-screen controls play while it is on. A game in the background takes a change here
        // when it comes back (GameActivity.onResume); the in-game menu's Kontrol switches it too. env.txt's B4S_TOUCH_PORT wins.
        final int envTouchPort = AppFiles.touchPortFromEnv();
        card.addView(toggle(Lang.t(R.string.set_ctrl_two_player_title), Lang.t(R.string.set_ctrl_two_player_about)
                + (envTouchPort >= 0 ? envText("B4S_TOUCH_PORT", envTouchPort == 0 ? Lang.t(R.string.set_off)
                : Lang.t(envTouchPort == 1 ? R.string.two_player_p1 : R.string.two_player_p2)) : ""),
                AppFiles.TWO_PLAYER_KEY, AppFiles.twoPlayer(a)));
        if (AppFiles.twoPlayer(a)) card.addView(twoPlayerTouchChoice());
    }

    /** B4S, 2026-12-11 (owner): under "2 pemain: sentuh + gamepad": the player the on-screen controls play, Pemain 1 or 2. */
    private View twoPlayerTouchChoice() {
        final int selected = AppFiles.twoPlayerTouch(a);
        final String title = Lang.t(R.string.set_ctrl_two_player_touch_title);
        final String[] names = {Lang.t(R.string.two_player_p1), Lang.t(R.string.two_player_p2)};
        final int[] about = {R.string.set_ctrl_two_player_p1_about, R.string.set_ctrl_two_player_p2_about};
        final LinearLayout row = row(title, names[selected - 1], Lang.t(R.string.set_ctrl_two_player_touch_about));
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, title, Lang.t(R.string.set_ctrl_two_player_sheet));
            for (int i = 0; i < names.length; i++) {
                final int pick = i + 1;
                s.option(names[i], Lang.t(about[i]), pick == selected, () -> {
                    AppFiles.prefs(a).edit().putInt(AppFiles.TWO_PLAYER_TOUCH_KEY, pick).apply();
                    a.refresh();
                    refresh();
                });
            }
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        });
        return row;
    }

    /**
     * B4S, 2026-12-08: a percent setting with a slider (the touch controls' opacity and size): its name, the value in the
     * accent, what it does, the slider under them. Saved when the finger lets go (no redraw: the slider stays in hand).
     */
    private View percentSlider(String title, String about, int min, int max, int value, String key) {
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(a.dp(14), a.dp(11), a.dp(14), a.dp(6));
        box.setBackground(Ui.box(a, Ui.CARD, 0, Ui.RADIUS_CARD));
        final TextView t = Ui.text(a, title, 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        box.addView(t);
        final TextView v = Ui.text(a, value + " %", 12.5f, Ui.ACCENT_PRESSED);
        v.setTypeface(Ui.BOLD);
        box.addView(v, Ui.matchWidth(a.dp(1)));
        box.addView(Ui.text(a, about, 12, Ui.SECONDARY), Ui.matchWidth(a.dp(2)));
        box.addView(Ui.slider(a, min, max, TouchLayout.PERCENT_STEP, value, now -> v.setText(now + " %"),
                done -> AppFiles.prefs(a).edit().putInt(key, done).apply()), Ui.matchWidth(a.dp(4)));
        box.setLayoutParams(cardParams());
        return box;
    }

    /** B4S, 2026-12-08: a card to read (no action): its name and the text under it. */
    private void info(String title, String text) {
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(a.dp(14), a.dp(11), a.dp(14), a.dp(11));
        box.setBackground(Ui.box(a, Ui.CARD, 0, Ui.RADIUS_CARD));
        final TextView t = Ui.text(a, title, 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        box.addView(t);
        box.addView(Ui.text(a, text, 12, Ui.SECONDARY), Ui.matchWidth(a.dp(2)));
        card.addView(box, cardParams());
    }

    /** The driver choice (its sheet as before), the same download, import and delete as rows, and what the phone has. */
    /**
     * The Driver GPU page. B4S, 2026-12-10 (dev14; docs/research/launcher-ux-2026-12-10.md §2, §4): the driver in use, the
     * table's recommendation for this GPU when it is another one (Pakai / Unduh / Impor in one tap: decision 7, downloads
     * from the known list after a tap; faux123 a download too since table 4), the other choices the table names with plain labels (cadangan,
     * tidak disarankan, tidak bisa), the drivers installed that the table does not name, then the full choice sheet, the
     * download list, import and delete as before. The table's warning in amber.
     */
    private void driverRows() {
        final String gpuName = AppFiles.prefs(a).getString("gpu_name", "");
        final Recommendation rec = Recommendation.forThisPhone(gpuName);
        final boolean inUse = !gpuName.isEmpty() && rec.driverInUse(a);
        driverHero(HomePage.driverShortName(a), inUse, inUse ? rec.driver() : null);
        if (rec.warning != null) envNote(rec.warning);
        if (!gpuName.isEmpty() && !inUse) {
            group(Lang.t(R.string.set_drv_page_rec_title, gpuName));
            driverEntry(rec.driver(), true);
        }
        final List<DriverManager.Installed> named = new ArrayList<>();
        if (rec.drivers.size() > 1 && !gpuName.isEmpty()) {
            group(Lang.t(R.string.set_drv_page_others, gpuName));
            for (int i = 1; i < rec.drivers.size(); i++) driverEntry(rec.drivers.get(i), false);
        }
        for (Recommendation.Driver d : rec.drivers) {
            final DriverManager.Installed have = d.installed();
            if (have != null) named.add(have);
        }
        if (!DeviceInfo.isAdreno(gpuName) && !gpuName.isEmpty()) note(Lang.t(R.string.set_drv_page_turnip_hidden));
        final List<DriverManager.Installed> installed = AppFiles.hasFileAccess() ? DriverManager.list() : new ArrayList<>();
        boolean headed = false;
        for (DriverManager.Installed d : installed) {
            boolean listed = false;
            for (DriverManager.Installed n : named) listed |= n.value.equals(d.value);
            if (listed) continue;
            if (!headed) {
                group(Lang.t(R.string.set_drv_page_installed));
                headed = true;
            }
            final boolean current = d.value.equals(AppFiles.effectiveDriver(a));
            final LinearLayout row = row(d.label(), current ? Lang.t(R.string.set_drv_page_in_use) : Lang.t(R.string.set_drv_page_use),
                    d.vendor.isEmpty() ? null : d.vendor);
            if (!current) row.setOnClickListener(v -> pickDriver(d.value));
            card.addView(row);
        }
        group(Lang.t(R.string.set_drv_page_manual));
        card.addView(driverChoice());
        card.addView(button(Lang.t(R.string.set_drv_download), Lang.t(R.string.set_drv_download_about,
                DriverManager.REPO_URL.replace("https://github.com/", "")), Ui.PLAIN, this::showDownloads));
        card.addView(button(Lang.t(R.string.set_drv_import), Lang.t(R.string.set_drv_import_about), Ui.PLAIN, a::pickDriverZip));
        if (!installed.isEmpty()) {
            card.addView(button(Lang.t(R.string.set_drv_delete), Lang.t(R.string.set_drv_delete_about, installed.size(),
                    AppFiles.customDriverDir()), Ui.DANGER, () -> deleteDrivers(installed)));
        }
        final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
        final int[] vk = DeviceInfo.systemVulkan(a);
        final String bundled = AppFiles.bundledDriverName(a);
        note(Lang.t(R.string.set_drv_note, gpu.isEmpty() ? Lang.t(R.string.set_drv_gpu_unknown) : gpu, vk[0], vk[1],
                bundled != null ? bundled : Lang.t(R.string.set_drv_bundled_missing), AppFiles.customDriverDir()));
    }

    /** The chosen .pkg files and how they are loaded (GamePage, the former Game tab), then preparing again. */
    private void gameDataRows() {
        gamePage.refresh();
        card.addView(gamePage.view(), cardParams());
        // Settings about the game's data (how it is read, its cache) go here, before Pemeliharaan.
        gameCacheRows();
        saveDataRows();
        group(Lang.t(R.string.set_data_group_maintenance));
        card.addView(button(Lang.t(R.string.set_data_prepare_again), Lang.t(R.string.set_data_prepare_again_about), Ui.PLAIN,
                () -> a.prepare(true)));
        note(Lang.t(R.string.set_data_folder_note, AppFiles.dataDir()));
    }

    /**
     * B4S PKGFAST (GameCacheSetting, docs/research/pkg-fast-read.md): "Cache data game" for the read-from-.pkg mode
     * (Mati / 2 / 4 / 8 GB, off by default), and a row to empty it while it holds something.
     */
    private void gameCacheRows() {
        group(Lang.t(R.string.cache_title));
        final GameSource source = GameSource.load(a);
        // B4S, 2026-12-11 (mixed source): a layered game's .pkg side is cached as the read mode's packages
        final boolean readMode = source.kind() == GameSource.Kind.PACKAGES
                && source.mode == io.github.dezer04.b4s.pkg.GamePreparer.MODE_READ
                || source.kind() == GameSource.Kind.MIXED && (source.base() != null || source.update() != null);
        final int selected = GameCacheSetting.choice(a);
        final String about = GameCacheSetting.about(a, readMode);
        final String[] names = GameCacheSetting.names();
        final LinearLayout row = row(Lang.t(R.string.cache_title), names[selected], about);
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, Lang.t(R.string.cache_title), Lang.t(R.string.set_data_cache_sheet,
                    GameCacheSetting.size(a.getFilesDir().getUsableSpace())));
            for (int i = 0; i < names.length; i++) {
                final int pick = i;
                s.option(names[i], i == selected, () -> {
                    AppFiles.prefs(a).edit().putInt(GameCacheSetting.KEY, pick).apply();
                    if (pick == 0 && !GameCacheSetting.gameRunning(a)) GameCacheSetting.delete(a); // else at the next start
                    refresh();
                    if (pick != selected) a.settingChangedNeedsRestart(Lang.t(R.string.cache_title));
                });
            }
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        });
        card.addView(row);
        final long used = GameCacheSetting.used(a);
        if (used > 0) {
            card.addView(button(Lang.t(R.string.set_data_cache_delete), Lang.t(R.string.set_data_cache_delete_about,
                    GameCacheSetting.size(used), GameCacheSetting.dir(a)), Ui.DANGER, () ->
                    new Sheet(a, Lang.t(R.string.set_data_cache_delete_title), Lang.t(R.string.set_data_cache_delete_sheet))
                            .action(Lang.t(R.string.common_delete), null, false, true, () -> {
                                if (GameCacheSetting.gameRunning(a)) {
                                    Toast.makeText(a, Lang.t(R.string.set_data_cache_close_game), Toast.LENGTH_LONG).show();
                                    return;
                                }
                                GameCacheSetting.delete(a);
                                refresh();
                            })
                            .action(Lang.t(R.string.common_cancel), null, false, false, null).show()));
        }
        // B4S, 2026-12-08 (quick win 5, ResetClean): the shader caches, the settings, env.txt and the logs, ticked in one sheet.
        card.addView(button(Lang.t(R.string.set_data_reset_clean), Lang.t(R.string.set_data_reset_clean_about), Ui.DANGER,
                () -> ResetClean.show(a, () -> {
                    a.refresh();
                    refresh();
                })));
    }

    /**
     * B4S SAVE (SaveManager, docs/research/savedata-backup-import.md): the save now (dirs, date, size), Backup Save (a zip
     * in Download with a manifest, to share), Impor Save (a backup, a decrypted PS4 save, the PC port's save folder) and
     * Reset Save; both of the last make an automatic backup in /sdcard/B4S/backup first.
     */
    private void saveDataRows() {
        group(Lang.t(R.string.set_data_group_saves));
        if (!AppFiles.hasFileAccess()) {
            note(Lang.t(R.string.set_data_saves_no_access, AppFiles.userDir()));
            return;
        }
        final boolean any = SaveData.hasAny();
        card.addView(button(Lang.t(R.string.set_data_backup), SaveData.summary() + "\n" + Lang.t(R.string.set_data_backup_about),
                any ? Ui.PRIMARY : Ui.PLAIN, saves::backup));
        card.addView(button(Lang.t(R.string.set_data_import), Lang.t(R.string.set_data_import_about), Ui.PLAIN, saves::importMenu));
        if (any) {
            card.addView(button(Lang.t(R.string.set_data_reset), Lang.t(R.string.set_data_reset_about), Ui.DANGER, saves::reset));
        }
        // No app version kept saves anywhere else (git history); a title folder elsewhere (another user id, the runtime's
        // UNKNOWN when it could not read param.sfo) is offered for import instead of being moved silently.
        for (File other : SaveData.elsewhere()) {
            final List<SaveData.Dir> dirs = SaveData.dirsIn(other);
            final StringBuilder about = new StringBuilder(Lang.t(R.string.set_data_elsewhere_about, other));
            for (SaveData.Dir d : dirs) about.append("\n• ").append(d.line());
            about.append('\n').append(Lang.t(R.string.set_data_elsewhere_tap));
            card.addView(button(Lang.t(R.string.set_data_elsewhere_title), about.toString(), Ui.PLAIN, () -> saves.importFile(other)));
        }
        final File[] auto = SaveData.autoBackups();
        // B4S, 2026-12-08: and one as each game starts (SaveData.startBackup), kept apart.
        note(auto.length > 0 ? Lang.t(R.string.set_data_save_note_auto, SaveData.titleDir(), SaveData.KEEP_AUTO, SaveData.backupDir(),
                auto.length, SaveData.date(auto[0].lastModified()))
                : Lang.t(R.string.set_data_save_note, SaveData.titleDir(), SaveData.KEEP_AUTO, SaveData.backupDir()));
    }

    private void advancedRows() {
        // B4S, 2026-12-07 (agent CHEAT, docs/research/cheats.md): AppFiles.CHEAT_PATCH over any preset, three cheats.
        cheatRows();
        // B4S, 2026-12-09: LauncherActivity.applyOrientation (the choice's refresh applies it at once).
        group(Lang.t(R.string.set_adv_group_launcher));
        card.addView(choice(Lang.t(R.string.set_adv_orientation_title), Lang.t(R.string.set_adv_orientation_about),
                Lang.texts(AppFiles.LAUNCHER_ORIENTATION_NAMES), "launcher_orientation", AppFiles.launcherOrientation(a)));
        card.addView(languageChoice()); // B4S, 2026-12-10 (agent I18N)
        card.addView(artToggle()); // B4S, 2026-12-10 (dev14): "Gambar dari game" (ArtStore)
        card.addView(levelChoice()); // B4S, 2026-12-10 (dev14): Dasar / Lanjutan
        // B4S, 2026-12-09: B4S Lite's tips card on Beranda (LiteEdition), hidden there with its ×, shown again here.
        if (BuildConfig.LITE) {
            card.addView(toggle(Lang.t(R.string.set_adv_lite_tips_title), Lang.t(R.string.set_adv_lite_tips_about), LiteEdition.TIPS_KEY,
                    LiteEdition.tipsShown(a)));
        }
        // B4S, 2026-12-08 (Updater, UpdateFlow): the quiet check when the launcher opens, and a check now.
        group(Lang.t(R.string.set_adv_group_update));
        card.addView(toggle(Lang.t(R.string.set_adv_update_auto_title), Lang.t(R.string.set_adv_update_auto_about), Updater.AUTO_KEY,
                Updater.autoCheck(a)));
        final String found = Updater.foundVersion(a);
        card.addView(button(Lang.t(R.string.set_adv_update_now), found != null
                ? Lang.t(R.string.set_adv_update_version_found, BuildConfig.VERSION_NAME, BuildConfig.VERSION_CODE, found)
                : Lang.t(R.string.set_adv_update_version, BuildConfig.VERSION_NAME, BuildConfig.VERSION_CODE),
                found != null ? Ui.PRIMARY : Ui.PLAIN, () -> a.updates().checkNow()));
        // B4S, 2026-12-10 (dev14; docs/research/launcher-ux-2026-12-10.md §2, owner §9 q9): Mode aman, the logs, env.txt and
        // the testing switches are Diagnostik's (its own section and page), at the end of Lanjutan.
        group(Lang.t(R.string.nav_section_diag));
        card.addView(button(Lang.t(R.string.nav_section_diag), Lang.t(R.string.nav_section_diag_about), Ui.PLAIN,
                () -> a.openSettings(SettingsMenu.DIAGNOSTICS)));
        note(Lang.t(R.string.set_data_folder_note, AppFiles.dataDir()));
    }

    /**
     * B4S, 2026-12-10 (dev14; docs/research/launcher-ux-2026-12-10.md §2): Diagnostik, for testers when the developer asks:
     * Mode aman, Kirim Log, the device info, the last crash, the performance lines in the log, RES2K's override, env.txt
     * (its active lines, the editor, "Hapus semua"), Reset & Bersihkan. Beranda's amber env.txt line opens it.
     */
    private void diagnosticRows() {
        group(Lang.t(R.string.set_adv_group_troubleshoot));
        card.addView(toggle(Lang.t(R.string.set_adv_safe_mode_title), Lang.t(R.string.set_adv_safe_mode_about), "safe_mode",
                AppFiles.safeMode(a)));
        card.addView(button(Lang.t(R.string.set_adv_send_log), Lang.t(R.string.set_adv_send_log_about), Ui.PRIMARY,
                () -> LogShare.share(a)));
        card.addView(button(Lang.t(R.string.set_adv_copy_device_info), null, Ui.PLAIN, () -> LogShare.copyDeviceInfo(a)));
        card.addView(button(Lang.t(R.string.about_last_crash), null, Ui.PLAIN, a::showLastCrash));
        card.addView(button(Lang.t(R.string.set_data_reset_clean), Lang.t(R.string.set_data_reset_clean_about), Ui.DANGER,
                () -> ResetClean.show(a, () -> {
                    a.refresh();
                    refresh();
                })));
        group(Lang.t(R.string.set_adv_group_testing));
        card.addView(toggle(Lang.t(R.string.set_adv_gpu_stats_title), Lang.t(R.string.set_adv_gpu_stats_about), "gpu_stats",
                AppFiles.gpuStats(a)));
        // B4S, 2026-12-11 (TesterMark, docs/research/next-features-2026-12-11.md, feature 2): ≡ MENU › Umum's marks.
        card.addView(toggle(Lang.t(R.string.set_diag_marks_title), Lang.t(R.string.set_diag_marks_about), TesterMark.KEY,
                TesterMark.enabled(a)));
        // B4S, 2026-12-10 (agent RES2K, docs/research/res-2k-2026-12-10.md): the override of the flagship rule for 1080p/2K.
        if (!BuildConfig.LITE) {
            // B4S, 2026-12-10 (owner): 1080p and 2K have their own rules now; 2K never on a Mali without the PanVK G925 driver.
            final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
            final long ram = DeviceInfo.ramMb(a);
            card.addView(toggle(Lang.t(R.string.set_adv_hires_title), Lang.t(R.string.set_adv_hires_about,
                    Lang.t(AppFiles.presetRuleMet(AppFiles.PRESET_1080, gpu, ram) ? R.string.common_yes : R.string.common_no),
                    Lang.t(AppFiles.presetRuleMet(AppFiles.PRESET_2K, gpu, ram) ? R.string.common_yes : R.string.common_no)),
                    AppFiles.HIGH_RES_ANY_KEY, AppFiles.highResAnyGpu(a)));
        }
        // The lines env.txt has now: they win over the settings in the other sections (B4S_PRESET, B4S_DISPLAY, ...).
        final StringBuilder env = new StringBuilder(Lang.t(R.string.set_adv_env_about));
        final java.util.Map<String, String> lines = AppFiles.readEnvFile();
        if (!lines.isEmpty()) {
            final StringBuilder list = new StringBuilder();
            int shown = 0;
            for (java.util.Map.Entry<String, String> e : lines.entrySet()) {
                if (shown == 6) {
                    list.append(", …");
                    break;
                }
                list.append(shown++ > 0 ? ", " : "").append(e.getKey()).append('=').append(e.getValue());
            }
            env.append('\n').append(Lang.t(R.string.set_adv_env_active, lines.size(), list));
        }
        card.addView(button(Lang.t(R.string.set_adv_env_title), env.toString(), Ui.PLAIN, this::editEnv));
        if (!lines.isEmpty()) {
            card.addView(button(Lang.t(R.string.set_diag_env_clear), null, Ui.DANGER, () ->
                    new Sheet(a, Lang.t(R.string.set_diag_env_clear), Lang.t(R.string.set_diag_env_clear_sheet))
                            .action(Lang.t(R.string.common_delete), null, false, true, () -> {
                                try {
                                    AppFiles.writeText(AppFiles.envFile(), "# default settings\n");
                                    Toast.makeText(a, Lang.t(R.string.set_diag_env_cleared), Toast.LENGTH_SHORT).show();
                                } catch (IOException e) {
                                    Toast.makeText(a, Lang.t(R.string.set_adv_env_save_failed, e.getMessage()), Toast.LENGTH_LONG).show();
                                }
                                a.refresh();
                                refresh();
                            })
                            .action(Lang.t(R.string.common_cancel), null, false, false, null).show()));
        }
        note(Lang.t(R.string.set_data_folder_note, AppFiles.dataDir()));
    }

    /**
     * B4S, 2026-12-10 (dev14, owner §10.7 q7): "Gambar dari game", on by default (ArtStore.setEnabled: off deletes the
     * pictures, on makes them again in the background).
     */
    private View artToggle() {
        final boolean on = io.github.dezer04.b4s.art.ArtStore.enabled(a);
        final View row = toggle(Lang.t(R.string.set_art_title), Lang.t(R.string.set_art_about), io.github.dezer04.b4s.art.ArtStore.KEY_ENABLED, on);
        row.setOnClickListener(v -> {
            io.github.dezer04.b4s.art.ArtStore.setEnabled(a, !on);
            Toast.makeText(a, Lang.t(on ? R.string.set_art_deleted : R.string.set_art_making), Toast.LENGTH_SHORT).show();
            a.refresh();
            refresh();
        });
        return row;
    }

    /** B4S, 2026-12-10 (dev14, owner §9 q3): Pengaturan's view, Dasar or Lanjutan (SettingsMenu.LEVEL_KEY). */
    private View levelChoice() {
        final int level = SettingsMenu.level(a);
        final String title = Lang.t(R.string.set_adv_level_title);
        final LinearLayout row = row(title, Lang.t(level == SettingsMenu.LEVEL_BASIC ? R.string.set_level_basic : R.string.set_level_advanced),
                Lang.t(R.string.set_adv_level_about));
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, title, Lang.t(R.string.set_adv_level_about));
            s.option(Lang.t(R.string.set_level_basic), level == SettingsMenu.LEVEL_BASIC, () -> a.settingsMenu().setLevel(SettingsMenu.LEVEL_BASIC));
            s.option(Lang.t(R.string.set_level_advanced), level == SettingsMenu.LEVEL_ADVANCED,
                    () -> a.settingsMenu().setLevel(SettingsMenu.LEVEL_ADVANCED));
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        });
        return row;
    }

    // --- B4S, 2026-12-10 (dev14): Pengaturan › Dasar ---------------------------------------------------------------------

    /**
     * Dasar (docs/research/launcher-ux-2026-12-10.md §2): what changes the game you see, one list: the Rekomendasi bar,
     * Profil grafis (a scale with the suggested step marked), Bayangan, Layar (Pas / Penuh / Lebar), Batas FPS (20 / 30 / 40
     * / 60, the rest in its sheet), HUD minimal (with what it hides), the touch controls, the gamepad, the driver and the
     * game's data. Every row writes the keys the Lanjutan rows write (preset, shadows, fit_mode + widescreen, fps_lock,
     * lite_hud, touch); Kustom's resolution and everything else stay in Lanjutan.
     */
    private void basicRows() {
        recommendationBar();
        group(Lang.t(R.string.set_basic_group_picture));
        card.addView(presetScale());
        card.addView(shadowsToggle());
        card.addView(screenChoice());
        group(Lang.t(R.string.set_basic_group_play));
        card.addView(fpsSegments());
        card.addView(toggle(Lang.t(R.string.set_gfx_hud_title), Lang.t(R.string.set_basic_hud_about), AppFiles.LITE_HUD_KEY,
                AppFiles.liteHud(a)));
        group(Lang.t(R.string.set_basic_group_device));
        card.addView(touchRow());
        card.addView(button(Lang.t(R.string.set_ctrl_pad_title), AppFiles.hasFileAccess() ? GamepadButtons.summary()
                : Lang.t(R.string.set_ctrl_pad_no_access), Ui.PLAIN, () -> new GamepadButtons(a, this::refresh).show()));
        final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
        final Recommendation rec = Recommendation.forThisPhone(gpu);
        final LinearLayout driver = row(Lang.t(R.string.nav_section_driver), HomePage.driverShortName(a), gpu.isEmpty() ? null
                : rec.driverAcceptable(a) ? Lang.t(R.string.home_chip_settings_ok) // B4S, 2026-12-11: as Beranda's chip
                : Lang.t(R.string.set_basic_driver_rec, rec.driver().name));
        driver.setOnClickListener(v -> a.openDriverPage());
        card.addView(driver);
        card.addView(button(Lang.t(R.string.set_basic_data_title), Lang.t(R.string.set_basic_data_about), Ui.PLAIN,
                () -> a.openSettings(SettingsMenu.DATA)));
        group(Lang.t(R.string.set_level_advanced));
        card.addView(button(Lang.t(R.string.set_basic_all), Lang.t(R.string.set_basic_all_about), Ui.PLAIN,
                () -> a.settingsMenu().setLevel(SettingsMenu.LEVEL_ADVANCED)));
    }

    /** The Rekomendasi bar: green when the settings are the table's for this GPU, amber with Terapkan when they differ. */
    private void recommendationBar() {
        final String gpu = AppFiles.prefs(a).getString("gpu_name", null);
        if (gpu == null || gpu.isEmpty()) return;
        final Recommendation rec = Recommendation.forThisPhone(gpu);
        if (rec.preset < 0) return;
        final boolean applied = AppFiles.recommendedApplied(a, gpu);
        final LinearLayout bar = new LinearLayout(a);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setPadding(a.dp(12), a.dp(8), a.dp(8), a.dp(8));
        bar.setMinimumHeight(a.dp(48));
        bar.setBackground(Ui.box(a, applied ? Ui.SUCCESS_BG : Ui.PENDING_BG, 0, Ui.RADIUS_CARD));
        final LinearLayout.LayoutParams ip = new LinearLayout.LayoutParams(a.dp(16), a.dp(16));
        ip.rightMargin = a.dp(9);
        bar.addView(Ui.icon(a, applied ? R.drawable.ic_check : R.drawable.ic_warn, applied ? Ui.SUCCESS : Ui.PENDING, 16), ip);
        bar.addView(Ui.text(a, Lang.t(applied ? R.string.set_basic_rec_ok : R.string.set_basic_rec_diff, gpu), 12.5f,
                applied ? Ui.SUCCESS : Ui.PENDING), new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        if (!applied) {
            bar.addView(Ui.chip(a, Lang.t(R.string.common_apply), true, v -> {
                if (a.busy()) return;
                a.home().apply(gpu, rec);
                refresh();
            }));
        } else {
            bar.setFocusable(false);
        }
        card.addView(bar, cardParams());
    }

    /** The presets of the scale, lightest first: PRESET_ORDER backwards without Kustom, 1080p / 2K only where listed. */
    private int[] scaleOrder(int selected) {
        final List<Integer> out = new ArrayList<>();
        for (int k = AppFiles.PRESET_ORDER.length - 1; k >= 0; k--) {
            final int p = AppFiles.PRESET_ORDER[k];
            if (p == AppFiles.PRESET_CUSTOM || !AppFiles.presetListed(a, p, selected)) continue;
            out.add(p);
        }
        final int[] order = new int[out.size()];
        for (int i = 0; i < order.length; i++) order[i] = out.get(i);
        return order;
    }

    /**
     * Profil grafis: one cell per preset, lightest on the left, filled up to the chosen one, the table's suggestion marked
     * ◆ under its cell; a tap (or a focused cell's A) picks it. Kustom (Lanjutan) leaves the scale empty and says so.
     */
    private View presetScale() {
        final int selected = AppFiles.presetChoice(a);
        final int forced = AppFiles.presetFromEnv();
        final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
        final int suggested = AppFiles.recommendedPreset(gpu);
        final int[] order = scaleOrder(selected);
        int at = -1;
        for (int i = 0; i < order.length; i++) if (order[i] == selected) at = i;
        final String title = Lang.t(R.string.set_basic_profile_title);
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(a.dp(14), a.dp(11), a.dp(14), a.dp(11));
        box.setBackground(Ui.panel(a, Ui.RADIUS_CARD));
        final LinearLayout head = new LinearLayout(a);
        head.setGravity(Gravity.CENTER_VERTICAL);
        final TextView t = Ui.text(a, title, 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        head.addView(t, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        final TextView value = Ui.text(a, AppFiles.presetName(selected), 12.5f, Ui.ACCENT_PRESSED);
        value.setTypeface(Ui.BOLD);
        head.addView(value);
        box.addView(head);
        final LinearLayout cells = new LinearLayout(a);
        final LinearLayout marks = new LinearLayout(a);
        for (int i = 0; i < order.length; i++) {
            final int preset = order[i];
            final boolean filled = at >= 0 && i <= at;
            final View cell = new View(a);
            final int fill = filled ? (BuildConfig.LITE ? Ui.ACCENT : Ui.ACCENT_HI) : 0xFF2B221E;
            cell.setBackground(Ui.focusBox(a, fill, preset == selected ? Ui.GOLD2 : 0, 2));
            cell.setContentDescription(AppFiles.presetName(preset));
            cell.setFocusable(true);
            cell.setClickable(true);
            cell.setOnClickListener(v -> {
                if (preset == AppFiles.presetChoice(a)) return;
                AppFiles.prefs(a).edit().putInt("preset", preset).apply();
                a.refresh();
                refresh();
                a.settingChangedNeedsRestart(Lang.t(R.string.set_gfx_preset_title));
            });
            final LinearLayout.LayoutParams cp = new LinearLayout.LayoutParams(0, a.dp(30), 1f);
            if (i > 0) cp.leftMargin = a.dp(4);
            cells.addView(cell, cp);
            final TextView mark = Ui.text(a, preset == suggested ? "◆" : "", 10, Ui.GOLD);
            mark.setGravity(Gravity.CENTER);
            final LinearLayout.LayoutParams mp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) mp.leftMargin = a.dp(4);
            marks.addView(mark, mp);
        }
        box.addView(cells, Ui.matchWidth(a.dp(9)));
        box.addView(marks, Ui.matchWidth(a.dp(1)));
        final LinearLayout ends = new LinearLayout(a);
        ends.addView(Ui.text(a, Lang.t(R.string.set_basic_profile_light), 10.5f, Ui.MUTED),
                new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        ends.addView(Ui.text(a, Lang.t(R.string.set_basic_profile_sharp), 10.5f, Ui.MUTED));
        box.addView(ends, Ui.matchWidth(0));
        final StringBuilder about = new StringBuilder(selected == AppFiles.PRESET_CUSTOM ? Lang.t(R.string.set_basic_profile_custom)
                : AppFiles.presetAbout(selected));
        if (suggested >= 0 && !gpu.isEmpty()) about.append('\n').append(Lang.t(R.string.set_basic_profile_rec, gpu));
        if (forced >= 0) about.append(envText("B4S_PRESET", AppFiles.presetName(forced)));
        if (AppFiles.twoKBlocked(a) != null) about.append('\n').append(Lang.t(R.string.set_gfx_preset_2k_blocked));
        box.addView(Ui.text(a, about.toString(), 12, Ui.SECONDARY), Ui.matchWidth(a.dp(6)));
        box.setLayoutParams(cardParams());
        return box;
    }

    /**
     * Layar: Pas / Penuh / Lebar in one choice, written as the Lanjutan rows' keys: Pas = fit_mode Pas and widescreen off,
     * Penuh = fit_mode Regang penuh and widescreen off, Lebar = widescreen on (fit_mode kept). Dimmed on a screen no wider
     * than 16:9 (nothing to fill).
     */
    private View screenChoice() {
        final boolean wide = AppFiles.wideChoice(a);
        final int active = wide ? 2 : AppFiles.fitChoice(a) == AppFiles.FIT_STRETCH ? 1 : 0;
        final String title = Lang.t(R.string.set_basic_screen_title);
        final boolean narrow = AppFiles.stretchBlock(a) == AppFiles.STRETCH_NARROW && AppFiles.wideSize(a) == null && !wide;
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(a.dp(14), a.dp(11), a.dp(14), a.dp(11));
        box.setBackground(Ui.panel(a, Ui.RADIUS_CARD));
        final TextView t = Ui.text(a, title, 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        box.addView(t);
        final LinearLayout seg = Ui.segments(a, new String[] {Lang.t(R.string.set_basic_screen_fit), Lang.t(R.string.set_basic_screen_fill),
                Lang.t(R.string.set_basic_screen_wide)}, active, pick -> {
            final android.content.SharedPreferences.Editor e = AppFiles.prefs(a).edit();
            if (pick == 2) {
                e.putBoolean("widescreen", true);
            } else {
                e.putBoolean("widescreen", false).putInt(AppFiles.FIT_KEY, pick == 1 ? AppFiles.FIT_STRETCH : AppFiles.FIT_BARS);
            }
            e.apply();
            a.refresh();
            refresh();
            a.settingChangedNeedsRestart(title);
        });
        if (narrow) {
            seg.setAlpha(0.55f);
            for (int i = 0; i < seg.getChildCount(); i++) seg.getChildAt(i).setEnabled(false);
        }
        box.addView(seg, Ui.matchWidth(a.dp(8)));
        final StringBuilder about = new StringBuilder(Lang.t(R.string.set_basic_screen_about));
        if (narrow) about.append('\n').append(Lang.t(R.string.set_not_wider));
        final int fitEnv = AppFiles.fitFromEnv(), wideEnv = AppFiles.wideFromEnv();
        if (fitEnv >= 0) about.append(envText("B4S_FIT", Lang.t(AppFiles.FIT_NAMES[fitEnv])));
        if (wideEnv >= 0) about.append(envText("B4S_WIDE", Lang.t(wideEnv == 1 ? R.string.set_on : R.string.set_off)));
        box.addView(Ui.text(a, about.toString(), 12, Ui.SECONDARY), Ui.matchWidth(a.dp(6)));
        box.setLayoutParams(cardParams());
        return box;
    }

    /** Batas FPS: 20 / 30 / 40 / 60 and "…" (the full sheet: Otomatis, 24, 25, 45, 50, Kustom); another lock shows in the title. */
    private View fpsSegments() {
        final int saved = AppFiles.fpsLockSaved(a);
        final boolean autoSaved = AppFiles.fpsAutoSaved(a);
        final int[] values = {20, 30, 40, 60};
        int active = -1;
        for (int i = 0; i < values.length; i++) if (!autoSaved && values[i] == saved) active = i;
        final String title = Lang.t(R.string.set_perf_fps_title);
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(a.dp(14), a.dp(11), a.dp(14), a.dp(11));
        box.setBackground(Ui.panel(a, Ui.RADIUS_CARD));
        final LinearLayout head = new LinearLayout(a);
        head.setGravity(Gravity.CENTER_VERTICAL);
        final TextView t = Ui.text(a, title, 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        head.addView(t, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        final TextView value = Ui.text(a, autoSaved ? FpsLock.autoLabel(saved) : saved + " FPS", 12.5f, Ui.ACCENT_PRESSED);
        value.setTypeface(Ui.BOLD);
        head.addView(value);
        box.addView(head);
        box.addView(Ui.segments(a, new String[] {"20", "30", "40", "60", "…"}, active, pick -> {
            if (pick == values.length) showFpsSheet();
            else saveFpsLock(saved, autoSaved, values[pick]);
        }), Ui.matchWidth(a.dp(8)));
        final StringBuilder about = new StringBuilder(Lang.t(R.string.set_basic_fps_about));
        final String hint = Recommendation.fpsHint(a);
        if (hint != null) about.append('\n').append(hint);
        if (AppFiles.gameFps30(a)) about.append('\n').append(Lang.t(R.string.set_perf_fps_game30_on, saved));
        final int forced = AppFiles.fpsLimitFromEnv();
        if (forced >= 0) about.append(envText("B4S_FPS_LIMIT", forced + " FPS"));
        box.addView(Ui.text(a, about.toString(), 12, Ui.SECONDARY), Ui.matchWidth(a.dp(6)));
        box.setLayoutParams(cardParams());
        return box;
    }

    /** Tombol sentuh: the switch (the row), and "Atur" for the layout editor. */
    private View touchRow() {
        final boolean on = AppFiles.touchControls(a);
        final LinearLayout row = cardRow();
        final LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        final TextView t = Ui.text(a, Lang.t(R.string.set_ctrl_touch_title), 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        words.addView(t);
        words.addView(Ui.text(a, Lang.t(R.string.set_ctrl_touch_about), 12, Ui.SECONDARY), Ui.matchWidth(a.dp(2)));
        final LinearLayout.LayoutParams wp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        wp.rightMargin = a.dp(10);
        row.addView(words, wp);
        final TextView edit = Ui.chip(a, Lang.t(R.string.set_basic_touch_edit), false, v -> a.editTouchLayout());
        final LinearLayout.LayoutParams ep = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        ep.rightMargin = a.dp(10);
        row.addView(edit, ep);
        row.addView(Ui.toggle(a, on));
        row.setOnClickListener(v -> {
            AppFiles.prefs(a).edit().putBoolean("touch", !on).apply();
            a.refresh();
            refresh();
        });
        return row;
    }

    /**
     * B4S, 2026-12-10 (agent I18N, docs/research/i18n-2026-12-10.md): "Bahasa / Language" (Lang: Otomatis, Bahasa Indonesia,
     * English), its name in both languages so either reader finds it. A new choice applies at once: the launcher is made
     * again in it (LauncherActivity.setLanguage); the in-game menu takes it at the game's next start.
     */
    private View languageChoice() {
        final String title = Lang.t(R.string.set_adv_language_title), about = Lang.t(R.string.set_adv_language_about);
        final String now = Lang.choice(a);
        int selected = 0;
        for (int i = 0; i < Lang.CHOICES.length; i++) if (Lang.CHOICES[i].equals(now)) selected = i;
        final String value = Lang.AUTO.equals(now) ? Lang.t(R.string.set_adv_language_value_auto,
                Lang.t(Lang.english() ? R.string.lang_choice_en : R.string.lang_choice_id)) : Lang.t(Lang.CHOICE_NAMES[selected]);
        final LinearLayout row = row(title, value, about);
        row.setOnClickListener(v -> a.languageSheet()); // B4S, 2026-12-10 (dev14): the same sheet as Beranda's ID / EN chip
        return row;
    }

    /** A setting with several values: its name, the current value under it; a tap opens the choices. */
    private View choice(String title, String about, String[] names, String key, int selected) {
        final LinearLayout row = row(title, names[selected], about);
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, title, about);
            for (int i = 0; i < names.length; i++) {
                final int pick = i;
                s.option(names[i], i == selected, () -> {
                    AppFiles.prefs(a).edit().putInt(key, pick).apply();
                    a.refresh();
                    refresh();
                });
            }
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        });
        return row;
    }

    /**
     * B4S, 2026-12-06 (docs/research/graphics-presets.md): the graphics preset (AppFiles.PRESET_NAMES), a line on
     * what each changes and the one suggested for this GPU marked; the resolution choice shows only under Kustom.
     * env.txt's B4S_PRESET wins over the saved one (phone tests), and the row says so.
     */
    private View presetChoice() {
        final int selected = AppFiles.presetChoice(a);
        final int forced = AppFiles.presetFromEnv();
        final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
        final int suggested = AppFiles.recommendedPreset(gpu);
        final StringBuilder about = new StringBuilder(AppFiles.presetAbout(selected));
        if (suggested >= 0) {
            about.append('\n').append(Lang.t(R.string.set_gfx_preset_recommended, gpu, AppFiles.presetName(suggested)));
        }
        if (forced >= 0) about.append(envText("B4S_PRESET", AppFiles.presetName(forced)));
        // B4S, 2026-12-10 (owner): a saved 2K on a Mali without the PanVK G925 driver plays as 1080p.
        if (AppFiles.twoKBlocked(a) != null) about.append('\n').append(Lang.t(R.string.set_gfx_preset_2k_blocked));
        final String title = Lang.t(R.string.set_gfx_preset_title);
        final LinearLayout row = row(title, AppFiles.presetName(selected), about.toString());
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, title, Lang.t(R.string.set_gfx_preset_sheet));
            for (int i : AppFiles.PRESET_ORDER) { // B4S, 2026-12-07: Tinggi (index 4) first, Kustom last
                // B4S, 2026-12-10 (agent RES2K): 2K and 1080p only on a flagship GPU (or Lanjutan's switch, or chosen already)
                if (!AppFiles.presetListed(a, i, selected)) continue;
                final int pick = i;
                s.option(i == suggested ? Lang.t(R.string.set_gfx_preset_suggested, AppFiles.presetName(i)) : AppFiles.presetName(i),
                        AppFiles.presetAbout(i), i == selected, () -> {
                            AppFiles.prefs(a).edit().putInt("preset", pick).apply();
                            a.refresh();
                            refresh();
                            if (pick != selected) a.settingChangedNeedsRestart(title);
                        });
            }
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        });
        return row;
    }

    /**
     * B4S, 2026-12-08 (docs/research/widescreen-2026-12-08.md): "Layar lebar (eksperimen)", off by default. On, the game
     * renders as wide as the screen at the preset's height (AppFiles.wideSize) with the "wide" patch layer: more of the
     * world at the sides, nothing stretched. Off by itself on a screen no wider than 16:9 and on Kustom.
     */
    private View wideToggle() {
        final boolean on = AppFiles.wideChoice(a);
        final int forced = AppFiles.wideFromEnv();
        final int[] wide = AppFiles.wideSize(a);
        final String about = Lang.t(R.string.set_gfx_wide_about)
                + (wide != null ? "\n" + Lang.t(R.string.set_gfx_wide_size, wide[0], wide[1]) : on ? "\n" + Lang.t(BuildConfig.LITE
                        ? R.string.set_gfx_wide_not_here : R.string.set_gfx_wide_not_here_or_custom) : "")
                + (forced >= 0 ? envText("B4S_WIDE", Lang.t(forced == 1 ? R.string.set_on : R.string.set_off)) : "");
        final View row = toggle(Lang.t(R.string.set_gfx_wide_title), about, "widescreen", on);
        row.setOnClickListener(v -> {
            AppFiles.prefs(a).edit().putBoolean("widescreen", !on).apply();
            a.refresh();
            refresh();
            a.settingChangedNeedsRestart(Lang.t(R.string.set_gfx_wide_name));
        });
        return row;
    }

    /**
     * B4S, 2026-12-10 (owner; docs/research/wide-tier-2026-12-10.md): "Resolusi layar lebar" under Layar lebar, while it is
     * switched on: Sesuai preset (the default) or Lebih ringan, the tier below the preset's (AppFiles.WIDE_TIER_*). The row
     * gives the size this phone gets and the other choice's; dimmed with the reason where Layar lebar does not apply (Kustom,
     * a screen no wider than 16:9). The render size is fixed when the game starts (sRender's setup), so there is no live
     * change in the in-game menu: a change asks for a restart. env.txt's B4S_WIDE_TIER wins, and the row says so.
     */
    private View wideTierChoice() {
        final int selected = AppFiles.wideTierChoice(a);
        final int preset = AppFiles.preset(a);
        final int[] base = AppFiles.baseRenderSize(a);
        final int[][] sizes = {AppFiles.wideSize(a, false), AppFiles.wideSize(a, true)};
        final String why = sizes[0] != null ? null : preset == AppFiles.PRESET_CUSTOM ? Lang.t(R.string.set_gfx_wide_tier_custom)
                : Lang.t(R.string.set_not_wider);
        final boolean lower = AppFiles.wideTierLower(a);
        final StringBuilder about = new StringBuilder(Lang.t(R.string.set_gfx_wide_tier_about));
        if (why != null) {
            about.append('\n').append(why);
        } else {
            about.append('\n').append(Lang.t(R.string.set_gfx_wide_tier_sizes, wideSizeText(sizes[lower ? 1 : 0], base),
                    AppFiles.presetName(preset), Lang.t(AppFiles.WIDE_TIER_NAMES[lower ? 0 : 1]), wideSizeText(sizes[lower ? 0 : 1], base),
                    base[0], base[1]));
            if (AppFiles.wideTier(base, true)[1] == base[1]) {
                about.append('\n').append(Lang.t(R.string.set_gfx_wide_tier_no_lower, AppFiles.presetName(preset)));
            }
        }
        about.append(envLine("B4S_WIDE_TIER", Lang.t(AppFiles.WIDE_TIER_NAMES[lower ? 1 : 0])));
        final String title = Lang.t(R.string.set_gfx_wide_tier_title);
        final LinearLayout row = row(title, why != null ? Lang.t(R.string.common_not_applicable)
                : Lang.t(AppFiles.WIDE_TIER_NAMES[selected]), about.toString());
        if (why != null) {
            row.setAlpha(0.55f);
            row.setOnClickListener(v -> Toast.makeText(a, why, Toast.LENGTH_SHORT).show());
            return row;
        }
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, title, Lang.t(R.string.set_gfx_wide_tier_sheet));
            for (int i = 0; i < AppFiles.WIDE_TIER_NAMES.length; i++) {
                final int pick = i;
                s.option(Lang.t(AppFiles.WIDE_TIER_NAMES[i]) + " (" + wideSizeText(sizes[i], base) + ")", Lang.t(AppFiles.WIDE_TIER_ABOUT[i]),
                        i == selected, () -> {
                            AppFiles.prefs(a).edit().putInt(AppFiles.WIDE_TIER_KEY, pick).apply();
                            a.refresh();
                            refresh();
                            if (pick != selected) a.settingChangedNeedsRestart(title);
                        });
            }
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        });
        return row;
    }

    /** "1060x480", or where that tier gives no wider frame on this screen the preset's "960x540 16:9 dengan bar hitam". */
    private static String wideSizeText(int[] wide, int[] base) {
        return wide != null ? wide[0] + "x" + wide[1] : Lang.t(R.string.set_gfx_wide_size_bars, base[0], base[1]);
    }

    /**
     * B4S, 2026-12-09 (docs/research/fit-stretch-2026-12-09.md): "Isi layar", Pas (bar hitam) by default or Regang penuh
     * (AppFiles.FIT_NAMES under "fit_mode"; GameActivity.surfaceSize). Not in force while Layar lebar is (the frame has the
     * screen's shape already) or on a screen no wider than 16:9: the row is dimmed and says why. env.txt's B4S_FIT wins.
     */
    private View fitChoice() {
        final int selected = AppFiles.fitChoice(a);
        final int forced = AppFiles.fitFromEnv();
        final int block = AppFiles.stretchBlock(a);
        final String why = block == AppFiles.STRETCH_WIDE ? Lang.t(R.string.set_gfx_fit_wide_on)
                : block == AppFiles.STRETCH_NARROW ? Lang.t(R.string.set_not_wider) : null;
        final String about = Lang.t(R.string.set_gfx_fit_about)
                + (why != null ? "\n" + why : "")
                + (forced >= 0 ? envText("B4S_FIT", Lang.t(AppFiles.FIT_NAMES[forced])) : "");
        final String title = Lang.t(R.string.set_gfx_fit_title);
        final LinearLayout row = row(title, why != null ? Lang.t(R.string.common_not_applicable) : Lang.t(AppFiles.FIT_NAMES[selected]),
                about);
        if (why != null) {
            row.setAlpha(0.55f);
            row.setOnClickListener(v -> Toast.makeText(a, why, Toast.LENGTH_SHORT).show());
            return row;
        }
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, title, Lang.t(R.string.set_next_start));
            for (int i = 0; i < AppFiles.FIT_NAMES.length; i++) {
                final int pick = i;
                s.option(Lang.t(AppFiles.FIT_NAMES[i]), Lang.t(AppFiles.FIT_ABOUT[i]), i == selected, () -> {
                    AppFiles.prefs(a).edit().putInt(AppFiles.FIT_KEY, pick).apply();
                    a.refresh();
                    refresh();
                    if (pick != selected) a.settingChangedNeedsRestart(title);
                });
            }
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        });
        return row;
    }

    /**
     * B4S, 2026-12-07 (agent SHADOW, docs/research/shadows-60fps-720p.md): "Bayangan", on by default. Off, no shadow map
     * is drawn (fewer draws for the GPU command thread, the battle's limit, and less GPU work) and surfaces are lit.
     * env.txt's B4S_SHADOWS wins over the saved one (phone tests), and the row says so.
     */
    private View shadowsToggle() {
        final boolean on = AppFiles.shadowsChoice(a);
        final int forced = AppFiles.shadowsFromEnv();
        final String about = Lang.t(R.string.set_gfx_shadows_about)
                + (forced >= 0 ? envText("B4S_SHADOWS", Lang.t(forced == 1 ? R.string.set_on : R.string.set_off)) : "");
        final String title = Lang.t(R.string.set_gfx_shadows_title);
        final View row = toggle(title, about, "shadows", on);
        row.setOnClickListener(v -> {
            AppFiles.prefs(a).edit().putBoolean("shadows", !on).apply();
            a.refresh();
            refresh();
            a.settingChangedNeedsRestart(title);
        });
        return row;
    }

    /**
     * B4S, 2026-12-09 (agent SHADOWRES, docs/research/shadow-quality-2026-12-09.md): "Kualitas bayangan" Otomatis / Rendah /
     * Sedang / Tinggi (AppFiles.SHADOW_QUALITY_*), the shadow map size the app's layer sets over the preset. Not used with
     * "Bayangan" off. env.txt's B4S_SHADOW_SIZE wins, and the row says so.
     */
    private View shadowQualityChoice() {
        final int selected = AppFiles.shadowQualityChoice(a);
        final int forced = AppFiles.shadowSizeFromEnv();
        final StringBuilder about = new StringBuilder(Lang.t(AppFiles.SHADOW_QUALITY_ABOUT[selected]));
        if (selected == 0) {
            about.append(' ').append(Lang.t(R.string.set_gfx_shadow_quality_preset, AppFiles.presetShadowSize(AppFiles.patchName(a))));
        }
        if (forced >= 0) {
            about.append(envText("B4S_SHADOW_SIZE", forced == 0 ? Lang.t(AppFiles.SHADOW_QUALITY_NAMES[0]) : forced + "²"));
        }
        if (!AppFiles.shadows(a)) about.append('\n').append(Lang.t(R.string.set_gfx_shadow_quality_shadows_off));
        final String title = Lang.t(R.string.set_gfx_shadow_quality_title);
        final LinearLayout row = row(title, Lang.t(AppFiles.SHADOW_QUALITY_NAMES[selected]), about.toString());
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, title, Lang.t(R.string.set_gfx_shadow_quality_sheet));
            for (int i = 0; i < AppFiles.SHADOW_QUALITY_NAMES.length; i++) {
                final int pick = i;
                s.option(Lang.t(AppFiles.SHADOW_QUALITY_NAMES[i]), Lang.t(AppFiles.SHADOW_QUALITY_ABOUT[i]), i == selected, () -> {
                    AppFiles.prefs(a).edit().putInt(AppFiles.SHADOW_QUALITY_KEY, pick).apply();
                    a.refresh();
                    refresh();
                    if (pick != selected) a.settingChangedNeedsRestart(title);
                });
            }
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        });
        return row;
    }

    /**
     * B4S, 2026-12-07 (agent CHEAT, docs/research/cheats.md): "Cheat", off by default. On, AppFiles.CHEAT_PATCH is laid over
     * the preset at the next start and the three cheats show under it, each its own switch (AppFiles.CHEAT_KEYS: the flag
     * it starts with); the in-game menu (Insert or L3+R3) switches them while playing. Each change applies at the next start.
     * B4S, 2026-12-09: BASARA and Sengoku Drive are a row with a sheet, Mati / Unlimited / Trigger (AppFiles.cheatMode).
     * B4S, 2026-12-11: Kebal (AppFiles.CHEAT_INVINCIBLE) is a switch, as 1 Hit Kill.
     */
    private void cheatRows() {
        group(Lang.t(R.string.set_adv_group_cheat));
        final boolean on = AppFiles.cheats(a);
        // B4S, 2026-12-07 (dev42): the cheats are always in the in-game menu (AppFiles.patchLayers); this switch picks the
        // ones that start on.
        final View row = toggle(Lang.t(R.string.set_adv_cheat_start_title), Lang.t(R.string.set_adv_cheat_start_about), "cheats", on);
        row.setOnClickListener(v -> {
            AppFiles.prefs(a).edit().putBoolean("cheats", !on).apply();
            a.refresh();
            refresh();
            a.settingChangedNeedsRestart(Lang.t(R.string.set_adv_group_cheat));
        });
        card.addView(row);
        if (!on) return;
        for (int k = 0; k < AppFiles.CHEAT_KEYS.length; k++) {
            final int which = k;
            final String key = "cheat_" + AppFiles.CHEAT_KEYS[k], name = Lang.t(AppFiles.CHEAT_NAMES[k]);
            final int mode = AppFiles.cheatMode(a, k);
            if (!AppFiles.CHEAT_HAS_MODES[k]) {
                final View cheat = toggle(name, Lang.t(AppFiles.CHEAT_ABOUT[k]), key, mode != AppFiles.CHEAT_OFF);
                cheat.setOnClickListener(v -> {
                    AppFiles.setCheatMode(a, which,
                            mode != AppFiles.CHEAT_OFF ? AppFiles.CHEAT_OFF : AppFiles.CHEAT_UNLIMITED);
                    a.refresh();
                    refresh();
                    a.settingChangedNeedsRestart(name);
                });
                card.addView(cheat);
                continue;
            }
            // B4S, 2026-12-09 (docs/research/cheats.md "Trigger"): BASARA and Sengoku Drive: Mati / Unlimited / Trigger.
            final LinearLayout cheat = row(name, Lang.t(AppFiles.CHEAT_MODES[mode]), Lang.t(AppFiles.CHEAT_ABOUT[k]));
            cheat.setOnClickListener(v -> {
                final Sheet s = new Sheet(a, name, Lang.t(R.string.set_adv_cheat_mode_sheet));
                for (int i = 0; i < AppFiles.CHEAT_MODES.length; i++) {
                    final int pick = i;
                    s.option(Lang.t(AppFiles.CHEAT_MODES[i]), Lang.t(AppFiles.CHEAT_MODE_ABOUT[which][i]), i == mode, () -> {
                        AppFiles.setCheatMode(a, which, pick);
                        a.refresh();
                        refresh();
                        if (pick != mode) a.settingChangedNeedsRestart(name);
                    });
                }
                s.action(Lang.t(R.string.common_close), null, false, false, null).show();
            });
            card.addView(cheat);
        }
    }

    /**
     * B4S, 2026-12-07 (agent SHADOW, docs/research/shadows-60fps-720p.md): "Batas FPS" 30 / 60.
     * B4S, 2026-12-09 (custom FPS lock, FpsLock, docs/research/fps-lock-2026-12-09.md): the presets 20, 25, 30, 40, 45, 50,
     * 60 and "Kustom…" (any whole number 15-60, a slider), saved in AppFiles.FPS_LOCK_KEY; under the row the phone's
     * refresh rates, what is even on them and a warning when the lock divides none. env.txt's B4S_FPS_LIMIT wins, and
     * its B4S_FRAME_CAP over everything (tests). Both editions (B4S Lite shares this section).
     */
    private View fpsLockChoice() {
        final int saved = AppFiles.fpsLockSaved(a);
        final int forced = AppFiles.fpsLimitFromEnv();
        final int lock = forced >= 0 ? forced : saved;
        final float[] rates = AppFiles.panelRates(a);
        // B4S, 2026-12-10 (agent FPSRATA, docs/research/fps-rata-2026-12-10.md): "Otomatis (maks 30 / 60)", B4S_FPS_AUTO's
        // ladder under the saved lock; env.txt's B4S_FPS_AUTO wins, the game's own 30 fps mode turns it off.
        final boolean autoSaved = AppFiles.fpsAutoSaved(a);
        final boolean auto = AppFiles.fpsAuto(a);
        final StringBuilder about = new StringBuilder(auto ? FpsLock.autoLine(rates, lock) : FpsLock.note(rates, lock));
        // B4S, 2026-12-10 (owner, docs/research/lowend-2026-12-10.md §11): on the weakest GPUs with a 120 Hz panel and the
        // lock at 30, a short hint at 24 (even at 120 Hz), and 24 in the sheet. Not with Otomatis, which steps to 24 itself.
        final float hint24 = auto ? 0f : FpsLock.hint24(rates, lock, AppFiles.prefs(a).getString("gpu_name", ""));
        if (hint24 > 0f) about.append('\n').append(Lang.t(R.string.set_perf_fps_hint24, Math.round(hint24)));
        if (AppFiles.gameFps30(a) && autoSaved) about.append('\n').append(Lang.t(R.string.set_perf_fps_auto_game30));
        else if (AppFiles.gameFps30(a) && lock != 30) about.append('\n').append(Lang.t(R.string.set_perf_fps_game30_on, lock));
        if (forced >= 0) about.append(envText("B4S_FPS_LIMIT", forced + " FPS"));
        final String envAuto = AppFiles.readEnvFile().get("B4S_FPS_AUTO");
        if (envAuto != null) about.append(envText("B4S_FPS_AUTO", envAuto));
        final String envCap = AppFiles.readEnvFile().get("B4S_FRAME_CAP");
        if (envCap != null) about.append('\n').append(Lang.t(R.string.set_perf_fps_env_cap, envCap));
        about.append('\n').append(Lang.t(R.string.set_perf_fps_ingame));
        final boolean preset = java.util.Arrays.binarySearch(FpsLock.PRESETS, saved) >= 0;
        final String title = Lang.t(R.string.set_perf_fps_title);
        final String value = autoSaved ? FpsLock.autoLabel(saved)
                : preset ? saved + " FPS" : Lang.t(R.string.set_perf_fps_value_custom, saved);
        final LinearLayout row = row(title, value, about.toString());
        row.setOnClickListener(v -> showFpsSheet());
        return row;
    }

    /** Batas FPS's choices (the row's sheet; Dasar's "…"): Otomatis, the presets with 24 where hinted, Kustom. */
    private void showFpsSheet() {
        final int saved = AppFiles.fpsLockSaved(a);
        final float[] rates = AppFiles.panelRates(a);
        final boolean autoSaved = AppFiles.fpsAutoSaved(a);
        final int forced = AppFiles.fpsLimitFromEnv();
        final float hint24 = AppFiles.fpsAuto(a) ? 0f : FpsLock.hint24(rates, forced >= 0 ? forced : saved,
                AppFiles.prefs(a).getString("gpu_name", ""));
        final boolean preset = java.util.Arrays.binarySearch(FpsLock.PRESETS, saved) >= 0;
        final String title = Lang.t(R.string.set_perf_fps_title);
        {
            final String hz = FpsLock.hzList(rates);
            final Sheet s = new Sheet(a, title, hz.isEmpty() ? Lang.t(R.string.set_perf_fps_sheet) : Lang.t(R.string.set_perf_fps_sheet_hz, hz));
            for (int ceiling : FpsLock.AUTO_CEILINGS) {
                final String steps = FpsLock.autoSteps(rates, ceiling);
                final String what = Lang.t(ceiling >= 60 ? R.string.set_perf_fps_auto_about_60 : R.string.set_perf_fps_auto_about_30)
                        + (steps.isEmpty() ? "" : " (" + steps + " FPS, " + Math.round(FpsLock.autoHome(rates, ceiling)) + " Hz)");
                s.option(Lang.t(R.string.set_perf_fps_auto_option, ceiling), what, autoSaved && saved == ceiling,
                        () -> saveFpsAuto(saved, autoSaved, ceiling));
            }
            for (int fps : FpsLock.PRESETS) {
                if (hint24 > 0f && fps == 25) {
                    s.option(Lang.t(R.string.set_perf_fps_24_suggested), FpsLock.presetAbout(rates, 24), false,
                            () -> saveFpsLock(saved, autoSaved, 24));
                }
                s.option(fps + " FPS", FpsLock.presetAbout(rates, fps), !autoSaved && fps == saved,
                        () -> saveFpsLock(saved, autoSaved, fps));
            }
            s.option(Lang.t(R.string.set_perf_fps_custom), preset || autoSaved ? Lang.t(R.string.set_perf_fps_custom_about)
                    : Lang.t(R.string.set_perf_fps_custom_now, saved), !preset && !autoSaved, () -> customFpsLock(saved, autoSaved, rates));
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        }
    }

    /** "Kustom…": a slider from FpsLock.MIN to MAX with − / +, the note for the value under it as it moves. */
    private void customFpsLock(int saved, boolean autoSaved, float[] rates) {
        final int[] value = {saved};
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        final TextView shown = Ui.text(a, saved + " FPS", 15, Ui.ACCENT_PRESSED);
        shown.setTypeface(Ui.BOLD);
        box.addView(shown);
        final TextView line = Ui.text(a, FpsLock.lockLine(rates, saved), 12, Ui.SECONDARY);
        box.addView(Ui.slider(a, FpsLock.MIN, FpsLock.MAX, 1, saved, now -> {
            value[0] = now;
            shown.setText(now + " FPS");
            line.setText(FpsLock.lockLine(rates, now));
        }, done -> {
            value[0] = done;
            shown.setText(done + " FPS");
            line.setText(FpsLock.lockLine(rates, done));
        }), Ui.matchWidth(a.dp(6)));
        box.addView(line, Ui.matchWidth(a.dp(4)));
        new Sheet(a, Lang.t(R.string.set_perf_fps_custom_title), Lang.t(R.string.set_perf_fps_custom_sheet, FpsLock.MIN, FpsLock.MAX))
                .view(box)
                .action(Lang.t(R.string.common_save), null, true, false, () -> saveFpsLock(saved, autoSaved, value[0]))
                .action(Lang.t(R.string.common_cancel), null, false, false, null).show();
    }

    /**
     * The thermal governor's line, with its steps from the lock in force on this screen ("layar 120 Hz: 60 → 40 → 30 → 24 →
     * 20 FPS") when the refresh is known.
     */
    private String governorAbout() {
        final float[] rates = AppFiles.panelRates(a);
        final int cap = AppFiles.frameCap(a);
        // B4S, 2026-12-10 (agent FPSRATA): with Otomatis the panel runs at its ladder's mode (120 Hz: 30 -> 24 -> 20).
        float hz = AppFiles.fpsAuto(a) ? FpsLock.autoHome(rates, cap) : FpsLock.panelMode(rates, cap);
        if (hz <= 0f) hz = AppFiles.panelRateNow(a);
        if (hz <= 0f) return Lang.t(R.string.set_perf_thermal_about);
        final StringBuilder s = new StringBuilder();
        final java.util.List<Integer> steps = FpsLock.governorSteps(hz, cap, FpsLock.GOVERNOR_FLOOR);
        for (int i = 0; i < steps.size(); i++) s.append(i > 0 ? " → " : "").append(steps.get(i));
        return Lang.t(R.string.set_perf_thermal_about_steps, Math.round(hz), s);
    }

    private void saveFpsLock(int before, boolean beforeAuto, int fps) {
        AppFiles.setFpsLock(a, fps);
        a.refresh();
        refresh();
        if (FpsLock.clamp(fps) != before || beforeAuto) a.settingChangedNeedsRestart(Lang.t(R.string.set_perf_fps_title));
    }

    /** B4S, 2026-12-10 (agent FPSRATA): "Otomatis (maks `ceiling`)" saved (AppFiles.setFpsAuto). */
    private void saveFpsAuto(int before, boolean beforeAuto, int ceiling) {
        AppFiles.setFpsAuto(a, ceiling);
        a.refresh();
        refresh();
        if (!beforeAuto || before != ceiling) a.settingChangedNeedsRestart(Lang.t(R.string.set_perf_fps_title));
    }

    /**
     * B4S, 2026-12-07 (docs/research/mali-texture-memory.md): "Kualitas tekstur" Otomatis / Rendah / Penuh
     * (B4S_TEX_MEM auto / low / full, AppFiles.TEX_MEM_*). env.txt's B4S_TEX_MEM wins, and the row says so.
     */
    private View texMemChoice() {
        final int selected = AppFiles.texMemChoice(a);
        final int forced = AppFiles.texMemFromEnv();
        final String about = Lang.t(AppFiles.TEX_MEM_ABOUT[selected])
                + (forced >= 0 ? envText("B4S_TEX_MEM", Lang.t(AppFiles.TEX_MEM_NAMES[forced])) : "");
        final String title = Lang.t(R.string.set_gfx_tex_mem_title);
        final LinearLayout row = row(title, Lang.t(AppFiles.TEX_MEM_NAMES[selected]), about);
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, title, Lang.t(R.string.set_gfx_tex_mem_sheet));
            for (int i = 0; i < AppFiles.TEX_MEM_NAMES.length; i++) {
                final int pick = i;
                s.option(Lang.t(AppFiles.TEX_MEM_NAMES[i]), Lang.t(AppFiles.TEX_MEM_ABOUT[i]), i == selected, () -> {
                    AppFiles.prefs(a).edit().putInt("tex_mem", pick).apply();
                    a.refresh();
                    refresh();
                    if (pick != selected) a.settingChangedNeedsRestart(title);
                });
            }
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        });
        return row;
    }

    private View driverChoice() {
        final List<String> values = new ArrayList<>(), names = new ArrayList<>();
        values.add(AppFiles.DRIVER_AUTO);
        names.add(Lang.t(R.string.set_drv_choice_auto));
        values.add(AppFiles.DRIVER_BUNDLED);
        names.add(Lang.t(R.string.set_drv_choice_bundled));
        final List<DriverManager.Installed> installed = AppFiles.hasFileAccess() ? DriverManager.list() : new ArrayList<>();
        for (DriverManager.Installed d : installed) {
            values.add(d.value);
            names.add(d.label());
        }
        values.add(AppFiles.DRIVER_SYSTEM);
        final int[] vk = DeviceInfo.systemVulkan(a);
        final boolean systemOk = DeviceInfo.systemVulkanUsable(a);
        // B4S, 2026-12-08: a Mali's own driver has no BC textures (the game's are BC): it crashes on the first frames.
        final boolean mali = DeviceInfo.isMali(AppFiles.prefs(a).getString("gpu_name", ""));
        names.add(Lang.t(!systemOk ? R.string.set_drv_choice_system_old : mali ? R.string.set_drv_choice_system_mali
                : R.string.set_drv_choice_system, vk[0], vk[1]));
        final String current = AppFiles.driverChoice(a);
        final int at = values.indexOf(current);
        // What "Otomatis" comes to here (the GPU's name from the launcher's query).
        final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
        final boolean bundledUsed = AppFiles.DRIVER_BUNDLED.equals(AppFiles.effectiveDriver(a));
        final String used = AppFiles.DRIVER_AUTO.equals(current)
                ? (gpu.isEmpty() ? Lang.t(bundledUsed ? R.string.set_drv_used_bundled : R.string.set_drv_used_system)
                        : Lang.t(bundledUsed ? R.string.set_drv_used_bundled_gpu : R.string.set_drv_used_system_gpu, gpu))
                : at < 0 ? Lang.t(R.string.set_drv_missing) : null;
        final String title = Lang.t(R.string.nav_section_driver);
        final LinearLayout row = row(title, at >= 0 ? names.get(at) : current, used);
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, title, Lang.t(R.string.set_drv_sheet, AppFiles.customDriverDir()));
            for (int i = 0; i < names.size(); i++) {
                final int pick = i;
                s.option(names.get(i), i == at, () -> {
                    if (AppFiles.DRIVER_SYSTEM.equals(values.get(pick)) && !systemOk) {
                        new Sheet(a, Lang.t(R.string.set_drv_system_unusable_title), Lang.t(R.string.set_drv_system_unusable, vk[0], vk[1]))
                                .action(Lang.t(R.string.set_drv_use_anyway), null, false, true, () -> pickDriver(values.get(pick)))
                                .action(Lang.t(R.string.common_cancel), null, true, false, null).show();
                        return;
                    }
                    pickDriver(values.get(pick));
                });
            }
            s.action(Lang.t(R.string.set_drv_download), Lang.t(R.string.set_drv_download_about,
                    DriverManager.REPO_URL.replace("https://github.com/", "")), false, false, this::showDownloads);
            s.action(Lang.t(R.string.set_drv_import), Lang.t(R.string.set_drv_import_about), false, false, a::pickDriverZip);
            if (!installed.isEmpty()) s.action(Lang.t(R.string.set_drv_delete), null, false, true, () -> deleteDrivers(installed));
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        });
        return row;
    }

    /** The driver in use, large, with its tags (Dipakai; Disarankan and the table's status when it is the recommended one). */
    private void driverHero(String name, boolean recommended, Recommendation.Driver entry) {
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(a.dp(14), a.dp(12), a.dp(14), a.dp(13));
        box.setBackground(Ui.panel(a, Ui.RADIUS_CARD));
        final LinearLayout tags = new LinearLayout(a);
        tags.addView(tag(Lang.t(R.string.set_drv_page_in_use), 0));
        if (recommended) {
            tags.addView(tag(Lang.t(R.string.set_drv_page_recommended), 1));
            if (entry != null) tags.addView(tag(Recommendation.statusName(entry.status), statusTone(entry.status)));
        }
        box.addView(tags);
        final TextView n = Ui.display(a, name, 19, Ui.TEXT);
        box.addView(n, Ui.matchWidth(a.dp(6)));
        final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
        final int[] vk = DeviceInfo.systemVulkan(a);
        box.addView(Ui.text(a, (gpu.isEmpty() ? Lang.t(R.string.set_drv_gpu_unknown) : gpu) + " · Vulkan " + vk[0] + "." + vk[1], 12, Ui.MUTED),
                Ui.matchWidth(a.dp(2)));
        if (entry != null && entry.note != null) box.addView(Ui.text(a, entry.note, 12, Ui.SECONDARY), Ui.matchWidth(a.dp(4)));
        card.addView(box, cardParams());
    }

    /**
     * One driver the table names: its name, its status as a tag, the note, and one action: Pakai (installed), Unduh (a
     * download), Impor .zip (no download), Pakai Otomatis / the phone's driver; none for one that won't work here.
     */
    private void driverEntry(Recommendation.Driver d, boolean first) {
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(a.dp(14), a.dp(11), a.dp(12), a.dp(12));
        box.setBackground(Ui.panel(a, Ui.RADIUS_CARD));
        final LinearLayout head = new LinearLayout(a);
        head.setGravity(Gravity.CENTER_VERTICAL);
        final TextView n = first ? Ui.display(a, d.name, 17, Ui.TEXT) : Ui.text(a, d.name, 14, Ui.TEXT);
        if (!first) n.setTypeface(Ui.MEDIUM);
        final LinearLayout.LayoutParams np = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        np.rightMargin = a.dp(8);
        head.addView(n, np);
        head.addView(tag(Recommendation.statusName(d.status), statusTone(d.status)));
        box.addView(head);
        if (d.note != null) box.addView(Ui.text(a, d.note, 12, Ui.SECONDARY), Ui.matchWidth(a.dp(4)));
        final View action = driverAction(d);
        if (action != null) {
            final LinearLayout.LayoutParams ap = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT);
            ap.topMargin = a.dp(9);
            box.addView(action, ap);
        }
        if (d.status == Recommendation.CANNOT || d.status == Recommendation.NOT_ADVISED) box.setAlpha(0.7f);
        card.addView(box, cardParams());
    }

    private View driverAction(Recommendation.Driver d) {
        if (d.status == Recommendation.CANNOT) return null;
        final boolean primary = d.status == Recommendation.TESTED;
        switch (d.kind) {
            case Recommendation.Driver.AUTO:
                return AppFiles.DRIVER_AUTO.equals(AppFiles.driverChoice(a)) ? null
                        : Ui.chip(a, Lang.t(R.string.set_drv_page_auto), primary, v -> pickDriver(AppFiles.DRIVER_AUTO));
            case Recommendation.Driver.SYSTEM:
                return AppFiles.DRIVER_SYSTEM.equals(AppFiles.driverChoice(a)) || d.status == Recommendation.NOT_ADVISED ? null
                        : Ui.chip(a, Lang.t(R.string.set_drv_page_use), false, v -> pickDriver(AppFiles.DRIVER_SYSTEM));
            default:
                final DriverManager.Installed have = d.installed();
                if (have != null) {
                    return have.value.equals(AppFiles.effectiveDriver(a)) ? null
                            : Ui.chip(a, Lang.t(R.string.set_drv_page_use), primary, v -> pickDriver(have.value));
                }
                if (d.status == Recommendation.NOT_ADVISED) return null;
                if (d.remote != null) return Ui.chip(a, Lang.t(R.string.set_drv_page_download), primary, v -> download(d.remote));
                return Ui.chip(a, Lang.t(R.string.set_drv_page_import), primary, v -> a.pickDriverZip());
        }
    }

    /** 0 gold edge, 1 the accent filled, 2 green, 3 amber, 4 red. */
    private static int statusTone(int status) {
        switch (status) {
            case Recommendation.TESTED:
                return 2;
            case Recommendation.FALLBACK:
                return 3;
            case Recommendation.NOT_ADVISED:
            case Recommendation.CANNOT:
                return 4;
            default:
                return 0;
        }
    }

    private TextView tag(String label, int tone) {
        final int fill = tone == 1 ? Ui.ACCENT : 0;
        final int edge = tone == 1 ? Ui.GOLD : tone == 2 ? Ui.SUCCESS : tone == 3 ? Ui.PENDING : tone == 4 ? Ui.DANGER_TEXT : Ui.GOLD;
        final int color = tone == 1 ? Ui.ON_ACCENT : tone == 2 ? Ui.SUCCESS : tone == 3 ? Ui.PENDING : tone == 4 ? Ui.DANGER_TEXT : Ui.GOLD2;
        final TextView t = Ui.tag(a, label, fill, edge, color);
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        p.rightMargin = a.dp(5);
        t.setLayoutParams(p);
        return t;
    }

    private void pickDriver(String value) {
        AppFiles.prefs(a).edit().putString("driver", value).apply();
        refresh();
        a.settingChangedNeedsRestart(Lang.t(R.string.nav_section_driver));
    }

    private void deleteDrivers(List<DriverManager.Installed> installed) {
        final Sheet s = new Sheet(a, Lang.t(R.string.set_drv_delete_title), Lang.t(R.string.set_drv_delete_sheet, AppFiles.customDriverDir()));
        for (DriverManager.Installed d : installed) {
            s.option(d.label(), false, () -> new Sheet(a, Lang.t(R.string.set_drv_delete_confirm), d.label())
                    .action(Lang.t(R.string.common_delete), null, false, true, () -> {
                        DriverManager.delete(d);
                        if (d.value.equals(AppFiles.driverChoice(a))) {
                            AppFiles.prefs(a).edit().putString("driver", AppFiles.DRIVER_AUTO).apply();
                        }
                        refresh();
                    })
                    .action(Lang.t(R.string.common_cancel), null, false, false, null).show());
        }
        s.action(Lang.t(R.string.common_close), null, false, false, null).show();
    }

    /**
     * B4S, 2026-12-07: on a Mali, the PanVK builds that worked on the testers' phones (DriverManager.recommended) instead
     * of the Turnip list, which is for Adreno only.
     */
    private void showMaliDownloads(String gpu) {
        final java.util.List<DriverManager.Remote> list = DriverManager.recommended(gpu);
        final int model = DeviceInfo.maliModel(gpu);
        final Sheet s = new Sheet(a, Lang.t(R.string.set_drv_mali_title, gpu), Lang.t(R.string.set_drv_mali_about));
        for (DriverManager.Remote r : list) {
            s.option(r.file + "\n" + r.release, false, () -> download(r));
        }
        if (model > 0 && model < 600) {
            s.paragraph(Lang.t(R.string.set_drv_mali_faux));
        }
        if (DeviceInfo.bifrostMali(gpu)) s.paragraph(Lang.t(R.string.set_drv_mali_bifrost));
        if (list.isEmpty() && (model <= 0 || model >= 600)) s.paragraph(Lang.t(R.string.set_drv_mali_none));
        s.action(Lang.t(R.string.common_close), null, false, false, null).show();
    }

    /**
     * The downloads the testers' logs back for this GPU (DriverManager.recommended: Recommendation's table), a tap
     * downloads one. B4S, 2026-12-11 (owner): no longer every release of whitebelyash/AdrenoToolsDrivers from GitHub's API
     * (60 calls an hour without an account; ~60 zips from 45 releases, most without a tester's log); Mainline Turnip v32
     * is in the table's rows where it ran, and the about text points to the repo page and Impor driver for the others.
     */
    private void showDownloads() {
        final String gpu = AppFiles.prefs(a).getString("gpu_name", null);
        if (DeviceInfo.isMali(gpu)) {
            showMaliDownloads(gpu);
            return;
        }
        final Sheet s = new Sheet(a, Lang.t(R.string.set_drv_list_title), Lang.t(R.string.set_drv_list_about,
                DriverManager.REPO_URL, Lang.t(R.string.set_drv_import)));
        // B4S, 2026-12-08: Adreno 8xx gets the Turnip Gen8 builds first (DriverManager.recommended).
        final List<DriverManager.Remote> list = DriverManager.recommended(gpu);
        for (DriverManager.Remote r : list) {
            s.option(r.file + "\n" + r.release + " · " + r.date + " · "
                    + String.format(java.util.Locale.ROOT, "%.1f MB", r.size / 1e6), false, () -> download(r));
        }
        if (list.isEmpty()) s.paragraph(Lang.t(R.string.set_drv_list_none));
        s.action(Lang.t(R.string.common_close), null, false, false, null).show();
    }

    /** B4S, 2026-12-09: "Unduh driver" from elsewhere (B4S Lite's tips card on Beranda: LauncherActivity.openDriverDownloads). */
    void showDriverDownloads() {
        showDownloads();
    }

    /** B4S, 2026-12-08: the first recommended driver for this GPU (crash notice after a device lost), as a tap on it. */
    void downloadRecommended(DriverManager.Remote r) {
        download(r);
    }

    private void download(DriverManager.Remote r) {
        final android.widget.ProgressBar bar = a.progressBar();
        final TextView label = Ui.text(a, Lang.t(R.string.set_drv_starting), 13, Ui.SECONDARY);
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(bar, Ui.matchWidth(0));
        box.addView(label, Ui.matchWidth(a.dp(6)));
        final java.util.concurrent.atomic.AtomicBoolean cancel = new java.util.concurrent.atomic.AtomicBoolean();
        final Sheet sheet = new Sheet(a, Lang.t(R.string.set_drv_downloading), r.file).view(box).cancelable(false);
        sheet.actionStay(Lang.t(R.string.common_cancel), true, b -> {
            cancel.set(true);
            b.setText(Lang.t(R.string.common_stopping));
        });
        sheet.show();
        new Thread(() -> {
            String error = null;
            DriverManager.Installed done = null;
            final File zip = new File(a.getCacheDir(), "driver-download.zip");
            try {
                DriverManager.download(r, zip, (got, total) -> a.runOnUiThread(() -> {
                    bar.setIndeterminate(total <= 0);
                    if (total > 0) bar.setProgress((int) (got * 1000 / total));
                    label.setText(Lang.t(R.string.set_drv_progress, got / 1e6, Math.max(total, got) / 1e6));
                }), cancel);
                done = DriverManager.install(zip, r.file, "unduhan " + r.tag); // source.txt: data, one fixed form
            } catch (java.io.IOException e) {
                error = e.getMessage();
            } finally {
                //noinspection ResultOfMethodCallIgnored
                zip.delete();
            }
            finish(sheet, done, cancel.get() ? null : error);
        }, "b4s:driver-download").start();
    }

    /** A zip from the system file picker (LauncherActivity), checked and installed like a download. */
    void importZip(android.net.Uri uri) {
        final android.widget.ProgressBar bar = a.progressBar();
        bar.setIndeterminate(true);
        final Sheet sheet = new Sheet(a, Lang.t(R.string.set_drv_import_title), Lang.t(R.string.set_drv_checking)).view(bar)
                .cancelable(false);
        sheet.show();
        new Thread(() -> {
            String error = null, name = "driver.zip";
            DriverManager.Installed done = null;
            final File zip = new File(a.getCacheDir(), "driver-import.zip");
            try (android.database.Cursor c = a.getContentResolver().query(uri,
                    new String[] {android.provider.OpenableColumns.DISPLAY_NAME}, null, null, null)) {
                if (c != null && c.moveToFirst() && c.getString(0) != null) name = c.getString(0);
            } catch (RuntimeException ignored) {
                // the default name
            }
            try (java.io.InputStream in = a.getContentResolver().openInputStream(uri);
                 java.io.OutputStream o = new java.io.FileOutputStream(zip)) {
                if (in == null) throw new java.io.IOException(Lang.t(R.string.set_err_cannot_open));
                final byte[] buf = new byte[1 << 16];
                long total = 0;
                for (int k; (k = in.read(buf)) > 0; ) {
                    o.write(buf, 0, k);
                    if ((total += k) > (64L << 20)) throw new java.io.IOException(Lang.t(R.string.set_drv_too_big));
                }
            } catch (java.io.IOException | RuntimeException e) {
                error = Lang.t(R.string.set_file_unreadable, e.getMessage());
            }
            if (error == null) {
                try {
                    done = DriverManager.install(zip, name, "impor"); // source.txt: data, one fixed form
                } catch (java.io.IOException e) {
                    error = e.getMessage();
                }
            }
            //noinspection ResultOfMethodCallIgnored
            zip.delete();
            finish(sheet, done, error);
        }, "b4s:driver-import").start();
    }

    /** After a download or an import: say how it went, and offer to use the new driver. */
    private void finish(Sheet sheet, DriverManager.Installed done, String error) {
        a.runOnUiThread(() -> {
            sheet.dismiss();
            refresh();
            if (done != null) {
                new Sheet(a, Lang.t(R.string.set_drv_installed), done.label() + (done.vendor.isEmpty() ? "" : " · " + done.vendor))
                        .paragraph(Lang.t(R.string.set_drv_page_first_session)) // B4S, 2026-12-10 (dev14)
                        .action(Lang.t(R.string.set_drv_use_this), null, true, false, () -> pickDriver(done.value))
                        .action(Lang.t(R.string.common_later), null, false, false, null).show();
            } else if (error != null) {
                new Sheet(a, Lang.t(R.string.set_drv_failed), error).action(Lang.t(R.string.common_ok), null, true, false, null).show();
            }
        });
    }

    /**
     * B4S FRAMEGEN (FrameGenSetting, docs/research/frame-generation.md): the switch, with what it does, that it
     * needs the player's own Lossless.dll and whether this GPU is strong enough. Turned on without the dll it
     * asks for the dll first.
     */
    private View frameGenToggle() {
        final boolean on = FrameGenSetting.on(a);
        final boolean have = FrameGenSetting.dll(a).isFile();
        final String hint = FrameGenSetting.gpuHint(AppFiles.prefs(a).getString("gpu_name", ""));
        final String about = Lang.t(R.string.set_gfx_framegen_about)
                + (hint.isEmpty() ? "" : "\n" + hint)
                + (on && !have ? "\n" + Lang.t(R.string.set_gfx_framegen_no_dll) : "")
                + (FrameGenSetting.libraryPresent(a) ? "" : "\n" + Lang.t(R.string.set_gfx_framegen_no_library));
        final View row = toggle(Lang.t(R.string.set_gfx_framegen_title), about, "framegen", on);
        row.setOnClickListener(v -> {
            if (!on && FrameGenSetting.blockedGpu(AppFiles.prefs(a).getString("gpu_name", ""))) {
                new Sheet(a, Lang.t(R.string.set_gfx_framegen_unavailable), hint)
                        .action(Lang.t(R.string.common_close), null, false, false, null).show();
                return;
            }
            if (!on && !have) {
                new Sheet(a, Lang.t(R.string.set_gfx_framegen_need_dll_title), Lang.t(R.string.set_gfx_framegen_need_dll))
                        .action(Lang.t(R.string.set_gfx_framegen_import), null, true, false, () -> {
                            AppFiles.prefs(a).edit().putBoolean("framegen", true).apply();
                            refresh();
                            a.pickFramegenDll();
                        })
                        .action(Lang.t(R.string.common_cancel), null, false, false, null).show();
                return;
            }
            AppFiles.prefs(a).edit().putBoolean("framegen", !on).apply();
            a.refresh();
            refresh();
            a.settingChangedNeedsRestart(Lang.t(R.string.set_gfx_group_framegen));
        });
        return row;
    }

    /** "Impor Lossless.dll": the picker, or (when one is there) a choice to replace or remove it. */
    private void frameGenDll() {
        if (!FrameGenSetting.dll(a).isFile()) {
            a.pickFramegenDll();
            return;
        }
        new Sheet(a, "Lossless.dll", FrameGenSetting.status(a))
                .action(Lang.t(R.string.set_gfx_framegen_replace), null, true, false, a::pickFramegenDll)
                .action(Lang.t(R.string.common_delete), Lang.t(R.string.set_gfx_framegen_delete_about), false, true, () -> {
                    FrameGenSetting.delete(a);
                    refresh();
                })
                .action(Lang.t(R.string.common_close), null, false, false, null).show();
    }

    /** A Lossless.dll from the system file picker (LauncherActivity): copied, checked, kept when it is the right one. */
    void importFramegenDll(android.net.Uri uri) {
        final android.widget.ProgressBar bar = a.progressBar();
        bar.setIndeterminate(true);
        final Sheet sheet = new Sheet(a, Lang.t(R.string.set_gfx_framegen_import), Lang.t(R.string.set_gfx_framegen_copying)).view(bar)
                .cancelable(false);
        sheet.show();
        new Thread(() -> {
            final FrameGenSetting.Check r = FrameGenSetting.importDll(a, uri);
            a.runOnUiThread(() -> {
                sheet.dismiss();
                refresh();
                if (r.problem != null) {
                    new Sheet(a, Lang.t(R.string.set_gfx_framegen_rejected), r.problem)
                            .action(Lang.t(R.string.common_ok), null, true, false, null).show();
                    return;
                }
                new Sheet(a, Lang.t(R.string.set_gfx_framegen_installed), String.format(java.util.Locale.ROOT, "%.1f MB, %s.\nSHA-256 %s",
                        r.size / 1e6, r.sets, r.sha256))
                        .paragraph(Lang.t(FrameGenSetting.on(a) ? R.string.set_gfx_framegen_on_next : R.string.set_gfx_framegen_turn_on))
                        .action(Lang.t(R.string.common_ok), null, true, false, () -> {
                            if (FrameGenSetting.on(a)) a.settingChangedNeedsRestart(Lang.t(R.string.set_gfx_group_framegen));
                        }).show();
            });
        }, "b4s:framegen-import").start();
    }

    private View toggle(String title, String about, String key, boolean on) {
        final LinearLayout row = cardRow();
        final LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        final TextView t = Ui.text(a, title, 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        words.addView(t);
        if (about != null) words.addView(Ui.text(a, about, 12, Ui.SECONDARY), Ui.matchWidth(a.dp(2)));
        final LinearLayout.LayoutParams wp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        wp.rightMargin = a.dp(12);
        row.addView(words, wp);
        row.addView(Ui.toggle(a, on));
        row.setOnClickListener(v -> {
            AppFiles.prefs(a).edit().putBoolean(key, !on).apply();
            a.refresh();
            refresh();
        });
        return row;
    }

    /** A setting with a value: its name, the value in the accent under it, what it does; "›": a tap opens a sheet. */
    private LinearLayout row(String title, String value, String about) {
        final LinearLayout row = cardRow();
        final LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        final TextView t = Ui.text(a, title, 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        words.addView(t);
        final TextView v = Ui.text(a, value, 12.5f, Ui.ACCENT_PRESSED);
        v.setTypeface(Ui.BOLD);
        words.addView(v, Ui.matchWidth(a.dp(1)));
        if (about != null) words.addView(Ui.text(a, about, 12, Ui.SECONDARY), Ui.matchWidth(a.dp(2)));
        row.addView(words, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        row.addView(chevron());
        return row;
    }

    /**
     * An action as a row of its own (B4S, 2026-12-06: before, a full-width button with a line under it): its name,
     * in the accent for the main one and red for a removal, what it does under it, and "›".
     */
    private View button(String label, String about, int style, Runnable run) {
        final LinearLayout row = cardRow();
        final LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        final TextView t = Ui.text(a, label, 14, style == Ui.PRIMARY ? Ui.ACCENT_PRESSED : style == Ui.DANGER ? Ui.DANGER_TEXT : Ui.TEXT);
        t.setTypeface(style == Ui.PRIMARY ? Ui.BOLD : Ui.MEDIUM);
        words.addView(t);
        if (about != null) words.addView(Ui.text(a, about, 12, Ui.SECONDARY), Ui.matchWidth(a.dp(2)));
        row.addView(words, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        row.addView(chevron());
        row.setOnClickListener(v -> run.run());
        return row;
    }

    /**
     * A row's panel: B4S, 2026-12-10 (dev14, direction B): the lacquer fill, no outline (§10.8), lighter with the gold ring
     * while a gamepad's focus is on it; a gap under it.
     */
    private LinearLayout cardRow() {
        final LinearLayout row = new LinearLayout(a);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(a.dp(14), a.dp(11), a.dp(14), a.dp(11));
        row.setMinimumHeight(a.dp(56));
        row.setBackground(Ui.panelTouch(a, Ui.RADIUS_CARD));
        row.setClickable(true);
        row.setFocusable(true);
        row.setLayoutParams(cardParams());
        return row;
    }

    private LinearLayout.LayoutParams cardParams() {
        final LinearLayout.LayoutParams p = Ui.matchWidth(0);
        p.bottomMargin = a.dp(8);
        return p;
    }

    private TextView chevron() {
        final TextView v = Ui.text(a, "›", 20, Ui.MUTED);
        v.setPadding(a.dp(12), 0, 0, a.dp(2));
        return v;
    }

    /** A heading over a group of rows in one section. */
    private void group(String title) {
        final TextView caption = Ui.caption(a, title);
        caption.setPadding(a.dp(4), card.getChildCount() > 0 ? a.dp(10) : a.dp(2), 0, a.dp(6));
        card.addView(caption);
    }

    /** Small dim text under the rows (paths, what the phone has), selectable. */
    private void note(String text) {
        final TextView v = Ui.text(a, text, 11.5f, Ui.MUTED);
        v.setTextIsSelectable(true);
        v.setPadding(a.dp(4), a.dp(4), a.dp(4), 0);
        card.addView(v, Ui.matchWidth(0));
    }

    /** A line env.txt sets that wins over this section's settings, in amber. */
    private void envNote(String text) {
        final TextView v = Ui.text(a, text, 12, Ui.PENDING);
        v.setBackground(Ui.box(a, Ui.PENDING_BG, 0, Ui.RADIUS_CONTROL));
        v.setPadding(a.dp(12), a.dp(8), a.dp(12), a.dp(8));
        card.addView(v, cardParams());
    }

    /** "\nenv.txt (KEY) memakai VALUE." when env.txt sets KEY (it wins over the saved choice), else "". */
    private static String envLine(String key, String value) {
        return AppFiles.readEnvFile().containsKey(key) ? envText(key, value) : "";
    }

    /** "\nenv.txt (KEY) memakai VALUE." (set_env_line), for a value env.txt is known to set. */
    private static String envText(String key, String value) {
        return "\n" + Lang.t(R.string.set_env_line, key, value);
    }

    /** env.txt in a plain editor: what the developer asks a tester to add, without a PC. */
    private void editEnv() {
        if (!AppFiles.hasFileAccess()) {
            Toast.makeText(a, Lang.t(R.string.set_adv_env_no_access), Toast.LENGTH_LONG).show();
            return;
        }
        final String text = AppFiles.readText(AppFiles.envFile());
        final EditText edit = new EditText(a);
        edit.setText(text != null ? text : "");
        edit.setTextColor(Ui.TEXT);
        edit.setHintTextColor(Ui.MUTED);
        edit.setHint(Lang.t(R.string.set_adv_env_hint));
        edit.setTypeface(Typeface.MONOSPACE);
        edit.setTextSize(13);
        edit.setMinLines(5);
        edit.setGravity(Gravity.TOP);
        edit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        edit.setBackground(Ui.box(a, Ui.RAISED, Ui.BORDER, Ui.RADIUS_CONTROL));
        edit.setPadding(a.dp(10), a.dp(8), a.dp(10), a.dp(8));
        new Sheet(a, Lang.t(R.string.set_adv_env_sheet_title), Lang.t(R.string.set_adv_env_sheet))
                .view(edit)
                .note(AppFiles.envFile().getPath())
                .action(Lang.t(R.string.common_save), null, true, false, () -> {
                    try {
                        final File dir = AppFiles.dataDir();
                        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
                        AppFiles.writeText(AppFiles.envFile(), edit.getText().toString());
                        Toast.makeText(a, Lang.t(R.string.set_adv_env_saved), Toast.LENGTH_SHORT).show();
                    } catch (IOException e) {
                        Toast.makeText(a, Lang.t(R.string.set_adv_env_save_failed, e.getMessage()), Toast.LENGTH_LONG).show();
                    }
                })
                .action(Lang.t(R.string.common_cancel), null, false, false, null)
                .show();
    }

    /**
     * B4S, 2026-12-09: B4S Lite's "Setelan disarankan" under its preset: what LiteEdition suggests for this GPU; a tap shows
     * it and applies it (the same sheet as Beranda's tips card). None while the GPU is not known or has no suggestion.
     */
    private void liteSuggestionRow() {
        final String line = LiteEdition.suggestionLine(a);
        if (line == null) return;
        final boolean applied = LiteEdition.suggestionApplied(a);
        final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
        card.addView(button(Lang.t(R.string.set_gfx_lite_suggest_title), Lang.t(applied ? R.string.set_gfx_lite_suggest_about_applied
                : R.string.set_gfx_lite_suggest_about, gpu, line), applied ? Ui.PLAIN : Ui.PRIMARY, LiteEdition.suggestionSheet(a)));
    }
}
