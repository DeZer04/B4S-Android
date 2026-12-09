package io.github.dezer04.b4s;

import android.content.Context;
import android.net.Uri;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;

/**
 * B4S FRAMEGEN (docs/research/frame-generation.md): the optional frame generation (Pengaturan > Grafis) and the
 * player's Lossless.dll it needs. The native side (runtime/gpu/shim/b4s_framegen.cpp) loads libbloodframe.so
 * (Bloodframe, MIT) only when this is on and the dll is here, and that library reads the frame generation
 * shaders out of the dll as data. The dll belongs to the player's own copy of Lossless Scaling: the app neither
 * includes nor downloads it, and needs no Steam sign-in. An import is copied into app-private storage after a
 * check that never runs it: the size, the Windows PE headers and the RCDATA resources the shaders are in (the
 * 48 DXBC shaders, ids 255-302, as lsfg-vk's extractor looks them up; the SPIR-V sets at +49 and +98).
 */
final class FrameGenSetting {
    private static final String TAG = "B4S";
    private static final int FIRST_SHADER = 255, LAST_SHADER = 302; // lsfg-vk src/extract/extract.cpp
    private static final int HALF_OFFSET = 49, FULL_OFFSET = 98;      // Bloodframe android/bb_spirv.cpp
    private static final long MIN_SIZE = 1L << 20, MAX_SIZE = 256L << 20;

    private FrameGenSetting() {
    }

    /** The player's Lossless.dll in the app's private files (B4S_FRAMEGEN_DLL). */
    static File dll(Context c) {
        return new File(new File(c.getFilesDir(), "framegen"), "Lossless.dll");
    }

    /**
     * The setting ("framegen"); it takes effect only with the dll there. Off by default. B4S, 2026-12-09: always off in
     * B4S Lite, which does not show it (SettingsPage); env.txt's B4S_FRAMEGEN still works there for a test.
     */
    static boolean on(Context c) {
        return !BuildConfig.LITE && AppFiles.prefs(c).getBoolean("framegen", false);
    }

    static boolean active(Context c) {
        return on(c) && dll(c).isFile();
    }

    /** The APK carries libbloodframe.so (tools/app/build_apk.ps1 stages it when it was built). */
    static boolean libraryPresent(Context c) {
        return new File(c.getApplicationInfo().nativeLibraryDir, "libbloodframe.so").isFile();
    }

    /** For the logs (device.txt, game.log's device line). */
    static String description(Context c) {
        if (!on(c)) return "off";
        if (blockedGpu(AppFiles.prefs(c).getString("gpu_name", ""))) return "on, but off on this GPU (FrameGenSetting.blockedGpu)";
        final File f = dll(c);
        return f.isFile() ? "on (Lossless.dll " + String.format(Locale.ROOT, "%.1f MB, sha256 %s", f.length() / 1e6,
                AppFiles.prefs(c).getString("framegen_dll_sha256", "?")) + ")" : "on but no Lossless.dll (off)";
    }

    /** A line under the setting: whether frame generation suits this phone's GPU (by its Adreno number). */
    /**
     * B4S, 2026-12-08: GPUs where frame generation did harm on testers' phones. POCO X3 NFC (Adreno 618, TurnipZ, 1.0): the
     * GPU never finished the first frames, four stalls of ~10 s, no picture. Galaxy S10+ (Mali-G76, PanVK faux123,
     * dev49.1): battle 2.6 fps against 4.5 without it, next to no frame generated. The other Bifrost Malis and the G57
     * are as weak. The game starts without it there (GameActivity); env.txt's B4S_FRAMEGEN=1 and B4S_FRAMEGEN_DLL still
     * turn it on for a test.
     */
    static boolean blockedGpu(String gpu) {
        final int adreno = DeviceInfo.adrenoModel(gpu);
        if (adreno > 0) return adreno < 700;
        return DeviceInfo.bifrostMali(gpu) || DeviceInfo.maliModel(gpu) == 57;
    }

    static String gpuHint(String gpu) {
        if (blockedGpu(gpu)) {
            return "Tidak tersedia di HP ini (" + gpu + "): di HP tester dengan GPU sekelas ini GPU macet sejak awal "
                    + "(Adreno 618) atau FPS battle turun separuh (Mali-G76).";
        }
        final int model = DeviceInfo.adrenoModel(gpu);
        if (model >= 740) return "HP ini (" + gpu + ") termasuk kuat: cocok dicoba.";
        if (model > 0) return "HP ini (" + gpu + ") tidak disarankan: GPU-nya sudah penuh untuk game, FPS asli akan turun.";
        return gpu == null || gpu.isEmpty() ? "" : "GPU HP ini (" + gpu + ") belum diuji.";
    }

