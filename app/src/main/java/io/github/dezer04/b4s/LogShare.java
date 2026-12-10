package io.github.dezer04.b4s;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.widget.Toast;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * "Kirim log": one zip for a bug report, through the share sheet or to the developer's Telegram (choose): device.txt (the phone,
 * the app version and every setting), the last two game logs, prepare.log, savedata.log, the last crash's report
 * and tombstone, env.txt. LogProvider hands the zip out with a one-off read grant (and a save backup, shareFile).
 * B4S, 2026-12-10 (agent I18N): the player's texts are string resources (log_*, Lang); the zip's files stay as they are.
 */
final class LogShare {
    /** Larger logs keep their last part. */
    private static final long MAX_FILE = 12L << 20;

    private LogShare() {}

    static void share(Activity a) {
        Toast.makeText(a, Lang.t(R.string.log_preparing), Toast.LENGTH_SHORT).show();
        final Handler main = new Handler(Looper.getMainLooper());
        new Thread(() -> {
            File zip = null;
            String failure = null;
            try {
                zip = makeZip(a);
            } catch (IOException | RuntimeException e) {
                failure = String.valueOf(e);
            }
            final File done = zip;
            final String error = failure;
            main.post(() -> {
                if (a.isFinishing()) return;
                if (done == null) {
                    new Sheet(a, Lang.t(R.string.log_title), Lang.t(R.string.log_pack_failed, error))
                            .action(Lang.t(R.string.common_ok), null, true, false, null).show();
                    return;
                }
                choose(a, done, caption(a));
            });
        }, "b4s:logshare").start();
    }

    /**
     * B4S, 2026-12-08 (owner): the zip goes out through the share sheet first again, as before dev46 (any app: WhatsApp,
     * Drive, Telegram...); the developer's Telegram chat (toTelegram's two steps) is the second choice.
     */
    private static void choose(Activity a, File zip, String caption) {
        new Sheet(a, Lang.t(R.string.log_title), Lang.t(R.string.log_packed, zip.getName(), TELEGRAM_URL))
                .action(Lang.t(R.string.log_share_file), Lang.t(R.string.log_share_file_about), true, false,
                        () -> send(a, zip, subject(), caption, Lang.t(R.string.log_chooser)))
                .action(Lang.t(R.string.log_telegram), Lang.t(R.string.log_telegram_about, TELEGRAM_URL), false, false,
                        () -> toTelegram(a, zip, caption))
                .action(Lang.t(R.string.common_cancel), null, false, false, null).show();
    }

    /** The share's subject line (an e-mail's): the app and its version, the same in both languages. */
    private static String subject() {
        return "B4S-Android " + BuildConfig.VERSION_NAME + " log";
    }

    // --- Telegram (as SB3Utage's LogShare) -----------------------------------------------------------------

    /** The developer's chat, where Kirim Log goes. */
    static final String TELEGRAM_URL = "https://t.me/deoexp";
    /** Telegram and its common forks, tried in this order; with none of them, the share sheet. */
    private static final String[] TELEGRAM_APPS = {"org.telegram.messenger", "org.telegram.messenger.web",
            "org.telegram.messenger.beta", "org.thunderdog.challegram", "tw.nekomimi.nekogram", "nekox.messenger",
            "org.telegram.plus"};

    /** The message before the zip: the app, the phone, the GPU, and a line for the player's story. */
    private static String caption(Context c) {
        return "B4S-Android " + BuildConfig.VERSION_NAME + " (" + BuildConfig.VERSION_CODE + "), " + android.os.Build.MANUFACTURER
                + " " + android.os.Build.MODEL + "\nGPU: " + AppFiles.prefs(c).getString("gpu_name", "?")
                + "\n" + Lang.t(R.string.log_caption_story) + " ";
    }

