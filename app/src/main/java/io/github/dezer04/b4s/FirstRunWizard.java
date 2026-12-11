package io.github.dezer04.b4s;

import android.content.Context;
import android.graphics.Bitmap;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.List;

import io.github.dezer04.b4s.art.ArtStore;

/**
 * B4S, 2026-12-10 (dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §3, §10.5): the first-run flow, a full
 * page in place of the tabs while the game is not ready on a new install. Its first page is the language (owner: the
 * switch must be easy to find), then seven steps, each built on what the launcher already does:
 * <ol>
 *   <li>Cek HP (Prechecks: CPU, GPU and its driver, RAM, free space; the ARMv8.0 APK's link when the CPU needs it);</li>
 *   <li>Izin file ("Akses semua file");</li>
 *   <li>File game: base game, update 01.02 (required), DLC, or an extracted folder (LauncherActivity.pickPackages,
 *       pickGameFolder; the picked files' sheet as before);</li>
 *   <li>Siapkan (LauncherActivity.prepare: Baca langsung or Ekstrak, the progress, "Menyiapkan gambar"), with the optional
 *       "Periksa isi file .pkg" (PkgVerify; owner's decision 5: offered, never run on its own);</li>
 *   <li>Driver GPU: Recommendation's first driver, Unduh / Pakai / Impor in one tap (decision 7);</li>
 *   <li>Setelan: the table's settings, Terapkan or Atur sendiri (decision 6: applied after one tap);</li>
 *   <li>Siap: the notification permission (moved here from the first Main), the RAM, Main.</li>
 * </ol>
 * The background of the step's header: our kozane band and crest; from step 4 the title background
 * (ArtStore.SLOT_TITLE_BG, the player's own pic0.png), step 6 the featured warlord (SLOT_FEATURED, normal edition) on the
 * right; the text always on the left over a 94 % → 35 % scrim.
 *
 * <p>Saved as "onboarded" (a new key, an int): absent/0 not started, 1 the language page passed, 2 finished or skipped. A
 * launcher whose game is ready marks it finished (an update over an installed, working game never sees it). Leaving the
 * flow (Back, "Ke Beranda") keeps it unfinished: Beranda's Main opens it again at the first step not done. The page's step
 * survives recreate() (LauncherActivity keeps it in its saved state).
 */
final class FirstRunWizard {
    static final String KEY = "onboarded";
    static final int NONE = 0, LANGUAGE_DONE = 1, DONE = 2;
    static final int STEP_LANGUAGE = 0, STEP_DEVICE = 1, STEP_ACCESS = 2, STEP_FILES = 3, STEP_PREPARE = 4, STEP_DRIVER = 5,
            STEP_SETTINGS = 6, STEP_READY = 7;
    private static final int[] STEP_NAMES = {0, R.string.wizard_step_device, R.string.wizard_step_access, R.string.wizard_step_files,
            R.string.wizard_step_prepare, R.string.wizard_step_driver, R.string.wizard_step_settings, R.string.wizard_step_ready};

    private final LauncherActivity a;
    private int step;
    private boolean landscape;
    /** Cek HP's results (Prechecks.run, off the main thread), null while it runs. */
    private List<Prechecks.Check> checks;
    private boolean checking;
    /** The header's art (ArtStore), looked for once. */
    private Bitmap titleBg, featured;
    private boolean artAsked;

    FirstRunWizard(LauncherActivity activity, int step) {
        a = activity;
        this.step = step;
    }

    static int progress(Context c) {
        return AppFiles.prefs(c).getInt(KEY, NONE);
    }

    static void mark(Context c, int value) {
        if (progress(c) < value) AppFiles.prefs(c).edit().putInt(KEY, value).apply();
    }

    /**
     * Whether the flow opens by itself now: not finished and the game not ready. A ready game marks it finished, so it never
     * comes back once the game ran (forgetting the game later does not bring it back either; Main does, see resumeStep).
     */
    static boolean wanted(LauncherActivity a) {
        if (progress(a) >= DONE) return false;
        if (a.state() == LauncherActivity.State.READY) {
            mark(a, DONE);
            return false;
        }
        return true;
    }

    /** Where the flow goes on: the language page until it is passed, then the first step the state says is not done. */
    static int resumeStep(LauncherActivity a) {
        if (progress(a) < LANGUAGE_DONE) return STEP_LANGUAGE;
        switch (a.state()) {
            case NO_ACCESS:
                return STEP_DEVICE;
            case NO_GAME:
                return STEP_FILES;
            case NEEDS_PREPARE:
                return STEP_PREPARE;
            default:
                return STEP_DRIVER;
        }
    }

    int step() {
        return step;
    }

    /** The launcher's state changed (LauncherActivity.refresh): a step done by it moves on, and the page is drawn again. */
    void refresh() {
        final LauncherActivity.State st = a.state();
        if (step == STEP_ACCESS && AppFiles.hasFileAccess()) step = st == LauncherActivity.State.NO_GAME ? STEP_FILES : next(STEP_FILES - 1);
        if (step == STEP_FILES && st == LauncherActivity.State.NEEDS_PREPARE) step = STEP_PREPARE;
        if ((step == STEP_FILES || step == STEP_PREPARE) && st == LauncherActivity.State.READY) step = STEP_DRIVER;
        a.redrawWizard();
    }