    /** The installed dll, in a line: missing, or its size, shader sets and hash. */
    static String status(Context c) {
        final File f = dll(c);
        if (!f.isFile()) {
            return "Belum ada. Kamu harus punya Lossless Scaling (Steam) sendiri: salin Lossless.dll dari folder "
                    + "instalasinya di PC (steamapps\\common\\Lossless Scaling) ke HP, lalu impor di sini. File ini tidak "
                    + "ikut di aplikasi dan tidak diunduh; tidak perlu login Steam.";
        }
        final String sets = AppFiles.prefs(c).getString("framegen_dll_sets", "");
        final String sum = AppFiles.prefs(c).getString("framegen_dll_sha256", "");
        return String.format(Locale.ROOT, "Terpasang: %.1f MB%s%s.", f.length() / 1e6, sets.isEmpty() ? "" : ", " + sets,
                sum.length() >= 12 ? ", SHA-256 " + sum.substring(0, 12) + "…" : "");
    }

    /** What the check of a file found. */
    static final class Check {
        String problem;     // null: it looks like the right dll
        String sets = "";   // the shader sets in it, for the status line
        String sha256 = "";
        long size;
    }

    /**
     * Copies the picked file (the system file picker's Uri) into app-private storage, checks it, and keeps it as
     * the dll when it passes. Runs on the caller's thread (a background one).
     */
    static Check importDll(Context c, Uri uri) {
        final Check r = new Check();
        final File dest = dll(c);
        final File dir = dest.getParentFile();
        final File tmp = new File(dir, "Lossless.dll.part");
        try {
            if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException("folder " + dir + " tidak bisa dibuat");
            final MessageDigest sha = MessageDigest.getInstance("SHA-256");
            try (InputStream in = c.getContentResolver().openInputStream(uri);
                 OutputStream out = new FileOutputStream(tmp)) {
                if (in == null) throw new IOException("tidak bisa dibuka");
                final byte[] buf = new byte[1 << 16];
                for (int n; (n = in.read(buf)) > 0; ) {
                    out.write(buf, 0, n);
                    sha.update(buf, 0, n);
                    if ((r.size += n) > MAX_SIZE) {
                        r.problem = "File terlalu besar untuk Lossless.dll.";
                        break;
                    }
                }
            }
            if (r.problem == null) {
                r.sha256 = hex(sha.digest());
                r.problem = checkFile(tmp, r);
            }
            if (r.problem == null) {
                if (dest.isFile() && !dest.delete()) throw new IOException("Lossless.dll lama tidak bisa diganti");
                if (!tmp.renameTo(dest)) throw new IOException("tidak bisa disimpan");
                AppFiles.prefs(c).edit().putString("framegen_dll_sha256", r.sha256).putString("framegen_dll_sets", r.sets)
                        .apply();
                Log.i(TAG, "Lossless.dll imported: " + r.size + " bytes, sha256 " + r.sha256 + ", " + r.sets);
            }
        } catch (IOException | RuntimeException | NoSuchAlgorithmException e) {
            r.problem = "File tidak bisa dibaca: " + e.getMessage();
        } finally {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
        }
        return r;
    }

    /** Removes the dll (the setting stays, without effect until another import). */
    static void delete(Context c) {
        //noinspection ResultOfMethodCallIgnored
        dll(c).delete();
        AppFiles.prefs(c).edit().remove("framegen_dll_sha256").remove("framegen_dll_sets").apply();
    }

    /**
     * The check, reading the file as data only: its size, the PE headers of a Windows DLL, and the resource tree
     * holding RT_RCDATA entries 255-302 (the shaders). Returns null when it passes, else what is wrong (shown to
     * the player); `r.sets` gets the shader sets found.
     */
    static String checkFile(File f, Check r) {
        final long size = f.length();
        if (size < MIN_SIZE || size > MAX_SIZE) {
            return String.format(Locale.ROOT, "Ukurannya (%.1f MB) tidak wajar untuk Lossless.dll.", size / 1e6);
        }
        try (RandomAccessFile file = new RandomAccessFile(f, "r")) {
            final Pe pe = new Pe(file);
            if (!pe.read()) return "Bukan file DLL Windows (header MZ/PE tidak ada).";
            if (!pe.dll) return "File Windows ini bukan DLL.";
            final Set<Integer> ids = pe.rcdataIds();
            if (ids == null) return "DLL ini tidak berisi resource shader: bukan Lossless.dll dari Lossless Scaling.";
            int dxbc = 0, half = 0, full = 0;
            for (int id = FIRST_SHADER; id <= LAST_SHADER; id++) {
                if (ids.contains(id)) dxbc++;
                if (ids.contains(id + HALF_OFFSET)) half++;
                if (ids.contains(id + FULL_OFFSET)) full++;
            }
            final int all = LAST_SHADER - FIRST_SHADER + 1;
            if (dxbc < all) {
                return "Ini DLL, tapi shader frame generation-nya tidak lengkap (" + dxbc + " dari " + all
                        + "): bukan Lossless.dll, atau versi Lossless Scaling terlalu lama. Pakai Lossless Scaling versi terbaru.";
            }
            r.sets = "shader " + all + " DXBC" + (half == all ? " + SPIR-V FP16" : "") + (full == all ? " + SPIR-V FP32" : "");
            return null;
        } catch (IOException e) {
            return "File tidak bisa dibaca: " + e.getMessage();
        }
    }

