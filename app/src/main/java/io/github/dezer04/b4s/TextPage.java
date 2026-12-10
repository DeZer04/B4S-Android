package io.github.dezer04.b4s;

import android.app.Activity;
import android.app.Dialog;
import android.content.pm.PackageInfo;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.util.DisplayMetrics;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;

/**
 * B4S, 2026-12-08 (docs/research/fitur-tambahan-2026-12-08.md, quick win 4): a page of text from the APK's assets in the
 * launcher's look (a window with a title bar, the text as cards, Tutup at the bottom; after the sibling port's
 * ReleaseNotes): "Yang baru" (assets/teks/yang-baru.txt, from Tentang, and once per versionCode on the launcher's first
 * open after an update) and "Panduan game" (assets/teks/panduan-game.txt, from Tentang and the in-game menu's Umum).
 * Also (2026-12-08, UpdateFlow) a newer release's notes from GitHub before its download, "Yang baru di v…" (showRelease).
 * B4S, 2026-12-10 (agent I18N): in English (Lang.english) the pages are read from assets/teks-en/ (the same names and marks),
 * else, or when a file is missing there, from assets/teks/. A release's notes are shown as GitHub has them.
 *
 * The files' lines, UTF-8:
 * <pre>
 *   # Judul            a heading (a version, a part of the guide)
 *   &gt; teks             a dim line under it
 *   ## Kelompok        a group's caption
 *   + teks             a card marked + (added)
 *   * teks             a card marked ✓ (fixed, faster)
 *   ! teks             a card marked ! (known problem, a warning)
 *   - teks             a card marked •
 *   = istilah | baca | arti   a term card (the reading may be left out: "= istilah | arti")
 *   teks lain          a paragraph
 *   // ...             not shown; an empty line neither
 * </pre>
 */
final class TextPage {
    static final String WHATS_NEW = "yang-baru.txt", GUIDE = "panduan-game.txt";
    /** The folders of the pages: Bahasa Indonesia, English (B4S, 2026-12-10, agent I18N). */
    static final String DIR = "teks/", DIR_EN = "teks-en/";
    /** The versionCode whose "Yang baru" was shown (or a fresh install's, which is not). */
    static final String NOTES_SEEN_KEY = "notes_seen";

    private final Activity activity;
    private final Dialog dialog;
    private final LinearLayout rows;

    /** "Yang baru" from Tentang (the guide one tap away). */
    static void showWhatsNew(Activity a) {
        new TextPage(a, Lang.t(R.string.text_whats_new_title), "v" + BuildConfig.VERSION_NAME, read(a, WHATS_NEW), false,
                Lang.t(R.string.text_guide_title), () -> showGuide(a, false), Lang.t(R.string.common_close), null).show();
    }

    /** "Panduan game", from Tentang or over the game (`inGame`: the in-game menu). */
    static void showGuide(Activity a, boolean inGame) {
        new TextPage(a, Lang.t(R.string.text_guide_title), Lang.t(R.string.text_guide_subtitle), read(a, GUIDE), inGame, null, null,
                Lang.t(R.string.common_close), null).show();
    }

    /**
     * B4S, 2026-12-08 (UpdateFlow): a release's text from GitHub, already in this page's marks (UpdateFlow.marks), with
     * "Nanti" and `action` (the accent button: "Unduh & Pasang") at the bottom.
     */
    static void showRelease(Activity a, String title, String right, String text, String action, Runnable onAction) {
        new TextPage(a, title, right, text, false, Lang.t(R.string.common_later), null, action, onAction).show();
    }

    /**
     * The launcher's first open after an update shows "Yang baru" once for this versionCode. A fresh install only notes it
     * (nothing is new to a new player; Tentang has the page). False when nothing was shown.
     */
    static boolean showWhatsNewOnce(Activity a) {
        final android.content.SharedPreferences prefs = AppFiles.prefs(a);
        if (prefs.getInt(NOTES_SEEN_KEY, -1) == BuildConfig.VERSION_CODE) return false;
        prefs.edit().putInt(NOTES_SEEN_KEY, BuildConfig.VERSION_CODE).apply();
        try {
            final PackageInfo info = a.getPackageManager().getPackageInfo(a.getPackageName(), 0);
            if (info.firstInstallTime == info.lastUpdateTime) return false;
        } catch (Exception e) {
            return false;
        }
        showWhatsNew(a);
        return true;
    }