    /**
     * B4S, 2026-12-08: Kirim Log to the developer's Telegram. Telegram lets no app put a file into one chat by itself
     * (without a bot, whose token would sit in the APK), and a player who never wrote to deoexp doesn't find that
     * chat in Telegram's share list. So two steps, each a button on a sheet that stays open: the chat opens with the
     * phone's details typed in (tg://resolve with text finds it for anyone), then the zip goes to Telegram's share
     * list, where deoexp is at the top once written to, with the same details as its caption. The first dev46 sent the
     * zip by itself when the launcher came back to the screen: a player who stayed in Telegram, or whose launcher
     * Android had closed meanwhile, sent the text without the file. Without Telegram: the share sheet, as before.
     */
    private static void toTelegram(Activity a, File zip, String caption) {
        final Sheet s = new Sheet(a, Lang.t(R.string.log_telegram_title), Lang.t(R.string.log_telegram_intro, TELEGRAM_URL));
        s.step("1", Lang.t(R.string.log_telegram_open_chat), Lang.t(R.string.log_telegram_step1_about));
        s.step("2", Lang.t(R.string.log_telegram_send_file), Lang.t(R.string.log_telegram_step2_about));
        s.note(zip.getName());
        s.actionStay(Lang.t(R.string.log_telegram_open_chat), false, b -> openChat(a, zip, caption));
        s.actionStay(Lang.t(R.string.log_telegram_send_file), false, b -> sendFile(a, zip, caption));
        s.action(Lang.t(R.string.common_done), null, false, false, null).show();
    }

    /** Step 1: the developer's chat with the details typed in; without Telegram, the zip through the share sheet. */
    private static void openChat(Activity a, File zip, String caption) {
        final Uri chat = Uri.parse("tg://resolve?domain=deoexp&text=" + Uri.encode(caption));
        // startActivity reaches an app by its package without a <queries> entry; a missing one throws.
        for (String app : TELEGRAM_APPS) {
            try {
                a.startActivity(new Intent(Intent.ACTION_VIEW, chat).setPackage(app));
                return;
            } catch (ActivityNotFoundException ignored) {
                // the next fork
            }
        }
        Toast.makeText(a, Lang.t(R.string.log_no_telegram, TELEGRAM_URL), Toast.LENGTH_LONG).show();
        send(a, zip, subject(), caption, Lang.t(R.string.log_chooser));
    }

    /** Step 2: the zip to Telegram's own chat list, the details as its caption; without Telegram, the share sheet. */
    private static void sendFile(Activity a, File zip, String caption) {
        final Uri uri = Uri.parse("content://" + LogProvider.AUTHORITY + "/" + zip.getName());
        for (String app : TELEGRAM_APPS) {
            final Intent send = new Intent(Intent.ACTION_SEND).setType("application/zip").putExtra(Intent.EXTRA_STREAM, uri)
                    .putExtra(Intent.EXTRA_TEXT, caption).setPackage(app).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            send.setClipData(ClipData.newRawUri(zip.getName(), uri));
            try {
                a.startActivity(send);
                Toast.makeText(a, Lang.t(R.string.log_telegram_pick_chat), Toast.LENGTH_LONG).show();
                return;
            } catch (ActivityNotFoundException ignored) {
                // the next fork
            }
        }
        send(a, zip, subject(), caption, Lang.t(R.string.log_chooser));
    }

    /** A zip in LogProvider's folder through the share sheet, with a one-off read grant. */
    private static void send(Activity a, File zip, String subject, String text, String chooser) {
        final Uri uri = Uri.parse("content://" + LogProvider.AUTHORITY + "/" + zip.getName());
        final Intent send = new Intent(Intent.ACTION_SEND);
        send.setType("application/zip");
        send.putExtra(Intent.EXTRA_STREAM, uri);
        send.putExtra(Intent.EXTRA_SUBJECT, subject);
        send.putExtra(Intent.EXTRA_TEXT, text);
        send.setClipData(ClipData.newRawUri(zip.getName(), uri));
        send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try {
            a.startActivity(Intent.createChooser(send, chooser));
        } catch (RuntimeException e) {
            Toast.makeText(a, Lang.t(R.string.log_no_share_app), Toast.LENGTH_LONG).show();
        }
    }

