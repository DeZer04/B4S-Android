package io.github.dezer04.b4s;

import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.view.View;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * B4S, 2026-12-08: the launcher's side of Updater (as the sibling port's LauncherActivity update part): the quiet check
 * when the launcher opens, "Cek Update" (Tentang, Pengaturan › Lanjutan, the row on Beranda), the release's notes before
 * anything is downloaded ("Yang baru di v…", a TextPage), "install unknown apps", the download sheet and the hand-over to
 * the system's installer.
 */
final class UpdateFlow {
    private final LauncherActivity a;
    private final Handler main = new Handler(Looper.getMainLooper());
    /** A quiet check, a Cek Update runs (Cek Update does not wait for the quiet one: the player is looking). */
    private boolean autoChecking, checking;
    /** The release waiting for "Instal aplikasi tak dikenal": back from the system's setting it carries on (onResume). */
    private Updater.Release waitingPermission;
    /** The update sheet while Android installs; UpdateReceiver closes it when the install failed or was cancelled. */
    private static Sheet installing;

    UpdateFlow(LauncherActivity activity) {
        a = activity;
    }

    /**
     * The launcher opened: the quiet check, when "Cek update otomatis" is on and the last check is 12 hours old. Never for
     * the scripted tests (`scripted`: started with autostart), never while the game runs or the launcher works on
     * something. It shows nothing but Beranda's row when it finds a newer release.
     */
    void autoCheck(boolean scripted) {
        if (scripted || autoChecking || checking || a.busy() || !Updater.autoDue(a) || a.gameRunning()) return;
        Updater.markChecked(a);
        autoChecking = true;
        final android.content.Context app = a.getApplicationContext();
        new Thread(() -> {
            final Updater.Check result = Updater.check(app);
            main.post(() -> {
                autoChecking = false;
                Updater.remember(app, result);
                if (!a.isDestroyed()) a.refresh();
            });
        }, "b4s:update-check").start();
    }

    /** Back in the launcher: the update that waited for the install permission carries on. */
    void onResume() {
        final Updater.Release r = waitingPermission;
        if (r == null) return;
        waitingPermission = null;
        if (Updater.canInstall(a)) {
            start(r);
        } else {
            Toast.makeText(a, "Izin memasang update belum diberikan.", Toast.LENGTH_LONG).show();
        }
    }

    /** "Cek Update": asks GitHub now and says what it found (the release's notes when there is a newer one). */
    void checkNow() {
        if (checking) return;
        checking = true;
        final ProgressBar bar = a.progressBar();
        bar.setIndeterminate(true);
        final boolean[] gone = {false};
        final Sheet wait = new Sheet(a, "Cek update", "Memeriksa rilis di GitHub…").view(bar);
        wait.action("Batal", null, false, false, () -> gone[0] = true).onCancel(() -> gone[0] = true).show();
        final android.content.Context app = a.getApplicationContext();
        new Thread(() -> {
            final Updater.Check result = Updater.check(app);
            main.post(() -> {
                checking = false;
                Updater.markChecked(app);
                Updater.remember(app, result);
                if (a.isDestroyed()) return;
                a.refresh();
                if (gone[0] || a.isFinishing()) return;
                wait.dismiss();
                showResult(result);
            });
        }, "b4s:update-check").start();
    }

    private void showResult(Updater.Check result) {
        if (result.best() != null) {
            showNotes(result);
            return;
        }
        final Sheet s = new Sheet(a, "Belum ada update", result.problem == null
                ? "B4S-Android " + installed() + " sudah versi terbaru."
                : "Versi sekarang: B4S-Android " + installed() + ".");
        if (result.problem != null) s.note(result.problem);
        final String override = Updater.overrideUrl(a);
        if (!override.isEmpty()) s.note("Sumber update uji: " + override);
        s.action("OK", null, true, false, null).show();
    }