    /** The step after `from`, past those the state says are done. */
    private int next(int from) {
        final LauncherActivity.State st = a.state();
        int s = from + 1;
        if (s == STEP_ACCESS && st != LauncherActivity.State.NO_ACCESS) s++;
        if (s == STEP_FILES && (st == LauncherActivity.State.NEEDS_PREPARE || st == LauncherActivity.State.READY)) s++;
        if (s == STEP_PREPARE && st == LauncherActivity.State.READY) s++;
        return Math.min(s, STEP_READY);
    }

    private void go(int to) {
        step = to;
        a.redrawWizard();
    }

    /** Finished (Main, "Lewati"): saved, the tabs back. */
    void finish() {
        mark(a, DONE);
        a.closeWizard();
    }

    /** Back: the language page counts as passed; any other step leaves the flow unfinished (Main opens it again). */
    void back() {
        if (step == STEP_LANGUAGE) {
            mark(a, LANGUAGE_DONE);
            a.closeWizard();
            return;
        }
        a.closeWizard();
    }

    /** Lanjut on the language page: the choice in force stays; on to Cek HP. */
    void languageDone() {
        mark(a, LANGUAGE_DONE);
        go(STEP_DEVICE);
    }

    // --- the page ---------------------------------------------------------------------------------------------------------

    /** The page for the phone's shape. */
    View view(boolean landscape) {
        this.landscape = landscape;
        loadArt();
        if (step == STEP_LANGUAGE) return languagePage(landscape);
        final LinearLayout body = column(Gravity.NO_GRAVITY);
        final LinearLayout foot = new LinearLayout(a);
        foot.setGravity(Gravity.CENTER_VERTICAL);
        foot.setPadding(a.dp(16), a.dp(8), a.dp(16), a.dp(12));
        final String[] head = fill(body, foot);
        final View top = header(head[0], head[1]);
        final ScrollView scroll = new ScrollView(a);
        scroll.setFillViewport(true);
        scroll.setVerticalScrollBarEnabled(false);
        final LinearLayout inner = column(Gravity.CENTER_HORIZONTAL);
        final int width = a.getResources().getDisplayMetrics().widthPixels;
        final int w = landscape ? ViewGroup.LayoutParams.MATCH_PARENT : Math.min(a.dp(560), width - a.dp(32));
        inner.addView(body, new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT));
        inner.setPadding(landscape ? a.dp(16) : 0, a.dp(6), landscape ? a.dp(16) : 0, a.dp(12));
        scroll.addView(inner, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        if (!landscape) {
            final LinearLayout page = column(Gravity.NO_GRAVITY);
            page.addView(top, Ui.matchWidth(0));
            page.addView(scroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
            page.addView(foot, Ui.matchWidth(0));
            return page;
        }
        // Landscape (§5): the step's header and the list of steps on the left, the content and its buttons on the right.
        final LinearLayout row = new LinearLayout(a);
        final LinearLayout left = column(Gravity.NO_GRAVITY);
        left.addView(top, Ui.matchWidth(0));
        left.addView(stepList(), Ui.matchWidth(a.dp(6)));
        final ScrollView leftScroll = new ScrollView(a);
        leftScroll.setVerticalScrollBarEnabled(false);
        leftScroll.addView(left);
        row.addView(leftScroll, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 0.42f));
        final LinearLayout right = column(Gravity.NO_GRAVITY);
        right.addView(scroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        right.addView(foot, Ui.matchWidth(0));
        row.addView(right, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 0.58f));
        return row;
    }

    /** The step's content into `body` and its buttons into `foot`; returns {title, lead}. */
    private String[] fill(LinearLayout body, LinearLayout foot) {
        switch (step) {
            case STEP_DEVICE:
                return deviceStep(body, foot);
            case STEP_ACCESS:
                return accessStep(body, foot);
            case STEP_FILES:
                return filesStep(body, foot);
            case STEP_PREPARE:
                return prepareStep(body, foot);
            case STEP_DRIVER:
                return driverStep(body, foot);
            case STEP_SETTINGS:
                return settingsStep(body, foot);
            default:
                return readyStep(body, foot);
        }
    }

    // --- 1. Cek HP ----------------------------------------------------------------------------------------------------

    private String[] deviceStep(LinearLayout body, LinearLayout foot) {
        if (checks == null) {
            body.addView(Ui.text(a, Lang.t(R.string.wizard_checking), 13, Ui.MUTED), Ui.matchWidth(a.dp(8)));
            if (!checking) {
                checking = true;
                new Thread(() -> {
                    DeviceInfo.gpuName(a); // queried once, off the main thread (the launcher may still be asking)
                    final List<Prechecks.Check> got = Prechecks.run(a);
                    a.runOnUiThread(() -> {
                        checking = false;
                        checks = got;
                        if (step == STEP_DEVICE) a.redrawWizard();
                    });
                }, "b4s:prechecks").start();
            }
        } else {
            int worst = Prechecks.OK;
            for (Prechecks.Check k : checks) worst = Math.max(worst, k.status);
            body.addView(bar(Prechecks.verdict(checks), worst), Ui.matchWidth(a.dp(4)));
            for (Prechecks.Check k : checks) check(body, k.status == Prechecks.OK ? 1 : k.status == Prechecks.WARN ? 0 : -1, k.title, k.note, null);
            if (Prechecks.cpuMissing(a) != null) {
                body.addView(Ui.button(a, Lang.t(R.string.launch_button_open_releases), Ui.PRIMARY, v -> {
                    try {
                        a.startActivity(new android.content.Intent(android.content.Intent.ACTION_VIEW,
                                android.net.Uri.parse(Updater.RELEASES_PAGE)));
                    } catch (RuntimeException e) {
                        android.widget.Toast.makeText(a, Updater.RELEASES_PAGE, android.widget.Toast.LENGTH_LONG).show();
                    }
                }), Ui.matchWidth(a.dp(10)));
                body.addView(Ui.text(a, Lang.t(R.string.launch_cpu_v80_install), 12, Ui.SECONDARY), Ui.matchWidth(a.dp(6)));
            }
        }
        buttons(foot, Lang.t(R.string.wizard_skip_all), this::finish, Lang.t(R.string.wizard_next), () -> go(next(STEP_DEVICE)));
        return new String[] {Lang.t(R.string.wizard_device_title), Lang.t(R.string.wizard_device_lead)};
    }