    /**
     * B4S SAVE: another zip (a save backup in Download) through the same share path: copied into LogProvider's folder
     * (it serves only that folder), the older save copies there removed.
     */
    static void shareFile(Activity a, File file, String subject, String text, String chooser) {
        final Handler main = new Handler(Looper.getMainLooper());
        new Thread(() -> {
            File copy = null;
            String failure = null;
            try {
                final File dir = LogProvider.shareDir(a);
                if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
                final File[] old = dir.listFiles((d, n) -> n.startsWith(SaveData.MANUAL_PREFIX));
                if (old != null) for (File f : old) //noinspection ResultOfMethodCallIgnored
                    f.delete();
                copy = new File(dir, file.getName());
                try (InputStream in = new FileInputStream(file); java.io.OutputStream out = new FileOutputStream(copy)) {
                    SaveData.copy(in, out);
                }
            } catch (IOException | RuntimeException e) {
                failure = String.valueOf(e);
                copy = null;
            }
            final File done = copy;
            final String error = failure;
            main.post(() -> {
                if (a.isFinishing()) return;
                if (done == null) {
                    Toast.makeText(a, Lang.t(R.string.log_share_failed, error), Toast.LENGTH_LONG).show();
                    return;
                }
                send(a, done, subject, text, chooser);
            });
        }, "b4s:share").start();
    }

