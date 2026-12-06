package io.github.dezer04.b4s;

import android.content.Context;
import android.system.ErrnoException;
import android.system.Os;

import java.io.File;
import java.util.Locale;

/**
 * B4S PKGFAST (docs/research/pkg-fast-read.md): Pengaturan › Data game › "Cache data game". When the game is read
 * straight from the .pkg files, the native reader (runtime/b4s/pkgfs.c) keeps the blocks it decrypted and
 * decompressed in app storage (files/pkgcache, not /sdcard), up to the chosen size, so a scene loads faster the
 * next time. Off by default. GameActivity passes it as B4S_PKG_DISK_CACHE and B4S_PKG_DISK_CACHE_MB (env.txt still
 * wins); the native side drops the cache by itself when a .pkg changes and removes the least recently used blocks
 * above the size.
 */
final class GameCacheSetting {
    static final String KEY = "pkg_cache";
    static final String[] NAMES = {"Mati", "2 GB", "4 GB", "8 GB"};
    private static final int[] MEGABYTES = {0, 2048, 4096, 8192};

    private GameCacheSetting() {
    }

    static int choice(Context c) {
        final int v = AppFiles.prefs(c).getInt(KEY, 0);
        return v < 0 || v >= NAMES.length ? 0 : v;
    }

    static int megabytes(Context c) {
        return MEGABYTES[choice(c)];
    }

    static File dir(Context c) {
        return new File(c.getFilesDir(), "pkgcache");
    }

    /** Bytes the cache takes on the storage (its data files are sparse: allocated blocks, not their length). */
    static long used(Context c) {
        final File[] files = dir(c).listFiles();
        long total = 0;
        if (files == null) return 0;
        for (File f : files) {
            try {
                total += Os.stat(f.getPath()).st_blocks * 512L;
            } catch (ErrnoException e) {
                total += f.length();
            }
        }
        return total;
    }

    static String size(long bytes) {
        return bytes >= 1e9 ? String.format(Locale.ROOT, "%.1f GB", bytes / 1e9) : String.format(Locale.ROOT, "%.0f MB", bytes / 1e6);
    }

    /** Removes the cache (its files and folder). */
    static void delete(Context c) {
        final File d = dir(c);
        final File[] files = d.listFiles();
        if (files != null) {
            for (File f : files) {
                //noinspection ResultOfMethodCallIgnored
                f.delete();
            }
        }
        //noinspection ResultOfMethodCallIgnored
        d.delete();
    }

    /** The game's process (":game") is running: its open cache files must not be removed under it. */
    static boolean gameRunning(Context c) {
        final android.app.ActivityManager am = c.getSystemService(android.app.ActivityManager.class);
        final java.util.List<android.app.ActivityManager.RunningAppProcessInfo> all = am != null ? am.getRunningAppProcesses() : null;
        if (all != null) {
            for (android.app.ActivityManager.RunningAppProcessInfo p : all) {
                if ((c.getPackageName() + ":game").equals(p.processName)) return true;
            }
        }
        return false;
    }

    /** What the row shows under the setting's name. */
    static String about(Context c, boolean readMode) {
        final StringBuilder s = new StringBuilder("Loading lebih cepat saat game dibaca langsung dari .pkg: data game yang sudah "
                + "pernah dimuat disimpan (sudah didekripsi) di memori internal aplikasi, jadi scene yang sama dimuat lebih cepat "
                + "berikutnya. Data lama dihapus otomatis kalau penuh atau kalau file .pkg diganti.");
        final long used = used(c);
        s.append("\nTerpakai: ").append(size(used)).append(" · ruang kosong: ").append(size(c.getFilesDir().getUsableSpace()));
        if (!readMode) s.append("\nGame ini tidak dibaca langsung dari .pkg, jadi cache ini tidak dipakai.");
        return s.toString();
    }

    /** For GameActivity (read mode only): the native reader's environment; the folder removed when the cache is off. */
    static void apply(Context c, java.util.function.BiConsumer<String, String> setenv) {
        final int mb = megabytes(c);
        if (mb <= 0) {
            if (dir(c).exists()) delete(c);
            return;
        }
        setenv.accept("B4S_PKG_DISK_CACHE", dir(c).getPath());
        setenv.accept("B4S_PKG_DISK_CACHE_MB", Integer.toString(mb));
    }
}
