package io.github.dezer04.b4s;

import android.content.Intent;
import android.graphics.Typeface;
import android.net.Uri;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;

/**
 * The Tentang tab: the version (for matching reports to builds), who made what (the repository's NOTICE.md,
 * shown in full from the APK's assets), "Kirim log" and the last crash's report, the source link, and that no
 * game data is included. Release notes: none in the repository yet (docs/research/launcher-relayout.md).
 * B4S, 2026-12-08 (quick win 4): "Yang baru" and "Panduan game" (TextPage, from the APK's assets/teks).
 * B4S, 2026-12-08: "Cek Update" under the version (UpdateFlow, Updater: the project's GitHub releases).
 */
final class AboutPage {
    private final LauncherActivity a;
    private final LinearLayout card;
    /** B4S, 2026-12-08 (Updater): under Cek Update, what the last check found (refresh). */
    private final TextView updateLine;

    AboutPage(LauncherActivity activity) {
        a = activity;
        card = Ui.card(a);
        final File recomp = new File(a.getApplicationInfo().nativeLibraryDir, "librecomp.so");
        // B4S, 2026-12-06 (docs/research/launcher-relayout.md): the version as the page's header, as the sibling port's.
        // B4S, 2026-12-10 (dev14, direction B): our crest and the name in the display face; the native code's line (from
        // Beranda's old status block) under the version.
        final LinearLayout head = new LinearLayout(a);
        head.setGravity(android.view.Gravity.CENTER_VERTICAL);
        // B4S, 2026-12-11 (agent LOGO): the app's emblem (Ui.emblem, the launcher icon's kabuto) in its own colours, was the
        // gold crest; 48 dp (the emblem ~38 dp wide, as the crest's ring was 40) and 2 dp less margin, so the name keeps
        // nearly the room it had.
        final LinearLayout.LayoutParams cp = new LinearLayout.LayoutParams(a.dp(48), a.dp(48));
        cp.rightMargin = a.dp(10);
        head.addView(Ui.emblem(a, 48), cp);
        // B4S, 2026-12-11 (owner): the app's name for players (app_name: "Basara 4 Sumeragi", Lite's "Basara 4 Sumeragi Lite",
        // was "B4S-Android" / "B4S Lite"), on one line beside the emblem: Lite's name is 260 dp at 22 sp, a little more
        // than a 360 dp phone leaves there, so it takes a smaller size rather than wrap (Ui.oneLine).
        final TextView app = Ui.oneLine(Ui.display(a, Lang.t(R.string.app_name), 22, Ui.TEXT), 14, 22);
        head.addView(app, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        card.addView(head);
        card.addView(Ui.text(a, Lang.t(R.string.about_game_for_android) + "  ·  v" + BuildConfig.VERSION_NAME + " (build "
                + BuildConfig.VERSION_CODE + ", " + BuildConfig.BUILD_TYPE + (BuildConfig.CPU_V80 ? ", ARMv8.0" : "") + ")", 12.5f,
                Ui.SECONDARY), Ui.matchWidth(a.dp(8)));
        card.addView(Ui.text(a, (recomp.isFile() ? Lang.t(R.string.home_version_native, Math.round(recomp.length() / 1e6))
                : Lang.t(R.string.home_version_fex)) + (AppFiles.safeMode(a) ? " · " + Lang.t(R.string.home_version_safe_mode) : ""),
                12, Ui.MUTED));
        // B4S, 2026-12-08 (Updater, docs/release/UPDATER.md): Cek Update, and what the last check found under it.
        card.addView(button(R.drawable.ic_download, Lang.t(R.string.about_check_update), () -> a.updates().checkNow()));
        updateLine = Ui.text(a, "", 12, Ui.MUTED);
        updateLine.setPadding(a.dp(2), a.dp(6), a.dp(2), 0);
        card.addView(updateLine);
        refresh();
        card.addView(Ui.line(a));
        card.addView(credit(Lang.t(R.string.about_credit_native), recomp.isFile() ? "librecomp.so, "
                + Math.round(recomp.length() / 1e6) + " MB" : Lang.t(R.string.about_credit_native_none)));
        card.addView(credit(Lang.t(R.string.about_credit_port), "DeZer04"));
        card.addView(credit(Lang.t(R.string.about_credit_pc_port), "krixsan · Basara-4-Sumeragi-Native-PC"));
        card.addView(credit(Lang.t(R.string.about_credit_derived), "SpartanPort (Felipe Prado) · bloodborne_pc for Windows (Supermedo) · bloodborne_pc (deadinside28)"));
        card.addView(credit(Lang.t(R.string.about_credit_renderer), Lang.t(R.string.about_credit_renderer_who)));
        card.addView(credit(Lang.t(R.string.about_credit_ngs2), "Razz (basara4-native-pc)"));
        card.addView(credit(Lang.t(R.string.about_credit_cpu), "FEX-Emu (MIT)"));
        card.addView(credit(Lang.t(R.string.nav_section_driver), Lang.t(R.string.about_credit_driver_who)));
        // B4S FRAMEGEN: libbloodframe.so, loaded only with frame generation on (FrameGenSetting); no Lossless.dll inside.
        card.addView(credit(Lang.t(R.string.about_credit_framegen), Lang.t(R.string.about_credit_framegen_who)));
        card.addView(credit(Lang.t(R.string.about_credit_icons), "Feather (Cole Bemis, MIT)"));
        card.addView(credit(Lang.t(R.string.about_credit_other), Lang.t(R.string.about_credit_other_who)));
        card.addView(button(Lang.t(R.string.about_whats_new, BuildConfig.VERSION_NAME), () -> TextPage.showWhatsNew(a)));
        card.addView(button(Lang.t(R.string.about_guide), () -> TextPage.showGuide(a, false)));
        card.addView(button(Lang.t(R.string.about_licenses), this::showNotice));
        card.addView(button(R.drawable.ic_share, Lang.t(R.string.about_send_log), () -> LogShare.share(a)));
        card.addView(button(Lang.t(R.string.about_last_crash), this::showCrash));
        card.addView(button(Lang.t(LauncherActivity.SOURCE_URL.isEmpty() ? R.string.about_source_soon : R.string.about_source), () -> {
            if (LauncherActivity.SOURCE_URL.isEmpty()) {
                new Sheet(a, Lang.t(R.string.about_source_title), Lang.t(R.string.about_source_later))
                        .action(Lang.t(R.string.common_ok), null, true, false, null).show();
                return;
            }
            try {
                a.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(LauncherActivity.SOURCE_URL)));
            } catch (RuntimeException e) {
                android.widget.Toast.makeText(a, LauncherActivity.SOURCE_URL, android.widget.Toast.LENGTH_LONG).show();
            }
        }));
        // B4S, 2026-12-09: support, as in the Utage port's Credits.
        final LinearLayout support = LauncherActivity.saweriaButton(a);
        support.setLayoutParams(Ui.matchWidth(a.dp(12)));
        card.addView(support);
        final TextView thanks = Ui.text(a, Lang.t(R.string.about_thanks), 11.5f, Ui.MUTED);
        card.addView(thanks, Ui.matchWidth(a.dp(8)));
        final TextView note = Ui.text(a, Lang.t(R.string.about_disclaimer), 11.5f, Ui.MUTED);
        card.addView(note, Ui.matchWidth(a.dp(12)));
    }

    View view() {
        return card;
    }

    /** The line under Cek Update: a newer release found, else when the last check ran and what it said. */
    void refresh() {
        final String found = Updater.foundVersion(a);
        final String override = Updater.overrideUrl(a);
        final StringBuilder s = new StringBuilder();
        int color = Ui.MUTED;
        if (found != null) {
            s.append(Lang.t(R.string.about_update_found, found));
            color = Ui.ACCENT_PRESSED;
        } else {
            final long at = Updater.lastChecked(a);
            final String note = Updater.lastNote(a);
            final String when = at > 0 ? new java.text.SimpleDateFormat("dd-MM-yyyy HH:mm", java.util.Locale.ROOT)
                    .format(new java.util.Date(at)) : null;
            s.append(when == null ? Lang.t(R.string.about_update_never_checked) : note != null
                    ? Lang.t(R.string.about_update_last_checked_note, when, note) : Lang.t(R.string.about_update_last_checked, when));
        }
        if (!Updater.autoCheck(a)) s.append(' ').append(Lang.t(R.string.about_update_auto_off));
        if (!override.isEmpty()) {
            s.append('\n').append(Lang.t(R.string.about_update_test_source, override));
            if (found == null) color = Ui.PENDING;
        }
        updateLine.setText(s);
        updateLine.setTextColor(color);
    }

    private View credit(String what, String who) {
        final LinearLayout row = new LinearLayout(a);
        row.setOrientation(LinearLayout.VERTICAL);
        row.setPadding(0, a.dp(5), 0, a.dp(5));
        row.addView(Ui.text(a, what, 11.5f, Ui.MUTED));
        final TextView name = Ui.text(a, who, 14, Ui.TEXT);
        name.setTypeface(Ui.BOLD);
        row.addView(name);
        return row;
    }

    private View button(String label, Runnable run) {
        return button(0, label, run);
    }

    private View button(int icon, String label, Runnable run) {
        final LinearLayout b = Ui.button(a, icon, label, Ui.PLAIN, v -> run.run());
        b.setLayoutParams(Ui.matchWidth(a.dp(8)));
        return b;
    }

    /**
     * The last game run's report (CrashReport: last_crash.txt in the app's files, also in "Kirim log"), with the
     * tail of game.log; or that there is none.
     */
    void showCrash() {
        final File report = new File(CrashReport.dir(a), "last_crash.txt");
        final String text = report.isFile() ? AppFiles.readText(report) : null;
        if (text == null || text.trim().isEmpty()) {
            new Sheet(a, Lang.t(R.string.about_crash_title), Lang.t(R.string.about_crash_none))
                    .action(Lang.t(R.string.common_ok), null, true, false, null).show();
            return;
        }
        final Sheet s = new Sheet(a, Lang.t(R.string.about_crash_last_title), new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm",
                java.util.Locale.ROOT).format(new java.util.Date(report.lastModified())));
        final TextView t = Ui.text(a, text.length() > 4000 ? text.substring(0, 4000) + "\n…" : text, 11, Ui.SECONDARY);
        t.setTypeface(Typeface.MONOSPACE);
        t.setTextIsSelectable(true);
        s.view(t);
        final String tail = AppFiles.hasFileAccess() ? AppFiles.logTail(8) : null;
        if (tail != null) s.note("game.log:\n" + tail);
        s.action(Lang.t(R.string.about_send_log), null, true, false, () -> LogShare.share(a))
                .action(Lang.t(R.string.common_close), null, false, false, null).show();
    }

    /** NOTICE.md from the APK (app/build.gradle copyNotice), as plain text. */
    private void showNotice() {
        String text;
        try (InputStream in = a.getAssets().open("NOTICE.md")) {
            final ByteArrayOutputStream out = new ByteArrayOutputStream();
            final byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            text = out.toString(StandardCharsets.UTF_8.name());
        } catch (IOException e) {
            text = Lang.t(R.string.text_asset_missing, "NOTICE.md");
        }
        final TextView t = Ui.text(a, text, 11.5f, Ui.SECONDARY);
        t.setTypeface(Typeface.MONOSPACE);
        t.setTextIsSelectable(true);
        new Sheet(a, Lang.t(R.string.about_licenses_title), null).view(t).action(Lang.t(R.string.common_close), null, true, false, null)
                .show();
    }
}