    // --- 2. Izin file ---------------------------------------------------------------------------------------------------

    private String[] accessStep(LinearLayout body, LinearLayout foot) {
        final boolean granted = AppFiles.hasFileAccess();
        body.addView(Ui.text(a, Lang.t(R.string.launch_access_text, BuildConfig.DATA_DIR, AppFiles.dataDir()), 13, Ui.SECONDARY),
                Ui.matchWidth(a.dp(6)));
        if (granted) {
            body.addView(bar(Lang.t(R.string.wizard_access_done), Prechecks.OK), Ui.matchWidth(a.dp(10)));
        } else {
            check(body, -2, Lang.t(R.string.launch_access_open), Lang.t(R.string.launch_access_step1_text, Lang.t(R.string.app_name)), "1");
            check(body, -2, Lang.t(R.string.launch_access_step2_title), Lang.t(R.string.launch_access_step2_text), "2");
        }
        buttons(foot, Lang.t(R.string.wizard_back), () -> go(STEP_DEVICE), Lang.t(granted ? R.string.wizard_next : R.string.wizard_access_allow),
                granted ? () -> go(next(STEP_ACCESS)) : a::grantFileAccess);
        return new String[] {Lang.t(R.string.wizard_access_title), Lang.t(R.string.wizard_access_lead)};
    }

    // --- 3. File game ---------------------------------------------------------------------------------------------------

    private String[] filesStep(LinearLayout body, LinearLayout foot) {
        final GameSource s = GameSource.load(a);
        final boolean wholeFolder = s.kind() == GameSource.Kind.FOLDER && !s.folderNeedsUpdate();
        if (wholeFolder) {
            check(body, 1, Lang.t(R.string.wizard_files_folder_in_use, AppFiles.folderDir(a)), null, null);
        } else {
            final GameSource.Pkg base = s.base(), update = s.update();
            // B4S, 2026-12-11 (mixed source): either side may be an extracted folder
            final boolean baseFolder = base == null && s.baseFolderInUse(), updateFolder = update == null && s.updateFolder != null;
            check(body, base != null || baseFolder ? 1 : -1, Lang.t(R.string.wizard_files_base), base != null
                    ? base.titleId + " · v" + base.version + " · " + GameSource.gb(base.size) + "\n" + base.name
                    : baseFolder ? Lang.t(R.string.wizard_files_folder_side, s.folderVersion(), s.folder)
                    : Lang.t(R.string.wizard_files_none), null);
            check(body, update != null || updateFolder ? 1 : -1, Lang.t(R.string.wizard_files_update), update != null
                    ? update.titleId + " · v" + update.version + " · " + GameSource.gb(update.size) + "\n" + update.name
                    : updateFolder ? Lang.t(R.string.wizard_files_folder_side, GameSource.appVersion(s.updateFolder), s.updateFolder)
                    : Lang.t(R.string.wizard_files_update_missing), null);
            if (s.hasBase() && !s.hasUpdate()) {
                // B4S, 2026-12-11 (mixed source): the update as a .pkg, or as an extracted folder
                body.addView(Ui.button(a, R.drawable.ic_file, Lang.t(R.string.wizard_files_pick_update), Ui.PRIMARY, v -> a.pickPackages()),
                        Ui.matchWidth(a.dp(6)));
                body.addView(Ui.button(a, R.drawable.ic_folder, Lang.t(R.string.launch_update_offer_folder), Ui.PLAIN,
                        v -> a.pickUpdateFolder()), Ui.matchWidth(a.dp(6)));
            }
            final int dlc = s.dlc().size();
            check(body, -3, Lang.t(R.string.wizard_files_dlc), dlc > 0 ? Lang.t(R.string.wizard_files_dlc_some, dlc)
                    : Lang.t(R.string.wizard_files_dlc_none), null);
        }
        final LinearLayout folder = new LinearLayout(a);
        folder.setOrientation(LinearLayout.VERTICAL);
        folder.setPadding(a.dp(14), a.dp(11), a.dp(14), a.dp(11));
        folder.setBackground(Ui.panelTouch(a, Ui.RADIUS_CARD));
        final TextView ft = Ui.text(a, Lang.t(R.string.wizard_files_folder), 13.5f, Ui.TEXT);
        ft.setTypeface(Ui.MEDIUM);
        folder.addView(ft);
        folder.addView(Ui.text(a, Lang.t(R.string.wizard_files_folder_about), 12, Ui.SECONDARY));
        folder.setFocusable(true);
        folder.setClickable(true);
        folder.setOnClickListener(v -> a.pickGameFolder());
        body.addView(folder, Ui.matchWidth(a.dp(9)));
        note(body, Lang.t(R.string.wizard_files_note));
        final boolean complete = wholeFolder || s.complete();
        buttons(foot, Lang.t(R.string.wizard_back), () -> go(STEP_DEVICE), Lang.t(complete ? R.string.wizard_next : R.string.wizard_files_pick),
                complete ? () -> go(STEP_PREPARE) : a::pickPackages);
        return new String[] {Lang.t(R.string.wizard_files_title), Lang.t(R.string.wizard_files_lead)};
    }

