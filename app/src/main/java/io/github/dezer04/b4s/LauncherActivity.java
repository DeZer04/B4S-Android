package io.github.dezer04.b4s;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.res.ColorStateList;
import android.content.res.Configuration;
import android.database.Cursor;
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

import io.github.dezer04.b4s.art.ArtExtractor;
import io.github.dezer04.b4s.art.ArtStore;
import io.github.dezer04.b4s.boot.BootException;
import io.github.dezer04.b4s.boot.BootFiles;
import io.github.dezer04.b4s.boot.BootLinker;
import io.github.dezer04.b4s.boot.BootStatus;
import io.github.dezer04.b4s.pkg.DlcImport;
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
    private static final int REQUEST_TOUCH_LAYOUT = 6; // B4S, 2026-12-07: Edit layout tombol (LayoutEditorActivity)
    private static final int REQUEST_DLC = 8; // B4S, 2026-12-08: Tambah DLC, add-on packages only
    private static final int REQUEST_GAME_FOLDER = 9; // B4S, 2026-12-08: Pilih Folder Game, an unpacked dump anywhere
    private static final int REQUEST_DLC_FOLDER = 10; // B4S, 2026-12-09: Tambah DLC › Pilih Folder DLC, unpacked add-ons
    private static final int REQUEST_UPDATE_FOLDER = 11; // B4S, 2026-12-11 (mixed source): Pilih Folder Update, an unpacked 01.02 update
    /** The pages: the bar at the top in portrait, the rail on the left in landscape. */
    static final int TAB_HOME = 0, TAB_SETTINGS = 1, TAB_ABOUT = 2;
    private static final int[] TAB_NAMES = {R.string.nav_tab_home, R.string.nav_tab_settings, R.string.nav_tab_about};
    private static final int[] TAB_ICONS = {R.drawable.ic_home, R.drawable.ic_sliders, R.drawable.ic_info};
    /** The public repository (since 2026-12-08): its releases and the GPL source. */
    static final String SOURCE_URL = "https://github.com/PotatoRecomp/B4S-Android";
    /** B4S, 2026-12-09 (as the sibling Utage port): the owner's support page. */
    static final String SAWERIA_URL = "https://saweria.co/deozz";
    /** Saweria's own orange, so the support button stands apart from the red Main button. */
    static final int SAWERIA_COLOR = 0xFFF2A31A;
    /** B4S, 2026-12-11 (owner): the owner's PayPal, beside Saweria (supporters outside Indonesia). */
    static final String PAYPAL_URL = "https://paypal.me/dezerox";
    /** PayPal's own blue; its white text reads at 5.2:1 (4.5:1 on the focused, lighter fill). */
    static final int PAYPAL_COLOR = 0xFF0070BA;

    /** Saweria's button: its orange with dark text. */
    static LinearLayout saweriaButton(Activity activity) {
        return supportButton(activity, R.string.launch_saweria_button, SAWERIA_URL, SAWERIA_COLOR, 0xFF1F1405);
    }

    /** B4S, 2026-12-11 (owner): PayPal's button, its blue with white text. */
    static LinearLayout paypalButton(Activity activity) {
        return supportButton(activity, R.string.launch_paypal_button, PAYPAL_URL, PAYPAL_COLOR, 0xFFFFFFFF);
    }

    /** A support button in its site's colour (focused: lighter, with the gold ring) that opens `url` in the browser. */
    private static LinearLayout supportButton(Activity activity, int label, String url, int fill, int text) {
        final LinearLayout button = Ui.button(activity, 0, Lang.t(label), Ui.PLAIN, v -> {
            try {
                activity.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)));
            } catch (ActivityNotFoundException e) {
                // No browser: the address, so the tap does not just do nothing.
                Toast.makeText(activity, url, Toast.LENGTH_LONG).show();
            }
        });
        button.setBackground(Ui.touchBox(activity, fill, 0, Ui.RADIUS_CONTROL + 2));
        Ui.label(button).setTextColor(text);
        return button;
    }

    /**
     * B4S, 2026-12-11 (owner): the support buttons, under Main (Beranda) and in Tentang: Saweria then PayPal, side by
     * side at equal widths, or one above the other (Saweria first) where the width is under 360 dp or a label would not
     * fit on one line in half of it (a narrow phone in portrait, Tentang's card on one, a large font size).
     */
    static View supportButtons(Activity activity) {
        return new SupportPair(activity);
    }

    /** {@link #supportButtons}: a row or a column of the two, chosen again at each measure (a turn, a new width). */
    private static final class SupportPair extends ViewGroup {
        /** Narrower than this the pair stacks, whatever its labels. */
        private static final int ROW_MIN_DP = 360;
        private final int gap;
        private boolean row;

        SupportPair(Activity activity) {
            super(activity);
            gap = Ui.dp(activity, 8);
            for (LinearLayout b : new LinearLayout[] {saweriaButton(activity), paypalButton(activity)}) {
                // 12 dp at the sides, not a lone button's 18: both labels fit side by side from 360 dp (Bahasa
                // Indonesia's "Dukung lewat PayPal", the longest, takes 173 dp of the 176 each gets there).
                b.setPadding(Ui.dp(activity, 12), b.getPaddingTop(), Ui.dp(activity, 12), b.getPaddingBottom());
                addView(b);
            }
        }

        @Override
        protected void onMeasure(int widthSpec, int heightSpec) {
            final int free = MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED);
            int width = MeasureSpec.getSize(widthSpec) - getPaddingLeft() - getPaddingRight();
            if (MeasureSpec.getMode(widthSpec) == MeasureSpec.UNSPECIFIED) {
                // Nothing to share: a column, as wide as the wider button wants.
                width = 0;
                for (int i = 0; i < getChildCount(); i++) {
                    getChildAt(i).measure(free, free);
                    width = Math.max(width, getChildAt(i).getMeasuredWidth());
                }
                row = false;
            } else {
                // A row while each label fits its half on one line (measured without a limit: its one-line width).
                row = width >= Ui.dp(getContext(), ROW_MIN_DP);
                for (int i = 0; row && i < getChildCount(); i++) {
                    getChildAt(i).measure(free, free);
                    row = getChildAt(i).getMeasuredWidth() <= share(i, width);
                }
            }
            int height = 0;
            for (int i = 0; i < getChildCount(); i++) {
                final View b = getChildAt(i);
                b.measure(MeasureSpec.makeMeasureSpec(row ? share(i, width) : width, MeasureSpec.EXACTLY), free);
                height = row ? Math.max(height, b.getMeasuredHeight())
                        : height + (i > 0 ? gap : 0) + b.getMeasuredHeight();
            }
            if (row) { // both as tall as the taller
                for (int i = 0; i < getChildCount(); i++) {
                    getChildAt(i).measure(MeasureSpec.makeMeasureSpec(share(i, width), MeasureSpec.EXACTLY),
                            MeasureSpec.makeMeasureSpec(height, MeasureSpec.EXACTLY));
                }
            }
            setMeasuredDimension(resolveSize(width + getPaddingLeft() + getPaddingRight(), widthSpec),
                    resolveSize(height + getPaddingTop() + getPaddingBottom(), heightSpec));
        }

        /** Button `i`'s width in a row: half each, the odd pixel to the second. */
        private int share(int i, int width) {
            final int half = (width - gap) / 2;
            return i == 0 ? half : width - gap - half;
        }

        @Override
        protected void onLayout(boolean changed, int l, int t, int r, int b) {
            int x = getPaddingLeft(), y = getPaddingTop();
            for (int i = 0; i < getChildCount(); i++) {
                final View c = getChildAt(i);
                c.layout(x, y, x + c.getMeasuredWidth(), y + c.getMeasuredHeight());
                if (row) x += c.getMeasuredWidth() + gap;
                else y += c.getMeasuredHeight() + gap;
            }
        }
    }

    /**
     * B4S, 2026-12-09: Pengaturan › Lanjutan › Orientasi launcher (AppFiles.LAUNCHER_ORIENTATION_NAMES): with the phone
     * (the manifest's fullUser, which keeps the system's rotation lock), landscape either way up, or portrait. The
     * layout follows whichever it gets (onConfigurationChanged, arrange).
     */
    void applyOrientation() {
        final int which = AppFiles.launcherOrientation(this);
        final int wanted = which == AppFiles.LAUNCHER_LANDSCAPE ? ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
                : which == AppFiles.LAUNCHER_PORTRAIT ? ActivityInfo.SCREEN_ORIENTATION_USER_PORTRAIT
                : ActivityInfo.SCREEN_ORIENTATION_FULL_USER;
        if (getRequestedOrientation() != wanted) setRequestedOrientation(wanted);
    }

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
    /** B4S, 2026-12-08: Cek Update and the quiet check (Updater, UpdateFlow). */
    private UpdateFlow updates;
    /** Started by the scripted tests (autostart): no quiet update check for this launcher. */
    private boolean scripted;
    /** B4S, 2026-12-10 (agent I18N): the open page and settings section kept across recreate() (setLanguage). */
    private static final String STATE_TAB = "b4s_tab", STATE_SECTION = "b4s_section";
    /** B4S, 2026-12-10 (dev14): the first-run flow's page (FirstRunWizard), -1 when it is not open; kept the same way. */
    private static final String STATE_WIZARD = "b4s_wizard";
    /** B4S, 2026-12-10 (dev14): the first-run flow while it is open (in place of the tabs), else null. */
    private FirstRunWizard wizard;
    /** B4S, 2026-12-10 (dev14): the launcher with a gamepad (GamepadNav) and its hint bar. */
    private GamepadNav pad;

    /** B4S, 2026-12-10 (agent I18N): the launcher's language for this screen (Lang; setLanguage changes it). */
    @Override
    protected void attachBaseContext(android.content.Context base) {
        super.attachBaseContext(Lang.wrap(base));
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        updates = new UpdateFlow(this);
        SettingsMenu.level(this); // B4S, 2026-12-10 (dev14): Dasar or Lanjutan decided at the first start of this version
        Updater.clearCache(this); // what a download stopped by the process ending left
        applyOrientation();
        // B4S, 2026-12-10 (agent I18N): the page and settings section open before Android made this screen again (a
        // language chosen in Pengaturan › Lanjutan, the phone's language changed).
        if (savedInstanceState != null) tab = savedInstanceState.getInt(STATE_TAB, TAB_HOME);
        setContentView(page());
        if (savedInstanceState != null && tab == TAB_SETTINGS) {
            settingsMenu.show(savedInstanceState.getInt(STATE_SECTION, SettingsMenu.GRAPHICS));
        }
        // B4S, 2026-12-10 (dev14): the first-run flow (its language page first) on a new install, or again at the page it
        // was on (a language picked there makes the screen again). Never for the scripted tests (autostart).
        final int wizardStep = savedInstanceState != null ? savedInstanceState.getInt(STATE_WIZARD, -1) : -1;
        if (wizardStep >= 0) {
            openWizard(wizardStep);
        } else if (savedInstanceState == null && !getIntent().getBooleanExtra("autostart", false) && FirstRunWizard.wanted(this)) {
            openWizard(FirstRunWizard.resumeStep(this));
        }
        // The GPU's name, for the driver choice and the notices (a GLES context: off the main thread, once); Beranda
        // shows the driver it gives once it is known.
        new Thread(() -> {
            DeviceInfo.gpuName(this);
            runOnUiThread(this::refresh);
        }, "b4s:gpu-name").start();
    }

    @Override
    protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        out.putInt(STATE_TAB, tab);
        if (settingsMenu != null) out.putInt(STATE_SECTION, settingsMenu.section());
        out.putInt(STATE_WIZARD, wizard != null ? wizard.step() : -1);
    }

    /** B4S, 2026-12-10 (dev14): the first-run flow in place of the tabs, at `step`. */
    void openWizard(int step) {
        wizard = new FirstRunWizard(this, step);
        if (root != null) arrange(landscapeLayout);
    }

    /** B4S, 2026-12-10 (dev14): the first-run flow's page again (its step or the state changed). */
    void redrawWizard() {
        if (wizard != null && root != null) arrange(landscapeLayout);
    }

    /** B4S, 2026-12-10 (dev14): back to the tabs (Beranda) from the first-run flow. */
    void closeWizard() {
        wizard = null;
        tab = TAB_HOME;
        if (root != null) arrange(landscapeLayout);
        refresh();
    }

    @Override
    public void onBackPressed() {
        if (!back()) super.onBackPressed();
    }

    /**
     * B4S, 2026-12-10 (dev14; docs/research/launcher-ux-2026-12-10.md §5): one step back, as Back and the gamepad's B: a
     * first-run page (FirstRunWizard.back), a Dasar page to its list, Pengaturan or Tentang to Beranda. False on Beranda.
     */
    boolean back() {
        if (wizard != null) {
            wizard.back();
            return true;
        }
        if (tab == TAB_SETTINGS && settingsMenu != null && settingsMenu.back()) return true;
        if (tab != TAB_HOME) {
            showTab(TAB_HOME);
            return true;
        }
        return false;
    }

    /**
     * B4S, 2026-12-10 (dev14, owner: the language within reach): "Bahasa / Language"'s three choices in a sheet, from
     * Beranda's ID / EN chip and Pengaturan › Lanjutan's row (the same choice: Lang).
     */
    void languageSheet() {
        final String now = Lang.choice(this);
        final Sheet s = new Sheet(this, Lang.t(R.string.set_adv_language_title), Lang.t(R.string.set_adv_language_about));
        for (int i = 0; i < Lang.CHOICES.length; i++) {
            final String pick = Lang.CHOICES[i];
            s.option(Lang.t(Lang.CHOICE_NAMES[i]), pick.equals(now), () -> {
                if (!pick.equals(now)) setLanguage(pick);
            });
        }
        s.action(Lang.t(R.string.common_close), null, false, false, null).show();
    }

    /**
     * B4S, 2026-12-10 (agent I18N): Pengaturan › Lanjutan › Bahasa / Language: the choice saved (Lang.choose), then this
     * screen made again in it, at the same section (onSaveInstanceState). Not while a preparation or a check runs.
     */
    void setLanguage(String which) {
        if (busy) {
            Toast.makeText(this, Lang.t(R.string.common_wait_busy), Toast.LENGTH_LONG).show();
            return;
        }
        Lang.choose(this, which);
        recreate();
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
    }

    @Override
    protected void onResume() {
        super.onResume();
        // B4S, 2026-12-08: the preferences again when the game's process wrote them (the in-game menu's touch settings).
        AppFiles.freshPrefs(this);
        refreshBundled();
        refresh();
        if (waitingAccess && AppFiles.hasFileAccess()) waitingAccess = false;
        // tools/phone/app_test.sh: start at once when everything is in place.
        if (getIntent().getBooleanExtra("autostart", false)) {
            scripted = true; // B4S, 2026-12-08: the bench's launcher never checks for updates (UpdateFlow.autoCheck)
            getIntent().removeExtra("autostart");
            if (state() == State.READY) {
                launch();
                return;
            }
        }
        startArt();
        final CrashReport.Report crash = CrashReport.checkLastGameExit(this);
        if (crash != null) crashNotice(crash);
        // B4S, 2026-12-08 (quick win 4): "Yang baru" once after an update; never over a crash notice (it waits for the next open).
        else TextPage.showWhatsNewOnce(this);
        // B4S, 2026-12-08 (Updater): an update that waited for "install unknown apps" carries on; the quiet check (at most
        // once per 12 h, not with a game running) only marks Beranda.
        updates.onResume();
        updates.autoCheck(scripted);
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
            case MIXED: // B4S, 2026-12-11 (mixed source): one side a .pkg, the other a folder (or both folders), layered
                return s.prepared(this) && BootFiles.status(AppFiles.gameDir(), AppFiles.bootDir()).missingBundled.isEmpty()
                        ? State.READY : State.NEEDS_PREPARE;
            case FOLDER:
                // B4S, 2026-12-11 (mixed source): a base game folder (not 01.02) waits for its update (.pkg or folder)
                if (s.folderNeedsUpdate()) return State.NO_GAME;
                return BootFiles.status(AppFiles.folderDir(this), AppFiles.bootDir()).ready() ? State.READY : State.NEEDS_PREPARE;
            default:
                return State.NO_GAME;
        }
    }

    /** The start screen, the tabs and the button again (after any change). */
    void refresh() {
        applyOrientation(); // Orientasi launcher just chosen (SettingsPage's choice calls refresh)
        if (status == null) return;
        final State st = state();
        final GameSource s = GameSource.load(this);
        String line;
        String button;
        switch (st) {
            case NO_ACCESS:
                // B4S, 2026-12-09: the edition's folder (B4S-Lite in B4S Lite).
                line = Lang.t(R.string.launch_state_no_access, BuildConfig.DATA_DIR);
                button = Lang.t(R.string.launch_button_allow_access);
                break;
            case NO_GAME:
                // B4S, 2026-12-11 (mixed source): a base game (.pkg or folder) without its update offers both kinds of update
                if (s.folderNeedsUpdate()) {
                    line = Lang.t(R.string.launch_state_folder_needs_update, s.folderVersion());
                    button = Lang.t(R.string.launch_button_add_update);
                } else if (s.hasBase() && !s.hasUpdate()) {
                    line = Lang.t(R.string.launch_state_no_update);
                    button = Lang.t(R.string.launch_button_add_update);
                } else {
                    line = Lang.t(s.base() == null ? R.string.launch_state_no_game : R.string.launch_state_no_update);
                    button = Lang.t(R.string.launch_button_pick_game);
                }
                break;
            case NEEDS_PREPARE:
                line = s.kind() == GameSource.Kind.MIXED ? Lang.t(R.string.launch_state_prepare_mixed, s.layoutLabel())
                        : Lang.t(s.kind() == GameSource.Kind.FOLDER ? R.string.launch_state_prepare_folder : R.string.launch_state_prepare_pkg);
                button = Lang.t(R.string.launch_button_prepare);
                break;
            default:
                line = s.kind() == GameSource.Kind.MIXED ? Lang.t(R.string.launch_state_ready_mixed, s.layoutLabel())
                        : Lang.t(s.kind() == GameSource.Kind.FOLDER ? R.string.launch_state_ready_folder
                        : s.mode == GamePreparer.MODE_READ ? R.string.launch_state_ready_read : R.string.launch_state_ready_extracted);
                if (AppFiles.safeMode(this)) line = Lang.t(R.string.launch_state_ready_safe_mode, line);
                button = Lang.t(R.string.launch_button_play);
        }
        // B4S, 2026-12-02 (0.1.2): a game still running in the background is brought back as it is.
        final boolean alive = gameProcess() != 0;
        if (alive) {
            line = Lang.t(R.string.launch_state_running);
            button = Lang.t(R.string.launch_button_resume);
        }
        restart.setVisibility(alive && !busy ? View.VISIBLE : View.GONE);
        if (busy) line = Lang.t(R.string.common_working);
        status.setText(line);
        status.setTextColor((st == State.READY || alive) && !busy ? Ui.SUCCESS : Ui.SECONDARY);
        Ui.label(primary).setText(button);
        primary.setAlpha(busy ? 0.4f : 1f);
        if (home != null && tab == TAB_HOME) home.refresh();
        if (settingsMenu != null && tab == TAB_SETTINGS) settingsMenu.refresh();
        if (wizard != null) wizard.refresh(); // B4S, 2026-12-10 (dev14): a step the state finished moves on
        if (aboutPage != null) aboutPage.refresh(); // B4S, 2026-12-08: what the last update check found
    }

    /** B4S, 2026-12-08: Cek Update (Tentang, Pengaturan › Lanjutan, Beranda's update row). */
    UpdateFlow updates() {
        return updates;
    }

    void onPrimary() {
        if (busy) return;
        if (gameProcess() != 0) {
            launch(); // the running game, as it was (GameActivity is singleTask)
            return;
        }
        // B4S, 2026-12-10 (dev14): a first-run flow left unfinished goes on where it was (docs/research/launcher-ux-2026-12-10.md §3).
        if (wizard == null && state() != State.READY && FirstRunWizard.progress(this) < FirstRunWizard.DONE) {
            openWizard(FirstRunWizard.resumeStep(this));
            return;
        }
        switch (state()) {
            case NO_ACCESS:
                requireAccess();
                break;
            case NO_GAME: {
                // B4S, 2026-12-11 (mixed source): a base game already chosen: its update as a .pkg or a folder
                final GameSource s = GameSource.load(this);
                if (s.hasBase() && !s.hasUpdate()) offerUpdate();
                else pickPackages();
                break;
            }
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
        root.setBackground(Ui.backdrop(this)); // B4S, 2026-12-10 (dev14): direction B's lacquer black with a glow at the top
        // B4S, 2026-12-10 (dev14, direction B): portrait has the tab bar at the bottom, full width, and the pages centre
        // their own columns; landscape has the rail at the left edge and a margin at the right.
        root.setOnApplyWindowInsetsListener((v, insets) -> {
            final android.graphics.Insets bars = insets.getInsets(android.view.WindowInsets.Type.systemBars()
                    | android.view.WindowInsets.Type.displayCutout());
            if (landscapeLayout && wizard == null) v.setPadding(bars.left, bars.top + dp(8), bars.right + dp(16), bars.bottom + dp(8));
            else v.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return insets;
        });
        pad = new GamepadNav(this);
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
        if (wizard != null) { // B4S, 2026-12-10 (dev14): the first-run flow fills the screen, no tabs
            root.addView(wizard.view(landscape), new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.MATCH_PARENT));
            addHintBar(false);
            return;
        }
        root.requestApplyInsets();
        final LinearLayout frame = new LinearLayout(this);
        // B4S, 2026-12-10 (dev14, direction B; docs/research/launcher-ux-2026-12-10.md §5): portrait a tab bar at the bottom
        // (thumbs), landscape a rail at the left edge with the emblem (thumbs and the D-pad), each with a line at its edge.
        nav.setOrientation(landscape ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL);
        nav.setPadding(dp(landscape ? 8 : 6), dp(landscape ? 12 : 0), dp(landscape ? 8 : 6), dp(landscape ? 8 : 2));
        nav.setBackground(navBackground(landscape));
        if (landscape) {
            frame.addView(nav, new LinearLayout.LayoutParams(dp(92), ViewGroup.LayoutParams.MATCH_PARENT));
            final LinearLayout.LayoutParams bp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f);
            bp.leftMargin = dp(14);
            frame.addView(body, bp);
        } else {
            frame.setOrientation(LinearLayout.VERTICAL);
            frame.addView(body, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
            frame.addView(nav, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(62)));
        }
        root.addView(frame, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        addHintBar(!landscape);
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

    /** B4S, 2026-12-09: Pengaturan › Driver GPU with "Unduh driver" open over it. */
    void openDriverDownloads() {
        openDriverPage();
        settingsPage.showDriverDownloads();
    }

    /** B4S, 2026-12-10 (dev14): the Driver GPU page (Beranda's Driver chip, the Rekomendasi card, the table's warning). */
    void openDriverPage() {
        openSettings(SettingsMenu.DRIVER);
    }

    /** B4S, 2026-12-10 (dev14): Diagnostik (Beranda's env.txt line): Mode aman, env.txt, logs, Reset & Bersihkan. */
    void openDiagnostics() {
        openSettings(SettingsMenu.DIAGNOSTICS);
    }

    /** B4S, 2026-12-10 (dev14): a recommended driver's download (Rekomendasi's Terapkan, the first-run flow). */
    void downloadDriver(DriverManager.Remote r) {
        settingsPage.downloadRecommended(r);
    }

    /** B4S, 2026-12-10 (dev14): Beranda (the Rekomendasi sheet for LiteEdition, the gamepad's Y). */
    HomePage home() {
        return home;
    }

    /** B4S, 2026-12-10 (dev14): the gamepad's hint bar over the page, above the bottom tab bar in portrait. */
    private void addHintBar(boolean overTabs) {
        if (pad == null) return;
        final View hint = pad.hintBar();
        HomePage.detach(hint);
        pad.drawHint();
        final FrameLayout.LayoutParams hp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        hp.bottomMargin = dp(overTabs ? 68 : 8);
        root.addView(hint, hp);
    }

    @Override
    public boolean dispatchKeyEvent(android.view.KeyEvent event) {
        // B4S, 2026-12-10 (dev14; docs/research/launcher-ux-2026-12-10.md §5): the launcher with a gamepad (GamepadNav).
        if (pad != null && pad.onKey(event)) return true;
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchTouchEvent(android.view.MotionEvent event) {
        if (pad != null && event.getActionMasked() == android.view.MotionEvent.ACTION_DOWN) pad.onTouch();
        return super.dispatchTouchEvent(event);
    }

    /** The gamepad's L1 / R1: the previous / next tab (not in the first-run flow). */
    void stepTab(int direction) {
        if (wizard != null) return;
        showTab((tab + direction + TAB_NAMES.length) % TAB_NAMES.length);
        if (pad != null) pad.focusStart();
    }

    /** The gamepad's L2 / R2: Lanjutan's previous / next section. */
    void stepSection(int direction) {
        if (wizard == null && tab == TAB_SETTINGS) settingsMenu.step(direction);
    }

    /** The gamepad's Start: Main, from any tab (Beranda first). */
    void startFromPad() {
        if (wizard != null) return;
        if (tab != TAB_HOME) showTab(TAB_HOME);
        onPrimary();
    }

    /** The gamepad's Select: Dasar ↔ Lanjutan (Pengaturan opened first). */
    void toggleSettingsLevel() {
        if (wizard != null) return;
        if (tab != TAB_SETTINGS) showTab(TAB_SETTINGS);
        else settingsMenu.toggleLevel();
    }

    /** The gamepad's Y: Terapkan rekomendasi on Beranda and Pengaturan, when the settings or the driver differ. */
    void applyRecommendation() {
        if (wizard != null || busy || tab == TAB_ABOUT) return;
        final String gpu = AppFiles.prefs(this).getString("gpu_name", null);
        if (gpu == null || gpu.isEmpty()) return;
        final Recommendation rec = Recommendation.forThisPhone(gpu);
        // B4S, 2026-12-11 (table 3): the driver differs only when it is neither the first entry nor one tested here.
        if (rec.preset >= 0 && !AppFiles.recommendedApplied(this, gpu) || !rec.driverAcceptable(this)) home.apply(gpu, rec);
    }

    /** Where a gamepad's focus starts: Main on Beranda, the page's first control elsewhere. */
    View defaultFocus() {
        if (wizard == null && tab == TAB_HOME) return primary;
        return body != null && body.getChildCount() > 0 ? body.getChildAt(0) : root;
    }

    /** B4S, 2026-12-10 (dev14): the open tab (TAB_HOME, TAB_SETTINGS, TAB_ABOUT). */
    int openTab() {
        return tab;
    }

    /** B4S, 2026-12-10 (dev14): Pengaturan (Dasar / Lanjutan, the gamepad's Select). */
    SettingsMenu settingsMenu() {
        return settingsMenu;
    }

    /** B4S, 2026-12-10 (dev14): Diagnostik's "Laporan crash terakhir" (Tentang's sheet). */
    void showLastCrash() {
        aboutPage.showCrash();
    }

    /** The bar's lacquer with a bronze line at its edge: the top in portrait, the right in landscape. */
    private android.graphics.drawable.Drawable navBackground(boolean landscape) {
        final GradientDrawable fill = new GradientDrawable(landscape ? GradientDrawable.Orientation.LEFT_RIGHT
                : GradientDrawable.Orientation.TOP_BOTTOM, new int[] {0xFF120E10, 0xFF0D0A0B});
        final GradientDrawable edge = new GradientDrawable();
        edge.setColor(Ui.BORDER);
        final android.graphics.drawable.LayerDrawable layers = new android.graphics.drawable.LayerDrawable(
                new android.graphics.drawable.Drawable[] {fill, edge});
        if (landscape) {
            layers.setLayerWidth(1, Math.max(1, dp(1)));
            layers.setLayerGravity(1, Gravity.END | Gravity.FILL_VERTICAL);
        } else {
            layers.setLayerHeight(1, Math.max(1, dp(1)));
            layers.setLayerGravity(1, Gravity.TOP | Gravity.FILL_HORIZONTAL);
        }
        return layers;
    }

    /**
     * The pages' buttons (icon over name). Portrait: the bottom bar, the open one in gold with a short gold line at its top.
     * Landscape: the rail under the emblem, the open one on a red banner with a gold mark (Shapes.Banner). Each one focusable
     * (the gamepad's L1 / R1 change the tab too: GamepadNav).
     */
    private void drawNav() {
        nav.removeAllViews();
        if (landscapeLayout) {
            // B4S, 2026-12-11 (agent LOGO): the app's emblem (Ui.emblem) at the rail's head, was the gold crest; 40 dp, the
            // emblem ~31 dp wide as the crest was.
            final android.widget.ImageView emblem = Ui.emblem(this, 40);
            final LinearLayout.LayoutParams cp = new LinearLayout.LayoutParams(dp(40), dp(40));
            cp.gravity = Gravity.CENTER_HORIZONTAL;
            cp.bottomMargin = dp(10);
            nav.addView(emblem, cp);
        }
        for (int i = 0; i < TAB_NAMES.length; i++) {
            final int which = i;
            final boolean open = i == tab;
            final LinearLayout item = new LinearLayout(this);
            item.setOrientation(LinearLayout.VERTICAL);
            item.setGravity(Gravity.CENTER);
            final android.graphics.drawable.Drawable touch = Ui.focusBox(this, 0, 0, Ui.RADIUS_CONTROL);
            if (open) {
                final android.graphics.drawable.Drawable mark;
                if (landscapeLayout) {
                    mark = new Shapes.Banner(this, Ui.ACCENT & 0x00FFFFFF | 0x66000000, Ui.GOLD);
                } else {
                    final GradientDrawable bar = new GradientDrawable();
                    bar.setColor(Ui.GOLD);
                    final android.graphics.drawable.LayerDrawable l = new android.graphics.drawable.LayerDrawable(
                            new android.graphics.drawable.Drawable[] {bar});
                    l.setLayerSize(0, dp(28), Math.max(1, dp(2)));
                    l.setLayerGravity(0, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
                    mark = l;
                }
                item.setBackground(new android.graphics.drawable.LayerDrawable(new android.graphics.drawable.Drawable[] {mark, touch}));
            } else {
                item.setBackground(touch);
            }
            final int color = open ? Ui.GOLD2 : Ui.MUTED;
            item.addView(Ui.icon(this, TAB_ICONS[i], color, 20));
            final TextView name = Ui.text(this, Lang.t(TAB_NAMES[i]), 11, color);
            name.setTypeface(open ? Ui.BOLD : Ui.MEDIUM);
            name.setSingleLine(true);
            final LinearLayout.LayoutParams np = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            np.topMargin = dp(4);
            item.addView(name, np);
            item.setContentDescription(name.getText());
            item.setFocusable(true);
            item.setOnClickListener(v -> {
                if (which != tab) showTab(which);
            });
            final LinearLayout.LayoutParams ip = landscapeLayout
                    ? new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(62))
                    : new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f);
            if (landscapeLayout && i > 0) ip.topMargin = dp(6);
            nav.addView(item, ip);
        }
    }

    // --- file access ------------------------------------------------------------------------------------

    private void requireAccess() {
        new Sheet(this, Lang.t(R.string.launch_access_title), Lang.t(R.string.launch_access_text, BuildConfig.DATA_DIR,
                AppFiles.dataDir()))
                .step("1", Lang.t(R.string.launch_access_open), Lang.t(R.string.launch_access_step1_text, Lang.t(R.string.app_name)))
                .step("2", Lang.t(R.string.launch_access_step2_title), Lang.t(R.string.launch_access_step2_text))
                .action(Lang.t(R.string.launch_access_open), null, true, false, this::grantFileAccess)
                .action(Lang.t(R.string.common_later), null, false, false, null)
                .show();
    }

    /** The system's "all files access" page for this app (the access sheet, the first-run flow's Izin file). */
    void grantFileAccess() {
        waitingAccess = true;
        try {
            startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName())));
        } catch (ActivityNotFoundException e) {
            startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
        }
    }

    /**
     * B4S, 2026-12-10 (dev14; docs/research/launcher-ux-2026-12-10.md §3, owner's decision 5): "Periksa isi file .pkg", the
     * chosen base game read whole through the launcher's reader (PkgVerify), with its progress and Batal; the result in a
     * sheet (the damaged file and where, or that it is intact). Offered, never run on its own.
     */
    void verifyPackage() {
        if (busy) return;
        final GameSource.Pkg base = GameSource.load(this).base();
        if (base == null) return;
        busy = true;
        refresh();
        final ProgressBar bar = progressBar();
        final TextView label = Ui.text(this, Lang.t(R.string.wizard_verify_about, Math.max(1, PkgVerify.estimateSeconds(base.size) / 60)),
                13, Ui.SECONDARY);
        final LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(bar, Ui.matchWidth(0));
        box.addView(label, Ui.matchWidth(dp(6)));
        final AtomicBoolean cancel = new AtomicBoolean();
        final Sheet sheet = new Sheet(this, Lang.t(R.string.verify_title), base.name).view(box).cancelable(false);
        sheet.actionStay(Lang.t(R.string.common_cancel), true, b -> {
            cancel.set(true);
            b.setText(Lang.t(R.string.common_stopping));
        });
        sheet.show();
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        new Thread(() -> {
            PkgVerify.Result r = null;
            String error = null;
            try (FileInputStream in = stream(base.open(this))) {
                r = PkgVerify.run(in.getChannel(), base.name, (done, total, file) -> main.post(() -> {
                    bar.setIndeterminate(false);
                    bar.setProgress(total > 0 ? (int) (done * 1000 / total) : 0);
                    label.setText(Lang.t(R.string.verify_progress, GameSource.gb(done), GameSource.gb(total)));
                }), cancel);
            } catch (IOException | RuntimeException e) {
                error = String.valueOf(e.getMessage());
            }
            final PkgVerify.Result result = r;
            final String problem = error;
            main.post(() -> {
                busy = false;
                getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                sheet.dismiss();
                refresh();
                if (problem != null) {
                    LogShare.errorSheet(this, Lang.t(R.string.launch_prepare_open_failed), problem, null).show();
                } else if (result.cancelled) {
                    Toast.makeText(this, Lang.t(R.string.verify_stopped), Toast.LENGTH_LONG).show();
                } else if (result.badPath != null) {
                    new Sheet(this, Lang.t(R.string.verify_title), base.name)
                            .warning(result.badPath, Lang.t(R.string.verify_bad, result.badPath, GameSource.gb(result.badPos)))
                            .note(result.error)
                            .action(Lang.t(R.string.launch_button_pick_file), null, true, false, this::pickPackages)
                            .action(Lang.t(R.string.common_close), null, false, false, null).show();
                } else {
                    new Sheet(this, Lang.t(R.string.verify_title), base.name)
                            .step("✓", Lang.t(R.string.verify_ok, result.files, GameSource.gb(result.bytes)), null)
                            .action(Lang.t(R.string.common_ok), null, true, false, null).show();
                }
            });
        }, "b4s:verify").start();
    }

    /** B4S, 2026-12-10 (dev14): the notification question from the first-run flow's Siap step (the system's dialog at once). */
    void askNotificationsNow() {
        if (android.os.Build.VERSION.SDK_INT < 33) return;
        AppFiles.prefs(this).edit().putBoolean(NOTIFICATIONS_ASKED_KEY, true).apply();
        afterNotifications = this::refresh;
        try {
            requestPermissions(new String[] {android.Manifest.permission.POST_NOTIFICATIONS}, REQUEST_NOTIFICATIONS);
        } catch (RuntimeException e) {
            android.util.Log.w("B4S/app", "notification permission: " + e);
            afterNotifications = null;
        }
    }

    // --- choosing the packages ------------------------------------------------------------------------

    /** The system file picker, several files at once, opening on Download. */
    void pickPackages() {
        pickPackages(REQUEST_PKGS);
    }

    /**
     * B4S, 2026-12-08 (Pengaturan › Data game › Tambah DLC): the same picker; only add-on packages are taken. B4S, 2026-12-09:
     * first a choice: files (.pkg, or .zip holding DLC packages or unpacked DLC folders) or an unpacked DLC folder.
     */
    void pickDlc() {
        if (busy) return;
        if (!AppFiles.hasFileAccess()) {
            requireAccess();
            return;
        }
        new Sheet(this, Lang.t(R.string.launch_dlc_add_title), Lang.t(R.string.launch_dlc_add_text, AppFiles.dlcDir()))
                .action(Lang.t(R.string.launch_dlc_add_files), Lang.t(R.string.launch_dlc_add_files_about), true, false,
                        () -> pickPackages(REQUEST_DLC))
                .action(Lang.t(R.string.launch_dlc_add_folder), Lang.t(R.string.launch_dlc_add_folder_about, AppFiles.dlcDir()),
                        false, false, this::pickDlcFolder)
                .action(Lang.t(R.string.common_cancel), null, false, false, null)
                .show();
    }

    /** B4S, 2026-12-09: Tambah DLC › Pilih Folder DLC: the system folder picker; the folder is then read by path (dlcFolderPicked). */
    private void pickDlcFolder() {
        final Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        i.putExtra("android.content.extra.SHOW_ADVANCED", true);
        try {
            startActivityForResult(i, REQUEST_DLC_FOLDER);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, Lang.t(R.string.common_no_folder_picker), Toast.LENGTH_LONG).show();
        }
    }

    private void pickPackages(int request) {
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
            startActivityForResult(i, request);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, Lang.t(R.string.common_no_file_picker), Toast.LENGTH_LONG).show();
        }
    }

    /**
     * B4S, 2026-12-07 (Pengaturan > Kontrol > Edit layout tombol): the on-screen controls' editor (LayoutEditorActivity). A
     * saved change while a game still runs in the background asks to close it: that one keeps its old layout.
     */
    void editTouchLayout() {
        startActivityForResult(new Intent(this, LayoutEditorActivity.class), REQUEST_TOUCH_LAYOUT);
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
            Toast.makeText(this, Lang.t(R.string.common_no_file_picker), Toast.LENGTH_LONG).show();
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
            Toast.makeText(this, Lang.t(R.string.common_no_file_picker), Toast.LENGTH_LONG).show();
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
            Toast.makeText(this, Lang.t(R.string.common_no_file_picker), Toast.LENGTH_LONG).show();
        }
    }

    /** B4S SAVE: a save folder (PS4/APOLLO/<user>_CUSA01159_<dir>, the PC port's user/savedata). */
    void pickSaveFolder() {
        final Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        i.putExtra("android.content.extra.SHOW_ADVANCED", true);
        try {
            startActivityForResult(i, REQUEST_SAVE_TREE);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, Lang.t(R.string.common_no_folder_picker), Toast.LENGTH_LONG).show();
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
                Toast.makeText(this, Lang.t(R.string.launch_close_game_not_yet), Toast.LENGTH_LONG).show();
                return;
            }
            if (then != null) then.run();
        }, pid != 0 ? 800 : 0);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQUEST_TOUCH_LAYOUT) {
            if (resultCode == RESULT_OK) settingChangedNeedsRestart(Lang.t(R.string.launch_restart_what_layout)); // a saved change
            return;
        }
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
        if (requestCode == REQUEST_GAME_FOLDER) {
            if (resultCode == RESULT_OK && data != null && data.getData() != null) gameFolderPicked(data.getData());
            return;
        }
        if (requestCode == REQUEST_DLC_FOLDER) {
            if (resultCode == RESULT_OK && data != null && data.getData() != null) dlcFolderPicked(data.getData());
            return;
        }
        if (requestCode == REQUEST_UPDATE_FOLDER) {
            if (resultCode == RESULT_OK && data != null && data.getData() != null) updateFolderPicked(data.getData());
            return;
        }
        if ((requestCode != REQUEST_PKGS && requestCode != REQUEST_DLC) || resultCode != RESULT_OK || data == null) return;
        final List<Uri> uris = new ArrayList<>();
        if (data.getClipData() != null) {
            for (int k = 0; k < data.getClipData().getItemCount(); k++) uris.add(data.getClipData().getItemAt(k).getUri());
        } else if (data.getData() != null) {
            uris.add(data.getData());
        }
        if (uris.isEmpty()) return;
        // B4S, 2026-12-08: Tambah DLC also takes .zip files holding add-on packages (importDlc); the rest as before.
        final List<Uri> zips = new ArrayList<>(), rest = new ArrayList<>();
        for (Uri u : uris) {
            if (requestCode == REQUEST_DLC && displayName(u).toLowerCase(Locale.ROOT).endsWith(".zip")) zips.add(u);
            else rest.add(u);
        }
        // B4S, 2026-12-09: a game played from a folder keeps no chosen packages (one would make it the .pkg mode,
        // GameSource.kind): its DLC packages are unpacked at once, like the ones in a zip. B4S, 2026-12-11: a layered game
        // (MIXED) keeps its packages as the .pkg mode does (unpacked when it is prepared).
        final GameSource.Kind kindNow = GameSource.load(this).kind();
        if (requestCode == REQUEST_DLC && kindNow != GameSource.Kind.PACKAGES && kindNow != GameSource.Kind.MIXED) {
            importDlc(zips, rest, null, new ArrayList<>());
        } else if (!zips.isEmpty()) {
            importDlc(zips, new ArrayList<>(), null, rest);
        } else {
            checkPicked(rest, requestCode == REQUEST_DLC);
        }
    }

    /** The name the provider shows for `u`, else the address's last part. */
    private String displayName(Uri u) {
        try (Cursor c = getContentResolver().query(u, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) return c.getString(0);
        } catch (RuntimeException ignored) {
            // the address's last part
        }
        final String last = u.getLastPathSegment();
        return last != null ? last : "";
    }

    /**
     * B4S, 2026-12-08 (Tambah DLC): .zip files holding add-on packages (e.g. one zip with dozens of DLC .pkg files). B4S,
     * 2026-12-09: DlcImport does the work, for zips of unpacked DLC folders too (each folder with sce_sys/param.sfo, at any
     * depth, copied to <dlcDir>/<content id>/), for packages to unpack at once (`now`: folder mode) and for a folder
     * picked with "Pilih Folder DLC" (`folder`, read by path). A .pkg in a zip is copied to the cache one at a time (the
     * space needed is the largest package, not the zip), checked like a picked package, unpacked and deleted; the zip is
     * read in place through its table of contents. Nothing picked here is remembered: the add-ons stay in the DLC folder
     * (GamePage lists them) and the content profile is written again from that folder (GamePreparer.installedDlcLabels),
     * here, at every preparation and before every start (syncDlcProfile). Then the packages picked with the zips (`later`,
     * .pkg mode) go through checkPicked.
     */
    private void importDlc(List<Uri> zips, List<Uri> now, File folder, List<Uri> later) {
        busy = true;
        refresh();
        final ProgressBar bar = progressBar();
        bar.setIndeterminate(true);
        final TextView label = Ui.text(this, Lang.t(folder != null ? R.string.launch_dlc_import_reading_folder : zips.isEmpty()
                ? R.string.launch_dlc_import_opening_files : R.string.launch_dlc_import_opening_zip), 13, Ui.SECONDARY);
        final LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(bar, Ui.matchWidth(0));
        box.addView(label, Ui.matchWidth(dp(6)));
        final AtomicBoolean cancel = new AtomicBoolean();
        final String title = Lang.t(folder != null ? R.string.launch_dlc_import_title_folder : !zips.isEmpty()
                ? R.string.launch_dlc_import_title_zip : R.string.launch_dlc_import_title);
        final Sheet wait = new Sheet(this, title, Lang.t(R.string.launch_dlc_import_text, AppFiles.dlcDir())).view(box)
                .cancelable(false);
        wait.actionStay(Lang.t(R.string.common_cancel), true, b -> {
            cancel.set(true);
            b.setText(Lang.t(R.string.common_stopping));
        });
        wait.show();
        new Thread(() -> {
            final DlcImport.Report r = new DlcImport.Report();
            final File dlcDir = AppFiles.dlcDir();
            final File scratch = new File(getCacheDir(), "dlc-import.pkg");
            final DlcImport.Listener progress = (text, percent) -> main.post(() -> {
                if (cancel.get()) return;
                bar.setIndeterminate(false);
                bar.setProgress(percent * 10);
                label.setText(text);
            });
            for (Uri zip : zips) {
                if (cancel.get()) break;
                final String zipName = displayName(zip);
                try (FileInputStream in = stream(getContentResolver().openFileDescriptor(zip, "r"))) {
                    final FileChannel ch = in.getChannel();
                    if (ch.size() <= 0) throw new IOException(Lang.t(R.string.launch_error_not_plain_zip));
                    DlcImport.importZip(ch, zipName, dlcDir, scratch, progress, cancel, r);
                } catch (IOException | RuntimeException e) {
                    r.refused.add(new String[] {zipName, Lang.t(R.string.launch_error_unreadable, e.getMessage())});
                }
            }
            for (Uri u : now) {
                if (cancel.get()) break;
                final String name = displayName(u);
                try (FileInputStream in = stream(getContentResolver().openFileDescriptor(u, "r"))) {
                    final FileChannel ch = in.getChannel();
                    if (ch.size() <= 0) throw new IOException(Lang.t(R.string.launch_error_not_plain_file));
                    DlcImport.installPkg(ch, name, dlcDir, progress, cancel, r);
                } catch (IOException | RuntimeException e) {
                    r.refused.add(new String[] {name, Lang.t(R.string.launch_error_unreadable, e.getMessage())});
                }
            }
            if (folder != null && !cancel.get()) DlcImport.importFolder(folder, dlcDir, scratch, progress, cancel, r);
            //noinspection ResultOfMethodCallIgnored
            scratch.delete();
            final String note = syncDlcProfile() ? null : Lang.t(R.string.launch_dlc_profile_not_written);
            final boolean stopped = cancel.get() || r.cancelled;
            main.post(() -> {
                wait.dismiss();
                busy = false;
                refresh();
                showDlcReport(Lang.t(folder != null ? R.string.launch_dlc_report_title_folder : !zips.isEmpty()
                        ? R.string.launch_dlc_report_title_zip : R.string.launch_dlc_add_title), r, stopped, note, later);
            });
        }, "b4s:dlc-import").start();
    }

    /** B4S, 2026-12-09: what an import did: installed, already there (skipped) and refused add-ons, with the reasons. */
    private void showDlcReport(String title, DlcImport.Report r, boolean stopped, String note, List<Uri> later) {
        String head = Lang.t(R.string.launch_dlc_report_installed, r.installed.size());
        if (!r.skipped.isEmpty()) head += ", " + Lang.t(R.string.launch_dlc_report_skipped, r.skipped.size());
        if (!r.refused.isEmpty()) head += ", " + Lang.t(R.string.launch_dlc_report_refused, r.refused.size());
        final Sheet s = new Sheet(this, title, Lang.t(stopped ? R.string.launch_dlc_report_line_cancelled : R.string.launch_dlc_report_line,
                head));
        if (!r.installed.isEmpty()) {
            final StringBuilder names = new StringBuilder();
            for (String[] i : r.installed) names.append(names.length() > 0 ? ", " : "").append(DlcImport.label(i[1]));
            s.step("✓", Lang.t(R.string.launch_dlc_report_installed_in, r.installed.size(), AppFiles.dlcDir()), names.toString());
        }
        if (!r.skipped.isEmpty()) {
            final StringBuilder why = new StringBuilder();
            for (String[] i : r.skipped) why.append(why.length() > 0 ? "\n" : "").append(i[0]).append(": ").append(i[1]);
            s.step("–", Lang.t(R.string.launch_dlc_report_skipped_title, r.skipped.size()), why.toString());
        }
        for (String[] i : r.refused) s.warning(i[0], i[1]);
        if (note != null) s.paragraph(note);
        s.action(Lang.t(R.string.common_ok), null, true, false, () -> {
            if (!later.isEmpty()) checkPicked(later, true);
        }).show();
    }

    /** B4S, 2026-12-09: "Pilih Folder DLC": the picked tree read by path, its add-on folders (or .pkg files) installed. */
    private void dlcFolderPicked(Uri tree) {
        final File dir = treePath(tree);
        if (dir == null || !dir.isDirectory() || dir.list() == null) {
            new Sheet(this, Lang.t(R.string.launch_folder_unreadable_title), Lang.t(R.string.launch_folder_unreadable_text,
                    dir != null ? dir : tree))
                    .action(Lang.t(R.string.common_close), null, false, false, null).show();
            return;
        }
        importDlc(new ArrayList<>(), new ArrayList<>(), dir, new ArrayList<>());
    }

    /** B4S, 2026-12-09: the add-on folders and the profile that names them, for GamePreparer.rewriteDlcProfile. */
    private static GamePreparer.Paths dlcPaths() {
        final GamePreparer.Paths paths = new GamePreparer.Paths();
        paths.dlcDir = AppFiles.dlcDir();
        paths.noDlcProfile = new File(AppFiles.bootDir(), "content-nodlc.bin");
        paths.dlcProfile = AppFiles.dlcProfile();
        return paths;
    }

    /**
     * B4S, 2026-12-09: content-dlc.bin again from what the DLC folder holds (off the main thread), the bundled
     * content-nodlc.bin it is made from installed first when missing. The game is started with it and --dlc-dir
     * (AppFiles.contentProfile) whatever loads the game: packages or a folder. False when it could not be written.
     */
    boolean syncDlcProfile() {
        final GamePreparer.Paths paths = dlcPaths();
        try {
            if (!paths.noDlcProfile.isFile()) BootFiles.installBundled(this, AppFiles.bootDir());
            GamePreparer.rewriteDlcProfile(paths, new GamePreparer.Listener() {
                @Override public void step(String step, int percent) {}
                @Override public void log(String line) {}
            });
            return true;
        } catch (IOException | RuntimeException e) {
            android.util.Log.w("B4S/app", "dlc profile: " + e);
            return false;
        }
    }

    /**
     * B4S, 2026-12-08: deletes the add-ons a .zip brought in (DLC folders no chosen package names), and writes the profile
     * again. B4S, 2026-12-09: the same for a folder's and, in folder mode, a package's (no package is kept then).
     */
    void removeZipDlc() {
        if (busy) return;
        final java.util.Set<String> fromPkgs = new java.util.HashSet<>();
        for (GameSource.Pkg p : GameSource.load(this).dlc()) if (p.contentId != null) fromPkgs.add(p.contentId);
        new Thread(() -> {
            final File[] folders = AppFiles.dlcDir().listFiles(File::isDirectory);
            if (folders != null) for (File f : folders) if (!fromPkgs.contains(f.getName())) GamePreparer.deleteTree(f);
            syncDlcProfile();
            main.post(this::refresh);
        }, "b4s:dlc-zip-remove").start();
    }

    /**
     * Each picked file: its grant kept, its header read (title, version, fake-signed), its place taken. `dlcOnly` (Tambah
     * DLC): a base game or update among them is left out with a note, so that it does not replace the chosen one.
     */
    private void checkPicked(List<Uri> uris, boolean dlcOnly) {
        busy = true;
        refresh();
        final ProgressBar bar = progressBar();
        bar.setIndeterminate(true);
        final Sheet wait = new Sheet(this, Lang.t(R.string.launch_check_title), Lang.t(R.string.launch_check_text, uris.size()))
                .view(bar).cancelable(false);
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
                    if (checked == null) throw new IOException(Lang.t(R.string.launch_error_not_plain_short));
                } catch (IOException | RuntimeException e) {
                    lines.add(new String[] {name, Lang.t(R.string.launch_error_unreadable, e.getMessage()), "0"});
                    continue;
                }
                if (checked.problem != null) {
                    lines.add(new String[] {name, checked.problem, "0"});
                    continue;
                }
                if (dlcOnly && !GamePreparer.ROLE_DLC.equals(checked.role)) {
                    lines.add(new String[] {name, Lang.t(GamePreparer.ROLE_BASE.equals(checked.role) ? R.string.launch_check_not_dlc_base
                            : R.string.launch_check_not_dlc_update), "0"});
                    continue;
                }
                try {
                    getContentResolver().takePersistableUriPermission(u, Intent.FLAG_GRANT_READ_URI_PERMISSION);
                } catch (SecurityException e) {
                    lines.add(new String[] {name, Lang.t(R.string.launch_check_not_persistable), "0"});
                    continue;
                }
                final String title = checked.info.title != null ? checked.info.title : "";
                final GameSource.Pkg was = source.base();
                if (GamePreparer.ROLE_BASE.equals(checked.role) && was != null && (!was.uri.equals(u.toString()) || was.size != size)) {
                    ArtStore.delete(this); // B4S, 2026-12-10: another base game: the art made from the old one goes
                }
                source.put(new GameSource.Pkg(u.toString(), name, checked.role, checked.info.titleId,
                        checked.info.appVersion != null ? checked.info.appVersion : "?", checked.info.contentId, title, size));
                // B4S, 2026-12-11 (mixed source): an update .pkg takes the place of a chosen update folder
                if (GamePreparer.ROLE_UPDATE.equals(checked.role)) {
                    AppFiles.prefs(this).edit().remove(GameSource.UPDATE_FOLDER_KEY).apply();
                    source.updateFolder = null;
                }
                final int what = GamePreparer.ROLE_BASE.equals(checked.role) ? R.string.launch_check_ok_base
                        : GamePreparer.ROLE_UPDATE.equals(checked.role) ? R.string.launch_check_ok_update : R.string.launch_check_ok_dlc;
                lines.add(new String[] {name, Lang.t(what, checked.info.titleId, checked.info.appVersion, GameSource.gb(size)), "1"});
                if (GamePreparer.ROLE_BASE.equals(checked.role)) savePictures(u);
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

    /**
     * The base game's sce_sys pictures from its PKG entries, for the screens before the game is prepared: icon0.png and,
     * B4S, 2026-12-10 (agent LAUNCHER2-ART, launcher-ux section 10.4), pic0.png and pic1.png too (a few MB), next to the
     * index (GameArt.copyFromPackage). Nothing with "Gambar dari game" off.
     */
    private void savePictures(Uri u) {
        if (!ArtStore.enabled(this)) return;
        try (FileInputStream in = stream(getContentResolver().openFileDescriptor(u, "r"));
             io.github.dezer04.b4s.pkg.PkgFileSystem fs = io.github.dezer04.b4s.pkg.PkgFileSystem.open(in.getChannel(), "base", 4)) {
            GameArt.copyFromPackage(this, fs);
        } catch (IOException | RuntimeException e) {
            android.util.Log.w("B4S/app", "pictures: " + e);
        }
    }

    private void showPickResult(List<String[]> lines, GameSource source) {
        // B4S, 2026-12-11 (mixed source): a base game folder or an update folder completes the packages too
        final boolean complete = source.complete();
        final Sheet s = new Sheet(this, Lang.t(R.string.launch_pick_result_title), null);
        for (String[] l : lines) {
            if ("1".equals(l[2])) s.step("✓", l[0], l[1]);
            else s.warning(l[0], l[1]);
        }
        if (!source.hasBase()) s.paragraph(Lang.t(R.string.launch_pick_result_need_base));
        if (!source.hasUpdate()) s.paragraph(Lang.t(R.string.launch_pick_result_need_update));
        if (complete) {
            if (source.kind() == GameSource.Kind.MIXED) s.paragraph(Lang.t(R.string.launch_pick_result_layered, source.layoutLabel()));
            s.action(Lang.t(R.string.launch_button_prepare_now), null, true, false, () -> prepare(false));
            s.action(Lang.t(R.string.common_later), null, false, false, null);
        } else if (source.hasBase()) {
            s.action(Lang.t(R.string.launch_update_offer_pkg), null, true, false, this::pickPackages);
            s.action(Lang.t(R.string.launch_update_offer_folder), Lang.t(R.string.launch_update_offer_folder_about), false, false,
                    this::pickUpdateFolder);
            s.action(Lang.t(R.string.common_close), null, false, false, null);
        } else {
            s.action(Lang.t(R.string.launch_button_pick_again), null, true, false, this::pickPackages);
            s.action(Lang.t(R.string.common_close), null, false, false, null);
        }
        s.show();
    }

    /**
     * B4S, 2026-12-08: forgets one add-on package (its grant too) and deletes what was unpacked from it in the DLC folder:
     * the game gets every folder there (--dlc-dir), so a forgotten add-on must not stay behind. The game is prepared
     * again before the next start (the chosen files are part of GameSource.signature).
     */
    void removeDlc(GameSource.Pkg p) {
        if (busy) return;
        final GameSource s = GameSource.load(this);
        GameSource.Pkg found = null;
        for (GameSource.Pkg k : s.pkgs) if (k.uri.equals(p.uri)) found = k;
        if (found == null) return;
        s.pkgs.remove(found);
        s.save(this);
        try {
            getContentResolver().releasePersistableUriPermission(Uri.parse(found.uri), Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (RuntimeException ignored) {
            // already gone
        }
        GameSource.clearPrepared(this);
        final File unpacked = found.contentId != null && !found.contentId.isEmpty() ? new File(AppFiles.dlcDir(), found.contentId) : null;
        new Thread(() -> {
            if (unpacked != null && unpacked.exists()) GamePreparer.deleteTree(unpacked);
            main.post(this::refresh);
        }, "b4s:dlc-remove").start();
    }

    /** Forgets every chosen package (their grants too); what was prepared stays until the next preparation. */
    /** B4S, 2026-12-08: "Pilih Folder Game": the system folder picker for an unpacked dump (CUSA01159 or its parent). */
    void pickGameFolder() {
        if (!AppFiles.hasFileAccess()) {
            requireAccess();
            return;
        }
        final Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        i.putExtra("android.content.extra.SHOW_ADVANCED", true);
        try {
            startActivityForResult(i, REQUEST_GAME_FOLDER);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, Lang.t(R.string.common_no_folder_picker), Toast.LENGTH_LONG).show();
        }
    }

    /**
     * The picked tree as a file path (the game is read with plain file access, which "Akses semua file" allows):
     * "primary:Download/x" is the phone's storage, "1234-ABCD:x" a memory card. Then the folder holding eboot.bin and
     * sce_sys/param.sfo: the picked one or its CUSA01159 child. The .pkg choice is forgotten so the folder is used.
     */
    private void gameFolderPicked(Uri tree) {
        final File dir = treePath(tree);
        File game = null;
        if (dir != null) {
            for (File d : new File[] {dir, new File(dir, AppFiles.TITLE_ID)}) {
                if (new File(d, "eboot.bin").isFile() && new File(d, "sce_sys/param.sfo").isFile()) {
                    game = d;
                    break;
                }
            }
        }
        if (game == null) {
            new Sheet(this, Lang.t(R.string.launch_not_game_folder_title), Lang.t(R.string.launch_not_game_folder_text,
                    dir != null ? dir : tree, AppFiles.TITLE_ID))
                    .action(Lang.t(R.string.common_close), null, false, false, null).show();
            return;
        }
        // B4S, 2026-12-11 (mixed source): a base game folder (its param.sfo not 01.02) becomes the base side: the update
        // .pkg or update folder chosen stays (or is asked for), a base .pkg goes. Checked first (title, a base game).
        final String version = GameSource.appVersion(game);
        if (io.github.dezer04.b4s.pkg.SourceLayout.folderIsBase(version)) {
            final GamePreparer.Checked c = GamePreparer.checkFolder(game, GamePreparer.ROLE_BASE);
            if (c.problem != null) {
                new Sheet(this, Lang.t(R.string.launch_folder_wrong_title), Lang.t(R.string.launch_folder_wrong_text, game, c.problem))
                        .action(Lang.t(R.string.common_close), null, false, false, null).show();
                return;
            }
            AppFiles.prefs(this).edit().putString("game_folder", game.getPath()).apply();
            ArtStore.delete(this);
            final GameSource s = GameSource.load(this);
            final GameSource.Pkg oldBase = s.base();
            if (oldBase != null) {
                try {
                    getContentResolver().releasePersistableUriPermission(Uri.parse(oldBase.uri), Intent.FLAG_GRANT_READ_URI_PERMISSION);
                } catch (RuntimeException ignored) {
                    // already gone
                }
                s.pkgs.remove(oldBase);
                s.save(this);
            }
            GameSource.clearPrepared(this);
            refresh();
            if (GameSource.load(this).complete()) prepare(false);
            else offerUpdate();
            return;
        }
        AppFiles.prefs(this).edit().putString("game_folder", game.getPath()).remove(GameSource.UPDATE_FOLDER_KEY).apply();
        ArtStore.delete(this); // B4S, 2026-12-10: the art made from the old source goes (made again from this folder)
        if (!GameSource.load(this).pkgs.isEmpty()) clearPackages();
        GameSource.clearPrepared(this);
        refresh();
        prepare(false);
    }

    /**
     * B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): a base game is chosen (a .pkg, or a game
     * folder that is not 01.02) and its update is not: the update as a .pkg (the file picker) or as an extracted folder.
     */
    void offerUpdate() {
        if (busy) return;
        final GameSource s = GameSource.load(this);
        final String base = s.base() != null ? Lang.t(R.string.source_base_pkg, s.base().version)
                : Lang.t(R.string.source_base_folder, s.folderVersion(), s.folder);
        new Sheet(this, Lang.t(R.string.launch_update_offer_title), Lang.t(R.string.launch_update_offer_text, base))
                .action(Lang.t(R.string.launch_update_offer_pkg), Lang.t(R.string.launch_update_offer_pkg_about), true, false,
                        this::pickPackages)
                .action(Lang.t(R.string.launch_update_offer_folder), Lang.t(R.string.launch_update_offer_folder_about), false, false,
                        this::pickUpdateFolder)
                .action(Lang.t(R.string.common_cancel), null, false, false, null)
                .show();
    }

    /** B4S, 2026-12-11 (mixed source): "Pilih Folder Update": the system folder picker; the folder is read by path. */
    void pickUpdateFolder() {
        if (busy) return;
        if (!AppFiles.hasFileAccess()) {
            requireAccess();
            return;
        }
        final Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        i.putExtra("android.content.extra.SHOW_ADVANCED", true);
        try {
            startActivityForResult(i, REQUEST_UPDATE_FOLDER);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, Lang.t(R.string.common_no_folder_picker), Toast.LENGTH_LONG).show();
        }
    }

    /**
     * B4S, 2026-12-11 (mixed source): the picked tree as an extracted 01.02 update folder: the picked folder, or its
     * CUSA01159-patch or CUSA01159 child, with sce_sys/param.sfo; checked (title, an update, exactly 01.02) before it is
     * kept. It takes the place of an update .pkg. Nothing in it is written.
     */
    private void updateFolderPicked(Uri tree) {
        final File dir = treePath(tree);
        File upd = null;
        if (dir != null) {
            for (File d : new File[] {dir, new File(dir, AppFiles.TITLE_ID + "-patch"), new File(dir, AppFiles.TITLE_ID)}) {
                if (new File(d, "sce_sys/param.sfo").isFile()) {
                    upd = d;
                    break;
                }
            }
        }
        if (upd == null) {
            new Sheet(this, Lang.t(R.string.launch_not_update_folder_title), Lang.t(R.string.launch_not_update_folder_text,
                    dir != null ? dir : tree, AppFiles.TITLE_ID))
                    .action(Lang.t(R.string.common_close), null, false, false, null).show();
            return;
        }
        final GamePreparer.Checked c = GamePreparer.checkFolder(upd, GamePreparer.ROLE_UPDATE);
        if (c.problem != null) {
            new Sheet(this, Lang.t(R.string.launch_update_folder_wrong_title), Lang.t(R.string.launch_folder_wrong_text, upd, c.problem))
                    .action(Lang.t(R.string.launch_update_offer_folder), null, true, false, this::pickUpdateFolder)
                    .action(Lang.t(R.string.common_close), null, false, false, null).show();
            return;
        }
        AppFiles.prefs(this).edit().putString(GameSource.UPDATE_FOLDER_KEY, upd.getPath()).apply();
        final GameSource s = GameSource.load(this);
        final GameSource.Pkg oldUpdate = s.update();
        if (oldUpdate != null) {
            try {
                getContentResolver().releasePersistableUriPermission(Uri.parse(oldUpdate.uri), Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (RuntimeException ignored) {
                // already gone
            }
            s.pkgs.remove(oldUpdate);
            s.save(this);
        }
        GameSource.clearPrepared(this);
        refresh();
        final GameSource now = GameSource.load(this);
        if (now.complete()) {
            prepare(false);
        } else {
            new Sheet(this, Lang.t(R.string.launch_pick_result_title), null)
                    .step("✓", upd.getPath(), Lang.t(R.string.launch_update_folder_ok, c.info != null ? c.info.appVersion : "?"))
                    .paragraph(Lang.t(R.string.launch_pick_result_need_base))
                    .action(Lang.t(R.string.launch_button_pick_file), null, true, false, this::pickPackages)
                    .action(Lang.t(R.string.gamepage_pick_folder), null, false, false, this::pickGameFolder)
                    .action(Lang.t(R.string.common_close), null, false, false, null).show();
        }
    }

    /** B4S, 2026-12-11 (mixed source): "Lupakan Folder Update": the folder is no longer used (nothing in it is touched). */
    void forgetUpdateFolder() {
        AppFiles.prefs(this).edit().remove(GameSource.UPDATE_FOLDER_KEY).apply();
        GameSource.clearPrepared(this);
        refresh();
    }

    /**
     * A picked tree as a file path, or null: "primary:Download/x" is the phone's storage, "1234-ABCD:x" a memory card
     * (B4S, 2026-12-09: out of gameFolderPicked, for "Pilih Folder DLC" too).
     */
    private static File treePath(Uri tree) {
        String id;
        try {
            id = DocumentsContract.getTreeDocumentId(tree);
        } catch (IllegalArgumentException e) {
            id = "";
        }
        final int colon = id.indexOf(':');
        if (colon <= 0) return null;
        final String volume = id.substring(0, colon), rest = id.substring(colon + 1);
        final File root = "primary".equalsIgnoreCase(volume) ? android.os.Environment.getExternalStorageDirectory()
                : new File("/storage", volume);
        return rest.isEmpty() ? root : new File(root, rest);
    }

    /** "Lupakan Folder Game": back to the default folder (/sdcard/B4S/CUSA01159) or the chosen .pkg files. */
    void forgetGameFolder() {
        AppFiles.prefs(this).edit().remove("game_folder").apply();
        GameSource.clearPrepared(this);
        ArtStore.delete(this); // B4S, 2026-12-10 (agent LAUNCHER2-ART): the pictures from the game go with its source
        refresh();
    }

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
        // B4S, 2026-12-11 (mixed source): a chosen update folder is forgotten with the files (the folder stays as it is)
        AppFiles.prefs(this).edit().remove(GameSource.UPDATE_FOLDER_KEY).apply();
        GameSource.clearPrepared(this);
        ArtStore.delete(this); // B4S, 2026-12-10 (agent LAUNCHER2-ART): the pictures from the game go with its source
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
            // B4S, 2026-12-11 (mixed source): a base game folder (not 01.02) asks for its update instead of failing
            if (source.folderNeedsUpdate()) {
                offerUpdate();
                return;
            }
            run(Lang.t(R.string.launch_prepare_title), null);
            return;
        }
        if (source.kind() == GameSource.Kind.MIXED) {
            // B4S, 2026-12-11 (mixed source): layered, read in place (no unpacking: a folder side is already a folder)
            run(Lang.t(R.string.launch_prepare_title), source);
            return;
        }
        if (source.base() == null || source.update() == null) {
            if (source.hasBase()) offerUpdate(); // B4S, 2026-12-11: the update as a .pkg or a folder
            else pickPackages();
            return;
        }
        if (again) {
            run(Lang.t(R.string.launch_prepare_title), source);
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
                    LogShare.errorSheet(this, Lang.t(R.string.launch_prepare_open_failed), problem, null).show();
                    return;
                }
                chooseMode(source, bytes);
            });
        }, "b4s:size").start();
    }

    private void chooseMode(GameSource source, long bytes) {
        final long free = AppFiles.dataDir().getUsableSpace();
        final boolean fits = bytes + (512L << 20) < free;
        new Sheet(this, Lang.t(R.string.launch_mode_title), Lang.t(R.string.launch_mode_text))
                .action(Lang.t(R.string.launch_mode_read), Lang.t(R.string.launch_mode_read_about), true, false, () -> {
                    source.mode = GamePreparer.MODE_READ;
                    source.save(this);
                    run(Lang.t(R.string.launch_prepare_title), source);
                })
                .action(Lang.t(R.string.launch_mode_extract), Lang.t(fits ? R.string.launch_mode_extract_about
                        : R.string.launch_mode_extract_about_no_space, GameSource.gb(bytes), GameSource.gb(free)),
                        false, false, () -> {
                    if (!fits) {
                        new Sheet(this, Lang.t(R.string.launch_no_space_title), Lang.t(R.string.launch_no_space_text,
                                GameSource.gb(bytes + (512L << 20)), GameSource.gb(free)))
                                .action(Lang.t(R.string.common_ok), null, true, false, null).show();
                        return;
                    }
                    source.mode = GamePreparer.MODE_EXTRACT;
                    source.save(this);
                    run(Lang.t(R.string.launch_extract_title), source);
                })
                .action(Lang.t(R.string.common_cancel), null, false, false, null)
                .show();
    }

    /** Runs a preparation (packages: GamePreparer; null: boot-linked.bin from the game folder) with its progress. */
    private void run(String title, GameSource source) {
        busy = true;
        refresh();
        final ProgressBar bar = progressBar();
        final TextView label = Ui.text(this, Lang.t(R.string.launch_prepare_starting), 13.5f, Ui.SECONDARY);
        final LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(bar, Ui.matchWidth(0));
        box.addView(label, Ui.matchWidth(dp(6)));
        final AtomicBoolean cancel = new AtomicBoolean();
        final Sheet sheet = new Sheet(this, title, Lang.t(R.string.launch_prepare_keep_open)).view(box).cancelable(false);
        sheet.actionStay(Lang.t(R.string.common_cancel), true, b -> {
            cancel.set(true);
            b.setText(Lang.t(R.string.common_stopping));
            label.setText(Lang.t(R.string.launch_prepare_stopping));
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
                    listener.step(Lang.t(R.string.launch_prepare_step_bundled), 1);
                    log.println("bundled boot files written: " + BootFiles.installBundled(this, AppFiles.bootDir()));
                    // B4S, 2026-12-11 (mixed source): one line naming the source layout
                    log.println("game source: " + (source != null ? source : GameSource.load(this)).layoutForLog());
                    if (source == null) {
                        prepareFolder(listener);
                    } else {
                        log.println("source: " + source.describeForLog(this));
                        if (source.kind() == GameSource.Kind.MIXED) prepareMixed(source, listener, cancel);
                        else preparePackages(source, listener, cancel);
                        source.markPrepared(this);
                    }
                    prepareArt(listener, cancel);
                    log.println("done");
                } catch (GamePreparer.Problem e) {
                    cancelled = e.kind == GamePreparer.Problem.Kind.CANCELLED;
                    failure = e.getMessage();
                    detail = e.detail;
                    log.println("problem " + e.kind + ": " + e.getMessage() + (e.detail != null ? " / " + e.detail : ""));
                } catch (IOException | RuntimeException | OutOfMemoryError e) {
                    failure = Lang.t(R.string.launch_prepare_failed, e.getMessage());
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
                    Toast.makeText(this, Lang.t(R.string.launch_prepare_stopped), Toast.LENGTH_LONG).show();
                } else if (error != null) {
                    LogShare.errorSheet(this, Lang.t(R.string.launch_prepare_error_title), error, why).show();
                } else {
                    Toast.makeText(this, Lang.t(R.string.launch_prepare_done), Toast.LENGTH_LONG).show();
                }
            });
        }, "b4s:prepare").start();
    }

    /**
     * B4S, 2026-12-10 (agent LAUNCHER2-ART, docs/research/launcher-ux-2026-12-10.md section 10.4): "Menyiapkan gambar", the
     * last stage of a successful preparation: the launcher's pictures from the game just prepared, for about 3 s (the rest
     * goes on in the background right after). It never fails the preparation: a problem is a line in prepare.log and the
     * slot keeps its fallback. Batal stops it. Nothing with "Gambar dari game" off.
     */
    private void prepareArt(GamePreparer.Listener listener, AtomicBoolean cancel) {
        if (!ArtStore.enabled(this)) {
            listener.log("art: off (Gambar dari game), nothing made");
            return;
        }
        listener.step(Lang.t(R.string.launch_prepare_step_art), 100);
        ArtExtractor.prepare(this, cancel, listener::log);
    }

    /**
     * B4S, 2026-12-10 (agent LAUNCHER2-ART): in the background, the pictures from the game not made yet (a pass stopped by
     * the game's start goes on here) and once per launcher process one more warlord (ArtExtractor.lazy; nothing to do costs
     * nothing), only when the game is ready and not running; the pages are drawn again when something was made or deleted
     * (ArtStore.listen).
     */
    private void startArt() {
        final java.lang.ref.WeakReference<LauncherActivity> me = new java.lang.ref.WeakReference<>(this);
        ArtStore.listen(() -> {
            final LauncherActivity a = me.get();
            if (a != null && !a.isDestroyed()) a.main.post(a::refresh);
        });
        if (ArtStore.enabled(this) && state() == State.READY && !GameCacheSetting.gameRunning(this)) ArtExtractor.lazy(this, false);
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
            if (icon.isFile() && ArtStore.enabled(this)) copy(icon, AppFiles.iconFile(this));
        } finally {
            for (FileInputStream s : streams) closeQuietly(s);
        }
    }

    /**
     * B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): a layered game (GameSource MIXED): the base
     * game (its .pkg, else the game folder) and the update (its .pkg, else the update folder) to GamePreparer.prepareLayered,
     * the read mode's paths; the add-on packages as always. The folders are read in place, nothing is written there.
     */
    private void prepareMixed(GameSource source, GamePreparer.Listener listener, AtomicBoolean cancel) throws IOException {
        final List<FileInputStream> streams = new ArrayList<>();
        try {
            final GamePreparer.Side base = source.base() != null ? GamePreparer.Side.pkg(input(source.base(), streams))
                    : GamePreparer.Side.folder(source.folder);
            final GamePreparer.Side update = source.update() != null ? GamePreparer.Side.pkg(input(source.update(), streams))
                    : GamePreparer.Side.folder(source.updateFolder);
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
            GamePreparer.prepareLayered(base, update, dlc, paths, listener, cancel);
            final File icon = new File(paths.smallDir, "sce_sys/icon0.png");
            if (icon.isFile() && ArtStore.enabled(this)) copy(icon, AppFiles.iconFile(this));
        } finally {
            for (FileInputStream s : streams) closeQuietly(s);
        }
    }

    /**
     * A picked file as a stream (and its channel, for positional reads) that owns the descriptor: closing it
     * closes the ParcelFileDescriptor once (closing both would close the fd twice, which fdsan reports).
     */
    static FileInputStream stream(ParcelFileDescriptor pfd) throws IOException {
        if (pfd == null) throw new IOException(Lang.t(R.string.launch_error_cannot_open));
        return new ParcelFileDescriptor.AutoCloseInputStream(pfd);
    }

    private GamePreparer.Input input(GameSource.Pkg p, List<FileInputStream> streams) throws IOException {
        final FileInputStream in = stream(p.open(this));
        streams.add(in);
        if (in.getChannel().size() != p.size && p.size > 0) {
            throw new GamePreparer.Problem(GamePreparer.Problem.Kind.CORRUPT, Lang.t(R.string.launch_error_size_changed_picked, p.name),
                    null);
        }
        return new GamePreparer.Input(in.getChannel(), p.name);
    }

    /** The adb tests' game folder: boot-linked.bin from it (BootLinker), checked against the tested file. */
    private void prepareFolder(GamePreparer.Listener listener) throws IOException {
        final File dir = AppFiles.folderDir(this);
        final BootStatus st = BootFiles.status(dir, AppFiles.bootDir());
        if (!st.canGenerate()) {
            throw new GamePreparer.Problem(GamePreparer.Problem.Kind.CORRUPT, Lang.t(R.string.launch_error_folder_incomplete, dir,
                    String.join("; ", st.gameProblems)), null);
        }
        try {
            final BootLinker.Result r = BootFiles.generate(dir, AppFiles.bootDir(),
                    (step, percent) -> listener.step(Lang.t(R.string.launch_prepare_step_boot_linked), percent));
            listener.log("boot-linked.bin: " + r.sha256 + (r.verified ? " (the tested v1.02 file)" : " NOT verified: " + r.notes));
            if (!r.verified) {
                throw new GamePreparer.Problem(GamePreparer.Problem.Kind.BOOT_MISMATCH, Lang.t(R.string.launch_error_boot_mismatch),
                        String.join("; ", r.notes));
            }
            final File icon = new File(dir, "sce_sys/icon0.png");
            if (icon.isFile() && ArtStore.enabled(this)) copy(icon, AppFiles.iconFile(this));
            // B4S, 2026-12-09: the add-ons in the DLC folder declared for this game too (GamePreparer does it for packages).
            try {
                GamePreparer.rewriteDlcProfile(dlcPaths(), listener);
            } catch (IOException e) {
                listener.log("content profile: " + e);
            }
        } catch (BootException e) {
            throw new GamePreparer.Problem(GamePreparer.Problem.Kind.CORRUPT, Lang.t(R.string.launch_error_boot_failed, e.getMessage()),
                    null);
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
            // B4S, 2026-12-09: the profile always names what the DLC folder holds now (an add-on removed or copied by hand).
            if (AppFiles.hasFileAccess()) syncDlcProfile();
            String missing = null;
            final boolean layered = s.kind() == GameSource.Kind.MIXED; // B4S, 2026-12-11 (mixed source)
            if (s.kind() == GameSource.Kind.PACKAGES && s.mode == GamePreparer.MODE_READ || layered) {
                for (GameSource.Pkg p : new GameSource.Pkg[] {s.base(), s.update()}) {
                    if (p == null) continue; // a layered game's folder side (below)
                    try (ParcelFileDescriptor pfd = p.open(this)) {
                        if (pfd.getStatSize() != p.size) missing = Lang.t(R.string.launch_error_size_changed_prepared, p.name);
                    } catch (IOException e) {
                        missing = p.name + ": " + e.getMessage();
                    }
                    if (missing != null) break;
                }
                // B4S, 2026-12-11 (mixed source): a folder side still there (moved, renamed, or the card taken out)
                for (File f : new File[] {s.baseLayerFolder(), s.updateLayerFolder()}) {
                    if (missing == null && f != null && !new File(f, "sce_sys/param.sfo").isFile()) {
                        missing = Lang.t(R.string.launch_error_folder_gone, f);
                    }
                }
            }
            final String gpu = DeviceInfo.gpuName(this);
            final String cpuMissing = BuildConfig.CPU_V80 ? null : DeviceInfo.cpuMissing(this);
            final String problem = missing;
            main.post(() -> {
                busy = false;
                refresh();
                if (problem != null) {
                    new Sheet(this, Lang.t(R.string.launch_pkg_missing_title), Lang.t(R.string.launch_pkg_missing_text, problem))
                            .action(Lang.t(R.string.launch_button_pick_file), null, true, false, this::pickPackages)
                            .action(Lang.t(R.string.common_close), null, false, false, null).show();
                    return;
                }
                // B4S, 2026-12-07: an ARMv8.0 CPU (Snapdragon 680 class) cannot run the native code at all (SIGILL).
                // B4S, 2026-12-10: the ARMv8.0 build (BuildConfig.CPU_V80, docs/research/armv80-2026-12-10.md) runs there;
                // the normal one points to it. Also when the APK's librecomp.so needs LRCPC (LDAPR) and the CPU lacks it
                // (Exynos 9820/9825/990; docs/research/rcpc-2026-12-10.md): the ARMv8.0 build has no LDAPR either.
                if (cpuMissing != null) {
                    new Sheet(this, Lang.t(R.string.launch_cpu_v80_title),
                            Lang.t("lrcpc".equals(cpuMissing) ? R.string.launch_cpu_rcpc_text : R.string.launch_cpu_v80_text))
                            .paragraph(Lang.t(R.string.launch_cpu_v80_install))
                            .action(Lang.t(R.string.launch_button_open_releases), null, true, false, () -> {
                                try {
                                    startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(Updater.RELEASES_PAGE)));
                                } catch (RuntimeException e) {
                                    Toast.makeText(this, Updater.RELEASES_PAGE, Toast.LENGTH_LONG).show();
                                }
                            })
                            .action(Lang.t(R.string.common_close), null, false, false, null).show();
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
                    final Sheet swap = new Sheet(this, Lang.t(R.string.launch_soulexit_title), Lang.t(R.string.launch_soulexit_text)
                            + (better == null ? " " + Lang.t(R.string.launch_soulexit_import) : ""));
                    if (better != null) {
                        swap.action(Lang.t(R.string.launch_soulexit_switch), null, true, false, () -> {
                            AppFiles.prefs(this).edit().putString("driver", better.value).apply();
                            launchChecked();
                        });
                    }
                    swap.action(Lang.t(R.string.launch_button_play_anyway), null, better == null, false, this::launchChecked).show();
                    return;
                }
                // B4S, 2026-12-09: a Turnip build (Adreno only: it needs Qualcomm's KGSL) chosen on another GPU finds no
                // device and the renderer stops at once (a Galaxy A56, Xclipse 540, with Mainline Turnip v32: code 23).
                final DriverManager.Installed picked = DriverManager.find(AppFiles.driverChoice(this));
                if (picked != null && !DeviceInfo.isAdreno(gpu)
                        && picked.label().toLowerCase(java.util.Locale.ROOT).contains("turnip")) {
                    new Sheet(this, Lang.t(R.string.launch_turnip_only_title), Lang.t(R.string.launch_turnip_only_text, picked.label(), gpu)
                            + " " + Lang.t(DeviceInfo.isMali(gpu) ? R.string.launch_turnip_only_mali : R.string.launch_turnip_only_other))
                            .action(Lang.t(R.string.launch_turnip_use_auto), null, true, false, () -> {
                                AppFiles.prefs(this).edit().putString("driver", AppFiles.DRIVER_AUTO).apply();
                                refresh();
                                play();
                            })
                            .action(Lang.t(R.string.common_cancel), null, false, false, null).show();
                    return;
                }
                // B4S, 2026-12-09: a Mali on the phone's own driver crashes in libGLES_mali.so at the first frames (POCO X7
                // Pro, r49p1, again on a fresh 1.0 install: Otomatis picks the phone's driver when no PanVK is chosen, and
                // the uninstall 1.0 needs cleared that choice). Every time: offer an installed PanVK, else the download.
                if (DeviceInfo.isMali(gpu) && AppFiles.DRIVER_SYSTEM.equals(AppFiles.effectiveDriver(this))) {
                    DriverManager.Installed panvk = null;
                    for (DriverManager.Installed d : DriverManager.list()) {
                        final String l = d.label().toLowerCase(java.util.Locale.ROOT);
                        if (l.contains("panvk") || l.contains("mali")) panvk = d;
                    }
                    // B4S, 2026-12-11 (table 3): the first download not advised against (Bifrost: faux123, a download since table 4).
                    final DriverManager.Remote first = Recommendation.forThisPhone(gpu).firstDownload();
                    final Sheet need = new Sheet(this, Lang.t(R.string.launch_mali_panvk_title), Lang.t(panvk != null
                            ? R.string.launch_mali_panvk_text_installed : R.string.launch_mali_panvk_text));
                    if (panvk != null) {
                        final DriverManager.Installed use = panvk;
                        need.action(Lang.t(R.string.launch_mali_use, use.label()), null, true, false, () -> {
                            AppFiles.prefs(this).edit().putString("driver", use.value).apply();
                            refresh();
                            launchChecked();
                        });
                    } else if (first != null) {
                        need.action(Lang.t(R.string.launch_download_recommended, first.file.replace(".zip", "")), first.release, true,
                                false, () -> settingsPage.downloadRecommended(first));
                    } else {
                        need.paragraph(Lang.t(R.string.launch_mali_import));
                    }
                    need.action(Lang.t(R.string.launch_button_play_anyway), Lang.t(R.string.launch_mali_play_anyway_about), false, true,
                                    this::launchChecked)
                            .action(Lang.t(R.string.common_cancel), null, false, false, null).show();
                    return;
                }
                final String gpuProblem = DeviceInfo.gpuProblem(this, gpu);
                final android.content.SharedPreferences prefs = AppFiles.prefs(this);
                if (gpuProblem != null && !gpu.equals(prefs.getString("gpu_warned", null))) {
                    prefs.edit().putString("gpu_warned", gpu).apply();
                    new Sheet(this, Lang.t(R.string.launch_gpu_unsupported_title), gpuProblem)
                            .action(Lang.t(R.string.launch_button_play_anyway), null, true, false, this::launchChecked)
                            .action(Lang.t(R.string.common_cancel), null, false, false, null).show();
                    return;
                }
                launchChecked();
            });
        }, "b4s:play").start();
    }

    private void launch() {
        ArtExtractor.stop(); // B4S, 2026-12-10: the launcher's background art pass leaves the CPU and memory to the game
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
        if (askNotifications(this::launchChecked)) return; // B4S, 2026-12-08: once, then here again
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
        final TextView rowText = Ui.text(this, Lang.t(R.string.launch_memory_dont_show), 13.5f, Ui.SECONDARY);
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
        new Sheet(this, Lang.t(R.string.launch_memory_title), Lang.t(info.lowMemory ? R.string.launch_memory_text_low
                : R.string.launch_memory_text, GameSource.gb(info.availMem), GameSource.gb(info.totalMem)))
                .paragraph(Lang.t(R.string.launch_memory_advice))
                .view(row)
                .action(Lang.t(R.string.launch_button_continue), null, true, false, () -> {
                    remember.run();
                    launch();
                })
                .action(Lang.t(R.string.common_cancel), null, false, false, remember)
                .onCancel(remember)
                .show();
    }

    /** B4S, 2026-12-08: set once the notification question was asked (askNotifications), whatever the answer. */
    static final String NOTIFICATIONS_ASKED_KEY = "notifications_asked";
    private static final int REQUEST_NOTIFICATIONS = 7;
    /** What Main does once the system's notification question is answered. */
    private Runnable afterNotifications;

    /**
     * B4S, 2026-12-08 (GameSessionService): on Android 13 and later, the first Main asks once whether the app may show
     * notifications: the "Game berjalan" one that brings the game back. A sheet says why, then the system asks. Without
     * the permission the session service still keeps the game alive, only its notification is not shown, so either answer
     * starts the game. True when it asked: `then` runs after the answer. Never for the scripted tests (autostart: launch).
     */
    private boolean askNotifications(Runnable then) {
        if (android.os.Build.VERSION.SDK_INT < 33) return false;
        if (checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) == android.content.pm.PackageManager.PERMISSION_GRANTED) {
            return false;
        }
        final android.content.SharedPreferences prefs = AppFiles.prefs(this);
        if (prefs.getBoolean(NOTIFICATIONS_ASKED_KEY, false)) return false;
        prefs.edit().putBoolean(NOTIFICATIONS_ASKED_KEY, true).apply();
        new Sheet(this, Lang.t(R.string.launch_notif_title), Lang.t(R.string.launch_notif_text))
                .paragraph(Lang.t(R.string.launch_notif_denied))
                .action(Lang.t(R.string.launch_notif_allow), null, true, false, () -> {
                    afterNotifications = then;
                    try {
                        requestPermissions(new String[] {android.Manifest.permission.POST_NOTIFICATIONS}, REQUEST_NOTIFICATIONS);
                    } catch (RuntimeException e) {
                        android.util.Log.w("B4S/app", "notification permission: " + e);
                        afterNotifications = null;
                        then.run();
                    }
                })
                .action(Lang.t(R.string.common_later), null, false, false, then)
                .onCancel(then)
                .show();
        return true;
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode != REQUEST_NOTIFICATIONS) return;
        final Runnable then = afterNotifications;
        afterNotifications = null;
        if (then != null) main.post(then); // after this activity is resumed again
    }

    /** Ends the game in the background (after asking) and starts a new one. */
    void confirmRestart() {
        final int pid = gameProcess();
        if (pid == 0) {
            refresh();
            return;
        }
        new Sheet(this, Lang.t(R.string.launch_restart_title), Lang.t(R.string.launch_restart_text))
                .action(Lang.t(R.string.launch_button_restart), null, true, false, () -> {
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
                .action(Lang.t(R.string.common_cancel), null, false, false, null).show();
    }

    /** B4S, 2026-12-08: a game runs (in the foreground or the background): no update check or install then. */
    boolean gameRunning() {
        return gameProcess() != 0;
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
     * background, Main would bring that one back, so ask to close it now. `what`: the setting's name in the launcher's
     * language (B4S, 2026-12-10, agent I18N: callers pass Lang.t(...)).
     */
    void settingChangedNeedsRestart(String what) {
        final int pid = gameProcess();
        if (pid == 0) return;
        new Sheet(this, Lang.t(R.string.launch_setting_changed_title, what), Lang.t(R.string.launch_setting_changed_text,
                inSentence(what)))
                .action(Lang.t(R.string.launch_button_close_game), null, true, false, () -> {
                    CrashReport.leavingOnPurpose(this, pid);
                    android.os.Process.killProcess(pid);
                })
                .action(Lang.t(R.string.common_later), null, false, false, null).show();
    }

    /**
     * B4S, 2026-12-10 (agent I18N): a setting's name inside a sentence: Bahasa Indonesia all lower case, as before ("driver
     * gpu"); English only its first letter, and not an abbreviation's ("GPU driver", "graphics preset").
     */
    private static String inSentence(String name) {
        if (!Lang.english()) return name.toLowerCase(Locale.ROOT);
        if (name.length() < 2 || !Character.isLowerCase(name.charAt(1))) return name;
        return Character.toLowerCase(name.charAt(0)) + name.substring(1);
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
            body.append(Lang.t(R.string.launch_crash_stall, r.stallCount, r.stallSeconds, Lang.t("system".equals(r.stallDriver)
                    ? R.string.launch_crash_stall_driver_system : "custom".equals(r.stallDriver) ? R.string.launch_crash_stall_driver_custom
                    : R.string.launch_crash_stall_driver_bundled)));
        }
        final Sheet s = new Sheet(this, Lang.t(r.what != null ? R.string.launch_crash_title : R.string.launch_crash_stall_title),
                body.toString());
        final String tail = AppFiles.hasFileAccess() ? AppFiles.logTail(6) : null;
        if (tail != null) s.note(tail);
        s.paragraph(Lang.t(R.string.launch_crash_send_log_hint));
        s.action(Lang.t(R.string.launch_button_send_log), null, true, false, () -> LogShare.share(this));
        // B4S, 2026-12-10 (dev14, owner's decision 5): after a "rusak" verdict, the .pkg check is offered (never run by itself).
        if (Lang.t(R.string.crash_damaged_pkg).equals(r.what) && GameSource.load(this).base() != null) {
            s.action(Lang.t(R.string.wizard_verify), null, false, false, this::verifyPackage);
        }
        final boolean onSystem = AppFiles.DRIVER_SYSTEM.equals(AppFiles.effectiveDriver(this));
        final String gpu = AppFiles.prefs(this).getString("gpu_name", "");
        // B4S, 2026-12-08: a device lost on the bundled Turnip of an Adreno 6xx/740/8xx: the driver that held there first.
        // The bundled Turnip hung on the same shaders on a POCO F4 (650) and a realme GT Master (642L, in Ultimate),
        // and TurnipZ v0.5.0 ran the F4 44 minutes without one (DriverManager.recommended). The other 7xx (TurnipZ in the
        // download list since 1.0, untried there) keep this notice without the offer. B4S, 2026-12-11 (table 3): the first
        // download not advised against (Recommendation.firstDownload), so the 642L gets no offer: TurnipZ lost the device
        // there 2 of 2 times, and the bundled Turnip is its row's first choice.
        final int adreno = DeviceInfo.adrenoModel(gpu);
        final DriverManager.Remote first = DeviceInfo.isAdreno(gpu) && r.what != null
                && (adreno < 700 || adreno == 740 || adreno >= 800)
                && r.deviceLost && AppFiles.DRIVER_BUNDLED.equals(AppFiles.effectiveDriver(this))
                ? Recommendation.forThisPhone(gpu).firstDownload() : null;
        if (first != null) {
            s.action(Lang.t(R.string.launch_download_recommended, first.file.replace(".zip", "")), first.release, true, false,
                    () -> settingsPage.downloadRecommended(first));
        }
        if (r.vulkanTooOld && DeviceInfo.isAdreno(gpu)) {
            // B4S (0.1.2): the driver in use had no Vulkan 1.3; Turnip has it on an Adreno.
            s.action(Lang.t(R.string.launch_crash_use_turnip), Lang.t(R.string.launch_crash_use_turnip_about),
                    true, false, () -> {
                        AppFiles.prefs(this).edit().putString("driver", AppFiles.DRIVER_BUNDLED).apply();
                        refresh();
                    });
        } else if (!onSystem && DeviceInfo.systemVulkanUsable(this) && !DeviceInfo.isMali(gpu)) {
            // B4S, 2026-12-08: not on a Mali. No Mali driver of the phone has BC textures, and the POCO X7 Pro's
            // (Mali-G720, r49p1, Vulkan 1.3) crashed in libGLES_mali.so on the first frames.
            s.action(Lang.t(R.string.launch_crash_try_system), Lang.t(R.string.launch_crash_try_system_about),
                    false, false, () -> {
                        AppFiles.prefs(this).edit().putString("driver", AppFiles.DRIVER_SYSTEM).apply();
                        refresh();
                    });
        } else if (DeviceInfo.isAdreno(gpu)) {
            s.action(Lang.t(R.string.launch_crash_try_turnip), Lang.t(R.string.launch_crash_try_turnip_about),
                    false, false, () -> {
                        AppFiles.prefs(this).edit().putString("driver", AppFiles.DRIVER_BUNDLED).apply();
                        refresh();
                    });
        }
        if (r.nativeCrash && !AppFiles.safeMode(this)) {
            s.action(Lang.t(R.string.launch_crash_try_safe), Lang.t(R.string.launch_crash_try_safe_about), false, false, () -> {
                AppFiles.prefs(this).edit().putBoolean("safe_mode", true).apply();
                refresh();
            });
        } else if (r.failed && !r.nativeCrash && AppFiles.safeMode(this)) {
            // B4S, 2026-12-07: Mode aman on, and an end it cannot help with (CrashReport.Report.nativeCrash).
            s.action(Lang.t(R.string.launch_crash_safe_off), Lang.t(R.string.launch_crash_safe_off_about), false, false,
                    () -> {
                        AppFiles.prefs(this).edit().putBoolean("safe_mode", false).apply();
                        refresh();
                    });
        }
        s.action(Lang.t(R.string.common_close), null, false, false, null).show();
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
