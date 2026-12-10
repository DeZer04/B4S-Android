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
            default:
                graphicsRows();
        }
    }

    private void graphicsRows() {
        group("Preset");
        card.addView(presetChoice());
        // B4S, 2026-12-09: B4S Lite's suggested settings for this GPU (LiteEdition; Beranda has them in its tips card).
        if (BuildConfig.LITE) liteSuggestionRow();
        if (AppFiles.presetChoice(a) == AppFiles.PRESET_CUSTOM) {
            card.addView(choice("Resolusi game", "Patch resolusi game untuk preset Kustom; makin kecil makin ringan.",
                    Lang.texts(AppFiles.PATCH_NAMES), "patch", AppFiles.patchChoice(a)));
        }
        // B4S, 2026-12-07 (agent SHADOW, docs/research/shadows-60fps-720p.md): AppFiles.NO_SHADOW_PATCH over any preset.
        card.addView(shadowsToggle());
        card.addView(shadowQualityChoice()); // B4S, 2026-12-09 (agent SHADOWRES): AppFiles.shadowPatch over any preset
        card.addView(wideToggle());
        // B4S, 2026-12-10 (owner, plan 1.2 Q4): the wide frame's height, only while Layar lebar is switched on.
        if (AppFiles.wideOn(a)) card.addView(wideTierChoice());
        // B4S, 2026-12-09 (docs/research/lite-edition-2026-12-09.md): AppFiles.LITE_HUD_PATCH's flag at the start.
        card.addView(toggle("HUD minimal", Lang.t(AppFiles.LITE_HUD_ABOUT)
                + "\nBisa diubah langsung saat main: tombol ≡ MENU (atau L3+R3) › Umum.", AppFiles.LITE_HUD_KEY, AppFiles.liteHud(a)));
        group("Gambar");
        if (BuildConfig.LITE) { // B4S, 2026-12-09: B4S Lite lists no 1080p and no screen-sized surface (LiteEdition.displaySheet)
            final String about = "Ukuran gambar yang dikirim ke layar."
                    + envLine("B4S_DISPLAY", Lang.t(AppFiles.DISPLAY_NAMES[AppFiles.display(a)]));
            final LinearLayout display = row("Resolusi layar", Lang.t(AppFiles.DISPLAY_NAMES[AppFiles.displayChoice(a)]), about);
            display.setOnClickListener(LiteEdition.displaySheet(a, about));
            card.addView(display);
        } else {
            card.addView(choice("Resolusi layar", "Ukuran gambar yang dikirim ke layar." + envLine("B4S_DISPLAY",
                    Lang.t(AppFiles.DISPLAY_NAMES[AppFiles.display(a)]))
                    // B4S, 2026-12-10 (agent RES2K): 2K presents at the game's size (AppFiles.surfaceFollowsGame)
                    + (AppFiles.surfaceFollowsGame(a) ? "\nPreset 2K selalu memakai ukuran game; pilihan ini dipakai lagi di "
                            + "preset lain." : ""), Lang.texts(AppFiles.DISPLAY_NAMES), "display", AppFiles.displayChoice(a)));
        }
        // B4S, 2026-12-09 (docs/research/fit-stretch-2026-12-09.md): Pas or Regang penuh, both editions.
        card.addView(fitChoice());
        // B4S, 2026-12-06: Snapdragon GSR 1 as the last step (B4S_UPSCALE=gsr; docs/research/present-gsr2-pacing.md).
        if (!BuildConfig.LITE) { // B4S, 2026-12-09: not in B4S Lite (AppFiles.imageSharpener)
            card.addView(toggle("Penajam gambar (Snapdragon GSR)", "Tepi gambar game lebih tajam. Dengan Resolusi layar \"Sama dengan "
                    + "game\" hanya menajamkan (paling ringan); dengan 1080p atau Resolusi layar HP gambar juga diperbesar lebih tajam, "
                    + "makin besar makin berat untuk GPU. Paling terasa di preset Ringan.", "gsr", AppFiles.imageSharpener(a)));
        }
        card.addView(toggle("Film latar menu di resolusi game", "Menu lebih ringan.", "menu_target", AppFiles.menuTarget(a)));
        card.addView(texMemChoice());
        if (!BuildConfig.LITE) { // B4S, 2026-12-09: B4S Lite is for weak phones: no frame generation (FrameGenSetting.on)
            group("Frame generation");
            card.addView(frameGenToggle());
            card.addView(button("Impor Lossless.dll", FrameGenSetting.status(a), Ui.PLAIN, this::frameGenDll));
        }
    }

    private void performanceRows() {
        group("Frame rate");
        // B4S, 2026-12-07 (agent SHADOW): "Batas FPS" 30 / 60. B4S, 2026-12-09: the custom lock (FpsLock, AppFiles.FPS_LOCK_KEY).
        card.addView(fpsLockChoice());
        // B4S, 2026-12-02 (0.1.2): the game's own 30 fps mode, apart from the cap (AppFiles.FPS_NAMES).
        card.addView(toggle("Mode 30 fps bawaan game", "Lebih halus kalau HP selalu kuat 30 fps, tapi game jadi lambat (slow-mo) "
                + "kalau fps turun di bawah 30 (juga saat HP panas). Otomatis mengunci tampilan ke 30 FPS: Batas FPS lain "
                + "(termasuk di bawah 30) tidak dipakai selama mode ini menyala. Biarkan mati kalau ragu.",
                "game_fps30", AppFiles.gameFps30(a)));
        // B4S, 2026-12-06: B4S_LOW_LATENCY=1 (shim/b4s_pacing.h; docs/research/present-gsr2-pacing.md).
        card.addView(toggle("Mode latensi rendah", "Aktif secara bawaan. Tombol terasa lebih cepat: paling banyak satu frame "
                + "antre antara game dan layar (Poco X6: delay 112 -> ~50 ms). Matikan hanya kalau fps turun di HP Anda. "
                + "Mali: hanya G720/G925 ke atas (6+ core); Mali lain tetap tanpa mode ini karena GPU-nya pernah macet.",
                "low_latency", AppFiles.lowLatency(a)));
        // B4S, 2026-12-07: B4S_HUD=1 (b4s/perf_android.c, gpu/shim/bbport_overlay.cpp).
        card.addView(toggle("Overlay performa", "Bar di tengah atas layar saat main: FPS, kecepatan game, CPU, GPU (kalau HP mengizinkan), "
                + "RAM dan suhu baterai. Dengan frame generation: fps asli/fps tampil (contoh 30/60, FG x2). "
                + "Diperbarui sekali per detik, sangat ringan.", "hud", AppFiles.hud(a)));
        group("Panas dan memori");
        // B4S, 2026-12-09 (custom FPS lock): the steps are whole refresh periods (b4s/perf_android.c gov_down, FpsLock mirror).
        card.addView(toggle("Turunkan FPS saat HP panas", "Thermal governor: membatasi frame rate sebelum HP mulai throttle, "
                + "bertahap dan tetap rata di layar ini" + governorStepsLine() + ". Naik lagi saat HP dingin, tidak pernah "
                + "di atas Batas FPS.", "thermal_gov", AppFiles.thermalGovernor(a)));
        card.addView(toggle("Peringatan memori sebelum main", "Ingatkan kalau RAM tersedia kurang dari 3 GB: aplikasi lain "
                + "yang terbuka bikin battle patah-patah.", "memory_warn", AppFiles.memoryWarning(a)));
        // The system's sustained performance mode is an env.txt test only (B4S_SUSTAINED=1, GameActivity.onCreate).
        if ("1".equals(AppFiles.readEnvFile().get("B4S_SUSTAINED"))) {
            envNote("env.txt (B4S_SUSTAINED=1): mode performa berkelanjutan sistem diminta saat game mulai.");
        }
    }

    private void controlRows() {
        group("Tombol sentuh");
        card.addView(toggle("Tombol sentuh di layar", "Disembunyikan otomatis saat gamepad dipakai.", "touch", AppFiles.touchControls(a)));
        card.addView(toggle("Tukar ○ dan ×", "Tombol × di layar jadi konfirmasi (game Jepang memakai ○).", "swap_confirm",
                AppFiles.swapConfirm(a)));
        // B4S, 2026-12-08 (quick win 1, TouchLayout.OPACITY_KEY, SCALE_KEY, HAPTICS_KEY): every control's look; the in-game
        // menu's Kontrol changes them while playing, and a game in the background takes them when it comes back.
        card.addView(percentSlider("Opasitas tombol", "0 % = tak terlihat tapi tetap berfungsi (untuk rekam layar). Bawaan "
                + TouchLayout.OPACITY_DEFAULT + " %.", 0, 100, TouchLayout.opacity(a), TouchLayout.OPACITY_KEY));
        card.addView(percentSlider("Ukuran semua tombol", "Semua tombol sekaligus, di atas ukuran tiap tombol dari Edit layout. "
                + "Bawaan 100 %.", TouchLayout.SCALE_MIN, TouchLayout.SCALE_MAX, TouchLayout.scale(a), TouchLayout.SCALE_KEY));
        card.addView(toggle("Getar saat sentuh", "Getaran kecil setiap tombol di layar ditekan.", TouchLayout.HAPTICS_KEY,
                TouchLayout.haptics(a)));
        card.addView(toggle("Geser layar untuk kamera", "Geser jari di area kosong sisi kanan layar untuk memutar kamera, "
                + "seperti stik kanan. Jari berhenti, kamera berhenti.", TouchLayout.CAMERA_KEY, TouchLayout.cameraSwipe(a)));
        // B4S, 2026-12-07: LayoutEditorActivity, the saved layout in TouchLayout.KEY.
        final int changed = TouchLayout.load(a).changed();
        card.addView(button("Edit layout tombol", "Pindahkan, ubah ukuran atau sembunyikan tombol sentuh. " + (changed > 0
                ? changed + " tombol sudah diubah." : "Sekarang: layout bawaan."), Ui.PLAIN, a::editTouchLayout));
        note("Opasitas, ukuran dan getar juga bisa diubah saat main: ≡ MENU › Kontrol.");
        // B4S, 2026-12-08 (quick win 3): the gamepad's buttons (GamepadButtons: pad.* lines in basara.ini, read at the start)
        // and how a second player joins (runtime_pad.c: ports 2-4 join by pressing; Back/Select is the touchpad).
        group("Gamepad");
        card.addView(button("Tombol gamepad", (AppFiles.hasFileAccess() ? GamepadButtons.summary() : "Butuh akses file.")
                + "\nBerlaku saat game dimulai berikutnya.", Ui.PLAIN, () -> new GamepadButtons(a, this::refresh).show()));
        info("Pemain 2", "Pemain 2: sambungkan gamepad kedua, tekan Back/Select di layar pilih karakter (Back/Select = TOUCHPAD "
                + "PS4). Layar dibagi atas-bawah; berat untuk HP, jadi turunkan preset.");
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
        v.setTypeface(Typeface.DEFAULT_BOLD);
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
    private void driverRows() {
        card.addView(driverChoice());
        final List<DriverManager.Installed> installed = AppFiles.hasFileAccess() ? DriverManager.list() : new ArrayList<>();
        card.addView(button("Unduh driver…", "Daftar build Turnip dari GitHub (" + DriverManager.REPO_URL.replace("https://github.com/", "")
                + "), termasuk build untuk Adreno 8xx.", Ui.PLAIN, () -> showDownloads(false)));
        card.addView(button("Impor driver (.zip)", "Paket driver AdrenoTools (zip berisi meta.json dan file .so).", Ui.PLAIN,
                a::pickDriverZip));
        if (!installed.isEmpty()) {
            card.addView(button("Hapus driver…", installed.size() + " driver tambahan di " + AppFiles.customDriverDir() + ".",
                    Ui.DANGER, () -> deleteDrivers(installed)));
        }
        final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
        final int[] vk = DeviceInfo.systemVulkan(a);
        final String bundled = AppFiles.bundledDriverName(a);
        note("GPU: " + (gpu.isEmpty() ? "belum diketahui" : gpu) + " · driver bawaan HP: Vulkan " + vk[0] + "." + vk[1]
                + " · Turnip bawaan: " + (bundled != null ? bundled : "tidak ada di APK ini") + "\nDriver tambahan disimpan di "
                + AppFiles.customDriverDir());
    }

    /** The chosen .pkg files and how they are loaded (GamePage, the former Game tab), then preparing again. */
    private void gameDataRows() {
        gamePage.refresh();
        card.addView(gamePage.view(), cardParams());
        // Settings about the game's data (how it is read, its cache) go here, before Pemeliharaan.
        gameCacheRows();
        saveDataRows();
        group("Pemeliharaan");
        card.addView(button("Siapkan Ulang Game", "Membuat ulang boot-linked.bin dan indeks file game.", Ui.PLAIN, () -> a.prepare(true)));
        note("Folder data: " + AppFiles.dataDir() + " (log di logs/, save di user/)");
    }

    /**
     * B4S PKGFAST (GameCacheSetting, docs/research/pkg-fast-read.md): "Cache data game" for the read-from-.pkg mode
     * (Mati / 2 / 4 / 8 GB, off by default), and a row to empty it while it holds something.
     */
    private void gameCacheRows() {
        group("Cache data game");
        final GameSource source = GameSource.load(a);
        final boolean readMode = source.kind() == GameSource.Kind.PACKAGES
                && source.mode == io.github.dezer04.b4s.pkg.GamePreparer.MODE_READ;
        final int selected = GameCacheSetting.choice(a);
        final String about = GameCacheSetting.about(a, readMode);
        final LinearLayout row = row("Cache data game", GameCacheSetting.NAMES[selected], about);
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, "Cache data game", "Ukuran paling besar cache di memori internal aplikasi. Berlaku saat "
                    + "game dimulai berikutnya. Ruang kosong sekarang: " + GameCacheSetting.size(a.getFilesDir().getUsableSpace())
                    + " (1 GB selalu dibiarkan kosong).");
            for (int i = 0; i < GameCacheSetting.NAMES.length; i++) {
                final int pick = i;
                s.option(GameCacheSetting.NAMES[i], i == selected, () -> {
                    AppFiles.prefs(a).edit().putInt(GameCacheSetting.KEY, pick).apply();
                    if (pick == 0 && !GameCacheSetting.gameRunning(a)) GameCacheSetting.delete(a); // else at the next start
                    refresh();
                    if (pick != selected) a.settingChangedNeedsRestart("Cache data game");
                });
            }
            s.action("Tutup", null, false, false, null).show();
        });
        card.addView(row);
        final long used = GameCacheSetting.used(a);
        if (used > 0) {
            card.addView(button("Hapus Cache Data Game", GameCacheSetting.size(used) + " di " + GameCacheSetting.dir(a)
                    + ". Loading berikutnya kembali seperti tanpa cache.", Ui.DANGER, () ->
                    new Sheet(a, "Hapus cache data game?", "Cache terisi lagi saat game dimainkan (kalau masih dinyalakan).")
                            .action("Hapus", null, false, true, () -> {
                                if (GameCacheSetting.gameRunning(a)) {
                                    Toast.makeText(a, "Tutup game dulu, lalu hapus cache.", Toast.LENGTH_LONG).show();
                                    return;
                                }
                                GameCacheSetting.delete(a);
                                refresh();
                            })
                            .action("Batal", null, false, false, null).show()));
        }
        // B4S, 2026-12-08 (quick win 5, ResetClean): the shader caches, the settings, env.txt and the logs, ticked in one sheet.
        card.addView(button("Reset & Bersihkan…", "Hapus cache shader, reset setelan, hapus env.txt, hapus log. Untuk game yang "
                + "crash saat mulai atau gambar rusak setelah update.", Ui.DANGER, () -> ResetClean.show(a, () -> {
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
        group("Save data");
        if (!AppFiles.hasFileAccess()) {
            note("Izinkan akses file dulu untuk backup, impor atau reset save (save ada di " + AppFiles.userDir() + ").");
            return;
        }
        final boolean any = SaveData.hasAny();
        card.addView(button("Backup Save", SaveData.summary() + "\nZip semua save ke Download/B4S-save-<tanggal>.zip, lalu bisa "
                + "langsung dibagikan.", any ? Ui.PRIMARY : Ui.PLAIN, saves::backup));
        card.addView(button("Impor Save", "Dari zip Backup Save, save PS4 yang sudah didekripsi (Apollo Save Tool / Save Wizard), "
                + "atau save port PC (user/savedata). Save sekarang dibackup otomatis dulu.", Ui.PLAIN, saves::importMenu));
        if (any) {
            card.addView(button("Reset Save", "Hapus save (dibackup otomatis dulu): game mulai dari awal.", Ui.DANGER, saves::reset));
        }
        // No app version kept saves anywhere else (git history); a title folder elsewhere (another user id, the runtime's
        // UNKNOWN when it could not read param.sfo) is offered for import instead of being moved silently.
        for (File other : SaveData.elsewhere()) {
            final List<SaveData.Dir> dirs = SaveData.dirsIn(other);
            final StringBuilder about = new StringBuilder("Save di " + other + " tidak dibaca game ini");
            for (SaveData.Dir d : dirs) about.append("\n• ").append(d.line());
            about.append("\nKetuk untuk mengimpornya (save sekarang dibackup dulu).");
            card.addView(button("Save di lokasi lain", about.toString(), Ui.PLAIN, () -> saves.importFile(other)));
        }
        final File[] auto = SaveData.autoBackups();
        // B4S, 2026-12-08: and one as each game starts (SaveData.startBackup), kept apart.
        note("Save: " + SaveData.titleDir() + "\nBackup otomatis setiap game dimulai, dan sebelum impor/reset (" + SaveData.KEEP_AUTO
                + " terakhir masing-masing): " + SaveData.backupDir()
                + (auto.length > 0 ? " · " + auto.length + " ada, terbaru " + SaveData.date(auto[0].lastModified()) : "")
                + "\nCatatan: logs/savedata.log (ikut Kirim Log).");
    }

    private void advancedRows() {
        // B4S, 2026-12-07 (agent CHEAT, docs/research/cheats.md): AppFiles.CHEAT_PATCH over any preset, three cheats.
        cheatRows();
        // B4S, 2026-12-09: LauncherActivity.applyOrientation (the choice's refresh applies it at once).
        group("Tampilan launcher");
        card.addView(choice("Orientasi launcher", "Posisi layar launcher. Ikuti HP: berputar sesuai HP (kunci rotasi sistem tetap "
                + "berlaku). Landscape: selalu mendatar, berguna untuk tablet atau HP dengan gamepad. Game sendiri selalu "
                + "landscape.", Lang.texts(AppFiles.LAUNCHER_ORIENTATION_NAMES), "launcher_orientation", AppFiles.launcherOrientation(a)));
        card.addView(languageChoice()); // B4S, 2026-12-10 (agent I18N)
        // B4S, 2026-12-09: B4S Lite's tips card on Beranda (LiteEdition), hidden there with its ×, shown again here.
        if (BuildConfig.LITE) {
            card.addView(toggle("Tips HP lemah di Beranda", "Driver yang disarankan untuk GPU ini, setelan disarankan, menutup "
                    + "aplikasi lain dan batas 30 FPS.", LiteEdition.TIPS_KEY, LiteEdition.tipsShown(a)));
        }
        // B4S, 2026-12-08 (Updater, UpdateFlow): the quiet check when the launcher opens, and a check now.
        group("Update aplikasi");
        card.addView(toggle("Cek update otomatis", "Saat launcher dibuka, paling sering 12 jam sekali, memeriksa rilis baru di "
                + "GitHub (tidak pernah saat game berjalan). Kalau ada, Beranda menampilkannya; update baru dipasang setelah "
                + "kamu setuju.", Updater.AUTO_KEY, Updater.autoCheck(a)));
        final String found = Updater.foundVersion(a);
        card.addView(button("Cek Update Sekarang", "Versi sekarang v" + BuildConfig.VERSION_NAME + " (build " + BuildConfig.VERSION_CODE
                + ")" + (found != null ? " · tersedia " + found : ""), found != null ? Ui.PRIMARY : Ui.PLAIN, () -> a.updates().checkNow()));
        group("Pemecahan masalah");
        card.addView(toggle("Mode aman", "Tanpa kode native (librecomp): semua kode game lewat FEX. Jauh lebih lambat; "
                + "nyalakan hanya kalau game langsung tertutup/crash di HP ini.", "safe_mode", AppFiles.safeMode(a)));
        card.addView(button("Kirim Log", "game.log, info HP dan laporan crash terakhir dalam satu zip.", Ui.PRIMARY, () -> LogShare.share(a)));
        card.addView(button("Salin Info Perangkat", null, Ui.PLAIN, () -> LogShare.copyDeviceInfo(a)));
        group("Pengujian");
        card.addView(toggle("Statistik performa di log", "Baris GPU dan frame per detik di game.log (untuk laporan).",
                "gpu_stats", AppFiles.gpuStats(a)));
        // B4S, 2026-12-10 (agent RES2K, docs/research/res-2k-2026-12-10.md): the override of the flagship rule for 1080p/2K.
        if (!BuildConfig.LITE) {
            // B4S, 2026-12-10 (owner): 1080p and 2K have their own rules now; 2K never on a Mali without the PanVK G925 driver.
            final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
            final long ram = DeviceInfo.ramMb(a);
            card.addView(toggle("Preset 1080p dan 2K di semua HP", "Menampilkan preset 1080p dan 2K (eksperimen) di Preset grafis "
                    + "walau HP ini tidak termasuk kelasnya (HP ini: 1080p " + (AppFiles.presetRuleMet(AppFiles.PRESET_1080, gpu, ram)
                    ? "ya" : "tidak") + ", 2K " + (AppFiles.presetRuleMet(AppFiles.PRESET_2K, gpu, ram) ? "ya" : "tidak")
                    + "). Di Mali, 2K hanya dengan driver PanVK G925. Sangat berat untuk GPU: battle bisa patah-patah dan HP "
                    + "cepat panas.", AppFiles.HIGH_RES_ANY_KEY, AppFiles.highResAnyGpu(a)));
        }
        // The lines env.txt has now: they win over the settings in the other sections (B4S_PRESET, B4S_DISPLAY, ...).
        final StringBuilder env = new StringBuilder("Untuk pengembang: baris KEY=VALUE yang dipakai terakhir saat game mulai.");
        final java.util.Map<String, String> lines = AppFiles.readEnvFile();
        if (!lines.isEmpty()) {
            env.append("\nAktif (").append(lines.size()).append("): ");
            int shown = 0;
            for (java.util.Map.Entry<String, String> e : lines.entrySet()) {
                if (shown == 6) {
                    env.append(", …");
                    break;
                }
                env.append(shown++ > 0 ? ", " : "").append(e.getKey()).append('=').append(e.getValue());
            }
        }
        card.addView(button("Opsi Pengujian (env.txt)", env.toString(), Ui.PLAIN, this::editEnv));
        note("Folder data: " + AppFiles.dataDir() + " (log di logs/, save di user/)");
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
        final int current = selected;
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, title, about);
            for (int i = 0; i < Lang.CHOICES.length; i++) {
                final String pick = Lang.CHOICES[i];
                s.option(Lang.t(Lang.CHOICE_NAMES[i]), i == current, () -> {
                    if (!pick.equals(now)) a.setLanguage(pick);
                });
            }
            s.action(Lang.t(R.string.common_close), null, false, false, null).show();
        });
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
            s.action("Tutup", null, false, false, null).show();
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
            about.append("\nDisarankan untuk HP ini (").append(gpu).append("): ").append(AppFiles.presetName(suggested)).append('.');
        }
        if (forced >= 0) about.append("\nenv.txt (B4S_PRESET) memakai ").append(AppFiles.presetName(forced)).append('.');
        // B4S, 2026-12-10 (owner): a saved 2K on a Mali without the PanVK G925 driver plays as 1080p.
        if (AppFiles.twoKBlocked(a) != null) about.append("\n2K tersimpan, dipakai 1080p: di Mali, 2K hanya dengan driver PanVK G925.");
        final LinearLayout row = row("Preset grafis", AppFiles.presetName(selected), about.toString());
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, "Preset grafis", "Berlaku saat game dimulai berikutnya. Preset yang lebih ringan membuat "
                    + "battle lebih lancar dan HP lebih lambat panas, dengan efek grafis yang lebih sedikit.");
            for (int i : AppFiles.PRESET_ORDER) { // B4S, 2026-12-07: Tinggi (index 4) first, Kustom last
                // B4S, 2026-12-10 (agent RES2K): 2K and 1080p only on a flagship GPU (or Lanjutan's switch, or chosen already)
                if (!AppFiles.presetListed(a, i, selected)) continue;
                final int pick = i;
                s.option(AppFiles.presetName(i) + (i == suggested ? " (disarankan untuk HP ini)" : ""), AppFiles.presetAbout(i),
                        i == selected, () -> {
                            AppFiles.prefs(a).edit().putInt("preset", pick).apply();
                            a.refresh();
                            refresh();
                            if (pick != selected) a.settingChangedNeedsRestart("Preset grafis");
                        });
            }
            s.action("Tutup", null, false, false, null).show();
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
        final String about = "Gambar memenuhi layar tanpa gepeng: dunia 3D terlihat lebih luas di kiri-kanan, HUD battle tetap "
                + "proporsional di pojok. Masih eksperimen: sebagian menu (persiapan battle, menu utama) tetap di area 16:9 kiri, "
                + "film menu ikut melebar, dan GPU bekerja ±20-25 % lebih berat (Resolusi layar lebar › Lebih ringan mengurangi "
                + "beban itu)."
                + (wide != null ? "\nUkuran game di HP ini: " + wide[0] + "x" + wide[1] + "." : on ? (BuildConfig.LITE
                        ? "\nTidak berlaku di layar ini." : "\nTidak berlaku di layar ini / preset Kustom.") : "")
                + (forced >= 0 ? "\nenv.txt (B4S_WIDE) memakai " + (forced == 1 ? "Aktif" : "Mati") + "." : "");
        final View row = toggle("Layar lebar (eksperimen)", about, "widescreen", on);
        row.setOnClickListener(v -> {
            AppFiles.prefs(a).edit().putBoolean("widescreen", !on).apply();
            a.refresh();
            refresh();
            a.settingChangedNeedsRestart("Layar lebar");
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
        final String why = sizes[0] != null ? null : preset == AppFiles.PRESET_CUSTOM ? "Tidak berlaku di preset Kustom."
                : "Tidak berlaku di layar ini: layar tidak lebih lebar dari 16:9.";
        final boolean lower = AppFiles.wideTierLower(a);
        final StringBuilder about = new StringBuilder("Sesuai preset: tinggi gambar sama dengan preset, paling tajam. Lebih "
                + "ringan: satu tingkat di bawah preset, sedikit lebih lembut tapi GPU lebih ringan.");
        if (why != null) {
            about.append('\n').append(why);
        } else {
            about.append("\nUkuran game di HP ini: ").append(wideSizeText(sizes[lower ? 1 : 0], base)).append(" (")
                    .append(AppFiles.presetName(preset)).append("; ").append(Lang.t(AppFiles.WIDE_TIER_NAMES[lower ? 0 : 1])).append(": ")
                    .append(wideSizeText(sizes[lower ? 0 : 1], base)).append("; tanpa Layar lebar: ").append(base[0]).append('x')
                    .append(base[1]).append(").");
            if (AppFiles.wideTier(base, true)[1] == base[1]) {
                about.append('\n').append(AppFiles.presetName(preset)).append(" tidak punya tingkat di bawahnya: Lebih ringan "
                        + "sama dengan Sesuai preset.");
            }
        }
        about.append(envLine("B4S_WIDE_TIER", Lang.t(AppFiles.WIDE_TIER_NAMES[lower ? 1 : 0])));
        final LinearLayout row = row("Resolusi layar lebar", why != null ? "Tidak berlaku" : Lang.t(AppFiles.WIDE_TIER_NAMES[selected]),
                about.toString());
        if (why != null) {
            row.setAlpha(0.55f);
            row.setOnClickListener(v -> Toast.makeText(a, why, Toast.LENGTH_SHORT).show());
            return row;
        }
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, "Resolusi layar lebar", "Berlaku saat game dimulai berikutnya (ukuran gambar dikunci saat "
                    + "game mulai, tidak bisa diubah dari ≡ MENU).");
            for (int i = 0; i < AppFiles.WIDE_TIER_NAMES.length; i++) {
                final int pick = i;
                s.option(Lang.t(AppFiles.WIDE_TIER_NAMES[i]) + " (" + wideSizeText(sizes[i], base) + ")", Lang.t(AppFiles.WIDE_TIER_ABOUT[i]),
                        i == selected, () -> {
                            AppFiles.prefs(a).edit().putInt(AppFiles.WIDE_TIER_KEY, pick).apply();
                            a.refresh();
                            refresh();
                            if (pick != selected) a.settingChangedNeedsRestart("Resolusi layar lebar");
                        });
            }
            s.action("Tutup", null, false, false, null).show();
        });
        return row;
    }

    /** "1060x480", or where that tier gives no wider frame on this screen the preset's "960x540 16:9 dengan bar hitam". */
    private static String wideSizeText(int[] wide, int[] base) {
        return wide != null ? wide[0] + "x" + wide[1] : base[0] + "x" + base[1] + " 16:9 dengan bar hitam";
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
        final String why = block == AppFiles.STRETCH_WIDE ? "Tidak berlaku selama Layar lebar aktif: gambar sudah selebar layar."
                : block == AppFiles.STRETCH_NARROW ? "Tidak berlaku di layar ini: layar tidak lebih lebar dari 16:9." : null;
        final String about = "Regang penuh: gambar memenuhi seluruh layar tanpa bar hitam, tapi terlihat sedikit melebar "
                + "(ditarik ke samping). Layar lebar juga memenuhi layar tanpa regang, tapi GPU bekerja sedikit lebih berat."
                + (why != null ? "\n" + why : "")
                + (forced >= 0 ? "\nenv.txt (B4S_FIT) memakai " + Lang.t(AppFiles.FIT_NAMES[forced]) + "." : "");
        final LinearLayout row = row("Isi layar", why != null ? "Tidak berlaku" : Lang.t(AppFiles.FIT_NAMES[selected]), about);
        if (why != null) {
            row.setAlpha(0.55f);
            row.setOnClickListener(v -> Toast.makeText(a, why, Toast.LENGTH_SHORT).show());
            return row;
        }
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, "Isi layar", "Berlaku saat game dimulai berikutnya.");
            for (int i = 0; i < AppFiles.FIT_NAMES.length; i++) {
                final int pick = i;
                s.option(Lang.t(AppFiles.FIT_NAMES[i]), Lang.t(AppFiles.FIT_ABOUT[i]), i == selected, () -> {
                    AppFiles.prefs(a).edit().putInt(AppFiles.FIT_KEY, pick).apply();
                    a.refresh();
                    refresh();
                    if (pick != selected) a.settingChangedNeedsRestart("Isi layar");
                });
            }
            s.action("Tutup", null, false, false, null).show();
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
        final String about = "Mati: game tidak menggambar bayangan sama sekali (permukaan tetap terang, tanpa tanah hitam). "
                + "Battle lebih ringan untuk CPU dan GPU (sekitar 120 draw per frame lebih sedikit di Osaka)."
                + (forced >= 0 ? "\nenv.txt (B4S_SHADOWS) memakai " + (forced == 1 ? "Aktif" : "Mati") + "." : "");
        final View row = toggle("Bayangan", about, "shadows", on);
        row.setOnClickListener(v -> {
            AppFiles.prefs(a).edit().putBoolean("shadows", !on).apply();
            a.refresh();
            refresh();
            a.settingChangedNeedsRestart("Bayangan");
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
        if (selected == 0) about.append(" Preset ini: ").append(AppFiles.presetShadowSize(AppFiles.patchName(a))).append("².");
        if (forced >= 0) about.append("\nenv.txt (B4S_SHADOW_SIZE) memakai ").append(forced == 0 ? "Otomatis" : forced + "²").append('.');
        if (!AppFiles.shadows(a)) about.append("\nBayangan Mati: pilihan ini tidak dipakai.");
        final LinearLayout row = row("Kualitas bayangan", Lang.t(AppFiles.SHADOW_QUALITY_NAMES[selected]), about.toString());
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, "Kualitas bayangan", "Berlaku saat game dimulai berikutnya. Makin besar peta bayangan, "
                    + "makin halus tepi bayangan dan makin berat untuk GPU. Tidak dipakai kalau Bayangan Mati.");
            for (int i = 0; i < AppFiles.SHADOW_QUALITY_NAMES.length; i++) {
                final int pick = i;
                s.option(Lang.t(AppFiles.SHADOW_QUALITY_NAMES[i]), Lang.t(AppFiles.SHADOW_QUALITY_ABOUT[i]), i == selected, () -> {
                    AppFiles.prefs(a).edit().putInt(AppFiles.SHADOW_QUALITY_KEY, pick).apply();
                    a.refresh();
                    refresh();
                    if (pick != selected) a.settingChangedNeedsRestart("Kualitas bayangan");
                });
            }
            s.action("Tutup", null, false, false, null).show();
        });
        return row;
    }

    /**
     * B4S, 2026-12-07 (agent CHEAT, docs/research/cheats.md): "Cheat", off by default. On, AppFiles.CHEAT_PATCH is laid over
     * the preset at the next start and the three cheats show under it, each its own switch (AppFiles.CHEAT_KEYS: the flag
     * it starts with); the in-game menu (Insert or L3+R3) switches them while playing. Each change applies at the next start.
     * B4S, 2026-12-09: BASARA and Sengoku Drive are a row with a sheet, Mati / Unlimited / Trigger (AppFiles.cheatMode).
     */
    private void cheatRows() {
        group("Cheat");
        final boolean on = AppFiles.cheats(a);
        // B4S, 2026-12-07 (dev42): the cheats are always in the in-game menu (AppFiles.patchLayers); this switch picks the
        // ones that start on.
        final View row = toggle("Cheat saat game dimulai", "Cheat selalu ada di menu dalam game: tombol ≡ MENU (atau "
                + "L3+R3) › tab Cheat, bisa dinyalakan kapan saja. Nyalakan ini untuk memilih cheat yang langsung aktif "
                + "saat game dimulai.\nPeringatan: cheat bisa merusak event cerita dan trofi.", "cheats", on);
        row.setOnClickListener(v -> {
            AppFiles.prefs(a).edit().putBoolean("cheats", !on).apply();
            a.refresh();
            refresh();
            a.settingChangedNeedsRestart("Cheat");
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
                final Sheet s = new Sheet(a, name, "Mode saat game dimulai. Saat main, bisa diganti di ≡ MENU › Cheat.");
                for (int i = 0; i < AppFiles.CHEAT_MODES.length; i++) {
                    final int pick = i;
                    s.option(Lang.t(AppFiles.CHEAT_MODES[i]), Lang.t(AppFiles.CHEAT_MODE_ABOUT[which][i]), i == mode, () -> {
                        AppFiles.setCheatMode(a, which, pick);
                        a.refresh();
                        refresh();
                        if (pick != mode) a.settingChangedNeedsRestart(name);
                    });
                }
                s.action("Tutup", null, false, false, null).show();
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
        final StringBuilder about = new StringBuilder(FpsLock.note(rates, lock));
        // B4S, 2026-12-10 (owner, docs/research/lowend-2026-12-10.md §11): on the weakest GPUs with a 120 Hz panel and the
        // lock at 30, a short hint at 24 (even at 120 Hz), and 24 in the sheet.
        final float hint24 = FpsLock.hint24(rates, lock, AppFiles.prefs(a).getString("gpu_name", ""));
        if (hint24 > 0f) about.append("\nSaran untuk HP ini: Batas FPS 24 (rata di ").append(Math.round(hint24)).append(" Hz).");
        if (AppFiles.gameFps30(a) && lock != 30) {
            about.append("\n! \"Mode 30 fps bawaan game\" menyala: batas tetap 30 FPS. Matikan mode itu untuk memakai ")
                    .append(lock).append(" FPS.");
        }
        if (forced >= 0) about.append("\nenv.txt (B4S_FPS_LIMIT) memakai ").append(forced).append(" FPS.");
        final String envCap = AppFiles.readEnvFile().get("B4S_FRAME_CAP");
        if (envCap != null) about.append("\nenv.txt (B4S_FRAME_CAP=").append(envCap).append(") menang saat game dimulai.");
        about.append("\nSaat main bisa diganti di ≡ MENU › Performa.");
        final boolean preset = java.util.Arrays.binarySearch(FpsLock.PRESETS, saved) >= 0;
        final LinearLayout row = row("Batas FPS", saved + " FPS" + (preset ? "" : " (kustom)"), about.toString());
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, "Batas FPS", "Berlaku saat game dimulai berikutnya. Kecepatan game tetap normal di "
                    + "batas mana pun. Paling rata kalau refresh layar kelipatan batasnya"
                    + (FpsLock.hzList(rates).isEmpty() ? "." : " (layar HP ini: " + FpsLock.hzList(rates) + ")."));
            for (int fps : FpsLock.PRESETS) {
                if (hint24 > 0f && fps == 25) {
                    s.option("24 FPS (disarankan untuk HP ini)", FpsLock.presetAbout(rates, 24), false, () -> saveFpsLock(saved, 24));
                }
                s.option(fps + " FPS", FpsLock.presetAbout(rates, fps), fps == saved, () -> saveFpsLock(saved, fps));
            }
            s.option("Kustom…", preset ? "Angka sendiri, 15 sampai 60." : "Sekarang " + saved + " FPS.", !preset,
                    () -> customFpsLock(saved, rates));
            s.action("Tutup", null, false, false, null).show();
        });
        return row;
    }

    /** "Kustom…": a slider from FpsLock.MIN to MAX with − / +, the note for the value under it as it moves. */
    private void customFpsLock(int saved, float[] rates) {
        final int[] value = {saved};
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        final TextView shown = Ui.text(a, saved + " FPS", 15, Ui.ACCENT_PRESSED);
        shown.setTypeface(Typeface.DEFAULT_BOLD);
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
        new Sheet(a, "Batas FPS kustom", "Angka bulat " + FpsLock.MIN + " sampai " + FpsLock.MAX + ". Berlaku saat game "
                + "dimulai berikutnya.").view(box)
                .action("Simpan", null, true, false, () -> saveFpsLock(saved, value[0]))
                .action("Batal", null, false, false, null).show();
    }

    /** " (layar 120 Hz: 60 → 40 → 30 → 24 → 20 FPS)": the thermal governor's steps from the lock in force, or "". */
    private String governorStepsLine() {
        final float[] rates = AppFiles.panelRates(a);
        final int cap = AppFiles.frameCap(a);
        float hz = FpsLock.panelMode(rates, cap);
        if (hz <= 0f) hz = AppFiles.panelRateNow(a);
        if (hz <= 0f) return "";
        final StringBuilder s = new StringBuilder(" (layar ").append(Math.round(hz)).append(" Hz: ");
        final java.util.List<Integer> steps = FpsLock.governorSteps(hz, cap, FpsLock.GOVERNOR_FLOOR);
        for (int i = 0; i < steps.size(); i++) s.append(i > 0 ? " → " : "").append(steps.get(i));
        return s.append(" FPS)").toString();
    }

    private void saveFpsLock(int before, int fps) {
        AppFiles.setFpsLock(a, fps);
        a.refresh();
        refresh();
        if (FpsLock.clamp(fps) != before) a.settingChangedNeedsRestart("Batas FPS");
    }

    /**
     * B4S, 2026-12-07 (docs/research/mali-texture-memory.md): "Kualitas tekstur" Otomatis / Rendah / Penuh
     * (B4S_TEX_MEM auto / low / full, AppFiles.TEX_MEM_*). env.txt's B4S_TEX_MEM wins, and the row says so.
     */
    private View texMemChoice() {
        final int selected = AppFiles.texMemChoice(a);
        final int forced = AppFiles.texMemFromEnv();
        final String about = Lang.t(AppFiles.TEX_MEM_ABOUT[selected])
                + (forced >= 0 ? "\nenv.txt (B4S_TEX_MEM) memakai " + Lang.t(AppFiles.TEX_MEM_NAMES[forced]) + "." : "");
        final LinearLayout row = row("Kualitas tekstur", Lang.t(AppFiles.TEX_MEM_NAMES[selected]), about);
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, "Kualitas tekstur", "Berlaku saat game dimulai berikutnya. Rendah: memori lebih "
                    + "hemat dan lebih lancar di HP Mali / RAM kecil; tekstur sedikit lebih buram dari dekat.");
            for (int i = 0; i < AppFiles.TEX_MEM_NAMES.length; i++) {
                final int pick = i;
                s.option(Lang.t(AppFiles.TEX_MEM_NAMES[i]), Lang.t(AppFiles.TEX_MEM_ABOUT[i]), i == selected, () -> {
                    AppFiles.prefs(a).edit().putInt("tex_mem", pick).apply();
                    a.refresh();
                    refresh();
                    if (pick != selected) a.settingChangedNeedsRestart("Kualitas tekstur");
                });
            }
            s.action("Tutup", null, false, false, null).show();
        });
        return row;
    }

    private View driverChoice() {
        final List<String> values = new ArrayList<>(), names = new ArrayList<>();
        values.add(AppFiles.DRIVER_AUTO);
        names.add("Otomatis (Turnip untuk Adreno 6xx/7xx; driver bawaan HP untuk Adreno 8xx dan GPU lain)");
        values.add(AppFiles.DRIVER_BUNDLED);
        names.add("Turnip bawaan aplikasi (teruji di Adreno 6xx/7xx)");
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
        names.add(!systemOk ? "Driver bawaan HP (tidak bisa: hanya Vulkan " + vk[0] + "." + vk[1] + ", game butuh 1.3)"
                : mali ? "Driver bawaan HP (Vulkan " + vk[0] + "." + vk[1] + "; belum bisa di Mali: tanpa tekstur BC)"
                : "Driver bawaan HP (Vulkan " + vk[0] + "." + vk[1] + ")");
        final String current = AppFiles.driverChoice(a);
        final int at = values.indexOf(current);
        // What "Otomatis" comes to here (the GPU's name from the launcher's query).
        final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
        final String used = AppFiles.DRIVER_AUTO.equals(current)
                ? (AppFiles.DRIVER_BUNDLED.equals(AppFiles.effectiveDriver(a)) ? "Dipakai: Turnip bawaan" : "Dipakai: driver bawaan HP")
                        + (gpu.isEmpty() ? "" : " (" + gpu + ")")
                : at < 0 ? "Driver yang dipilih tidak ada lagi: Turnip bawaan dipakai bila bisa" : null;
        final LinearLayout row = row("Driver GPU", at >= 0 ? names.get(at) : current, used);
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, "Driver GPU", "Berlaku saat game dimulai berikutnya. Driver tambahan disimpan di "
                    + AppFiles.customDriverDir() + ".");
            for (int i = 0; i < names.size(); i++) {
                final int pick = i;
                s.option(names.get(i), i == at, () -> {
                    if (AppFiles.DRIVER_SYSTEM.equals(values.get(pick)) && !systemOk) {
                        new Sheet(a, "Driver bawaan HP tidak bisa dipakai", "Driver HP ini hanya Vulkan " + vk[0] + "." + vk[1]
                                + "; game butuh Vulkan 1.3, jadi game akan langsung berhenti. Tetap pakai?")
                                .action("Tetap Pakai", null, false, true, () -> pickDriver(values.get(pick)))
                                .action("Batal", null, true, false, null).show();
                        return;
                    }
                    pickDriver(values.get(pick));
                });
            }
            s.action("Unduh driver…", "Daftar build Turnip dari GitHub (" + DriverManager.REPO_URL.replace("https://github.com/", "")
                    + "), termasuk build untuk Adreno 8xx.", false, false, () -> showDownloads(false));
            s.action("Impor driver (.zip)", "Paket driver AdrenoTools (zip berisi meta.json dan file .so).", false, false,
                    a::pickDriverZip);
            if (!installed.isEmpty()) s.action("Hapus driver…", null, false, true, () -> deleteDrivers(installed));
            s.action("Tutup", null, false, false, null).show();
        });
        return row;
    }

    private void pickDriver(String value) {
        AppFiles.prefs(a).edit().putString("driver", value).apply();
        refresh();
        a.settingChangedNeedsRestart("Driver GPU");
    }

    private void deleteDrivers(List<DriverManager.Installed> installed) {
        final Sheet s = new Sheet(a, "Hapus driver", "Pilih driver yang dihapus dari " + AppFiles.customDriverDir() + ".");
        for (DriverManager.Installed d : installed) {
            s.option(d.label(), false, () -> new Sheet(a, "Hapus driver?", d.label())
                    .action("Hapus", null, false, true, () -> {
                        DriverManager.delete(d);
                        if (d.value.equals(AppFiles.driverChoice(a))) {
                            AppFiles.prefs(a).edit().putString("driver", AppFiles.DRIVER_AUTO).apply();
                        }
                        refresh();
                    })
                    .action("Batal", null, false, false, null).show());
        }
        s.action("Tutup", null, false, false, null).show();
    }

    /**
     * B4S, 2026-12-07: on a Mali, the PanVK builds that worked on the testers' phones (DriverManager.recommended) instead
     * of the Turnip list, which is for Adreno only.
     */
    private void showMaliDownloads(String gpu) {
        final java.util.List<DriverManager.Remote> list = DriverManager.recommended(gpu);
        final int model = DeviceInfo.maliModel(gpu);
        final Sheet s = new Sheet(a, "Driver untuk " + gpu, "Mali butuh driver PanVK (driver bawaan HP tidak bisa menjalankan game). "
                + "Driver yang sudah jalan di HP tester:");
        for (DriverManager.Remote r : list) {
            s.option(r.file + "\n" + r.release, false, () -> download(r));
        }
        if (model > 0 && model < 600) {
            s.paragraph("PanVK faux123 v1.1.9: jalan di Mali-G57 (Helio G99, 20-26 fps) dan Mali-G52. Belum ada link resmi; "
                    + "kalau punya file-nya, pakai \"Impor Driver\".");
        }
        if (DeviceInfo.bifrostMali(gpu)) {
            s.paragraph("Mali generasi ini (G52/G72/G76) masih berat: 3-10 fps di battle. Setelan aman dipasang otomatis.");
        }
        if (list.isEmpty() && (model <= 0 || model >= 600)) s.paragraph("Belum ada driver yang terbukti untuk GPU ini.");
        s.action("Tutup", null, false, false, null).show();
    }

    /** The releases' zips (from GitHub, or a copy of under an hour), newest first; a tap downloads one. */
    private void showDownloads(boolean fresh) {
        final String gpu = AppFiles.prefs(a).getString("gpu_name", null);
        if (DeviceInfo.isMali(gpu)) {
            showMaliDownloads(gpu);
            return;
        }
        final android.widget.ProgressBar bar = a.progressBar();
        bar.setIndeterminate(true);
        final Sheet wait = new Sheet(a, "Unduh driver", "Mengambil daftar driver dari GitHub…").view(bar);
        wait.show();
        new Thread(() -> {
            List<DriverManager.Remote> list = null;
            String error = null;
            try {
                list = DriverManager.releases(a, fresh);
            } catch (java.io.IOException e) {
                error = e.getMessage();
            }
            final List<DriverManager.Remote> found = list;
            final String problem = error;
            a.runOnUiThread(() -> {
                wait.dismiss();
                if (problem != null) {
                    new Sheet(a, "Daftar driver tidak bisa diambil", problem).action("OK", null, true, false, null).show();
                    return;
                }
                final Sheet s = new Sheet(a, "Unduh driver", "Disarankan: \"Otomatis\" (Turnip bawaan aplikasi, yang dipakai di semua "
                        + "pengujian), tidak perlu unduh. Build Turnip lain (Mesa, MIT) dari " + DriverManager.REPO_URL
                        + ". \"sync\": varian dengan sinkronisasi lain; coba yang biasa dulu. A8XX/gen8: untuk Adreno 8xx.");
                // B4S, 2026-12-08: Adreno 8xx gets the Turnip Gen8 builds first (DriverManager.recommended).
                for (DriverManager.Remote r : DriverManager.recommended(gpu)) {
                    s.option(r.file + "\n" + r.release + " · " + r.date + " · "
                            + String.format(java.util.Locale.ROOT, "%.1f MB", r.size / 1e6), false, () -> download(r));
                }
                for (DriverManager.Remote r : found) {
                    s.option(r.file + "\n" + r.release + (r.prerelease ? " (pra-rilis)" : "") + " · " + r.date + " · "
                            + String.format(java.util.Locale.ROOT, "%.1f MB", r.size / 1e6), false, () -> download(r));
                }
                if (found.isEmpty()) s.paragraph("Tidak ada file driver di rilis-rilisnya.");
                s.action("Muat Ulang", null, false, false, () -> showDownloads(true));
                s.action("Tutup", null, false, false, null).show();
            });
        }, "b4s:driver-list").start();
    }

    /** B4S, 2026-12-09: "Unduh driver" from elsewhere (B4S Lite's tips card on Beranda: LauncherActivity.openDriverDownloads). */
    void showDriverDownloads() {
        showDownloads(false);
    }

    /** B4S, 2026-12-08: the first recommended driver for this GPU (crash notice after a device lost), as a tap on it. */
    void downloadRecommended(DriverManager.Remote r) {
        download(r);
    }

    private void download(DriverManager.Remote r) {
        final android.widget.ProgressBar bar = a.progressBar();
        final TextView label = Ui.text(a, "Mulai…", 13, Ui.SECONDARY);
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(bar, Ui.matchWidth(0));
        box.addView(label, Ui.matchWidth(a.dp(6)));
        final java.util.concurrent.atomic.AtomicBoolean cancel = new java.util.concurrent.atomic.AtomicBoolean();
        final Sheet sheet = new Sheet(a, "Mengunduh driver", r.file).view(box).cancelable(false);
        sheet.actionStay("Batal", true, b -> {
            cancel.set(true);
            b.setText("Menghentikan…");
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
                    label.setText(String.format(java.util.Locale.ROOT, "%.1f dari %.1f MB", got / 1e6, Math.max(total, got) / 1e6));
                }), cancel);
                done = DriverManager.install(zip, r.file, "unduhan " + r.tag);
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
        final Sheet sheet = new Sheet(a, "Impor driver", "Memeriksa file…").view(bar).cancelable(false);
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
                if (in == null) throw new java.io.IOException("tidak bisa dibuka");
                final byte[] buf = new byte[1 << 16];
                long total = 0;
                for (int k; (k = in.read(buf)) > 0; ) {
                    o.write(buf, 0, k);
                    if ((total += k) > (64L << 20)) throw new java.io.IOException("file terlalu besar untuk driver");
                }
            } catch (java.io.IOException | RuntimeException e) {
                error = "File tidak bisa dibaca: " + e.getMessage();
            }
            if (error == null) {
                try {
                    done = DriverManager.install(zip, name, "impor");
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
                new Sheet(a, "Driver terpasang", done.label() + (done.vendor.isEmpty() ? "" : " · " + done.vendor))
                        .action("Pakai Driver Ini", null, true, false, () -> pickDriver(done.value))
                        .action("Nanti", null, false, false, null).show();
            } else if (error != null) {
                new Sheet(a, "Driver tidak bisa dipasang", error).action("OK", null, true, false, null).show();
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
        final String about = "Menyisipkan frame buatan di antara frame game: battle 30 FPS tampil ~60 FPS (Lossless Scaling "
                + "Frame Generation). Hanya untuk HP kuat (Snapdragon 8 Gen 2 / 8 Elite ke atas); di HP lain FPS game justru turun. "
                + "Gerakan lebih halus, input lag sedikit bertambah, kadang ada artefak di tepi objek atau HUD."
                + (hint.isEmpty() ? "" : "\n" + hint)
                + (on && !have ? "\nBelum aktif: impor Lossless.dll dulu." : "")
                + (FrameGenSetting.libraryPresent(a) ? "" : "\nAPK ini tidak membawa libbloodframe.so: tidak tersedia.");
        final View row = toggle("Frame generation (eksperimen)", about, "framegen", on);
        row.setOnClickListener(v -> {
            if (!on && FrameGenSetting.blockedGpu(AppFiles.prefs(a).getString("gpu_name", ""))) {
                new Sheet(a, "Tidak tersedia di HP ini", hint).action("Tutup", null, false, false, null).show();
                return;
            }
            if (!on && !have) {
                new Sheet(a, "Butuh Lossless.dll", "Frame generation memakai shader dari Lossless.dll milik Lossless Scaling "
                        + "(Steam) kamu sendiri. Aplikasi ini tidak menyertakan atau mengunduh file itu.")
                        .action("Impor Lossless.dll", null, true, false, () -> {
                            AppFiles.prefs(a).edit().putBoolean("framegen", true).apply();
                            refresh();
                            a.pickFramegenDll();
                        })
                        .action("Batal", null, false, false, null).show();
                return;
            }
            AppFiles.prefs(a).edit().putBoolean("framegen", !on).apply();
            a.refresh();
            refresh();
            a.settingChangedNeedsRestart("Frame generation");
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
                .action("Ganti dengan file lain", null, true, false, a::pickFramegenDll)
                .action("Hapus", "Frame generation tidak aktif sampai ada Lossless.dll lagi.", false, true, () -> {
                    FrameGenSetting.delete(a);
                    refresh();
                })
                .action("Tutup", null, false, false, null).show();
    }

    /** A Lossless.dll from the system file picker (LauncherActivity): copied, checked, kept when it is the right one. */
    void importFramegenDll(android.net.Uri uri) {
        final android.widget.ProgressBar bar = a.progressBar();
        bar.setIndeterminate(true);
        final Sheet sheet = new Sheet(a, "Impor Lossless.dll", "Menyalin dan memeriksa file (tidak dijalankan)…").view(bar)
                .cancelable(false);
        sheet.show();
        new Thread(() -> {
            final FrameGenSetting.Check r = FrameGenSetting.importDll(a, uri);
            a.runOnUiThread(() -> {
                sheet.dismiss();
                refresh();
                if (r.problem != null) {
                    new Sheet(a, "Lossless.dll tidak dipakai", r.problem).action("OK", null, true, false, null).show();
                    return;
                }
                new Sheet(a, "Lossless.dll terpasang", String.format(java.util.Locale.ROOT, "%.1f MB, %s.\nSHA-256 %s",
                        r.size / 1e6, r.sets, r.sha256))
                        .paragraph(FrameGenSetting.on(a) ? "Frame generation aktif saat game dimulai berikutnya."
                                : "Nyalakan \"Frame generation (eksperimen)\" untuk memakainya.")
                        .action("OK", null, true, false, () -> {
                            if (FrameGenSetting.on(a)) a.settingChangedNeedsRestart("Frame generation");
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
        v.setTypeface(Typeface.DEFAULT_BOLD);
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
        t.setTypeface(style == Ui.PRIMARY ? Typeface.DEFAULT_BOLD : Ui.MEDIUM);
        words.addView(t);
        if (about != null) words.addView(Ui.text(a, about, 12, Ui.SECONDARY), Ui.matchWidth(a.dp(2)));
        row.addView(words, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        row.addView(chevron());
        row.setOnClickListener(v -> run.run());
        return row;
    }

    /** A row's card (as the sibling port's settings): rounded, a ripple when tapped, a gap under it. */
    private LinearLayout cardRow() {
        final LinearLayout row = new LinearLayout(a);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(a.dp(14), a.dp(11), a.dp(14), a.dp(11));
        row.setMinimumHeight(a.dp(56));
        row.setBackground(Ui.touchBox(a, Ui.CARD, 0, Ui.RADIUS_CARD));
        row.setClickable(true);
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
        return AppFiles.readEnvFile().containsKey(key) ? "\nenv.txt (" + key + ") memakai " + value + "." : "";
    }

    /** env.txt in a plain editor: what the developer asks a tester to add, without a PC. */
    private void editEnv() {
        if (!AppFiles.hasFileAccess()) {
            Toast.makeText(a, "Izinkan akses file dulu.", Toast.LENGTH_LONG).show();
            return;
        }
        final String text = AppFiles.readText(AppFiles.envFile());
        final EditText edit = new EditText(a);
        edit.setText(text != null ? text : "");
        edit.setTextColor(Ui.TEXT);
        edit.setHintTextColor(Ui.MUTED);
        edit.setHint("KEY=VALUE, satu per baris (# = komentar)");
        edit.setTypeface(Typeface.MONOSPACE);
        edit.setTextSize(13);
        edit.setMinLines(5);
        edit.setGravity(Gravity.TOP);
        edit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        edit.setBackground(Ui.box(a, Ui.RAISED, Ui.BORDER, Ui.RADIUS_CONTROL));
        edit.setPadding(a.dp(10), a.dp(8), a.dp(10), a.dp(8));
        new Sheet(a, "Opsi pengujian (env.txt)", "Hanya ubah kalau diminta pengembang. Berlaku saat game dimulai berikutnya; "
                + "mengalahkan pengaturan di atas.")
                .view(edit)
                .note(AppFiles.envFile().getPath())
                .action("Simpan", null, true, false, () -> {
                    try {
                        final File dir = AppFiles.dataDir();
                        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
                        AppFiles.writeText(AppFiles.envFile(), edit.getText().toString());
                        Toast.makeText(a, "env.txt disimpan.", Toast.LENGTH_SHORT).show();
                    } catch (IOException e) {
                        Toast.makeText(a, "Gagal menyimpan: " + e.getMessage(), Toast.LENGTH_LONG).show();
                    }
                })
                .action("Batal", null, false, false, null)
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
        card.addView(button("Setelan disarankan", "Untuk " + AppFiles.prefs(a).getString("gpu_name", "") + ": " + line
                + (applied ? " (sudah dipakai)" : ""), applied ? Ui.PLAIN : Ui.PRIMARY, LiteEdition.suggestionSheet(a)));
    }
}
