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
        final TextView app = Ui.text(a, BuildConfig.LITE ? "B4S Lite" : "B4S-Android", 20, Ui.TEXT); // B4S, 2026-12-09: the edition
        app.setTypeface(Typeface.DEFAULT_BOLD);
        card.addView(app);
        card.addView(Ui.text(a, "Sengoku Basara 4 Sumeragi untuk Android  ·  v" + BuildConfig.VERSION_NAME + " (build "
                + BuildConfig.VERSION_CODE + ", " + BuildConfig.BUILD_TYPE + (BuildConfig.CPU_V80 ? ", ARMv8.0" : "") + ")", 12.5f,
                Ui.SECONDARY));
        // B4S, 2026-12-08 (Updater, docs/release/UPDATER.md): Cek Update, and what the last check found under it.
        card.addView(button(R.drawable.ic_download, "Cek Update", () -> a.updates().checkNow()));
        updateLine = Ui.text(a, "", 12, Ui.MUTED);
        updateLine.setPadding(a.dp(2), a.dp(6), a.dp(2), 0);
        card.addView(updateLine);
        refresh();
        card.addView(Ui.line(a));
        card.addView(credit("Kode game native", recomp.isFile() ? "librecomp.so, " + Math.round(recomp.length() / 1e6) + " MB"
                : "tidak ada (FEX saja)"));
        card.addView(credit("Port Android", "DeZer04"));
        card.addView(credit("Port PC asli (dasar port ini, GPL-2.0-or-later)", "krixsan · Basara-4-Sumeragi-Native-PC"));
        card.addView(credit("Turunan dari", "SpartanPort (Felipe Prado) · bloodborne_pc for Windows (Supermedo) · bloodborne_pc (deadinside28)"));
        card.addView(credit("Renderer PS4 ke Vulkan", "shadPS4 team · perbaikan oleh cuesta4"));
        card.addView(credit("Suara Ngs2, patch dan perbaikan", "Razz (basara4-native-pc)"));
        card.addView(credit("CPU x86-64 di ARM", "FEX-Emu (MIT)"));
        card.addView(credit("Driver GPU", "Mesa Turnip (MIT): build bawaan oleh Vauzi; unduhan dari whitebelyash/AdrenoToolsDrivers"));
        // B4S FRAMEGEN: libbloodframe.so, loaded only with frame generation on (FrameGenSetting); no Lossless.dll inside.
        card.addView(credit("Frame generation (opsional)", "Bloodframe (ducvd89, MIT) · lsfg-vk (PancakeTAS, MIT) via fork Android "
                + "GameNative (Ragnarok93, MIT) · dxbc (zlib) · pe-parse (MIT) · volk (MIT). Tidak berafiliasi dengan Lossless "
                + "Scaling; Lossless.dll tidak disertakan, pakai milikmu sendiri."));
        card.addView(credit("Ikon launcher", "Feather (Cole Bemis, MIT)"));
        card.addView(credit("Lainnya", "SDL3 (zlib) · libadrenotools (BSD-2) · LibAtrac9 (MIT) · "
                + "Vulkan-Headers · VMA · Boost · robin-map · AMD FidelityFX · Snapdragon GSR (Qualcomm, BSD-3) · Dear ImGui · "
                + "sirit · xbyak · miniz · magic_enum · "
                + "half · DejaVu · LLVM libc++ · pembaca .pkg mengikuti shadPS4 (GPL-2.0-or-later)"));
        card.addView(button("Yang baru di v" + BuildConfig.VERSION_NAME, () -> TextPage.showWhatsNew(a)));
        card.addView(button("Panduan game (menu Jepang)", () -> TextPage.showGuide(a, false)));
        card.addView(button("Lisensi & Kredit Lengkap", this::showNotice));
        card.addView(button(R.drawable.ic_share, "Kirim Log", () -> LogShare.share(a)));
        card.addView(button("Laporan Crash Terakhir", this::showCrash));
        card.addView(button(LauncherActivity.SOURCE_URL.isEmpty() ? "Kode Sumber (segera)" : "Kode Sumber", () -> {
            if (LauncherActivity.SOURCE_URL.isEmpty()) {
                new Sheet(a, "Kode sumber", "Kode sumber (GPL) akan dipublikasikan bersama rilis publik. Untuk sekarang tanyakan "
                        + "ke pengembang.").action("OK", null, true, false, null).show();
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
        final TextView thanks = Ui.text(a, "Terima kasih untuk para tester dan semua yang mendukung project ini di Saweria "
                + "(saweria.co/deozz).", 11.5f, Ui.MUTED);
        card.addView(thanks, Ui.matchWidth(a.dp(8)));
        final TextView note = Ui.text(a, "Proyek penggemar tidak resmi, tidak berafiliasi dengan Capcom; Sengoku Basara milik "
                + "Capcom. Aplikasi ini tidak berisi data game: pakai file game dari salinan milikmu sendiri.", 11.5f, Ui.MUTED);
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
            s.append("Update tersedia: ").append(found).append(". Ketuk Cek Update untuk melihat yang baru dan memasang.");
            color = Ui.ACCENT_PRESSED;
        } else {
            final long at = Updater.lastChecked(a);
            final String note = Updater.lastNote(a);
            s.append(at > 0 ? "Terakhir dicek " + new java.text.SimpleDateFormat("dd-MM-yyyy HH:mm", java.util.Locale.ROOT)
                    .format(new java.util.Date(at)) + (note != null ? ": " + note : ".") : "Belum pernah dicek.");
        }
        if (!Updater.autoCheck(a)) s.append(" Cek otomatis mati (Pengaturan › Lanjutan).");
        if (!override.isEmpty()) {
            s.append("\nSumber update uji: ").append(override);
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
        name.setTypeface(Typeface.DEFAULT_BOLD);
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
    private void showCrash() {
        final File report = new File(CrashReport.dir(a), "last_crash.txt");
        final String text = report.isFile() ? AppFiles.readText(report) : null;
        if (text == null || text.trim().isEmpty()) {
            new Sheet(a, "Laporan crash", "Belum ada laporan crash: game belum pernah tertutup tiba-tiba di HP ini.")
                    .action("OK", null, true, false, null).show();
            return;
        }
        final Sheet s = new Sheet(a, "Laporan crash terakhir", new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm",
                java.util.Locale.ROOT).format(new java.util.Date(report.lastModified())));
        final TextView t = Ui.text(a, text.length() > 4000 ? text.substring(0, 4000) + "\n…" : text, 11, Ui.SECONDARY);
        t.setTypeface(Typeface.MONOSPACE);
        t.setTextIsSelectable(true);
        s.view(t);
        final String tail = AppFiles.hasFileAccess() ? AppFiles.logTail(8) : null;
        if (tail != null) s.note("game.log:\n" + tail);
        s.action("Kirim Log", null, true, false, () -> LogShare.share(a)).action("Tutup", null, false, false, null).show();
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
            text = "NOTICE.md tidak ada di APK ini.";
        }
        final TextView t = Ui.text(a, text, 11.5f, Ui.SECONDARY);
        t.setTypeface(Typeface.MONOSPACE);
        t.setTextIsSelectable(true);
        new Sheet(a, "Lisensi & kredit", null).view(t).action("Tutup", null, true, false, null).show();
    }
}
