package io.github.dezer04.b4s;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Bundle;
import android.provider.Settings;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.Switch;
import android.widget.TextView;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;

import io.github.dezer04.b4s.boot.BootException;
import io.github.dezer04.b4s.boot.BootFiles;
import io.github.dezer04.b4s.boot.BootLinker;
import io.github.dezer04.b4s.boot.BootStatus;

/**
 * The start screen: whether everything the game needs is in place (file access, the game folder,
 * the boot files, the GPU driver), the few settings that matter on a phone, Start, and the end of
 * the last run's log (the game runs in its own process; a crash shows up here). The boot files are
 * made here from the player's own game (boot/BootLinker: boot-linked.bin) plus our small files from
 * the APK's assets (BootFiles.installBundled); "Share log" sends game.log for bug reports.
 */
public final class LauncherActivity extends Activity {
    private static final int ACCENT = 0xFFDC2626, TEXT = 0xFFF5F5F5, DIM = 0xFF9CA3AF, OK = 0xFF4ADE80, BAD = 0xFFF87171;

    private LinearLayout status;
    private TextView log;
    private Button start;
    private volatile boolean working; // boot files being made (a worker thread)
    private volatile String workText; // its progress, shown in the status list

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        final ScrollView scroll = new ScrollView(this);
        final LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        final int pad = dp(20);
        root.setPadding(pad, pad, pad, pad);
        scroll.addView(root);
        setContentView(scroll);

        final TextView title = text("Sengoku Basara 4 Sumeragi", 24, TEXT);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        root.addView(title);
        root.addView(text("B4S-Android " + BuildConfig.VERSION_NAME + "  ·  PS4 " + AppFiles.TITLE_ID
                + " v1.02 under FEXCore, Vulkan through Turnip", 13, DIM));

        root.addView(header("Status"));
        status = new LinearLayout(this);
        status.setOrientation(LinearLayout.VERTICAL);
        root.addView(status);