    /**
     * "Yang baru di v…": the text of every release newer than this build (the three newest, newest first) before anything
     * is downloaded, then "Unduh & Pasang" for the newest.
     */
    private void showNotes(Updater.Check result) {
        final Updater.Release best = result.best();
        final List<Updater.Release> newer = result.newer;
        final StringBuilder page = new StringBuilder();
        page.append("> Terpasang ").append(installed()).append(" · ")
                .append(best.size > 0 ? "unduhan " + Updater.mb(best.size) : "ukuran unduhan tidak diketahui").append(" dari GitHub\n");
        if (!best.hasChecksum()) {
            page.append("! Rilis ini tidak mencantumkan SHA-256, jadi file unduhannya tidak bisa diperiksa.\n");
        }
        final int shown = Math.min(3, newer.size());
        for (int i = 0; i < shown; i++) {
            final Updater.Release r = newer.get(i);
            if (newer.size() > 1) {
                page.append("# ").append(r.label()).append('\n');
                final String when = when(r);
                if (!when.isEmpty()) page.append("> ").append(when).append('\n');
            }
            final String notes = marks(r.body);
            page.append(notes.isEmpty() ? "- Tidak ada catatan untuk rilis ini.\n" : notes);
        }
        if (newer.size() > shown) {
            page.append("> Dan ").append(newer.size() - shown).append(" rilis lain sebelumnya: lihat halaman rilis di GitHub.\n");
        }
        final String right = "build " + best.code + (newer.size() > 1 ? "" : (when(best).isEmpty() ? "" : " · " + when(best)));
        TextPage.showRelease(a, "Yang baru di v" + best.version, right, page.toString(), "Unduh & Pasang", () -> confirm(best));
    }

    /** "pre-release · 2026-12-09" (either part may be missing). */
    private static String when(Updater.Release r) {
        final String date = r.published.length() >= 10 ? r.published.substring(0, 10) : "";
        return r.prerelease ? "pre-release" + (date.isEmpty() ? "" : " · " + date) : date;
    }

    /** A release without any SHA-256 asks first. */
    private void confirm(Updater.Release r) {
        if (r.hasChecksum()) {
            start(r);
            return;
        }
        new Sheet(a, "Pasang tanpa pemeriksaan?", "Rilis " + r.label() + " tidak mencantumkan SHA-256 (file " + r.apkName
                + ".sha256 atau baris \"SHA-256:\" di teks rilis), jadi aplikasi tidak bisa memastikan file unduhannya utuh.")
                .paragraph("Android tetap hanya memasang update yang ditandatangani dengan kunci yang sama dengan aplikasi ini.")
                .action("Tetap Pasang", null, true, false, () -> start(r))
                .action("Batal", null, false, false, null)
                .show();
    }

    /** The game closed first, the install permission, then the download. */
    private void start(Updater.Release r) {
        if (a.gameRunning()) {
            new Sheet(a, "Game masih berjalan", "Memasang update menutup game yang berjalan di latar belakang. Progres sejak save "
                    + "terakhir hilang.")
                    .action("Tutup Game & Update", null, true, false, () -> a.closeGameThen(() -> start(r)))
                    .action("Nanti", null, false, false, null)
                    .show();
            return;
        }
        if (!Updater.canInstall(a)) {
            new Sheet(a, "Izinkan pasang update", "Supaya bisa memasang update, Android perlu izin \"Instal aplikasi tak dikenal\" "
                    + "untuk " + a.getString(R.string.app_name) + ". Izin ini hanya dipakai untuk update dari halaman rilis B4S-Android.")
                    .step("1", "Buka Pengaturan", "Nyalakan \"Izinkan dari sumber ini\".")
                    .step("2", "Kembali ke sini", "Update lanjut sendiri.")
                    .action("Buka Pengaturan", null, true, false, () -> {
                        waitingPermission = r;
                        try {
                            a.startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:" + a.getPackageName())));
                        } catch (ActivityNotFoundException e) {
                            waitingPermission = null;
                            Toast.makeText(a, "Buka Pengaturan HP › Aplikasi › " + a.getString(R.string.app_name) + " › Instal aplikasi tak dikenal.",
                                    Toast.LENGTH_LONG).show();
                        }
                    })
                    .action("Nanti", null, false, false, null)
                    .show();
            return;
        }
        download(r);
    }