    // --- 4. Siapkan -----------------------------------------------------------------------------------------------------

    private String[] prepareStep(LinearLayout body, LinearLayout foot) {
        final LauncherActivity.State st = a.state();
        final GameSource s = GameSource.load(a);
        if (st == LauncherActivity.State.READY) {
            body.addView(bar(Lang.t(R.string.wizard_prepare_done), Prechecks.OK), Ui.matchWidth(a.dp(4)));
        } else if (s.kind() == GameSource.Kind.MIXED) {
            // B4S, 2026-12-11 (mixed source): one way only: layered, read in place
            check(body, -3, Lang.t(R.string.wizard_prepare_layered, s.layoutLabel()), Lang.t(R.string.wizard_prepare_layered_about), null);
        } else if (s.kind() != GameSource.Kind.FOLDER) {
            check(body, -3, Lang.t(R.string.wizard_prepare_read), Lang.t(R.string.launch_mode_read_about), null);
            check(body, -3, Lang.t(R.string.wizard_prepare_extract), Lang.t(R.string.wizard_prepare_extract_about), null);
        }
        if ((s.kind() == GameSource.Kind.PACKAGES || s.kind() == GameSource.Kind.MIXED) && s.base() != null) {
            final LinearLayout verify = new LinearLayout(a);
            verify.setOrientation(LinearLayout.VERTICAL);
            verify.setPadding(a.dp(14), a.dp(11), a.dp(14), a.dp(11));
            verify.setBackground(Ui.panelTouch(a, Ui.RADIUS_CARD));
            final TextView vt = Ui.text(a, Lang.t(R.string.wizard_verify), 13.5f, Ui.TEXT);
            vt.setTypeface(Ui.MEDIUM);
            verify.addView(vt);
            verify.addView(Ui.text(a, Lang.t(R.string.wizard_verify_about, Math.max(1, PkgVerify.estimateSeconds(s.base().size) / 60)),
                    12, Ui.SECONDARY));
            verify.setFocusable(true);
            verify.setClickable(true);
            verify.setOnClickListener(v -> a.verifyPackage());
            body.addView(verify, Ui.matchWidth(a.dp(9)));
        }
        buttons(foot, Lang.t(R.string.wizard_back), () -> go(STEP_FILES), Lang.t(st == LauncherActivity.State.READY ? R.string.wizard_next
                : R.string.wizard_prepare_go), st == LauncherActivity.State.READY ? () -> go(STEP_DRIVER) : () -> a.prepare(false));
        return new String[] {Lang.t(R.string.wizard_prepare_title), Lang.t(R.string.wizard_prepare_lead)};
    }

    // --- 5. Driver GPU --------------------------------------------------------------------------------------------------

    private String[] driverStep(LinearLayout body, LinearLayout foot) {
        final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
        final Recommendation rec = Recommendation.forThisPhone(gpu);
        final int[] vk = DeviceInfo.systemVulkan(a);
        check(body, -3, gpu.isEmpty() ? Lang.t(R.string.set_drv_gpu_unknown) : gpu, Lang.t(R.string.pre_gpu_vulkan, vk[0], vk[1]), null);
        final Recommendation.Driver d = rec.driver();
        final boolean inUse = rec.driverInUse(a);
        final LinearLayout card = Ui.card(a);
        final LinearLayout tags = new LinearLayout(a);
        tags.addView(tag(Lang.t(R.string.set_drv_page_recommended), Ui.ACCENT, Ui.GOLD, Ui.ON_ACCENT));
        tags.addView(tag(Recommendation.statusName(d.status), 0, d.status == Recommendation.TESTED ? Ui.SUCCESS : Ui.GOLD,
                d.status == Recommendation.TESTED ? Ui.SUCCESS : Ui.GOLD2));
        card.addView(tags);
        card.addView(Ui.display(a, d.name, 20, Ui.TEXT), Ui.matchWidth(a.dp(6)));
        if (d.note != null) card.addView(Ui.text(a, d.note, 12, Ui.SECONDARY), Ui.matchWidth(a.dp(4)));
        final View action = inUse ? Ui.text(a, "✓ " + Lang.t(R.string.wizard_driver_in_use), 13, Ui.SUCCESS) : driverAction(d);
        if (action != null) {
            final LinearLayout.LayoutParams ap = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            ap.topMargin = a.dp(10);
            card.addView(action, ap);
        }
        body.addView(card, Ui.matchWidth(a.dp(9)));
        if (rec.warning != null) body.addView(bar(rec.warning, Prechecks.WARN), Ui.matchWidth(a.dp(8)));
        note(body, Lang.t(R.string.set_drv_page_first_session));
        if (rec.drivers.size() > 1) {
            final StringBuilder others = new StringBuilder();
            for (int i = 1; i < rec.drivers.size(); i++) {
                final Recommendation.Driver o = rec.drivers.get(i);
                others.append(i > 1 ? "; " : "").append(o.name).append(" (").append(Recommendation.statusName(o.status)).append(')');
            }
            note(body, Lang.t(R.string.wizard_driver_others, others));
        }
        buttons(foot, Lang.t(R.string.wizard_skip), () -> go(STEP_SETTINGS), Lang.t(R.string.wizard_next), () -> go(STEP_SETTINGS));
        return new String[] {Lang.t(R.string.wizard_driver_title), Lang.t(R.string.wizard_driver_lead)};
    }

