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
 * The Pengaturan tab: the game's settings the launcher sets before each start (GameActivity turns them into
 * the loader's arguments and the native side's environment), then System: "Kirim log", the device info,
 * env.txt (the expert override: its lines come last and win) and preparing the game again.
 */
final class SettingsPage {
    private final LauncherActivity a;
    private final LinearLayout card;

    SettingsPage(LauncherActivity activity) {
        a = activity;
        card = Ui.card(a);
    }

    View view() {
        return card;
    }

    void refresh() {
        card.removeAllViews();
        card.addView(Ui.caption(a, "Grafis"));
        card.addView(presetChoice());
        if (AppFiles.presetChoice(a) == AppFiles.PRESET_CUSTOM) {
            card.addView(choice("Resolusi game", "Patch resolusi game untuk preset Kustom; makin kecil makin ringan.",
                    AppFiles.PATCH_NAMES, "patch", AppFiles.patchChoice(a)));
        }
        card.addView(choice("Resolusi layar", "Ukuran gambar yang dikirim ke layar.", AppFiles.DISPLAY_NAMES, "display",
                AppFiles.displayChoice(a)));
        card.addView(choice("Frame rate", "Kunci 30 FPS hanya membatasi tampilan: lebih stabil dan lebih dingin, kecepatan game "
                + "tetap normal walau fps turun.", AppFiles.FPS_NAMES, "fps", AppFiles.fpsChoice(a)));
        card.addView(driverChoice());
        card.addView(toggle("Film latar menu di resolusi game", "Menu lebih ringan.", "menu_target", AppFiles.menuTarget(a)));

        card.addView(Ui.caption(a, "Performa"));
        card.addView(toggle("Mode aman", "Tanpa kode native (librecomp): semua kode game lewat FEX. Jauh lebih lambat; "
                + "nyalakan hanya kalau game langsung tertutup/crash di HP ini.", "safe_mode", AppFiles.safeMode(a)));
        card.addView(toggle("Turunkan FPS saat HP panas", "Thermal governor: membatasi frame rate sebelum HP mulai throttle.",
                "thermal_gov", AppFiles.thermalGovernor(a)));
        card.addView(toggle("Statistik performa di log", "Baris GPU dan frame per detik di game.log (untuk laporan).",
                "gpu_stats", AppFiles.gpuStats(a)));
        card.addView(toggle("Peringatan memori sebelum main", "Ingatkan kalau RAM tersedia kurang dari 3 GB: aplikasi lain "
                + "yang terbuka bikin battle patah-patah.", "memory_warn", AppFiles.memoryWarning(a)));

        // B4S, 2026-12-02 (0.1.2): the game's own 30 fps mode, apart from the cap (AppFiles.FPS_NAMES).
        card.addView(Ui.caption(a, "Lanjutan"));
        card.addView(toggle("Mode 30 fps bawaan game", "Lebih halus kalau HP selalu kuat 30 fps, tapi game jadi lambat (slow-mo) "
                + "kalau fps turun di bawah 30 (juga saat HP panas). Otomatis mengunci tampilan ke 30 FPS. Biarkan mati kalau ragu.",
                "game_fps30", AppFiles.gameFps30(a)));

        card.addView(Ui.caption(a, "Kontrol"));
        card.addView(toggle("Tombol sentuh di layar", "Disembunyikan otomatis saat gamepad dipakai.", "touch", AppFiles.touchControls(a)));
        card.addView(toggle("Tukar ○ dan ×", "Tombol × di layar jadi konfirmasi (game Jepang memakai ○).", "swap_confirm",
                AppFiles.swapConfirm(a)));

        card.addView(Ui.caption(a, "Sistem"));
        card.addView(button("Kirim Log", "game.log, info HP dan laporan crash terakhir dalam satu zip.", Ui.PRIMARY, () -> LogShare.share(a)));
        card.addView(button("Salin Info Perangkat", null, Ui.PLAIN, () -> LogShare.copyDeviceInfo(a)));
        card.addView(button("Opsi Pengujian (env.txt)", "Untuk pengembang: baris KEY=VALUE yang dipakai terakhir saat game mulai.",
                Ui.PLAIN, this::editEnv));
        card.addView(button("Siapkan Ulang Game", "Membuat ulang boot-linked.bin dan indeks file game.", Ui.PLAIN, () -> a.prepare(true)));
        final TextView where = Ui.text(a, "Folder data: " + AppFiles.dataDir() + " (log di logs/, save di user/)", 11.5f, Ui.MUTED);
        where.setTextIsSelectable(true);
        card.addView(where, Ui.matchWidth(a.dp(10)));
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
        final StringBuilder about = new StringBuilder(AppFiles.PRESET_ABOUT[selected]);
        if (suggested >= 0) {
            about.append("\nDisarankan untuk HP ini (").append(gpu).append("): ").append(AppFiles.PRESET_NAMES[suggested]).append('.');
        }
        if (forced >= 0) about.append("\nenv.txt (B4S_PRESET) memakai ").append(AppFiles.PRESET_NAMES[forced]).append('.');
        final LinearLayout row = row("Preset grafis", AppFiles.PRESET_NAMES[selected], about.toString());
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, "Preset grafis", "Berlaku saat game dimulai berikutnya. Preset yang lebih ringan membuat "
                    + "battle lebih lancar dan HP lebih lambat panas, dengan efek grafis yang lebih sedikit.");
            for (int i = 0; i < AppFiles.PRESET_NAMES.length; i++) {
                final int pick = i;
                s.option(AppFiles.PRESET_NAMES[i] + (i == suggested ? " (disarankan untuk HP ini)" : ""), AppFiles.PRESET_ABOUT[i],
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
        names.add(systemOk ? "Driver bawaan HP (Vulkan " + vk[0] + "." + vk[1] + ")"
                : "Driver bawaan HP (tidak bisa: hanya Vulkan " + vk[0] + "." + vk[1] + ", game butuh 1.3)");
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

    /** The releases' zips (from GitHub, or a copy of under an hour), newest first; a tap downloads one. */
    private void showDownloads(boolean fresh) {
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
                final Sheet s = new Sheet(a, "Unduh driver", "Build Turnip (Mesa, MIT) dari " + DriverManager.REPO_URL
                        + ". \"sync\": varian dengan sinkronisasi lain; coba yang biasa dulu. A8XX/gen8: untuk Adreno 8xx.");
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

    private View toggle(String title, String about, String key, boolean on) {
        final LinearLayout row = new LinearLayout(a);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, a.dp(8), 0, a.dp(8));
        final LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        final TextView t = Ui.text(a, title, 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        words.addView(t);
        if (about != null) words.addView(Ui.text(a, about, 12, Ui.MUTED));
        final LinearLayout.LayoutParams wp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        wp.rightMargin = a.dp(12);
        row.addView(words, wp);
        row.addView(Ui.toggle(a, on));
        row.setBackground(Ui.touchBox(a, 0, 0, Ui.RADIUS_CONTROL));
        row.setOnClickListener(v -> {
            AppFiles.prefs(a).edit().putBoolean(key, !on).apply();
            a.refresh();
            refresh();
        });
        return row;
    }

    private LinearLayout row(String title, String value, String about) {
        final LinearLayout row = new LinearLayout(a);
        row.setOrientation(LinearLayout.VERTICAL);
        row.setPadding(0, a.dp(8), 0, a.dp(8));
        row.setBackground(Ui.touchBox(a, 0, 0, Ui.RADIUS_CONTROL));
        final TextView t = Ui.text(a, title, 14, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        row.addView(t);
        final TextView v = Ui.text(a, value, 12.5f, Ui.ACCENT_PRESSED);
        v.setTypeface(Typeface.DEFAULT_BOLD);
        row.addView(v);
        if (about != null) row.addView(Ui.text(a, about, 12, Ui.MUTED));
        row.setClickable(true);
        return row;
    }

    private View button(String label, String about, int style, Runnable run) {
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(Ui.button(a, label, style, v -> run.run()), Ui.matchWidth(0));
        if (about != null) {
            final TextView t = Ui.text(a, about, 11.5f, Ui.MUTED);
            t.setPadding(a.dp(4), a.dp(3), 0, 0);
            box.addView(t);
        }
        box.setLayoutParams(Ui.matchWidth(a.dp(8)));
        return box;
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
}