    private static String hex(byte[] d) {
        final StringBuilder s = new StringBuilder(d.length * 2);
        for (byte b : d) s.append(String.format(Locale.ROOT, "%02x", b & 0xff));
        return s.toString();
    }

    /** Just enough of the PE format to find a DLL's RT_RCDATA resource ids (never loaded or run). */
    private static final class Pe {
        private final RandomAccessFile f;
        boolean dll;
        private long[][] sections = new long[0][]; // {virtual address, virtual size, raw size, raw offset}
        private long resRva;

        Pe(RandomAccessFile f) {
            this.f = f;
        }

        private int u16(long at) throws IOException {
            f.seek(at);
            final int lo = f.read(), hi = f.read();
            if ((lo | hi) < 0) throw new IOException("unexpected end of file");
            return lo | hi << 8;
        }

        private long u32(long at) throws IOException {
            f.seek(at);
            final long v = f.read() | (long) f.read() << 8 | (long) f.read() << 16 | (long) f.read() << 24;
            if (v < 0) throw new IOException("unexpected end of file");
            return v;
        }

        boolean read() throws IOException {
            if (u16(0) != 0x5a4d) return false; // "MZ"
            final long pe = u32(0x3c);
            if (pe <= 0 || pe > f.length() - 24 || u32(pe) != 0x00004550L) return false; // "PE\0\0"
            final int machine = u16(pe + 4);
            if (machine != 0x14c && machine != 0x8664) return false; // i386 or AMD64
            final int count = u16(pe + 6);
            final int optSize = u16(pe + 20);
            dll = (u16(pe + 22) & 0x2000) != 0; // IMAGE_FILE_DLL
            final long opt = pe + 24;
            final int magic = u16(opt);
            final long dirs;
            if (magic == 0x10b) dirs = opt + 96;      // PE32
            else if (magic == 0x20b) dirs = opt + 112; // PE32+
            else return false;
            final long dirCount = u32(dirs - 4);
            resRva = dirCount > 2 ? u32(dirs + 2 * 8) : 0; // IMAGE_DIRECTORY_ENTRY_RESOURCE
            if (count <= 0 || count > 96) return false;
            sections = new long[count][];
            final long table = opt + optSize;
            for (int i = 0; i < count; i++) {
                final long s = table + 40L * i;
                sections[i] = new long[] {u32(s + 12), u32(s + 8), u32(s + 16), u32(s + 20)};
            }
            return true;
        }

        private long offset(long rva) {
            for (long[] s : sections) {
                final long span = Math.max(s[1], s[2]);
                if (rva >= s[0] && rva < s[0] + span) return rva - s[0] + s[3];
            }
            return -1;
        }

        /** The ids of the RT_RCDATA (type 10) resources, or null when there are none. */
        Set<Integer> rcdataIds() throws IOException {
            if (resRva == 0) return null;
            final long root = offset(resRva);
            if (root < 0 || root >= f.length()) return null;
            final int named = u16(root + 12), numbered = u16(root + 14);
            for (int i = 0; i < named + numbered && i < 4096; i++) {
                final long e = root + 16 + 8L * i;
                final long name = u32(e), data = u32(e + 4);
                if ((name & 0x80000000L) != 0 || name != 10 || (data & 0x80000000L) == 0) continue;
                final long dir = root + (data & 0x7fffffffL);
                if (dir >= f.length()) return null;
                final int n2 = u16(dir + 12), i2 = u16(dir + 14);
                final Set<Integer> ids = new HashSet<>();
                for (int k = 0; k < n2 + i2 && k < 65536; k++) {
                    final long id = u32(dir + 16 + 8L * k);
                    if ((id & 0x80000000L) == 0) ids.add((int) id);
                }
                return ids;
            }
            return null;
        }
    }
}