    /** One tap for the recommended driver: Pakai (installed), Unduh (the known download), Impor .zip, Otomatis. */
    private View driverAction(Recommendation.Driver d) {
        if (d.status == Recommendation.CANNOT) return null;
        switch (d.kind) {
            case Recommendation.Driver.AUTO:
                return Ui.chip(a, Lang.t(R.string.set_drv_page_auto), true, v -> {
                    AppFiles.prefs(a).edit().putString("driver", AppFiles.DRIVER_AUTO).apply();
                    a.refresh();
                });
            case Recommendation.Driver.SYSTEM:
                return null;
            default:
                final DriverManager.Installed have = d.installed();
                if (have != null) {
                    return Ui.chip(a, Lang.t(R.string.set_drv_page_use), true, v -> {
                        AppFiles.prefs(a).edit().putString("driver", have.value).apply();
                        a.refresh();
                    });
                }
                if (d.remote != null) {
                    return Ui.button(a, R.drawable.ic_download, Lang.t(R.string.set_drv_page_download) + " " + d.name, Ui.PRIMARY,
                            v -> a.downloadDriver(d.remote));
                }
                return Ui.button(a, R.drawable.ic_file, Lang.t(R.string.set_drv_page_import), Ui.PRIMARY, v -> a.pickDriverZip());
        }
    }

    // --- 6. Setelan -----------------------------------------------------------------------------------------------------

    private String[] settingsStep(LinearLayout body, LinearLayout foot) {
        final String gpu = AppFiles.prefs(a).getString("gpu_name", "");
        final Recommendation rec = Recommendation.forThisPhone(gpu);
        if (rec.preset < 0) {
            body.addView(bar(Lang.t(R.string.wizard_settings_none), Prechecks.WARN), Ui.matchWidth(a.dp(4)));
            buttons(foot, Lang.t(R.string.wizard_back), () -> go(STEP_DRIVER), Lang.t(R.string.wizard_next), () -> go(STEP_READY));
        } else {
            final LinearLayout card = Ui.card(a);
            final TextView t = Ui.text(a, Lang.t(R.string.home_rec_title, gpu), 13.5f, Ui.TEXT);
            t.setTypeface(Ui.BOLD);
            card.addView(t);
            kv(card, Lang.t(R.string.set_basic_profile_title), AppFiles.presetName(rec.preset));
            kv(card, Lang.t(R.string.set_perf_fps_title), "30");
            kv(card, Lang.t(R.string.set_gfx_shadows_title), Lang.t(rec.shadows ? R.string.set_on : R.string.set_off));
            kv(card, Lang.t(R.string.set_basic_screen_title), Lang.t(R.string.set_basic_screen_fit));
            if (BuildConfig.LITE) kv(card, Lang.t(R.string.set_gfx_hud_title), Lang.t(R.string.set_on));
            kv(card, Lang.t(R.string.nav_section_driver), rec.driver().name);
            body.addView(card, Ui.matchWidth(a.dp(4)));
            final boolean applied = AppFiles.recommendedApplied(a, gpu);
            if (applied) body.addView(bar(Lang.t(R.string.home_rec_applied, HomePage.summary(rec)), Prechecks.OK), Ui.matchWidth(a.dp(8)));
            note(body, Lang.t(R.string.wizard_settings_game30));
            buttons(foot, Lang.t(R.string.wizard_settings_self), () -> go(STEP_READY), Lang.t(R.string.common_apply), () -> {
                if (!applied) AppFiles.applyRecommended(a, gpu);
                go(STEP_READY);
            });
        }
        return new String[] {Lang.t(R.string.wizard_settings_title), Lang.t(R.string.wizard_settings_lead)};
    }

    // --- 7. Siap ----------------------------------------------------------------------------------------------------------

