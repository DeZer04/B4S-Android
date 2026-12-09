package io.github.dezer04.b4s;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Typeface;
import android.util.Log;
import android.view.Gravity;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.Arrays;
import java.util.HashSet;
import java.util.Set;

/**
 * B4S, 2026-12-08 (docs/research/fitur-tambahan-2026-12-08.md, quick win 5; after the sibling port's DevTools "Reset and
 * Clear", same author): Pengaturan › Data game › Reset & Bersihkan, one sheet to tick what to clear, done at once:
 * - the shader and pipeline caches: the renderer's folders (BB_GPU_USER_DIR: files/gpu for Turnip and custom drivers,
 *   files/gpu-system for the phone's own driver, GameActivity.prepareEnvironment) and Mesa's own shader cache
 *   (cache/mesa_shader_cache), with the recipe made from them (files/shaders, ShaderPrepare; B4S, 2026-12-10); the next
 *   start builds them again and takes longer;
 * - the settings back to their defaults (every preference but the chosen game files, what was learnt of the phone and the
 *   notices already seen);
 * - env.txt, written as "# default settings" (as tools/phone's scripts leave it);
 * - the logs (/sdcard/B4S/logs, the sound log, the last crash reports, the hang shaders, old share zips).
 * The files, saves, imported drivers and the gamepad buttons (basara.ini) stay. Never while the game runs: it holds these
 * files open, so the sheet offers to close it first (LauncherActivity.closeGameThen).
 */
final class ResetClean {
    private static final String TAG = "B4S/app";
    private static final int SHADERS = 0, SETTINGS = 1, ENV = 2, LOGS = 3;
    private static final String[] NAMES = {"Hapus cache shader", "Reset setelan", "Hapus env.txt", "Hapus log"};
    private static final String[] ABOUT = {
            "Cache shader dan pipeline GPU dihapus. Start berikutnya menyusun shader lagi: loading lebih lama dan battle "
                    + "pertama bisa sedikit patah-patah. Coba ini kalau game crash saat mulai atau gambar rusak setelah update.",
            "Semua setelan kembali ke bawaan: grafis, performa, kontrol (layout, opasitas, ukuran, getar), driver GPU, cheat. "
                    + "File game, save, driver yang diimpor dan tombol gamepad tetap.",
            "Opsi pengujian dikosongkan (env.txt ditulis \"# default settings\").",
            "game.log, log sebelumnya, savedata.log dan laporan crash terakhir dihapus."};
    /**
     * Kept through Reset setelan: the chosen game files and their preparation (GameSource, LauncherActivity), what was
     * learnt of the phone (the GPU's name, the bundled files' stamp, the crash already reported, the Lossless.dll's check)
     * and the notices already shown once.
     */
    private static final Set<String> KEEP = new HashSet<>(Arrays.asList("source_pkgs", "source_mode", "prepared_sig", "gpu_name",
            "bundled_stamp", "crash_seen_ms", "framegen_dll_sha256", "framegen_dll_sets", "soulexit_warned", "gpu_warned",
            TextPage.NOTES_SEEN_KEY, LauncherActivity.NOTIFICATIONS_ASKED_KEY));

    private ResetClean() {
    }

    /** The sheet: each choice a row with its switch (none ticked at first); `after` once it is done (the pages again). */
    static void show(LauncherActivity a, Runnable after) {
        final boolean[] picked = new boolean[NAMES.length];
        final LinearLayout list = new LinearLayout(a);
        list.setOrientation(LinearLayout.VERTICAL);
        final Runnable[] draw = new Runnable[1];
        draw[0] = () -> {
            list.removeAllViews();
            for (int i = 0; i < NAMES.length; ++i) {
                final int index = i;
                final LinearLayout row = new LinearLayout(a);
                row.setGravity(Gravity.CENTER_VERTICAL);
                row.setPadding(a.dp(12), a.dp(10), a.dp(12), a.dp(10));
                row.setBackground(Ui.touchBox(a, picked[i] ? Ui.ACCENT_SUBTLE : Ui.CARD, picked[i] ? Ui.ACCENT : 0, Ui.RADIUS_CONTROL));
                final LinearLayout words = new LinearLayout(a);
                words.setOrientation(LinearLayout.VERTICAL);
                final TextView title = Ui.text(a, NAMES[i], 14, Ui.TEXT);
                title.setTypeface(Typeface.DEFAULT_BOLD);
                words.addView(title);
                words.addView(Ui.text(a, ABOUT[i], 12, Ui.SECONDARY), Ui.matchWidth(a.dp(2)));
                final LinearLayout.LayoutParams wp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
                wp.rightMargin = a.dp(10);
                row.addView(words, wp);
                row.addView(Ui.toggle(a, picked[i]));
                row.setClickable(true);
                row.setOnClickListener(v -> {
                    picked[index] = !picked[index];
                    draw[0].run();
                });
                list.addView(row, Ui.matchWidth(i == 0 ? 0 : a.dp(6)));
            }
        };
        draw[0].run();
        final boolean running = GameCacheSetting.gameRunning(a);
        new Sheet(a, "Reset & Bersihkan", running
                ? "Pilih yang mau direset atau dihapus. Game yang masih berjalan ditutup dulu (progres sejak save terakhir hilang). "
                        + "Tidak bisa dibatalkan."
                : "Pilih yang mau direset atau dihapus. Tidak bisa dibatalkan.")
                .view(list)
                .action("Reset & Bersihkan", null, true, false, () -> {
                    boolean any = false;
                    for (boolean p : picked) any |= p;
                    if (!any) {
                        Toast.makeText(a, "Pilih minimal satu.", Toast.LENGTH_SHORT).show();
                        return;
                    }
                    if (!AppFiles.hasFileAccess() && (picked[ENV] || picked[LOGS])) {
                        Toast.makeText(a, "Izinkan akses file dulu: env.txt dan log ada di " + AppFiles.dataDir() + ".",
                                Toast.LENGTH_LONG).show();
                        return;
                    }
                    // The game holds the caches and logs open: it ends first (its progress since the last save is lost).
                    a.closeGameThen(() -> run(a, picked.clone(), after));
                })
                .action("Batal", null, false, false, null)
                .show();
    }