        start = new Button(this);
        start.setText("Start");
        start.setTextSize(TypedValue.COMPLEX_UNIT_SP, 18);
        start.setOnClickListener(v -> startActivity(new Intent(this, GameActivity.class)));
        final LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(56));
        lp.topMargin = dp(12);
        root.addView(start, lp);

        root.addView(header("Settings"));
        root.addView(choice("Game resolution (patch in boot/)", AppFiles.PATCH_NAMES, "patch", AppFiles.patchChoice(this)));
        root.addView(choice("Display resolution", AppFiles.DISPLAY_NAMES, "display", AppFiles.displayChoice(this)));
        root.addView(choice("Frame rate", AppFiles.FPS_NAMES, "fps", AppFiles.fpsChoice(this)));
        root.addView(toggle("Menu background movie at the game's resolution (faster menus)", "menu_target",
                AppFiles.menuTarget(this)));
        root.addView(toggle("Thermal governor: cap the frame rate as the phone heats up", "thermal_gov",
                AppFiles.thermalGovernor(this)));
        root.addView(driverChoice());
        root.addView(toggle("On-screen controls (hidden while a gamepad is used)", "touch", AppFiles.touchControls(this)));
        root.addView(toggle("Confirm with × on screen (swaps ○ and ×)", "swap_confirm", AppFiles.swapConfirm(this)));
        root.addView(toggle("GPU stats in the log (B4S_GPU_STATS)", "gpu_stats", AppFiles.gpuStats(this)));

        root.addView(header("Last run"));
        root.addView(text("Log: " + AppFiles.gameLog().getPath() + " (game-prev.log: the run before). "
                + "Extra environment: " + AppFiles.envFile().getPath() + " (KEY=VALUE lines).", 12, DIM));
        final Button share = new Button(this);
        share.setText("Share log (for bug reports)");
        share.setOnClickListener(v -> shareLog());
        root.addView(share);
        log = text("", 11, DIM);
        log.setTypeface(Typeface.MONOSPACE);
        log.setTextIsSelectable(true);
        root.addView(log);
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshBundled();
        refresh();
        // Scripted phone tests (tools/phone/app_test.sh): `am start ... --ez autostart true` starts the
        // game at once when everything is in place (GameActivity is not exported to the shell).
        if (getIntent().getBooleanExtra("autostart", false)) {
            getIntent().removeExtra("autostart");
            if (start.isEnabled()) startActivity(new Intent(this, GameActivity.class));
        }
    }

    private void refresh() {
        if (status == null || start == null || log == null) return; // a spinner's first callback during onCreate
        status.removeAllViews();
        boolean ready = true;
        final boolean access = AppFiles.hasFileAccess();
        if (access) {
            status.addView(line(true, "All files access", "granted"));
        } else {
            ready = false;
            status.addView(line(false, "All files access", "needed to read the game from " + AppFiles.dataDir()));
            final Button grant = new Button(this);
            grant.setText("Grant all files access");
            grant.setOnClickListener(v -> {
                try {
                    startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                            Uri.parse("package:" + getPackageName())));
                } catch (Exception e) {
                    startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
                }
            });
            status.addView(grant);
        }
        if (access) {
            final String[] sfo = AppFiles.readParamSfo();
            if (sfo == null) {
                ready = false;
                status.addView(line(false, "Game", "no " + new File(AppFiles.gameDir(), "sce_sys/param.sfo")));
            } else {
                final boolean right = AppFiles.TITLE_ID.equals(sfo[0]);
                final boolean v102 = "01.02".equals(sfo[1]);
                if (!right) ready = false;
                status.addView(line(right && v102, "Game", sfo[0] + " version " + sfo[1]
                        + (right ? (v102 ? "" : " (expected 01.02: merge the v1.02 update)") : " (expected " + AppFiles.TITLE_ID + ")")));
            }
            final BootStatus boot = BootFiles.status(AppFiles.gameDir(), AppFiles.bootDir());
            if (working) {
                ready = false;
                status.addView(line(false, "Boot files", workText != null ? workText : "being made..."));
            } else if (boot.ready()) {
                status.addView(line(true, "Boot files", "ready in " + AppFiles.bootDir().getPath()));
            } else {
                ready = false;
                status.addView(line(false, "Boot files", boot.describe()));
                if (boot.canGenerate()) {
                    final Button prepare = new Button(this);
                    prepare.setText("Prepare boot files from the game");
                    prepare.setOnClickListener(v -> prepareBoot());
                    status.addView(prepare);
                }
            }
            status.addView(line(AppFiles.contentProfile() != null, "Content profile",
                    AppFiles.contentProfile() != null ? "content-nodlc.bin (no DLC)" : "none (boot/content-nodlc.bin)"));
            final File patch = AppFiles.patchFile(this);
            final String want = AppFiles.PATCH_FILES[AppFiles.patchChoice(this)];
            status.addView(line(want.isEmpty() || patch != null, "Resolution patch",
                    want.isEmpty() ? "none (the game's 1080p)" : patch != null ? want : "boot/" + want + " missing: the game runs at 1080p"));
        }
        final String driver = AppFiles.driverChoice(this);
        final String bundled = AppFiles.bundledDriverName(this);
        if (AppFiles.DRIVER_SYSTEM.equals(driver)) {
            status.addView(line(false, "GPU driver", "the phone's own (most need Turnip: Vulkan 1.3 is required)"));
        } else if (AppFiles.DRIVER_BUNDLED.equals(driver)) {
            status.addView(line(bundled != null, "GPU driver", bundled != null ? "bundled Turnip (" + bundled + ")" : "no driver in this APK"));
        } else {
            final boolean there = new File(AppFiles.customDriverDir(), driver).isFile();
            status.addView(line(there, "GPU driver", (there ? "" : "missing: ") + new File(AppFiles.customDriverDir(), driver)));
        }
        start.setEnabled(ready);
        final String tail = access ? AppFiles.logTail(14) : null;
        log.setText(tail != null ? tail : "(no log yet)");
    }

    /** Our small boot files (assets/boot) to /sdcard/B4S/boot: once per installed APK version. */
    private void refreshBundled() {
        if (!AppFiles.hasFileAccess()) return;
        long stamp;
        try {
            stamp = getPackageManager().getPackageInfo(getPackageName(), 0).lastUpdateTime;
        } catch (Exception e) {
            stamp = 0;
        }
        final android.content.SharedPreferences prefs = AppFiles.prefs(this);
        if (stamp != 0 && prefs.getLong("bundled_stamp", 0) == stamp
                && BootFiles.status(AppFiles.gameDir(), AppFiles.bootDir()).missingBundled.isEmpty()) {
            return;
        }
        final long done = stamp;
        new Thread(() -> {
            try {
                BootFiles.installBundled(this, AppFiles.bootDir());
                prefs.edit().putLong("bundled_stamp", done).apply();
            } catch (IOException e) {
                android.util.Log.w("B4S/app", "bundled boot files: " + e);
            }
            runOnUiThread(this::refresh);
        }, "b4s:bundled").start();
    }

    /** boot-linked.bin from /sdcard/B4S/CUSA01159 (a few seconds), on a worker thread. */
    private void prepareBoot() {
        if (working) return;
        working = true;
        workText = "starting...";
        refresh();
        new Thread(() -> {
            String result;
            try {
                BootFiles.installBundled(this, AppFiles.bootDir());
                final BootLinker.Result r = BootFiles.generate(AppFiles.gameDir(), AppFiles.bootDir(), (step, percent) -> {
                    workText = step + " (" + percent + "%)";
                    runOnUiThread(this::refresh);
                });
                result = r.verified ? null : "made, but it is not the tested v1.02 file: " + TextUtils.join("; ", r.notes);
            } catch (BootException e) {
                result = e.getMessage();
            } catch (IOException | RuntimeException e) {
                result = "failed: " + e;
            }
            final String problem = result;
            runOnUiThread(() -> {
                working = false;
                workText = null;
                refresh();
                if (problem != null) {
                    new android.app.AlertDialog.Builder(this).setTitle("Boot files").setMessage(problem)
                            .setPositiveButton(android.R.string.ok, null).show();
                }
            });
        }, "b4s:boot").start();
    }

    /** game.log (and the run before) with a device header, to a chat or mail through the share sheet. */
    private void shareLog() {
        final File dir = LogProvider.shareDir(this);
        dir.mkdirs();
        final File[] old = dir.listFiles();
        if (old != null) for (File f : old) f.delete();
        final String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new Date());
        final File out = new File(dir, "b4s-log-" + stamp + ".txt");
        try (OutputStream o = new FileOutputStream(out)) {
            final String header = "B4S-Android " + BuildConfig.VERSION_NAME + "\n"
                    + "Device: " + android.os.Build.MANUFACTURER + " " + android.os.Build.MODEL + " (" + android.os.Build.HARDWARE
                    + ", " + (android.os.Build.VERSION.SDK_INT >= 31 ? android.os.Build.SOC_MODEL : "?") + "), Android " + android.os.Build.VERSION.RELEASE
                    + " (API " + android.os.Build.VERSION.SDK_INT + ")\n"
                    + "GPU driver: " + AppFiles.driverChoice(this) + ", resolution patch: "
                    + AppFiles.PATCH_FILES[AppFiles.patchChoice(this)] + "\n\n";
            o.write(header.getBytes(StandardCharsets.UTF_8));
            for (File f : new File[] {AppFiles.gameLog(), new File(AppFiles.gameLog().getParentFile(), "game-prev.log")}) {
                if (!f.isFile()) continue;
                o.write(("===== " + f.getName() + " (" + f.length() + " bytes)\n").getBytes(StandardCharsets.UTF_8));
                try (InputStream in = new FileInputStream(f)) {
                    final byte[] buf = new byte[1 << 16];
                    for (int n; (n = in.read(buf)) > 0; ) o.write(buf, 0, n);
                }
                o.write('\n');
            }
        } catch (IOException e) {
            new android.app.AlertDialog.Builder(this).setTitle("Share log").setMessage("could not copy the log: " + e)
                    .setPositiveButton(android.R.string.ok, null).show();
            return;
        }
        final Uri uri = Uri.parse("content://" + LogProvider.AUTHORITY + "/" + out.getName());
        final Intent send = new Intent(Intent.ACTION_SEND);
        send.setType("text/plain");
        send.putExtra(Intent.EXTRA_STREAM, uri);
        send.putExtra(Intent.EXTRA_SUBJECT, "B4S-Android log " + stamp);
        send.setClipData(android.content.ClipData.newRawUri(out.getName(), uri));
        send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        startActivity(Intent.createChooser(send, "Share the game log"));
    }

    private View line(boolean ok, String what, String detail) {
        final TextView t = text((ok ? "✓  " : "✗  ") + what + ": " + detail, 14, ok ? OK : BAD);
        t.setPadding(0, dp(3), 0, dp(3));
        return t;
    }

    private TextView text(String s, int sp, int color) {
        final TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        t.setTextColor(color);
        return t;
    }

    private TextView header(String s) {
        final TextView t = text(s, 16, ACCENT);
        t.setTypeface(Typeface.DEFAULT_BOLD);
        t.setPadding(0, dp(18), 0, dp(6));
        return t;
    }

    private View choice(String label, String[] names, String key, int selected) {
        final LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        final TextView t = text(label, 14, TEXT);
        row.addView(t, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final Spinner spinner = new Spinner(this);
        final ArrayAdapter<String> adapter = new ArrayAdapter<>(this, android.R.layout.simple_spinner_item, names);
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        spinner.setAdapter(adapter);
        spinner.setSelection(selected);
        spinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override
            public void onItemSelected(AdapterView<?> parent, View view, int position, long id) {
                AppFiles.prefs(LauncherActivity.this).edit().putInt(key, position).apply();
                refresh();
            }

            @Override
            public void onNothingSelected(AdapterView<?> parent) {
            }
        });
        row.addView(spinner);
        return row;
    }

    private View driverChoice() {
        final List<String> values = new ArrayList<>();
        final List<String> names = new ArrayList<>();
        values.add(AppFiles.DRIVER_BUNDLED);
        names.add("Bundled Turnip");
        if (AppFiles.hasFileAccess()) {
            for (File f : AppFiles.customDrivers()) {
                values.add(f.getName());
                names.add("driver/" + f.getName());
            }
        }
        values.add(AppFiles.DRIVER_SYSTEM);
        names.add("Phone's own");
        final String current = AppFiles.driverChoice(this);
        final int at = Math.max(0, values.indexOf(current));
        final LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.addView(text("GPU driver", 14, TEXT), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final Spinner spinner = new Spinner(this);
        final ArrayAdapter<String> adapter = new ArrayAdapter<>(this, android.R.layout.simple_spinner_item, names);
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        spinner.setAdapter(adapter);
        spinner.setSelection(at);
        spinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override
            public void onItemSelected(AdapterView<?> parent, View view, int position, long id) {
                AppFiles.prefs(LauncherActivity.this).edit().putString("driver", values.get(position)).apply();
                refresh();
            }

            @Override
            public void onNothingSelected(AdapterView<?> parent) {
            }
        });
        row.addView(spinner);
        return row;
    }

    private View toggle(String label, String key, boolean on) {
        final Switch s = new Switch(this);
        s.setText(label);
        s.setTextColor(TEXT);
        s.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        s.setChecked(on);
        s.setPadding(0, dp(6), 0, dp(6));
        s.setOnCheckedChangeListener((b, checked) -> AppFiles.prefs(this).edit().putBoolean(key, checked).apply());
        return s;
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }
}
