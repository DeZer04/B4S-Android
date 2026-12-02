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
        card.addView(choice("Resolusi game", "Patch resolusi game; makin kecil makin ringan.", AppFiles.PATCH_NAMES, "patch",
                AppFiles.patchChoice(a)));
        card.addView(choice("Resolusi layar", "Ukuran gambar yang dikirim ke layar.", AppFiles.DISPLAY_NAMES, "display",
                AppFiles.displayChoice(a)));
        card.addView(choice("Frame rate", null, AppFiles.FPS_NAMES, "fps", AppFiles.fpsChoice(a)));
        card.addView(driverChoice());
        card.addView(toggle("Film latar menu di resolusi game", "Menu lebih ringan.", "menu_target", AppFiles.menuTarget(a)));

        card.addView(Ui.caption(a, "Performa"));
        card.addView(toggle("Mode aman", "Tanpa kode native (librecomp): semua kode game lewat FEX. Jauh lebih lambat; "
                + "nyalakan hanya kalau game langsung tertutup/crash di HP ini.", "safe_mode", AppFiles.safeMode(a)));
        card.addView(toggle("Turunkan FPS saat HP panas", "Thermal governor: membatasi frame rate sebelum HP mulai throttle.",
                "thermal_gov", AppFiles.thermalGovernor(a)));
        card.addView(toggle("Statistik performa di log", "Baris GPU dan frame per detik di game.log (untuk laporan).",
                "gpu_stats", AppFiles.gpuStats(a)));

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

    private View driverChoice() {
        final List<String> values = new ArrayList<>(), names = new ArrayList<>();
        values.add(AppFiles.DRIVER_AUTO);
        names.add("Otomatis (Turnip untuk Adreno, bawaan HP untuk GPU lain)");
        values.add(AppFiles.DRIVER_BUNDLED);
        names.add("Turnip bawaan aplikasi");
        if (AppFiles.hasFileAccess()) {
            for (File f : AppFiles.customDrivers()) {
                values.add(f.getName());
                names.add("driver/" + f.getName());
            }
        }
        values.add(AppFiles.DRIVER_SYSTEM);
        names.add("Driver bawaan HP");
        final int at = Math.max(0, values.indexOf(AppFiles.driverChoice(a)));
        final LinearLayout row = row("Driver GPU", names.get(at), null);
        row.setOnClickListener(v -> {
            final Sheet s = new Sheet(a, "Driver GPU", "Driver lain bisa ditaruh di " + AppFiles.customDriverDir() + " (file .so).");
            for (int i = 0; i < names.size(); i++) {
                final int pick = i;
                s.option(names.get(i), i == at, () -> {
                    AppFiles.prefs(a).edit().putString("driver", values.get(pick)).apply();
                    refresh();
                });
            }
            s.action("Tutup", null, false, false, null).show();
        });
        return row;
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