    /** `text` in the marks above; `extra` (may be null) a plain button, `close` the accent one; each closes, then runs its own. */
    private TextPage(Activity a, String title, String right, String text, boolean inGame, String extra, Runnable onExtra,
                     String close, Runnable onClose) {
        activity = a;
        final LinearLayout window = new LinearLayout(a);
        window.setOrientation(LinearLayout.VERTICAL);
        window.setBackground(Ui.box(a, Ui.WINDOW, Ui.BORDER, Ui.RADIUS_WINDOW));
        window.setClipToOutline(true);
        window.addView(Ui.titleBar(a, title, right), Ui.matchWidth(0));
        rows = new LinearLayout(a);
        rows.setOrientation(LinearLayout.VERTICAL);
        rows.setPadding(dp(18), dp(2), dp(18), dp(12));
        final ScrollView scroll = new ScrollView(a);
        scroll.setScrollBarStyle(View.SCROLLBARS_OUTSIDE_OVERLAY);
        scroll.setVerticalFadingEdgeEnabled(true);
        scroll.setFadingEdgeLength(dp(16));
        scroll.addView(rows);
        window.addView(scroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        window.addView(Ui.line(a));
        final LinearLayout footer = new LinearLayout(a);
        footer.setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
        footer.setPadding(dp(14), dp(4), dp(14), dp(12));
        dialog = new Dialog(a);
        if (extra != null) {
            footer.addView(Ui.chip(a, extra, false, v -> {
                dialog.dismiss();
                if (onExtra != null) onExtra.run();
            }), footerParams());
        }
        final TextView closeChip = Ui.chip(a, close, true, v -> {
            dialog.dismiss();
            if (onClose != null) onClose.run();
        });
        closeChip.setMinWidth(dp(84));
        footer.addView(closeChip, footerParams());
        window.addView(footer, Ui.matchWidth(0));
        render(text);

        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        dialog.setContentView(window);
        final Window w = dialog.getWindow();
        if (w != null) {
            w.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
            w.addFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND);
            w.setDimAmount(0.65f);
            final DisplayMetrics screen = a.getResources().getDisplayMetrics();
            w.setLayout(Math.min(dp(640), Math.round(screen.widthPixels * 0.92f)), Math.round(screen.heightPixels * 0.88f));
        }
        if (inGame) {
            // Over the game (the in-game menu): no status or navigation bar, a gamepad's B closes, A presses.
            dialog.setOnShowListener(d -> Ui.hideBars(w));
            dialog.setOnKeyListener((d, code, e) -> {
                if (code == KeyEvent.KEYCODE_BUTTON_B) {
                    if (e.getAction() == KeyEvent.ACTION_UP) dialog.cancel();
                    return true;
                }
                if (code == KeyEvent.KEYCODE_BUTTON_A) {
                    final View focused = w != null ? w.getCurrentFocus() : null;
                    if (e.getAction() == KeyEvent.ACTION_UP && focused != null) focused.performClick();
                    return focused != null;
                }
                return false;
            });
        }
    }

    private void show() {
        if (!activity.isFinishing()) dialog.show();
    }