    static File makeZip(Context c) throws IOException {
        final File dir = LogProvider.shareDir(c);
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        final File[] old = dir.listFiles();
        if (old != null) for (File f : old) //noinspection ResultOfMethodCallIgnored
            f.delete();
        final String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date());
        final File zip = new File(dir, "b4s-log-" + BuildConfig.VERSION_NAME + "-" + stamp + ".zip");
        try (ZipOutputStream out = new ZipOutputStream(new FileOutputStream(zip))) {
            put(out, "device.txt", DeviceInfo.report(c).getBytes(StandardCharsets.UTF_8));
            if (BuildConfig.PGO) addPgo(out, c);
            final File crash = CrashReport.dir(c);
            for (String n : new String[] {"last_crash.txt", "last_crash_trace.txt", "last_crash_tombstone.pb"}) {
                add(out, new File(crash, n), n);
            }
            if (AppFiles.hasFileAccess()) {
                final File logs = AppFiles.logDir();
                // B4S SAVE: savedata.log, the launcher's backups, imports and resets of the save (SaveData.log).
                for (String n : new String[] {"game.log", "game-prev.log", "prepare.log", "ngs2-prev.log", "savedata.log"}) {
                    add(out, new File(logs, n), n);
                }
                // B4S, 2026-12-07: the last run's sound graph log (B4S_NGS2_LOG=1) before the next start moves it to
                // ngs2-prev.log (AppFiles.keepPrivateLog): a tester sends the log right after the music went silent.
                add(out, new File(c.getFilesDir(), "ngs2.log"), "ngs2.log");
                add(out, AppFiles.envFile(), "env.txt");
                // B4S, 2026-12-07: the shaders a GPU hang named (vk_breadcrumbs.cpp writes hang_shader_<hash>.bin into
                // the game's folder, or its out/): a Snapdragon 732G tester's Turnip hung on one, and only these show
                // why. The newest 4 from the last day, 64 KiB each.
                for (File place : new File[] {AppFiles.dataDir(), new File(AppFiles.dataDir(), "out")}) {
                    final File[] hangs = place.listFiles((d, n) -> n.startsWith("hang_shader_") && n.endsWith(".bin"));
                    if (hangs == null) continue;
                    java.util.Arrays.sort(hangs, (x, y) -> Long.compare(y.lastModified(), x.lastModified()));
                    for (int i = 0; i < hangs.length && i < 4; i++) {
                        if (System.currentTimeMillis() - hangs[i].lastModified() < 24L * 3600 * 1000) add(out, hangs[i], hangs[i].getName());
                    }
                }
            } else {
                put(out, "note.txt", ("No \"All files access\": the game logs in /sdcard/" + BuildConfig.DATA_DIR
                        + "/logs could not be read.\n").getBytes(StandardCharsets.UTF_8));
            }
        }
        return zip;
    }

    private static void add(ZipOutputStream out, File f, String name) throws IOException {
        if (!f.isFile()) return;
        out.putNextEntry(new ZipEntry(name));
        try (InputStream in = new FileInputStream(f)) {
            final long skip = Math.max(0, f.length() - MAX_FILE);
            if (skip > 0) {
                out.write(("[first " + skip + " bytes left out]\n").getBytes(StandardCharsets.UTF_8));
                long left = skip;
                while (left > 0) {
                    final long k = in.skip(left);
                    if (k <= 0) break;
                    left -= k;
                }
            }
            final byte[] buf = new byte[1 << 16];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        }
        out.closeEntry();
    }

    /**
     * B4S, 2026-12-10 (docs/research/pgo-thinlto-2026-12-10.md): the PGO build's counters, which the instrumented libmain.so
     * writes into the app's files folder, one file per session (b4s/pgo_dump.c: files/pgo/libmain-<date>-<time>-<pid>.profraw,
     * rewritten whole every 30 s). The newest PGO_SESSIONS, whole (compressed by the zip), as
     * pgo/<maker>-<device>-<date>-<time>-<pid>.profraw: tools/pgo/merge.sh import sorts them by phone. Counters and names
     * of libmain's functions only: no personal data, no game data.
     */
    private static final int PGO_SESSIONS = 4;

    private static void addPgo(ZipOutputStream out, Context c) throws IOException {
        final File[] files = new File(c.getFilesDir(), "pgo").listFiles((d, n) -> n.startsWith("libmain-") && n.endsWith(".profraw"));
        if (files == null || files.length == 0) {
            put(out, "pgo/none.txt", "PGO build: no counters written yet (play first).\n".getBytes(StandardCharsets.UTF_8));
            return;
        }
        java.util.Arrays.sort(files, (x, y) -> y.getName().compareTo(x.getName())); // newest first (the names hold the time)
        final String phone = (Build.MANUFACTURER + "-" + Build.DEVICE).replaceAll("[^A-Za-z0-9_.]+", "_");
        for (int i = 0; i < files.length && i < PGO_SESSIONS; i++) {
            final String session = files[i].getName().substring("libmain-".length());
            out.putNextEntry(new ZipEntry("pgo/" + phone + "-" + session));
            try (InputStream in = new FileInputStream(files[i])) {
                final byte[] buf = new byte[1 << 16];
                int n;
                while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            }
            out.closeEntry();
        }
    }

    private static void put(ZipOutputStream out, String name, byte[] data) throws IOException {
        out.putNextEntry(new ZipEntry(name));
        out.write(data);
        out.closeEntry();
    }

    /** device.txt to the clipboard. */
    static void copyDeviceInfo(Activity a) {
        new Thread(() -> {
            final String text = DeviceInfo.report(a);
            a.runOnUiThread(() -> {
                final ClipboardManager clip = a.getSystemService(ClipboardManager.class);
                if (clip != null) clip.setPrimaryClip(ClipData.newPlainText("B4S device info", text));
                Toast.makeText(a, Lang.t(R.string.log_device_info_copied), Toast.LENGTH_SHORT).show();
            });
        }, "b4s:deviceinfo").start();
    }

    /** An error with its message, "Kirim Log" and OK. */
    static Sheet errorSheet(Activity a, String title, String message, String detail) {
        final Sheet s = new Sheet(a, title, message);
        if (detail != null && !detail.isEmpty()) s.note(detail);
        return s.action(Lang.t(R.string.common_ok), null, true, false, null)
                .action(Lang.t(R.string.log_send), null, false, false, () -> share(a));
    }
}
