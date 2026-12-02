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
 * shown in full from the APK's assets), the source link, and that no game data is included.
 */
final class AboutPage {
    private final LauncherActivity a;
    private final LinearLayout card;

    AboutPage(LauncherActivity activity) {
        a = activity;
        card = Ui.card(a);
        final File recomp = new File(a.getApplicationInfo().nativeLibraryDir, "librecomp.so");
        card.addView(credit("Versi", "B4S-Android " + BuildConfig.VERSION_NAME + " (build " + BuildConfig.VERSION_CODE + ", "
                + BuildConfig.BUILD_TYPE + ")"));
        card.addView(credit("Kode game native", recomp.isFile() ? "librecomp.so, " + Math.round(recomp.length() / 1e6) + " MB"
                : "tidak ada (FEX saja)"));
        card.addView(credit("Port Android", "DeZer04"));
        card.addView(credit("Port PC asli (dasar port ini, GPL-2.0-or-later)", "krixsan · Basara-4-Sumeragi-Native-PC"));
        card.addView(credit("Turunan dari", "SpartanPort (Felipe Prado) · bloodborne_pc for Windows (Supermedo) · bloodborne_pc (deadinside28)"));
        card.addView(credit("Renderer PS4 ke Vulkan", "shadPS4 team · perbaikan oleh cuesta4"));
        card.addView(credit("Suara Ngs2, patch dan perbaikan", "Razz (basara4-native-pc)"));
        card.addView(credit("CPU x86-64 di ARM", "FEX-Emu (MIT)"));
        card.addView(credit("Driver GPU", "Mesa Turnip (MIT): build bawaan oleh Vauzi; unduhan dari whitebelyash/AdrenoToolsDrivers"));
        card.addView(credit("Lainnya", "SDL3 (zlib) · libadrenotools (BSD-2) · LibAtrac9 (MIT) · "
                + "Vulkan-Headers · VMA · Boost · robin-map · AMD FidelityFX · Dear ImGui · sirit · xbyak · miniz · magic_enum · "
                + "half · DejaVu · LLVM libc++ · pembaca .pkg mengikuti shadPS4 (GPL-2.0-or-later)"));
        card.addView(button("Lisensi & Kredit Lengkap", this::showNotice));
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
        final TextView note = Ui.text(a, "Proyek penggemar tidak resmi, tidak berafiliasi dengan Capcom; Sengoku Basara milik "
                + "Capcom. Aplikasi ini tidak berisi data game: pakai file game dari salinan milikmu sendiri.", 11.5f, Ui.MUTED);
        card.addView(note, Ui.matchWidth(a.dp(12)));
    }

    View view() {
        return card;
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
        final LinearLayout b = Ui.button(a, label, Ui.PLAIN, v -> run.run());
        b.setLayoutParams(Ui.matchWidth(a.dp(8)));
        return b;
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