    /** The download sheet: progress, Batal; checked, then handed to the installer (the sheet stays until it answers). */
    private void download(Updater.Release r) {
        final ProgressBar bar = a.progressBar();
        bar.setIndeterminate(true);
        final TextView label = Ui.text(a, "Mulai…", 13.5f, Ui.SECONDARY);
        final LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(bar, Ui.matchWidth(0));
        box.addView(label, Ui.matchWidth(a.dp(6)));
        final AtomicBoolean cancel = new AtomicBoolean();
        final Sheet sheet = new Sheet(a, "Update ke v" + r.version, "Setelan, save dan cache shader tetap ada.").view(box).cancelable(false);
        final TextView stop = sheet.actionStay("Batal", true, b -> {
            cancel.set(true);
            b.setText("Menghentikan…");
        });
        sheet.show();
        a.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        final android.content.Context app = a.getApplicationContext();
        new Thread(() -> {
            String error = null, detail = null;
            int kind = Updater.Failure.OTHER;
            try {
                final File apk = Updater.download(app, r, new Updater.Progress() {
                    @Override
                    public void step(String text) {
                        main.post(() -> {
                            if (cancel.get()) return;
                            bar.setIndeterminate(true);
                            label.setText(text);
                        });
                    }

                    @Override
                    public void bytes(long done, long total) {
                        main.post(() -> {
                            if (cancel.get()) return;
                            bar.setIndeterminate(total <= 0);
                            if (total > 0) bar.setProgress((int) Math.min(1000, done * 1000 / total));
                            label.setText("Mengunduh… " + (done >> 20) + (total > 0 ? " / " + (total >> 20) : "") + " MB");
                        });
                    }
                }, cancel);
                if (cancel.get()) throw new Updater.Failure(Updater.Failure.CANCELLED, "Dibatalkan."); // Batal at the last byte
                main.post(() -> {
                    stop.setVisibility(View.GONE); // past this point it goes to the installer
                    bar.setIndeterminate(true);
                    label.setText("Memeriksa paket…");
                });
                Updater.checkApk(app, apk, r);
                main.post(() -> label.setText("Menyerahkan ke pemasang Android…"));
                Updater.install(app, apk);
            } catch (Updater.Failure e) {
                error = e.getMessage();
                kind = e.kind;
            } catch (IOException | RuntimeException e) {
                error = "Update gagal: " + e.getMessage();
                detail = String.valueOf(e);
                android.util.Log.w(Updater.TAG, "update", e);
            } finally {
                if (error != null) Updater.clearCache(app);
            }
            final String message = error, why = detail;
            final int failure = kind;
            main.post(() -> {
                a.getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                if (message == null) {
                    waitForInstaller(sheet, bar, label, stop);
                    return;
                }
                sheet.dismiss();
                if (failure == Updater.Failure.CANCELLED) {
                    Toast.makeText(a, "Update dibatalkan.", Toast.LENGTH_SHORT).show();
                } else if (failure == Updater.Failure.WRONG_KEY) {
                    wrongKey(r, message);
                } else {
                    LogShare.errorSheet(a, "Update gagal", message, why).show();
                }
            });
        }, "b4s:update-download").start();
    }

    /** Committed: the system's confirmation comes next; on success Android replaces the app and this process ends. */
    private void waitForInstaller(Sheet sheet, ProgressBar bar, TextView label, TextView stop) {
        bar.setIndeterminate(false);
        bar.setProgress(1000);
        label.setText("Konfirmasi pemasangan di layar Android. Setelah update terpasang aplikasi tertutup sendiri: buka lagi "
                + a.getString(R.string.app_name) + ".");
        // Closable now: should the system's confirmation not come up, the sheet must not hold the launcher.
        stop.setText("Tutup");
        stop.setOnClickListener(v -> {
            installing = null;
            sheet.dismiss();
        });
        stop.setVisibility(View.VISIBLE);
        sheet.cancelable(true);
        installing = sheet;
    }

