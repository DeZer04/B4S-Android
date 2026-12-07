package io.github.dezer04.b4s;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.res.ColorStateList;
import android.content.res.Configuration;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.PrintWriter;
import java.nio.channels.FileChannel;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;

import io.github.dezer04.b4s.boot.BootException;
import io.github.dezer04.b4s.boot.BootFiles;
import io.github.dezer04.b4s.boot.BootLinker;
import io.github.dezer04.b4s.boot.BootStatus;
import io.github.dezer04.b4s.pkg.GamePreparer;

/**
 * The start screen, for testers without a PC, in three pages laid out like the sibling port's launcher
 * (U3Wii-Android; B4S, 2026-12-06, docs/research/launcher-relayout.md): Beranda (HomePage: the game's art from the
 * player's own files, Main and the state), Pengaturan (SettingsMenu: the settings by section, the GPU driver,
 * the .pkg files to choose, read in place or unpack once, and prepare; Mode aman, "Kirim log", env.txt) and
 * Tentang (version, credits, licenses, the last crash). Everything the game needs is made here from the
 * player's files (GamePreparer, BootLinker); nothing needs a PC.
 *
 * Scripted phone tests (tools/phone/app_test.sh, app_bench.sh) push a game folder and start the game with
 * `am start ... --ez autostart true` (GameActivity is not exported): that still works, with no taps.
 */
public final class LauncherActivity extends Activity {
    private static final int REQUEST_PKGS = 1;
    private static final int REQUEST_DRIVER_ZIP = 2;
    private static final int REQUEST_FRAMEGEN_DLL = 3; // B4S FRAMEGEN: the player's Lossless.dll
    private static final int REQUEST_SAVE_FILE = 4; // B4S SAVE: Impor Save, a zip or BSR4_SUMERAGI.DAT
    private static final int REQUEST_SAVE_TREE = 5; // B4S SAVE: Impor Save, a folder
    /** The pages: the bar at the top in portrait, the rail on the left in landscape. */
    static final int TAB_HOME = 0, TAB_SETTINGS = 1, TAB_ABOUT = 2;
    private static final String[] TAB_NAMES = {"Beranda", "Pengaturan", "Tentang"};
    private static final int[] TAB_ICONS = {R.drawable.ic_home, R.drawable.ic_sliders, R.drawable.ic_info};
    /** Not owned by anyone yet; the About tab says so. */
    static final String SOURCE_URL = "";