    private String[] readyStep(LinearLayout body, LinearLayout foot) {
        if (android.os.Build.VERSION.SDK_INT >= 33) {
            final boolean granted = a.checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS)
                    == android.content.pm.PackageManager.PERMISSION_GRANTED;
            if (granted) {
                body.addView(bar(Lang.t(R.string.wizard_ready_notif_done), Prechecks.OK), Ui.matchWidth(a.dp(4)));
            } else {
                check(body, -3, Lang.t(R.string.launch_notif_title), Lang.t(R.string.launch_notif_text), null);
                body.addView(Ui.button(a, Lang.t(R.string.wizard_ready_notif), Ui.PLAIN, v -> a.askNotificationsNow()), Ui.matchWidth(a.dp(6)));
            }
        }
        final android.app.ActivityManager.MemoryInfo m = LauncherActivity.memoryInfo(a);
        if (m != null) {
            final boolean low = LauncherActivity.memoryLow(m);
            check(body, low ? 0 : 1, Lang.t(R.string.lite_tip_close_apps_title),
                    Lang.t(R.string.lite_tip_close_apps_ram, GameSource.gb(m.availMem), GameSource.gb(m.totalMem)), null);
        }
        note(body, Lang.t(R.string.wizard_ready_tip));
        buttons(foot, Lang.t(R.string.wizard_ready_home), this::finish, Lang.t(R.string.home_play), () -> {
            finish();
            a.onPrimary();
        });
        return new String[] {Lang.t(R.string.wizard_ready_title), Lang.t(R.string.wizard_ready_lead)};
    }

    // --- the language page --------------------------------------------------------------------------------------------

    private View languagePage(boolean landscape) {
        final ScrollView scroll = new ScrollView(a);
        scroll.setFillViewport(true);
        scroll.setVerticalScrollBarEnabled(false);
        final LinearLayout outer = column(Gravity.CENTER_HORIZONTAL);
        final View band = new View(a);
        band.setBackground(Ui.kozane(a));
        outer.addView(band, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(landscape ? 40 : 90)));
        final LinearLayout column = column(Gravity.NO_GRAVITY);
        final int w = Math.min(a.dp(560), a.getResources().getDisplayMetrics().widthPixels - a.dp(32));
        outer.addView(column, new LinearLayout.LayoutParams(w, ViewGroup.LayoutParams.WRAP_CONTENT));
        final ImageView mark = Ui.icon(a, R.drawable.ic_globe, Ui.GOLD, 44);
        final LinearLayout.LayoutParams mp = new LinearLayout.LayoutParams(a.dp(44), a.dp(44));
        mp.topMargin = a.dp(landscape ? 0 : 6);
        mp.gravity = Gravity.CENTER_HORIZONTAL;
        column.addView(mark, mp);
        final TextView title = Ui.display(a, Lang.t(R.string.set_adv_language_title), 26, Ui.TEXT);
        title.setGravity(Gravity.CENTER);
        column.addView(title, Ui.matchWidth(a.dp(10)));
        final TextView lead = Ui.text(a, Lang.t(R.string.wizard_lang_lead), 13.5f, Ui.SECONDARY);
        lead.setGravity(Gravity.CENTER);
        column.addView(lead, Ui.matchWidth(a.dp(8)));
        final String now = Lang.choice(a);
        View chosen = null;
        for (int i = 0; i < Lang.CHOICES.length; i++) {
            final String pick = Lang.CHOICES[i];
            final boolean auto = Lang.AUTO.equals(pick);
            final String name = auto ? Lang.t(R.string.wizard_lang_auto) : Lang.t(Lang.CHOICE_NAMES[i]);
            final String about = auto ? Lang.t(R.string.wizard_lang_auto_now,
                    Lang.t(Lang.resolvesToEnglish(Lang.AUTO) ? R.string.lang_choice_en : R.string.lang_choice_id)) : null;
            final View row = option(name, about, pick.equals(now));
            if (pick.equals(now)) chosen = row;
            row.setOnClickListener(v -> {
                if (!pick.equals(now)) a.setLanguage(pick); // the screen is made again in it, on this page
            });
            column.addView(row, Ui.matchWidth(a.dp(i == 0 ? 18 : 8)));
        }
        final LinearLayout next = Ui.button(a, Lang.t(R.string.wizard_next), Ui.PRIMARY, v -> languageDone());
        next.setMinimumHeight(a.dp(54));
        final LinearLayout.LayoutParams np = Ui.matchWidth(a.dp(22));
        np.bottomMargin = a.dp(16);
        column.addView(next, np);
        final View focus = chosen;
        if (focus != null) focus.post(focus::requestFocus);
        scroll.addView(outer, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return scroll;
    }

    /** One language: a radio mark, its name, a line under it (may be null); the chosen one marked. */
    private View option(String name, String about, boolean selected) {
        final LinearLayout row = new LinearLayout(a);
        row.setOrientation(LinearLayout.VERTICAL);
        row.setPadding(a.dp(16), a.dp(12), a.dp(16), a.dp(12));
        row.setMinimumHeight(a.dp(52));
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setBackground(selected ? Ui.focusBox(a, Ui.ACCENT_SUBTLE, 0, Ui.RADIUS_CARD) : Ui.panelTouch(a, Ui.RADIUS_CARD));
        row.setFocusable(true);
        row.setClickable(true);
        final TextView t = Ui.text(a, (selected ? "●  " : "○  ") + name, 15, selected ? Ui.ACCENT_PRESSED : Ui.TEXT);
        t.setTypeface(selected ? Ui.BOLD : Ui.MEDIUM);
        row.addView(t);
        if (about != null) {
            final TextView line = Ui.text(a, about, 12.5f, Ui.SECONDARY);
            line.setPadding(a.dp(22), a.dp(2), 0, 0);
            row.addView(line);
        }
        return row;
    }

    // --- the header ---------------------------------------------------------------------------------------------------

    /**
     * The step's header: the art (title_bg from step 4, the featured warlord on step 6) or our kozane band and crest, the
     * left-to-right scrim, "Persiapan · n/7 · name" with "Lewati" at its right, seven marks, the title and the lead.
     */
    private View header(String title, String lead) {
        final FrameLayout top = new FrameLayout(a);
        final Bitmap art = step == STEP_SETTINGS && featured != null ? null : step >= STEP_PREPARE ? titleBg : null;
        if (art != null) {
            final ArtView picture = new ArtView(a, 0.3f, 0.4f);
            picture.setImageBitmap(art);
            top.addView(picture, match());
        } else {
            final View band = new View(a);
            band.setBackground(Ui.kozane(a));
            top.addView(band, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(64), Gravity.TOP));
            // B4S, 2026-12-11 (agent LOGO): the crest stays here: a faint watermark standing in for the art
            // (launcher-ux-2026-12-10.md §10.5), not the app's mark (Ui.emblem).
            final ImageView crest = Ui.crest(a, Ui.GOLD & 0x00FFFFFF | 0x17000000, 170);
            final FrameLayout.LayoutParams cp = new FrameLayout.LayoutParams(a.dp(170), a.dp(170), Gravity.TOP | Gravity.END);
            cp.rightMargin = -a.dp(30);
            cp.topMargin = -a.dp(14);
            top.addView(crest, cp);
        }
        if (step == STEP_SETTINGS && featured != null) {
            final ImageView fig = new ImageView(a);
            fig.setScaleType(ImageView.ScaleType.FIT_END);
            fig.setImageBitmap(featured);
            final FrameLayout.LayoutParams fp = new FrameLayout.LayoutParams(a.dp(190), a.dp(230), Gravity.TOP | Gravity.END);
            fp.rightMargin = -a.dp(14);
            top.addView(fig, fp);
        }
        final View across = new View(a);
        across.setBackground(Ui.scrimAcross(0xF0, 0xCC, 0x59));
        top.addView(across, match());
        final View fade = new View(a);
        fade.setBackground(Ui.scrim(0x33, 0x00, 0xFF));
        top.addView(fade, match());
        final LinearLayout words = column(Gravity.NO_GRAVITY);
        words.setPadding(a.dp(16), a.dp(14), a.dp(12), a.dp(16));
        final LinearLayout caption = new LinearLayout(a);
        caption.setGravity(Gravity.CENTER_VERTICAL);
        final TextView c = Ui.text(a, Lang.t(R.string.wizard_caption, step, Lang.t(STEP_NAMES[step])).toUpperCase(java.util.Locale.ROOT),
                10.5f, Ui.GOLD);
        c.setTypeface(Ui.BOLD);
        c.setLetterSpacing(0.12f);
        caption.addView(c, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final TextView skip = Ui.text(a, Lang.t(R.string.wizard_skip_all), 12, Ui.MUTED);
        skip.setPadding(a.dp(10), a.dp(8), a.dp(4), a.dp(8));
        skip.setBackground(Ui.focusBox(a, 0, 0, Ui.RADIUS_CONTROL));
        skip.setFocusable(true);
        skip.setOnClickListener(v -> finish());
        caption.addView(skip);
        words.addView(caption);
        final LinearLayout dots = new LinearLayout(a);
        for (int i = STEP_DEVICE; i <= STEP_READY; i++) {
            final View dot = new View(a);
            dot.setBackground(Ui.box(a, i < step ? Ui.GOLD : i == step ? Ui.ACCENT_HI : 0xFF3A2D25, 0, 1));
            final LinearLayout.LayoutParams dp = new LinearLayout.LayoutParams(0, a.dp(3), 1f);
            if (i > STEP_DEVICE) dp.leftMargin = a.dp(4);
            dots.addView(dot, dp);
        }
        final LinearLayout.LayoutParams dsp = new LinearLayout.LayoutParams(a.dp(landscape ? 200 : 180), ViewGroup.LayoutParams.WRAP_CONTENT);
        dsp.topMargin = a.dp(6);
        words.addView(dots, dsp);
        final TextView t = Ui.display(a, title, landscape ? 22 : 24, Ui.TEXT);
        t.setShadowLayer(a.dp(5), 0, a.dp(1), 0xFF000000);
        words.addView(t, Ui.matchWidth(a.dp(10)));
        final TextView l = Ui.text(a, lead, 13, Ui.SECONDARY);
        l.setShadowLayer(a.dp(4), 0, 0, 0xFF000000);
        words.addView(l, Ui.matchWidth(a.dp(3)));
        top.addView(words, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return top;
    }

    /** Landscape: the seven steps under the header, the done ones in gold, the open one marked. */
    private View stepList() {
        final LinearLayout list = column(Gravity.NO_GRAVITY);
        list.setPadding(a.dp(16), 0, a.dp(8), a.dp(12));
        for (int i = STEP_DEVICE; i <= STEP_READY; i++) {
            final TextView t = Ui.text(a, (i < step ? "✓  " : i == step ? "◆  " : "·  ") + Lang.t(STEP_NAMES[i]), 12.5f,
                    i < step ? Ui.GOLD : i == step ? Ui.TEXT : Ui.MUTED);
            t.setTypeface(i == step ? Ui.BOLD : Ui.REGULAR);
            t.setPadding(0, a.dp(3), 0, a.dp(3));
            list.addView(t);
        }
        return list;
    }

    /** The art for the header, once (off the main thread); the page is drawn again when it comes. */
    private void loadArt() {
        if (artAsked) return;
        artAsked = true;
        new Thread(() -> {
            final Bitmap t = ArtStore.get(a, ArtStore.SLOT_TITLE_BG);
            final Bitmap f = ArtStore.inEdition(ArtStore.SLOT_FEATURED) ? ArtStore.get(a, ArtStore.SLOT_FEATURED) : null;
            a.runOnUiThread(() -> {
                titleBg = t;
                featured = f;
                if ((t != null || f != null) && step != STEP_LANGUAGE) a.redrawWizard();
            });
        }, "b4s:wizard-art").start();
    }

    // --- pieces ----------------------------------------------------------------------------------------------------------

    /**
     * A check row: a mark in a disc (1 ✓ gold, 0 ! amber, -1 × red, -2 a number `number`, -3 a plain dot), the title, a
     * note under it (may be null); fill only.
     */
    private void check(LinearLayout body, int ok, String title, String note, String number) {
        final LinearLayout row = new LinearLayout(a);
        row.setPadding(a.dp(12), a.dp(10), a.dp(12), a.dp(10));
        row.setBackground(Ui.panel(a, Ui.RADIUS_CARD));
        final TextView mark = Ui.text(a, ok == 1 ? "✓" : ok == 0 ? "!" : ok == -1 ? "×" : ok == -2 ? number : "·", 12,
                ok == 1 ? 0xFF1A1206 : ok == 0 ? Ui.PENDING : ok == -1 ? Ui.DANGER_TEXT : Ui.GOLD2);
        mark.setTypeface(Ui.BOLD);
        mark.setGravity(Gravity.CENTER);
        mark.setBackground(Ui.box(a, ok == 1 ? Ui.GOLD : ok == 0 ? Ui.PENDING_BG : ok == -1 ? Ui.DANGER_BG : Ui.ACCENT_SUBTLE, 0, Ui.RADIUS_PILL));
        final LinearLayout.LayoutParams mp = new LinearLayout.LayoutParams(a.dp(22), a.dp(22));
        mp.rightMargin = a.dp(11);
        row.addView(mark, mp);
        final LinearLayout words = column(Gravity.NO_GRAVITY);
        final TextView t = Ui.text(a, title, 13.5f, Ui.TEXT);
        t.setTypeface(Ui.MEDIUM);
        words.addView(t);
        if (note != null && !note.isEmpty()) {
            words.addView(Ui.text(a, note, 12, ok == -1 && number == null ? Ui.DANGER_TEXT : Ui.SECONDARY), Ui.matchWidth(a.dp(2)));
        }
        row.addView(words, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        body.addView(row, Ui.matchWidth(a.dp(7)));
    }

    /** A verdict bar: green (OK), amber (WARN) or red (BAD) fill, no outline. */
    private View bar(String text, int status) {
        final TextView t = Ui.text(a, text, 12.5f, status == Prechecks.OK ? Ui.SUCCESS : status == Prechecks.WARN ? Ui.PENDING : Ui.DANGER_TEXT);
        t.setPadding(a.dp(12), a.dp(9), a.dp(12), a.dp(9));
        t.setBackground(Ui.box(a, status == Prechecks.OK ? Ui.SUCCESS_BG : status == Prechecks.WARN ? Ui.PENDING_BG : Ui.DANGER_BG, 0,
                Ui.RADIUS_CARD));
        return t;
    }

    private void note(LinearLayout body, String text) {
        final TextView t = Ui.text(a, text, 12, Ui.MUTED);
        t.setPadding(a.dp(2), 0, a.dp(2), 0);
        body.addView(t, Ui.matchWidth(a.dp(10)));
    }

    private void kv(LinearLayout card, String key, String value) {
        final LinearLayout row = new LinearLayout(a);
        row.setPadding(0, a.dp(6), 0, 0);
        row.addView(Ui.text(a, key, 12.5f, Ui.MUTED), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final TextView v = Ui.text(a, value, 12.5f, Ui.TEXT);
        v.setTypeface(Ui.BOLD);
        v.setGravity(Gravity.END);
        v.setSingleLine(true);
        v.setEllipsize(TextUtils.TruncateAt.END);
        row.addView(v, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.2f));
        card.addView(row, Ui.matchWidth(0));
    }

    private TextView tag(String label, int fill, int edge, int color) {
        final TextView t = Ui.tag(a, label, fill, edge, color);
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        p.rightMargin = a.dp(5);
        t.setLayoutParams(p);
        return t;
    }

    /** The foot: a plain button (left) and the primary one (right, focused first). */
    private void buttons(LinearLayout foot, String secondary, Runnable onSecondary, String primary, Runnable onPrimary) {
        final LinearLayout s = Ui.button(a, secondary, Ui.PLAIN, v -> onSecondary.run());
        foot.addView(s, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final LinearLayout p = Ui.button(a, primary, Ui.PRIMARY, v -> {
            if (!a.busy()) onPrimary.run();
        });
        final LinearLayout.LayoutParams pp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.4f);
        pp.leftMargin = a.dp(10);
        foot.addView(p, pp);
        p.post(p::requestFocus);
    }

    private LinearLayout column(int gravity) {
        final LinearLayout c = new LinearLayout(a);
        c.setOrientation(LinearLayout.VERTICAL);
        c.setGravity(gravity);
        return c;
    }

    private static FrameLayout.LayoutParams match() {
        return new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
    }
}