    /** The release's APK is signed with another key: what that means, and the release page to install it by hand. */
    private void wrongKey(Updater.Release r, String message) {
        final Sheet s = new Sheet(a, "Update tidak bisa dipasang di atas versi ini", message)
                .paragraph("Untuk memakai versi ini: uninstall " + a.getString(R.string.app_name) + ", lalu pasang APK dari halaman rilis. File di "
                        + AppFiles.dataDir() + " (termasuk save) tetap ada; setelan dan cache shader di dalam aplikasi hilang.");
        final String page = !r.pageUrl.isEmpty() ? r.pageUrl : Updater.RELEASES_PAGE;
        s.action("Buka Halaman Rilis", null, true, false, () -> {
            try {
                a.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(page)));
            } catch (RuntimeException e) {
                Toast.makeText(a, page, Toast.LENGTH_LONG).show();
            }
        });
        s.action("Tutup", null, false, false, null).show();
    }

    /** UpdateReceiver: the install failed or was cancelled. Main thread. */
    static void installEnded() {
        final Sheet sheet = installing;
        installing = null;
        if (sheet != null) sheet.dismiss();
    }

    private static String installed() {
        return "v" + BuildConfig.VERSION_NAME + " (build " + BuildConfig.VERSION_CODE + ")";
    }

    // --- a release's text as TextPage's marks ----------------------------------------------------------------------------

    /**
     * GitHub's Markdown, lightly: "#" a heading, "##"/"###" a caption, "-", "*", "+" items as • cards, "&gt;" a dim line,
     * table rows as plain lines; HTML comments (the versionCode marker), tags, images, link targets, ** and ` dropped, a
     * line that only gives the SHA-256 left out. A wrapped line joins the item or paragraph before it, as Markdown reads
     * it. A plain line that would read as one of TextPage's marks gets a zero-width space before it.
     */
    static String marks(String body) {
        final String text = body.replace("\r", "").replaceAll("(?s)<!--.*?-->", "");
        final List<String[]> entries = new java.util.ArrayList<>(); // {mark, text}
        boolean fence = false, joinable = false;
        for (String raw : text.split("\n")) {
            String line = raw.trim();
            if (line.startsWith("```") || line.startsWith("~~~")) {
                fence = !fence;
                joinable = false;
                continue;
            }
            if (line.isEmpty()) {
                joinable = false;
                continue;
            }
            if (!fence) {
                if (line.matches("^\\|?[\\s:|-]*-{3,}[\\s:|-]*$") || line.matches("^(\\*\\s*){3,}$|^(_\\s*){3,}$")) { // rules
                    joinable = false;
                    continue;
                }
                if (line.matches("(?i)^[-*+\\s]*\\**sha-?256\\**\\W*[0-9a-f]{64}\\W*$")) continue;
            }
            String mark = "";
            final boolean block = fence || line.matches("^([-*+]\\s|#|>|\\||\\d+[.)]\\s).*");
            if (!block && joinable && !entries.isEmpty()) {
                final String[] last = entries.get(entries.size() - 1);
                final String more = inline(line);
                if (!more.isEmpty()) last[1] = last[1] + " " + more;
                continue;
            }
            if (!fence) {
                if (line.startsWith("#")) {
                    final int level = line.length() - line.replaceFirst("^#+", "").length();
                    mark = level <= 1 ? "# " : "## ";
                    line = line.replaceFirst("^#+\\s*", "").replaceFirst("\\s*#+$", "");
                } else if (line.matches("^[-*+]\\s+.*")) {
                    mark = "- ";
                    line = line.substring(1).trim();
                    if (line.matches("^\\[[ xX]]\\s+.*")) line = line.substring(3).trim(); // a task list's box
                } else if (line.startsWith(">")) {
                    mark = "> ";
                    line = line.replaceFirst("^(>\\s*)+", "");
                } else if (line.startsWith("|")) {
                    final StringBuilder cells = new StringBuilder();
                    for (String cell : line.replaceFirst("^\\|", "").replaceFirst("\\|$", "").split("\\|")) {
                        if (cell.trim().isEmpty()) continue;
                        if (cells.length() > 0) cells.append(" · ");
                        cells.append(cell.trim());
                    }
                    line = cells.toString();
                }
            }
            line = inline(line);
            if (line.isEmpty()) continue;
            entries.add(new String[] {mark, line});
            // A heading or a table row takes no wrapped line.
            joinable = !fence && !mark.startsWith("#") && !raw.trim().startsWith("|");
        }
        final String zeroWidth = String.valueOf((char) 0x200B);
        final StringBuilder out = new StringBuilder();
        for (String[] e : entries) {
            final String line = e[0].isEmpty() && e[1].matches("^([-+*!=>]\\s|#|//).*") ? zeroWidth + e[1] : e[1];
            out.append(e[0]).append(line).append('\n');
        }
        return out.toString();
    }

    private static String inline(String line) {
        return line.replaceAll("!\\[[^\\]]*]\\([^)]*\\)", "")
                .replaceAll("\\[([^\\]]*)]\\([^)]*\\)", "$1")
                .replaceAll("<(https?://[^>\\s]+)>", "$1")
                .replaceAll("<[^>]+>", "")
                .replace("**", "").replace("__", "").replace("~~", "").replace("`", "")
                .replace("&nbsp;", " ").replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&#39;", "'")
                .replace("&amp;", "&")
                .trim();
    }
}