    private final Handler main = new Handler(Looper.getMainLooper());
    private FrameLayout root;
    /** The pages' buttons, and the open page beside or under them (arrange). */
    private LinearLayout nav;
    private FrameLayout body;
    private TextView status;
    private LinearLayout primary;
    /** "Main Ulang": shown while a game still runs in the background (Lanjutkan brings that one back). */
    private LinearLayout restart;
    private int tab = TAB_HOME;
    private boolean landscapeLayout;
    /** A preparation or a file check runs: no Play, no second one. */
    private boolean busy;
    private boolean waitingAccess;
    private HomePage home;
    private SettingsPage settingsPage;
    private SettingsMenu settingsMenu;
    private AboutPage aboutPage;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(page());
        // The GPU's name, for the driver choice and the notices (a GLES context: off the main thread, once); Beranda
        // shows the driver it gives once it is known.
        new Thread(() -> {
            DeviceInfo.gpuName(this);
            runOnUiThread(this::refresh);
        }, "b4s:gpu-name").start();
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
        if (waitingAccess && AppFiles.hasFileAccess()) waitingAccess = false;
        // tools/phone/app_test.sh: start at once when everything is in place.
        if (getIntent().getBooleanExtra("autostart", false)) {
            getIntent().removeExtra("autostart");
            if (state() == State.READY) {
                launch();
                return;
            }
        }
        final CrashReport.Report crash = CrashReport.checkLastGameExit(this);
        if (crash != null) crashNotice(crash);
    }

    @Override
    public void onConfigurationChanged(Configuration config) {
        super.onConfigurationChanged(config);
        final boolean landscape = config.orientation == Configuration.ORIENTATION_LANDSCAPE;
        if (root != null && landscape != landscapeLayout) arrange(landscape);
    }

    // --- the state of things -------------------------------------------------------------------------

    enum State { NO_ACCESS, NO_GAME, NEEDS_PREPARE, READY }

    State state() {
        if (!AppFiles.hasFileAccess()) return State.NO_ACCESS;
        final GameSource s = GameSource.load(this);
        switch (s.kind()) {
            case PACKAGES:
                if (s.base() == null || s.update() == null) return State.NO_GAME;
                return s.prepared(this) && BootFiles.status(AppFiles.gameDir(), AppFiles.bootDir()).missingBundled.isEmpty()
                        ? State.READY : State.NEEDS_PREPARE;
            case FOLDER:
                return BootFiles.status(AppFiles.gameDir(), AppFiles.bootDir()).ready() ? State.READY : State.NEEDS_PREPARE;
            default:
                return State.NO_GAME;
        }
    }

    /** The start screen, the tabs and the button again (after any change). */
    void refresh() {
        if (status == null) return;
        final State st = state();
        final GameSource s = GameSource.load(this);
        String line;
        String button;
        switch (st) {
            case NO_ACCESS:
                line = "Izinkan akses file dulu: log, save dan file boot disimpan di folder B4S.";
                button = "Izinkan Akses File";
                break;
            case NO_GAME:
                line = s.base() == null ? "Pilih file .pkg game milikmu: game dasar CUSA01159 dan update 01.02."
                        : "Update 01.02 belum dipilih. Update ini wajib.";
                button = "Pilih File Game";
                break;
            case NEEDS_PREPARE:
                line = s.kind() == GameSource.Kind.FOLDER ? "Game dari folder CUSA01159: boot-linked.bin perlu dibuat."
                        : "File game sudah dipilih. Siapkan sekali sebelum main (beberapa detik).";
                button = "Siapkan Game";
                break;
            default:
                line = "Siap dimainkan" + (s.kind() == GameSource.Kind.FOLDER ? " (folder CUSA01159)"
                        : s.mode == GamePreparer.MODE_READ ? " (dibaca langsung dari .pkg)" : " (hasil ekstrak)")
                        + (AppFiles.safeMode(this) ? " · Mode aman" : "");
                button = "Main";
        }
        // B4S, 2026-12-02 (0.1.2): a game still running in the background is brought back as it is.
        final boolean alive = gameProcess() != 0;
        if (alive) {
            line = "Game masih berjalan di latar belakang.";
            button = "Lanjutkan Game";
        }
        restart.setVisibility(alive && !busy ? View.VISIBLE : View.GONE);
        if (busy) line = "Sedang bekerja…";
        status.setText(line);
        status.setTextColor((st == State.READY || alive) && !busy ? Ui.SUCCESS : Ui.SECONDARY);
        Ui.label(primary).setText(button);
        primary.setAlpha(busy ? 0.4f : 1f);
        if (home != null && tab == TAB_HOME) home.refresh();
        if (settingsMenu != null && tab == TAB_SETTINGS) settingsMenu.refresh();
    }

    void onPrimary() {
        if (busy) return;
        if (gameProcess() != 0) {
            launch(); // the running game, as it was (GameActivity is singleTask)
            return;
        }
        switch (state()) {
            case NO_ACCESS:
                requireAccess();
                break;
            case NO_GAME:
                pickPackages();
                break;
            case NEEDS_PREPARE:
                prepare(false);
                break;
            default:
                play();
        }
    }

    // --- the page: the navigation and the open page ------------------------------------------------------

    private View page() {
        home = new HomePage(this);
        primary = home.primary;
        restart = home.restart;
        status = home.status;
        settingsPage = new SettingsPage(this);
        settingsMenu = new SettingsMenu(this, settingsPage);
        aboutPage = new AboutPage(this);
        nav = new LinearLayout(this);
        body = new FrameLayout(this);
        root = new FrameLayout(this);
        root.setBackground(new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, new int[] {0xFF2A1114, Ui.BG, Ui.BG}));
        root.setOnApplyWindowInsetsListener((v, insets) -> {
            final android.graphics.Insets bars = insets.getInsets(android.view.WindowInsets.Type.systemBars()
                    | android.view.WindowInsets.Type.displayCutout());
            v.setPadding(bars.left + dp(16), bars.top + dp(12), bars.right + dp(16), bars.bottom + dp(12));
            return insets;
        });
        arrange(getResources().getConfiguration().orientation == Configuration.ORIENTATION_LANDSCAPE);
        return root;
    }

    /**
     * Portrait: the pages' bar at the top, the open page under it. Landscape: a rail on the left, the page beside
     * it. The pages keep their views and only lay them out again (a preparation's sheet carries on).
     */
    private void arrange(boolean landscape) {
        landscapeLayout = landscape;
        HomePage.detach(nav);
        HomePage.detach(body);
        root.removeAllViews();
        final LinearLayout frame = new LinearLayout(this);
        nav.setOrientation(landscape ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL);
        nav.setPadding(dp(landscape ? 6 : 3), dp(landscape ? 6 : 3), dp(landscape ? 6 : 3), dp(landscape ? 6 : 3));
        nav.setBackground(landscape ? Ui.box(this, Ui.CARD, Ui.BORDER, Ui.RADIUS_WINDOW) : Ui.box(this, Ui.RAISED, Ui.BORDER, Ui.RADIUS_PILL));
        if (landscape) {
            frame.addView(nav, new LinearLayout.LayoutParams(dp(80), ViewGroup.LayoutParams.WRAP_CONTENT));
            final LinearLayout.LayoutParams bp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f);
            bp.leftMargin = dp(14);
            frame.addView(body, bp);
        } else {
            frame.setOrientation(LinearLayout.VERTICAL);
            frame.setGravity(Gravity.CENTER_HORIZONTAL);
            final int w = Math.min(dp(520), getResources().getDisplayMetrics().widthPixels - dp(32));
            frame.addView(nav, new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT));
            final LinearLayout.LayoutParams bp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f);
            bp.topMargin = dp(12);
            frame.addView(body, bp);
        }
        root.addView(frame, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        showTab(tab);
    }

    private ScrollView scrolling() {
        final ScrollView s = new ScrollView(this);
        s.setFillViewport(true);
        s.setClipToPadding(false);
        s.setVerticalScrollBarEnabled(false);
        return s;
    }

    /** Opens page `which` (TAB_HOME, TAB_SETTINGS, TAB_ABOUT), laid out for the phone's shape, and marks it. */
    void showTab(int which) {
        tab = which;
        drawNav();
        body.removeAllViews();
        final View page;
        if (which == TAB_SETTINGS) {
            page = settingsMenu.view(landscapeLayout);
        } else if (which == TAB_ABOUT) {
            final ScrollView scroll = scrolling();
            final LinearLayout column = new LinearLayout(this);
            column.setOrientation(LinearLayout.VERTICAL);
            column.setGravity(Gravity.CENTER_HORIZONTAL);
            HomePage.detach(aboutPage.view());
            final int w = Math.min(dp(600), getResources().getDisplayMetrics().widthPixels - dp(landscapeLayout ? 150 : 32));
            column.addView(aboutPage.view(), new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT));
            scroll.addView(column, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            page = scroll;
        } else {
            home.refresh();
            page = home.view(landscapeLayout);
        }
        body.addView(page, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    }

    /** Pengaturan, opened at `section` (SettingsMenu: a status row on Beranda). */
    void openSettings(int section) {
        showTab(TAB_SETTINGS);
        settingsMenu.show(section);
    }

    /** The pages' buttons: portrait a rounded bar (icon and name side by side), landscape a rail (icon over name). */
    private void drawNav() {
        nav.removeAllViews();
        for (int i = 0; i < TAB_NAMES.length; i++) {
            final int which = i;
            final boolean open = i == tab;
            final LinearLayout item = new LinearLayout(this);
            item.setOrientation(landscapeLayout ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL);
            item.setGravity(Gravity.CENTER);
            final float radius = landscapeLayout ? Ui.RADIUS_CARD : Ui.RADIUS_PILL;
            item.setBackground(open ? Ui.box(this, Ui.ACCENT, 0, radius) : Ui.touchBox(this, 0, 0, radius));
            final int color = open ? Color.WHITE : Ui.SECONDARY;
            item.addView(Ui.icon(this, TAB_ICONS[i], color, 18));
            final TextView name = Ui.text(this, TAB_NAMES[i], landscapeLayout ? 11 : 13, color);
            name.setTypeface(open ? Typeface.DEFAULT_BOLD : Ui.MEDIUM);
            name.setSingleLine(true);
            final LinearLayout.LayoutParams np = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            if (landscapeLayout) np.topMargin = dp(4);
            else np.leftMargin = dp(7);
            item.addView(name, np);
            item.setContentDescription(TAB_NAMES[i]);
            item.setOnClickListener(v -> {
                if (which != tab) showTab(which);
            });
            final LinearLayout.LayoutParams ip = landscapeLayout
                    ? new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(62))
                    : new LinearLayout.LayoutParams(0, dp(40), 1f);
            if (landscapeLayout && i > 0) ip.topMargin = dp(6);
            nav.addView(item, ip);
        }
    }

    // --- file access ------------------------------------------------------------------------------------

    private void requireAccess() {
        new Sheet(this, "Izinkan akses file", "Game menulis log, save dan file boot ke folder B4S di memori HP ("
                + AppFiles.dataDir() + "). Tanpa izin ini game tidak bisa jalan.")
                .step("1", "Buka Pengaturan", "Nyalakan \"Izinkan akses untuk mengelola semua file\" untuk B4S Sumeragi.")
                .step("2", "Kembali ke sini", "Lanjutkan dari layar ini.")
                .action("Buka Pengaturan", null, true, false, () -> {
                    waitingAccess = true;
                    try {
                        startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                                Uri.parse("package:" + getPackageName())));
                    } catch (ActivityNotFoundException e) {
                        startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
                    }
                })
                .action("Nanti", null, false, false, null)
                .show();
    }

    // --- choosing the packages ------------------------------------------------------------------------

    /** The system file picker, several files at once, opening on Download. */
    void pickPackages() {
        if (busy) return;
        if (!AppFiles.hasFileAccess()) {
            requireAccess();
            return;
        }
        final Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
        i.putExtra(DocumentsContract.EXTRA_INITIAL_URI,
                DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:Download"));
        i.putExtra("android.content.extra.SHOW_ADVANCED", true);
        i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        try {
            startActivityForResult(i, REQUEST_PKGS);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, "HP ini tidak punya pemilih file.", Toast.LENGTH_LONG).show();
        }
    }

    /** A driver package (Pengaturan > Driver GPU > Impor driver), any file: the zip itself is checked. */
    void pickDriverZip() {
        if (!AppFiles.hasFileAccess()) {
            requireAccess();
            return;
        }
        final Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(DocumentsContract.EXTRA_INITIAL_URI,
                DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:Download"));
        try {
            startActivityForResult(i, REQUEST_DRIVER_ZIP);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, "HP ini tidak punya pemilih file.", Toast.LENGTH_LONG).show();
        }
    }

    /**
     * B4S FRAMEGEN (Pengaturan > Grafis > Impor Lossless.dll): the player's own Lossless.dll through the system file
     * picker (Storage Access Framework, no storage permission needed); SettingsPage copies and checks it.
     */
    void pickFramegenDll() {
        final Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(DocumentsContract.EXTRA_INITIAL_URI,
                DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:Download"));
        try {
            startActivityForResult(i, REQUEST_FRAMEGEN_DLL);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, "HP ini tidak punya pemilih file.", Toast.LENGTH_LONG).show();
        }
    }

    /**
     * B4S SAVE (Pengaturan > Data game > Impor Save): a zip (a Backup Save zip, a decrypted PS4 save from Apollo Save
     * Tool or Save Wizard, a PC port save folder zipped) or BSR4_SUMERAGI.DAT; SaveManager reads and checks it.
     */
    void pickSaveFile() {
        final Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(DocumentsContract.EXTRA_INITIAL_URI,
                DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:Download"));
        i.putExtra("android.content.extra.SHOW_ADVANCED", true);
        try {
            startActivityForResult(i, REQUEST_SAVE_FILE);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, "HP ini tidak punya pemilih file.", Toast.LENGTH_LONG).show();
        }
    }

    /** B4S SAVE: a save folder (PS4/APOLLO/<user>_CUSA01159_<dir>, the PC port's user/savedata). */
    void pickSaveFolder() {
        final Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        i.putExtra("android.content.extra.SHOW_ADVANCED", true);
        try {
            startActivityForResult(i, REQUEST_SAVE_TREE);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, "HP ini tidak punya pemilih folder.", Toast.LENGTH_LONG).show();
        }
    }

    /**
     * B4S SAVE: ends the game in the background (its progress since the last save is lost), then runs `then` once the
     * process is gone (it may be null).
     */
    void closeGameThen(Runnable then) {
        final int pid = gameProcess();
        if (pid != 0) {
            CrashReport.leavingOnPurpose(this, pid);
            android.os.Process.killProcess(pid);
        }
        busy = true;
        refresh();
        main.postDelayed(() -> {
            busy = false;
            refresh();
            if (gameProcess() != 0) {
                Toast.makeText(this, "Game belum tertutup. Coba lagi sebentar lagi.", Toast.LENGTH_LONG).show();
                return;
            }
            if (then != null) then.run();
        }, pid != 0 ? 800 : 0);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if ((requestCode == REQUEST_SAVE_FILE || requestCode == REQUEST_SAVE_TREE) && resultCode == RESULT_OK && data != null
                && data.getData() != null) {
            settingsPage.saves().importUri(data.getData(), requestCode == REQUEST_SAVE_TREE);
            return;
        }
        if (requestCode == REQUEST_DRIVER_ZIP && resultCode == RESULT_OK && data != null && data.getData() != null) {
            settingsPage.importZip(data.getData());
            return;
        }
        if (requestCode == REQUEST_FRAMEGEN_DLL && resultCode == RESULT_OK && data != null && data.getData() != null) {
            settingsPage.importFramegenDll(data.getData());
            return;
        }
        if (requestCode != REQUEST_PKGS || resultCode != RESULT_OK || data == null) return;
        final List<Uri> uris = new ArrayList<>();
        if (data.getClipData() != null) {
            for (int k = 0; k < data.getClipData().getItemCount(); k++) uris.add(data.getClipData().getItemAt(k).getUri());
        } else if (data.getData() != null) {
            uris.add(data.getData());
        }
        if (!uris.isEmpty()) checkPicked(uris);
    }

    /** Each picked file: its grant kept, its header read (title, version, fake-signed), its place taken. */
    private void checkPicked(List<Uri> uris) {
        busy = true;
        refresh();
        final ProgressBar bar = progressBar();
        bar.setIndeterminate(true);
        final Sheet wait = new Sheet(this, "Memeriksa file", "Membaca header " + uris.size() + " file…").view(bar).cancelable(false);
        wait.show();
        new Thread(() -> {
            final List<String[]> lines = new ArrayList<>(); // {name, text, ok}
            final GameSource source = GameSource.load(this);
            for (Uri u : uris) {
                String name = u.getLastPathSegment();
                long size = -1;
                try (Cursor c = getContentResolver().query(u, new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE}, null, null, null)) {
                    if (c != null && c.moveToFirst()) {
                        name = c.getString(0);
                        if (!c.isNull(1)) size = c.getLong(1);
                    }
                } catch (RuntimeException ignored) {
                    // the name stays the address's last part
                }
                GamePreparer.Checked checked;
                try (FileInputStream in = stream(getContentResolver().openFileDescriptor(u, "r"))) {
                    final FileChannel ch = in.getChannel();
                    if (size < 0) size = ch.size();
                    checked = ch.size() > 0 ? GamePreparer.check(ch, name) : null;
                    if (checked == null) throw new IOException("bukan file biasa (simpan file-nya di memori HP dulu)");
                } catch (IOException | RuntimeException e) {
                    lines.add(new String[] {name, "Tidak bisa dibaca: " + e.getMessage(), "0"});
                    continue;
                }
                if (checked.problem != null) {
                    lines.add(new String[] {name, checked.problem, "0"});
                    continue;
                }
                try {
                    getContentResolver().takePersistableUriPermission(u, Intent.FLAG_GRANT_READ_URI_PERMISSION);
                } catch (SecurityException e) {
                    lines.add(new String[] {name, "Lokasi file ini tidak bisa diingat. Pindahkan ke memori HP (misalnya Download) lalu pilih lagi.", "0"});
                    continue;
                }
                final String title = checked.info.title != null ? checked.info.title : "";
                source.put(new GameSource.Pkg(u.toString(), name, checked.role, checked.info.titleId,
                        checked.info.appVersion != null ? checked.info.appVersion : "?", checked.info.contentId, title, size));
                final String what = GamePreparer.ROLE_BASE.equals(checked.role) ? "game dasar"
                        : GamePreparer.ROLE_UPDATE.equals(checked.role) ? "update" : "DLC";
                lines.add(new String[] {name, what + " " + checked.info.titleId + " v" + checked.info.appVersion + " · "
                        + GameSource.gb(size), "1"});
                if (GamePreparer.ROLE_BASE.equals(checked.role)) saveIcon(u);
            }
            source.save(this);
            main.post(() -> {
                wait.dismiss();
                busy = false;
                refresh();
                showPickResult(lines, source);
            });
        }, "b4s:check").start();
    }

    /** The base game's icon0.png from its PKG entries, for the start screen (a few hundred KB). */
    private void saveIcon(Uri u) {
        try (FileInputStream in = stream(getContentResolver().openFileDescriptor(u, "r"));
             io.github.dezer04.b4s.pkg.PkgFileSystem fs = io.github.dezer04.b4s.pkg.PkgFileSystem.open(in.getChannel(), "base", 4)) {
            final io.github.dezer04.b4s.pkg.PkgNode n = fs.stat("sce_sys/icon0.png");
            if (n == null) return;
            final File out = AppFiles.iconFile(this);
            if (!out.getParentFile().isDirectory() && !out.getParentFile().mkdirs()) return;
            try (InputStream s = fs.openStream(n); OutputStream o = new FileOutputStream(out)) {
                final byte[] buf = new byte[1 << 16];
                int k;
                while ((k = s.read(buf)) > 0) o.write(buf, 0, k);
            }
        } catch (IOException | RuntimeException e) {
            android.util.Log.w("B4S/app", "icon: " + e);
        }
    }

    private void showPickResult(List<String[]> lines, GameSource source) {
        final boolean complete = source.base() != null && source.update() != null;
        final Sheet s = new Sheet(this, "File dipilih", null);
        for (String[] l : lines) {
            if ("1".equals(l[2])) s.step("✓", l[0], l[1]);
            else s.warning(l[0], l[1]);
        }
        if (source.base() == null) s.paragraph("Masih perlu: game dasar (base game) CUSA01159.");
        if (source.update() == null) s.paragraph("Masih perlu: update 01.02 (wajib).");
        if (complete) {
            s.action("Siapkan Sekarang", null, true, false, () -> prepare(false));
            s.action("Nanti", null, false, false, null);
        } else {
            s.action("Pilih File Lagi", null, true, false, this::pickPackages);
            s.action("Tutup", null, false, false, null);
        }
        s.show();
    }

    /** Forgets every chosen package (their grants too); what was prepared stays until the next preparation. */
    void clearPackages() {
        final GameSource s = GameSource.load(this);
        for (GameSource.Pkg p : s.pkgs) {
            try {
                getContentResolver().releasePersistableUriPermission(Uri.parse(p.uri), Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (RuntimeException ignored) {
                // already gone
            }
        }
        s.pkgs.clear();
        s.save(this);
        GameSource.clearPrepared(this);
        refresh();
    }

    // --- preparing ----------------------------------------------------------------------------------------

    /**
     * The step before the first start: for packages, how to load them (read in place, or unpack once with
     * the space shown first) unless `again` keeps the chosen way, then GamePreparer; for a game folder,
     * boot-linked.bin from it.
     */
    void prepare(boolean again) {
        if (busy) return;
        if (!AppFiles.hasFileAccess()) {
            requireAccess();
            return;
        }
        final GameSource source = GameSource.load(this);
        if (source.kind() == GameSource.Kind.FOLDER) {
            run("Menyiapkan game", null);
            return;
        }
        if (source.base() == null || source.update() == null) {
            pickPackages();
            return;
        }
        if (again) {
            run("Menyiapkan game", source);
            return;
        }
        busy = true;
        refresh();
        new Thread(() -> {
            long need = -1;
            String error = null;
            try (FileInputStream bi = stream(source.base().open(this)); FileInputStream ui = stream(source.update().open(this))) {
                need = GamePreparer.gameBytes(new GamePreparer.Input(bi.getChannel(), source.base().name),
                        new GamePreparer.Input(ui.getChannel(), source.update().name));
            } catch (IOException e) {
                error = e.getMessage();
            }
            final long bytes = need;
            final String problem = error;
            main.post(() -> {
                busy = false;
                refresh();
                if (problem != null) {
                    LogShare.errorSheet(this, "File game tidak bisa dibuka", problem, null).show();
                    return;
                }
                chooseMode(source, bytes);
            });
        }, "b4s:size").start();
    }

    private void chooseMode(GameSource source, long bytes) {
        final long free = AppFiles.dataDir().getUsableSpace();
        final boolean fits = bytes + (512L << 20) < free;
        new Sheet(this, "Cara memuat game", "Keduanya memainkan game yang sama; save tetap aman.")
                .action("Baca langsung dari .pkg (disarankan)", "Tidak perlu ruang tambahan. File .pkg harus tetap di "
                        + "tempatnya. Siap dalam beberapa detik.", true, false, () -> {
                    source.mode = GamePreparer.MODE_READ;
                    source.save(this);
                    run("Menyiapkan game", source);
                })
                .action("Ekstrak sekali ke memori HP", "Butuh " + GameSource.gb(bytes) + ", tersedia " + GameSource.gb(free)
                        + (fits ? ". Lama (puluhan menit); setelahnya file .pkg boleh dipindah." : ". Ruang tidak cukup."),
                        false, false, () -> {
                    if (!fits) {
                        new Sheet(this, "Ruang tidak cukup", "Ekstrak butuh " + GameSource.gb(bytes + (512L << 20)) + ", tersedia "
                                + GameSource.gb(free) + ". Kosongkan ruang, atau pilih Baca langsung dari .pkg.")
                                .action("OK", null, true, false, null).show();
                        return;
                    }
                    source.mode = GamePreparer.MODE_EXTRACT;
                    source.save(this);
                    run("Mengekstrak game", source);
                })
                .action("Batal", null, false, false, null)
                .show();
    }

    /** Runs a preparation (packages: GamePreparer; null: boot-linked.bin from the game folder) with its progress. */
    private void run(String title, GameSource source) {
        busy = true;
        refresh();
        final ProgressBar bar = progressBar();
        final TextView label = Ui.text(this, "Mulai…", 13.5f, Ui.SECONDARY);
        final LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(bar, Ui.matchWidth(0));
        box.addView(label, Ui.matchWidth(dp(6)));
        final AtomicBoolean cancel = new AtomicBoolean();
        final Sheet sheet = new Sheet(this, title, "Biarkan aplikasi terbuka sampai selesai.").view(box).cancelable(false);
        sheet.actionStay("Batal", true, b -> {
            cancel.set(true);
            b.setText("Menghentikan…");
            label.setText("Menghentikan… (bagian yang sudah selesai disimpan)");
        });
        sheet.show();
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        new Thread(() -> {
            String failure = null, detail = null;
            boolean cancelled = false;
            try (PrintWriter log = prepareLog()) {
                log.println("B4S-Android " + BuildConfig.VERSION_NAME + " (" + BuildConfig.VERSION_CODE + ") prepare, "
                        + new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT).format(new Date()));
                log.println("device: " + android.os.Build.MANUFACTURER + " " + android.os.Build.MODEL + ", API " + android.os.Build.VERSION.SDK_INT);
                final GamePreparer.Listener listener = new GamePreparer.Listener() {
                    @Override
                    public void step(String step, int percent) {
                        main.post(() -> {
                            if (cancel.get()) return;
                            bar.setIndeterminate(false);
                            bar.setProgress(percent * 10);
                            label.setText(step);
                        });
                    }

                    @Override
                    public void log(String line) {
                        log.println(line);
                        log.flush();
                    }
                };
                try {
                    listener.step("Memasang file boot bawaan aplikasi", 1);
                    log.println("bundled boot files written: " + BootFiles.installBundled(this, AppFiles.bootDir()));
                    if (source == null) {
                        prepareFolder(listener);
                    } else {
                        log.println("source: " + source.describeForLog(this));
                        preparePackages(source, listener, cancel);
                        source.markPrepared(this);
                    }
                    log.println("done");
                } catch (GamePreparer.Problem e) {
                    cancelled = e.kind == GamePreparer.Problem.Kind.CANCELLED;
                    failure = e.getMessage();
                    detail = e.detail;
                    log.println("problem " + e.kind + ": " + e.getMessage() + (e.detail != null ? " / " + e.detail : ""));
                } catch (IOException | RuntimeException | OutOfMemoryError e) {
                    failure = "Gagal: " + e.getMessage();
                    detail = String.valueOf(e);
                    e.printStackTrace(log);
                }
            }
            final String error = failure, why = detail;
            final boolean stopped = cancelled;
            main.post(() -> {
                busy = false;
                getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                sheet.dismiss();
                refresh();
                if (stopped) {
                    Toast.makeText(this, "Dihentikan. Siapkan lagi untuk melanjutkan.", Toast.LENGTH_LONG).show();
                } else if (error != null) {
                    LogShare.errorSheet(this, "Game belum bisa disiapkan", error, why).show();
                } else {
                    Toast.makeText(this, "Game siap dimainkan.", Toast.LENGTH_LONG).show();
                }
            });
        }, "b4s:prepare").start();
    }

    /** /sdcard/B4S/logs/prepare.log for "Kirim log" (a PrintWriter that drops lines when it can't write). */
    private PrintWriter prepareLog() {
        try {
            final File d = AppFiles.logDir();
            if (!d.isDirectory() && !d.mkdirs()) throw new IOException("no " + d);
            return new PrintWriter(new FileOutputStream(new File(d, "prepare.log")), true);
        } catch (IOException e) {
            return new PrintWriter(new OutputStream() {
                @Override
                public void write(int b) {
                }
            });
        }
    }

    private void preparePackages(GameSource source, GamePreparer.Listener listener, AtomicBoolean cancel) throws IOException {
        final List<FileInputStream> streams = new ArrayList<>();
        try {
            final GamePreparer.Input base = input(source.base(), streams);
            final GamePreparer.Input update = input(source.update(), streams);
            final List<GamePreparer.Input> dlc = new ArrayList<>();
            for (GameSource.Pkg p : source.dlc()) dlc.add(input(p, streams));
            final GamePreparer.Paths paths = new GamePreparer.Paths();
            paths.bootDir = AppFiles.bootDir();
            paths.indexFile = AppFiles.pkgIndex(this);
            paths.smallDir = AppFiles.smallDir(this);
            paths.gameDir = AppFiles.gameDir();
            paths.dlcDir = AppFiles.dlcDir();
            paths.noDlcProfile = new File(AppFiles.bootDir(), "content-nodlc.bin");
            paths.dlcProfile = AppFiles.dlcProfile();
            paths.tempDir = new File(getCacheDir(), "prepare");
            if (!AppFiles.pkgDir(this).isDirectory() && !AppFiles.pkgDir(this).mkdirs()) throw new IOException("no " + AppFiles.pkgDir(this));
            GameSource.clearPrepared(this);
            GamePreparer.prepare(base, update, dlc, source.mode, paths, listener, cancel);
            final File icon = new File(source.mode == GamePreparer.MODE_READ ? paths.smallDir : paths.gameDir, "sce_sys/icon0.png");
            if (icon.isFile()) copy(icon, AppFiles.iconFile(this));
        } finally {
            for (FileInputStream s : streams) closeQuietly(s);
        }
    }

    /**
     * A picked file as a stream (and its channel, for positional reads) that owns the descriptor: closing it
     * closes the ParcelFileDescriptor once (closing both would close the fd twice, which fdsan reports).
     */
    static FileInputStream stream(ParcelFileDescriptor pfd) throws IOException {
        if (pfd == null) throw new IOException("tidak bisa dibuka");
        return new ParcelFileDescriptor.AutoCloseInputStream(pfd);
    }

    private GamePreparer.Input input(GameSource.Pkg p, List<FileInputStream> streams) throws IOException {
        final FileInputStream in = stream(p.open(this));
        streams.add(in);
        if (in.getChannel().size() != p.size && p.size > 0) {
            throw new GamePreparer.Problem(GamePreparer.Problem.Kind.CORRUPT, p.name + " berubah ukuran sejak dipilih. Pilih file-nya lagi.",
                    null);
        }
        return new GamePreparer.Input(in.getChannel(), p.name);
    }

    /** The adb tests' game folder: boot-linked.bin from it (BootLinker), checked against the tested file. */
    private void prepareFolder(GamePreparer.Listener listener) throws IOException {
        final BootStatus st = BootFiles.status(AppFiles.gameDir(), AppFiles.bootDir());
        if (!st.canGenerate()) {
            throw new GamePreparer.Problem(GamePreparer.Problem.Kind.CORRUPT, "Folder game " + AppFiles.gameDir()
                    + " tidak lengkap: " + String.join("; ", st.gameProblems), null);
        }
        try {
            final BootLinker.Result r = BootFiles.generate(AppFiles.gameDir(), AppFiles.bootDir(),
                    (step, percent) -> listener.step("Membuat boot-linked.bin", percent));
            listener.log("boot-linked.bin: " + r.sha256 + (r.verified ? " (the tested v1.02 file)" : " NOT verified: " + r.notes));
            if (!r.verified) {
                throw new GamePreparer.Problem(GamePreparer.Problem.Kind.BOOT_MISMATCH, "boot-linked.bin dari folder game tidak sama "
                        + "dengan file versi 01.02 yang sudah diuji. Pastikan folder berisi game 01.02 yang tidak dimodifikasi.",
                        String.join("; ", r.notes));
            }
            final File icon = new File(AppFiles.gameDir(), "sce_sys/icon0.png");
            if (icon.isFile()) copy(icon, AppFiles.iconFile(this));
        } catch (BootException e) {
            throw new GamePreparer.Problem(GamePreparer.Problem.Kind.CORRUPT, "boot-linked.bin tidak bisa dibuat: " + e.getMessage(), null);
        }
    }

    /** Our small boot files from the APK's assets, once per installed APK (BootFiles.installBundled). */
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

    // --- playing --------------------------------------------------------------------------------------------

    /** Play: the packages still there, the GPU notice (once per GPU), then the game. */
    private void play() {
        final GameSource s = GameSource.load(this);
        busy = true;
        refresh();
        new Thread(() -> {
            String missing = null;
            if (s.kind() == GameSource.Kind.PACKAGES && s.mode == GamePreparer.MODE_READ) {
                for (GameSource.Pkg p : new GameSource.Pkg[] {s.base(), s.update()}) {
                    try (ParcelFileDescriptor pfd = p.open(this)) {
                        if (pfd.getStatSize() != p.size) missing = p.name + " berubah ukuran sejak disiapkan.";
                    } catch (IOException e) {
                        missing = p.name + ": " + e.getMessage();
                    }
                    if (missing != null) break;
                }
            }
            final String gpu = DeviceInfo.gpuName(this);
            final String problem = missing;
            main.post(() -> {
                busy = false;
                refresh();
                if (problem != null) {
                    new Sheet(this, "File .pkg tidak ditemukan", problem + " Pilih file-nya lagi di Pengaturan > Data game, lalu siapkan ulang.")
                            .action("Pilih File", null, true, false, this::pickPackages)
                            .action("Tutup", null, false, false, null).show();
                    return;
                }
                // B4S, 2026-12-07: an ARMv8.0 CPU (Snapdragon 680 class) cannot run the native code at all (SIGILL).
                if (!DeviceInfo.cpuSupported()) {
                    new Sheet(this, "CPU HP ini belum didukung", "Prosesor HP ini (ARMv8.0, misalnya Snapdragon 460/662/665/680/685 "
                            + "atau Helio G35/G37) tidak punya instruksi yang dipakai game ini, jadi game langsung tertutup saat dibuka.")
                            .action("Tutup", null, true, false, null).show();
                    return;
                }
                // B4S, 2026-12-07: soulexit PanVK 1.0.004 drew skinned models as long spikes on two Mali-G52 testers'
                // phones; faux123 v1.1.9 drew them right. Offer the switch (once per choice) when faux123 is installed.
                final DriverManager.Installed chosen = DeviceInfo.bifrostMali(gpu) ? DriverManager.find(AppFiles.driverChoice(this)) : null;
                if (chosen != null && chosen.label().toLowerCase(java.util.Locale.ROOT).contains("soulexit")
                        && !chosen.value.equals(AppFiles.prefs(this).getString("soulexit_warned", null))) {
                    AppFiles.prefs(this).edit().putString("soulexit_warned", chosen.value).apply();
                    DriverManager.Installed faux = null;
                    for (DriverManager.Installed d : DriverManager.list()) {
                        if (d.label().toLowerCase(java.util.Locale.ROOT).contains("faux123") && d.label().contains("1.1.9")) faux = d;
                    }
                    final DriverManager.Installed better = faux;
                    final Sheet swap = new Sheet(this, "Driver soulexit kurang cocok", "Di Mali-G52, driver soulexit membuat model karakter "
                            + "tampil rusak (melar seperti duri). PanVK faux123 v1.1.9 menampilkannya dengan benar."
                            + (better == null ? " Impor faux123 v1.1.9 di Pengaturan > Driver GPU." : ""));
                    if (better != null) {
                        swap.action("Ganti ke faux123", null, true, false, () -> {
                            AppFiles.prefs(this).edit().putString("driver", better.value).apply();
                            launchChecked();
                        });
                    }
                    swap.action("Tetap Main", null, better == null, false, this::launchChecked).show();
                    return;
                }
                final String gpuProblem = DeviceInfo.gpuProblem(this, gpu);
                final android.content.SharedPreferences prefs = AppFiles.prefs(this);
                if (gpuProblem != null && !gpu.equals(prefs.getString("gpu_warned", null))) {
                    prefs.edit().putString("gpu_warned", gpu).apply();
                    new Sheet(this, "GPU ini mungkin tidak didukung", gpuProblem)
                            .action("Tetap Main", null, true, false, this::launchChecked)
                            .action("Batal", null, false, false, null).show();
                    return;
                }
                launchChecked();
            });
        }, "b4s:play").start();
    }

    private void launch() {
        startActivity(new Intent(this, GameActivity.class));
    }

    /** Available memory under which Main shows the memory notice first (decimal GB, as the notice says it). */
    static final long MEMORY_WARN_BYTES = 3_000_000_000L;

    /** The memory now (ActivityManager), or null. */
    static android.app.ActivityManager.MemoryInfo memoryInfo(android.content.Context c) {
        final android.app.ActivityManager am = c.getSystemService(android.app.ActivityManager.class);
        if (am == null) return null;
        final android.app.ActivityManager.MemoryInfo info = new android.app.ActivityManager.MemoryInfo();
        am.getMemoryInfo(info);
        return info;
    }

    /** Little memory free: under MEMORY_WARN_BYTES, or the system's low-memory flag (the notice before Main, Beranda). */
    static boolean memoryLow(android.app.ActivityManager.MemoryInfo info) {
        return info.lowMemory || info.availMem < MEMORY_WARN_BYTES;
    }

    /**
     * B4S, 2026-12-06 (docs/research/memory-footprint.md): with little memory free the phone reclaims it in the
     * middle of battles (10-14 fps for up to a minute, other apps closed and started again); with the other apps
     * closed it did not happen. Under 3 GB available (or the system's low-memory flag) a notice comes first:
     * Lanjutkan starts the game anyway, Batal goes back; "Jangan tampilkan lagi" turns it off (Pengaturan has it
     * too). It never stops the game from starting. Not asked when a running game is brought back, nor for the
     * scripted tests (autostart).
     */
    private void launchChecked() {
        if (!AppFiles.memoryWarning(this)) {
            launch();
            return;
        }
        final android.app.ActivityManager.MemoryInfo info = memoryInfo(this);
        if (info == null || !memoryLow(info)) {
            launch();
            return;
        }
        android.util.Log.i("B4S/app", "memory notice: available " + (info.availMem >> 20) + " MB of " + (info.totalMem >> 20)
                + " MB, low " + info.lowMemory + " (threshold " + (info.threshold >> 20) + " MB)");
        final boolean[] never = {false};
        final LinearLayout row = new LinearLayout(this);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp(8), 0, dp(4));
        final TextView rowText = Ui.text(this, "Jangan tampilkan lagi", 13.5f, Ui.SECONDARY);
        final LinearLayout.LayoutParams textParams = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        textParams.rightMargin = dp(12);
        row.addView(rowText, textParams);
        row.addView(Ui.toggle(this, false));
        row.setBackground(Ui.touchBox(this, 0, 0, Ui.RADIUS_CONTROL));
        row.setOnClickListener(v -> {
            never[0] = !never[0];
            row.removeViewAt(1);
            row.addView(Ui.toggle(this, never[0]));
        });
        final Runnable remember = () -> {
            if (never[0]) AppFiles.prefs(this).edit().putBoolean("memory_warn", false).apply();
        };
        new Sheet(this, "Memori HP hampir penuh", "Tersedia " + GameSource.gb(info.availMem) + " dari "
                + GameSource.gb(info.totalMem) + " RAM" + (info.lowMemory ? " (sistem sedang kekurangan memori)" : "") + ".")
                .paragraph("Tutup aplikasi lain dulu (tombol Recent → Hapus semua) agar battle tidak patah-patah. Kalau memori "
                        + "kurang, HP menutup dan membuka ulang aplikasi di tengah battle, dan frame rate turun.")
                .view(row)
                .action("Lanjutkan", null, true, false, () -> {
                    remember.run();
                    launch();
                })
                .action("Batal", null, false, false, remember)
                .onCancel(remember)
                .show();
    }

    /** Ends the game in the background (after asking) and starts a new one. */
    void confirmRestart() {
        final int pid = gameProcess();
        if (pid == 0) {
            refresh();
            return;
        }
        new Sheet(this, "Main ulang?", "Game yang berjalan di latar belakang ditutup dan dimulai dari awal. Progres sejak save "
                + "terakhir hilang.")
                .action("Main Ulang", null, true, false, () -> {
                    CrashReport.leavingOnPurpose(this, pid);
                    android.os.Process.killProcess(pid);
                    busy = true;
                    refresh();
                    // The old process must be gone before the new game starts in a process of its own.
                    main.postDelayed(() -> {
                        busy = false;
                        refresh();
                        if (state() == State.READY) play();
                    }, 800);
                })
                .action("Batal", null, false, false, null).show();
    }

    /** The game's process (":game") while it runs, else 0. */
    private int gameProcess() {
        final android.app.ActivityManager am = getSystemService(android.app.ActivityManager.class);
        final List<android.app.ActivityManager.RunningAppProcessInfo> all = am != null ? am.getRunningAppProcesses() : null;
        if (all != null) {
            for (android.app.ActivityManager.RunningAppProcessInfo p : all) {
                if ((getPackageName() + ":game").equals(p.processName)) return p.pid;
            }
        }
        return 0;
    }

    /**
     * A setting that only a new start of the game takes (the GPU driver): while a game still runs in the
     * background, Main would bring that one back, so ask to close it now.
     */
    void settingChangedNeedsRestart(String what) {
        final int pid = gameProcess();
        if (pid == 0) return;
        new Sheet(this, what + " diganti", "Game masih berjalan di latar belakang dengan pengaturan lama. Tutup game sekarang "
                + "supaya Main memulainya lagi dengan " + what.toLowerCase(Locale.ROOT) + " yang baru? Progres sejak save terakhir hilang.")
                .action("Tutup Game", null, true, false, () -> {
                    CrashReport.leavingOnPurpose(this, pid);
                    android.os.Process.killProcess(pid);
                })
                .action("Nanti", null, false, false, null).show();
    }

    /**
     * The last run ended badly or its GPU stalled (CrashReport): what happened, "Kirim Log", and what to try:
     * the other GPU driver (the phone's own after Turnip or a custom driver; the bundled Turnip after the
     * phone's own, on an Adreno), and Mode aman after a failure.
     */
    private void crashNotice(CrashReport.Report r) {
        final StringBuilder body = new StringBuilder();
        if (r.what != null) body.append(r.what);
        if (r.stallDriver != null) {
            if (body.length() > 0) body.append("\n\n");
            body.append(String.format(Locale.ROOT, "GPU sempat macet %d kali, sampai %.0f detik, dengan %s.", r.stallCount,
                    r.stallSeconds, "system".equals(r.stallDriver) ? "driver bawaan HP" : "custom".equals(r.stallDriver)
                            ? "driver custom" : "driver Turnip bawaan"));
        }
        final Sheet s = new Sheet(this, r.what != null ? "Game tertutup tiba-tiba" : "Game sempat macet", body.toString());
        final String tail = AppFiles.hasFileAccess() ? AppFiles.logTail(6) : null;
        if (tail != null) s.note(tail);
        s.paragraph("Kirim log ke pengembang supaya bisa diperbaiki.");
        s.action("Kirim Log", null, true, false, () -> LogShare.share(this));
        final boolean onSystem = AppFiles.DRIVER_SYSTEM.equals(AppFiles.effectiveDriver(this));
        final String gpu = AppFiles.prefs(this).getString("gpu_name", "");
        if (r.vulkanTooOld && DeviceInfo.isAdreno(gpu)) {
            // B4S (0.1.2): the driver in use had no Vulkan 1.3; Turnip has it on an Adreno.
            s.action("Pakai Turnip", "Driver Turnip bawaan aplikasi (Vulkan 1.3+). Bisa diganti lagi di Pengaturan > Driver GPU.",
                    true, false, () -> {
                        AppFiles.prefs(this).edit().putString("driver", AppFiles.DRIVER_BUNDLED).apply();
                        refresh();
                    });
        } else if (!onSystem && DeviceInfo.systemVulkanUsable(this)) {
            s.action("Coba Driver bawaan HP", "Pakai driver GPU dari HP ini. Bisa diganti lagi di Pengaturan > Driver GPU.",
                    false, false, () -> {
                        AppFiles.prefs(this).edit().putString("driver", AppFiles.DRIVER_SYSTEM).apply();
                        refresh();
                    });
        } else if (DeviceInfo.isAdreno(gpu)) {
            s.action("Coba Driver Turnip", "Pakai driver Turnip bawaan aplikasi. Bisa diganti lagi di Pengaturan > Driver GPU.",
                    false, false, () -> {
                        AppFiles.prefs(this).edit().putString("driver", AppFiles.DRIVER_BUNDLED).apply();
                        refresh();
                    });
        }
        if (r.failed && !AppFiles.safeMode(this)) {
            s.action("Coba Mode Aman", "Main tanpa kode native (lebih lambat). Bisa dimatikan lagi di Pengaturan.", false, false, () -> {
                AppFiles.prefs(this).edit().putBoolean("safe_mode", true).apply();
                refresh();
            });
        }
        s.action("Tutup", null, false, false, null).show();
    }

    // --- pieces ---------------------------------------------------------------------------------------------

    ProgressBar progressBar() {
        final ProgressBar bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setProgressTintList(ColorStateList.valueOf(Ui.ACCENT));
        bar.setProgressBackgroundTintList(ColorStateList.valueOf(Ui.RAISED));
        bar.setIndeterminateTintList(ColorStateList.valueOf(Ui.ACCENT));
        bar.setMax(1000);
        return bar;
    }

    boolean busy() {
        return busy;
    }

    static void copy(File from, File to) throws IOException {
        final File dir = to.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        try (InputStream in = new FileInputStream(from); OutputStream o = new FileOutputStream(to)) {
            final byte[] buf = new byte[1 << 16];
            int n;
            while ((n = in.read(buf)) > 0) o.write(buf, 0, n);
        }
    }

    private static void closeQuietly(java.io.Closeable c) {
        try {
            if (c != null) c.close();
        } catch (IOException ignored) {
            // read-only
        }
    }

    int dp(int v) {
        return Ui.dp(this, v);
    }
}