    private LinearLayout.LayoutParams footerParams() {
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(38));
        p.leftMargin = dp(8);
        return p;
    }

    /** A page in the launcher's language: assets/teks-en/ in English when it has the file, else assets/teks/. */
    private static String read(Activity a, String name) {
        if (Lang.english()) {
            final String en = readAsset(a, DIR_EN + name);
            if (en != null) return en;
        }
        final String id = readAsset(a, DIR + name);
        return id != null ? id : "! " + Lang.t(R.string.text_asset_missing, DIR + name);
    }

    private static String readAsset(Activity a, String asset) {
        try (InputStream in = a.getAssets().open(asset)) {
            final ByteArrayOutputStream out = new ByteArrayOutputStream();
            final byte[] buf = new byte[8192];
            for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
            return out.toString(StandardCharsets.UTF_8.name());
        } catch (IOException e) {
            return null;
        }
    }

    /** The file's lines as headings, captions, cards and paragraphs (the class comment has the marks). */
    private void render(String text) {
        for (String raw : text.split("\n")) {
            final String line = raw.replace("\r", "").trim();
            if (line.isEmpty() || line.startsWith("//")) continue;
            if (line.startsWith("## ")) {
                final TextView caption = Ui.caption(activity, line.substring(3));
                caption.setPadding(dp(2), dp(14), 0, dp(4));
                rows.addView(caption);
            } else if (line.startsWith("# ")) {
                final TextView heading = Ui.text(activity, line.substring(2), 18, Ui.TEXT);
                heading.setTypeface(Typeface.DEFAULT_BOLD);
                rows.addView(heading, Ui.matchWidth(rows.getChildCount() > 0 ? dp(18) : dp(6)));
            } else if (line.startsWith("> ")) {
                rows.addView(Ui.text(activity, line.substring(2), 12, Ui.MUTED), Ui.matchWidth(dp(2)));
            } else if (line.startsWith("+ ")) {
                card("+", Ui.ACCENT_PRESSED, line.substring(2));
            } else if (line.startsWith("* ")) {
                card("✓", Ui.SUCCESS, line.substring(2));
            } else if (line.startsWith("! ")) {
                card("!", Ui.PENDING, line.substring(2));
            } else if (line.startsWith("- ")) {
                card("•", Ui.MUTED, line.substring(2));
            } else if (line.startsWith("= ")) {
                term(line.substring(2).split("\\|"));
            } else {
                final TextView p = Ui.text(activity, line, 13.5f, Ui.SECONDARY);
                p.setLineSpacing(0, 1.1f);
                rows.addView(p, Ui.matchWidth(dp(6)));
            }
        }
    }

    /** A card: its mark on the left, the text beside it. */
    private void card(String mark, int markColor, String text) {
        final LinearLayout card = new LinearLayout(activity);
        card.setPadding(dp(12), dp(10), dp(12), dp(10));
        card.setBackground(Ui.box(activity, Ui.CARD, 0, Ui.RADIUS_CARD));
        final TextView m = Ui.text(activity, mark, 14, markColor);
        m.setTypeface(Typeface.DEFAULT_BOLD);
        m.setGravity(Gravity.CENTER_HORIZONTAL);
        card.addView(m, new LinearLayout.LayoutParams(dp(18), ViewGroup.LayoutParams.WRAP_CONTENT));
        final TextView words = Ui.text(activity, text, 13.5f, Ui.TEXT);
        words.setLineSpacing(0, 1.1f);
        final LinearLayout.LayoutParams wp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        wp.leftMargin = dp(8);
        card.addView(words, wp);
        rows.addView(card, Ui.matchWidth(dp(6)));
    }

    /** A term card: the Japanese term large, its reading dim beside it, the meaning under them. */
    private void term(String[] parts) {
        final String word = parts[0].trim();
        final String reading = parts.length > 2 ? parts[1].trim() : "";
        final String meaning = parts.length > 2 ? parts[2].trim() : parts.length > 1 ? parts[1].trim() : "";
        final LinearLayout card = new LinearLayout(activity);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(12), dp(9), dp(12), dp(10));
        card.setBackground(Ui.box(activity, Ui.CARD, 0, Ui.RADIUS_CARD));
        final LinearLayout top = new LinearLayout(activity);
        top.setGravity(Gravity.BOTTOM);
        final TextView w = Ui.text(activity, word, 17, Ui.TEXT);
        w.setTypeface(Typeface.DEFAULT_BOLD);
        top.addView(w);
        if (!reading.isEmpty()) {
            final TextView r = Ui.text(activity, reading, 12, Ui.MUTED);
            final LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            rp.leftMargin = dp(10);
            rp.bottomMargin = dp(2);
            top.addView(r, rp);
        }
        card.addView(top);
        if (!meaning.isEmpty()) card.addView(Ui.text(activity, meaning, 13, Ui.SECONDARY), Ui.matchWidth(dp(2)));
        rows.addView(card, Ui.matchWidth(dp(6)));
    }

    private int dp(int v) {
        return Ui.dp(activity, v);
    }
}
