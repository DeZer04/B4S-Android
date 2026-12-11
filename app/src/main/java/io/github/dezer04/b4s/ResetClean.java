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

import io.github.dezer04.b4s.art.ArtStore;

/**
 * B4S, 2026-12-08 (docs/research/fitur-tambahan-2026-12-08.md, quick win 5; after the sibling port's DevTools "Reset and
 * Clear", same author): Pengaturan › Data game › Reset & Bersihkan, one sheet to tick what to clear, done at once:
 * - the shader and pipeline caches: the renderer's folders (BB_GPU_USER_DIR: files/gpu for Turnip and custom drivers,
 *   files/gpu-system for the phone's own driver, GameActivity.prepareEnvironment) and Mesa's own shader cache
 *   (cache/mesa_shader_cache), with the recipe made from them (files/shaders, ShaderPrepare; B4S, 2026-12-10); the next
 *   start builds them again and takes longer;
 *   B4S, 2026-12-10 (agent LAUNCHER2-ART): with the launcher's pictures from the game (files/art and the copies next to
 *   the index, ArtStore.delete), made again at the next launcher start;
 * - the settings back to their defaults (every preference but the chosen game files, what was learnt of the phone and the
 *   notices already seen);
 * - env.txt, written as "# default settings" (as tools/phone's scripts leave it);
 * - the logs (/sdcard/B4S/logs, the sound log, the last crash reports, the hang shaders, old share zips).
 * The files, saves, imported drivers and the gamepad buttons (basara.ini) stay. Never while the game runs: it holds these
 * files open, so the sheet offers to close it first (LauncherActivity.closeGameThen).
 * B4S, 2026-12-10 (agent I18N): the texts are string resources (reset_*, Lang); "Reset setelan" keeps the language (Lang.KEY)
 * as it keeps the game files: a player who reset to fix the game is not left with a language they cannot read.
 */
final class ResetClean {
    private static final String TAG = "B4S/app";
    private static final int SHADERS = 0, SETTINGS = 1, ENV = 2, LOGS = 3;
    private static final int[] NAMES = {R.string.reset_shaders_name, R.string.reset_settings_name, R.string.reset_env_name,
            R.string.reset_logs_name};
    private static final int[] ABOUT = {R.string.reset_shaders_about, R.string.reset_settings_about, R.string.reset_env_about,
            R.string.reset_logs_about};
    /**
     * Kept through Reset setelan: the chosen game files and their preparation (GameSource, LauncherActivity), what was
     * learnt of the phone (the GPU's name, the bundled files' stamp, the crash already reported, the Lossless.dll's check)
     * and the notices already shown once. B4S, 2026-12-11 (mixed source): the chosen update folder too (a chosen game file).
     */
    private static final Set<String> KEEP = new HashSet<>(Arrays.asList("source_pkgs", "source_mode", "prepared_sig", "gpu_name",
            "bundled_stamp", "crash_seen_ms", "framegen_dll_sha256", "framegen_dll_sets", "soulexit_warned", "gpu_warned",
            TextPage.NOTES_SEEN_KEY, LauncherActivity.NOTIFICATIONS_ASKED_KEY, Lang.KEY, GameSource.UPDATE_FOLDER_KEY));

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
                final TextView title = Ui.text(a, Lang.t(NAMES[i]), 14, Ui.TEXT);
                title.setTypeface(Ui.BOLD);
                words.addView(title);
                words.addView(Ui.text(a, Lang.t(ABOUT[i]), 12, Ui.SECONDARY), Ui.matchWidth(a.dp(2)));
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
        new Sheet(a, Lang.t(R.string.reset_title), Lang.t(running ? R.string.reset_about_running : R.string.reset_about))
                .view(list)
                .action(Lang.t(R.string.reset_title), null, true, false, () -> {
                    boolean any = false;
                    for (boolean p : picked) any |= p;
                    if (!any) {
                        Toast.makeText(a, Lang.t(R.string.reset_pick_one), Toast.LENGTH_SHORT).show();
                        return;
                    }
                    if (!AppFiles.hasFileAccess() && (picked[ENV] || picked[LOGS])) {
                        Toast.makeText(a, Lang.t(R.string.reset_need_access, AppFiles.dataDir()), Toast.LENGTH_LONG).show();
                        return;
                    }
                    // The game holds the caches and logs open: it ends first (its progress since the last save is lost).
                    a.closeGameThen(() -> run(a, picked.clone(), after));
                })
                .action(Lang.t(R.string.common_cancel), null, false, false, null)
                .show();
    }

    private static void run(LauncherActivity a, boolean[] picked, Runnable after) {
        final Context app = a.getApplicationContext();
        if (picked[SETTINGS]) resetSettings(app);
        Toast.makeText(a, Lang.t(R.string.reset_working), Toast.LENGTH_SHORT).show();
        new Thread(() -> {
            final StringBuilder done = new StringBuilder();
            if (picked[SHADERS]) {
                for (File f : new File[] {new File(app.getFilesDir(), "gpu"), new File(app.getFilesDir(), "gpu-system"),
                        new File(app.getCacheDir(), "mesa_shader_cache"), ShaderPrepare.dir(app)}) {
                    SaveData.deleteTree(f);
                }
                ArtStore.delete(app);
                done.append(Lang.t(R.string.reset_done_shaders));
            }
            if (picked[SETTINGS]) done.append(done.length() > 0 ? ", " : "").append(Lang.t(R.string.reset_done_settings));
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
                done.append(done.length() > 0 ? ", " : "").append(Lang.t(R.string.reset_done_logs));
            }
            Log.i(TAG, "Reset & Bersihkan: " + done);
            a.runOnUiThread(() -> {
                Toast.makeText(a, Lang.t(R.string.reset_done, done) + (picked[SHADERS] ? " " + Lang.t(R.string.reset_done_shaders_note) : ""),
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