    private static void run(LauncherActivity a, boolean[] picked, Runnable after) {
        final Context app = a.getApplicationContext();
        if (picked[SETTINGS]) resetSettings(app);
        Toast.makeText(a, "Sedang membersihkan…", Toast.LENGTH_SHORT).show();
        new Thread(() -> {
            final StringBuilder done = new StringBuilder();
            if (picked[SHADERS]) {
                for (File f : new File[] {new File(app.getFilesDir(), "gpu"), new File(app.getFilesDir(), "gpu-system"),
                        new File(app.getCacheDir(), "mesa_shader_cache"), ShaderPrepare.dir(app)}) {
                    SaveData.deleteTree(f);
                }
                done.append("cache shader");
            }
            if (picked[SETTINGS]) done.append(done.length() > 0 ? ", " : "").append("setelan");
            if (picked[ENV]) {
                try {
                    if (AppFiles.envFile().exists()) AppFiles.writeText(AppFiles.envFile(), "# default settings\n");
                    done.append(done.length() > 0 ? ", " : "").append("env.txt");
                } catch (IOException e) {
                    Log.w(TAG, "env.txt: " + e);
                }
            }
            if (picked[LOGS]) {
                deleteLogs(app);
                done.append(done.length() > 0 ? ", " : "").append("log");
            }
            Log.i(TAG, "Reset & Bersihkan: " + done);
            a.runOnUiThread(() -> {
                Toast.makeText(a, "Selesai: " + done + "." + (picked[SHADERS] ? " Start berikutnya lebih lama (shader disusun lagi)." : ""),
                        Toast.LENGTH_LONG).show();
                if (after != null) after.run();
            });
        }, "b4s:reset-clean").start();
    }

    /** Every preference but KEEP's, written at once (the game's process reads the file at its next start). */
    private static void resetSettings(Context c) {
        final SharedPreferences prefs = AppFiles.freshPrefs(c);
        final SharedPreferences.Editor edit = prefs.edit();
        for (String key : prefs.getAll().keySet()) {
            if (!KEEP.contains(key)) edit.remove(key);
        }
        edit.commit();
    }

    /** The logs Kirim Log takes, and the copies made for sharing; the crash notices' own markers stay. */
    private static void deleteLogs(Context c) {
        if (AppFiles.hasFileAccess()) {
            final File[] logs = AppFiles.logDir().listFiles(File::isFile);
            if (logs != null) for (File f : logs) delete(f);
            for (File place : new File[] {AppFiles.dataDir(), new File(AppFiles.dataDir(), "out")}) {
                final File[] hangs = place.listFiles((d, n) -> n.startsWith("hang_shader_") && n.endsWith(".bin"));
                if (hangs != null) for (File f : hangs) delete(f);
            }
        }
        delete(new File(c.getFilesDir(), "ngs2.log"));
        final File crash = CrashReport.dir(c);
        for (String n : new String[] {"last_crash.txt", "last_crash_trace.txt", "last_crash_tombstone.pb", "last_gpu_stall.txt"}) {
            delete(new File(crash, n));
        }
        final File[] shared = LogProvider.shareDir(c).listFiles(File::isFile);
        if (shared != null) for (File f : shared) delete(f);
    }

    private static void delete(File f) {
        if (f.exists() && !f.delete()) Log.w(TAG, "cannot delete " + f);
    }
}
