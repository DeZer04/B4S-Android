package io.github.dezer04.b4s;

import android.app.ActivityManager;
import android.content.Context;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES20;
import android.os.Build;
import android.util.Log;

import java.io.File;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;

/**
 * What this phone is, for testers' reports (device.txt in "Kirim log") and for the checks before the
 * game: the GPU's name (GLES, queried once and kept in the settings), the system Vulkan version, RAM, chip.
 */
final class DeviceInfo {
    private static final String TAG = "B4S/app";

    private DeviceInfo() {}

    /** The GPU's name ("Adreno (TM) 710"), from a throwaway GLES context; "" when it can't be read. */
    static String queryGpuName() {
        EGLDisplay display = EGL14.EGL_NO_DISPLAY;
        EGLContext ctx = EGL14.EGL_NO_CONTEXT;
        EGLSurface surface = EGL14.EGL_NO_SURFACE;
        try {
            display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
            final int[] version = new int[2];
            if (!EGL14.eglInitialize(display, version, 0, version, 1)) return "";
            final int[] attribs = {EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT, EGL14.EGL_SURFACE_TYPE,
                    EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE};
            final EGLConfig[] configs = new EGLConfig[1];
            final int[] count = new int[1];
            if (!EGL14.eglChooseConfig(display, attribs, 0, configs, 0, 1, count, 0) || count[0] == 0) return "";
            ctx = EGL14.eglCreateContext(display, configs[0], EGL14.EGL_NO_CONTEXT,
                    new int[] {EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE}, 0);
            surface = EGL14.eglCreatePbufferSurface(display, configs[0], new int[] {EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE}, 0);
            if (!EGL14.eglMakeCurrent(display, surface, surface, ctx)) return "";
            final String name = GLES20.glGetString(GLES20.GL_RENDERER);
            return name != null ? name : "";
        } catch (RuntimeException e) {
            Log.w(TAG, "GPU name query failed", e);
            return "";
        } finally {
            if (display != EGL14.EGL_NO_DISPLAY) {
                EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
                if (surface != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, surface);
                if (ctx != EGL14.EGL_NO_CONTEXT) EGL14.eglDestroyContext(display, ctx);
                EGL14.eglTerminate(display);
            }
        }
    }

    /** The cached GPU name; queried (off the main thread, please) and kept when missing. */
    static String gpuName(Context c) {
        String name = AppFiles.prefs(c).getString("gpu_name", null);
        if (name == null) {
            name = queryGpuName();
            AppFiles.prefs(c).edit().putString("gpu_name", name).apply();
        }
        return name;
    }

    static boolean isAdreno(String gpu) {
        return gpu != null && gpu.toLowerCase(Locale.ROOT).contains("adreno");
    }

    /** B4S, 2026-12-09: Samsung's Xclipse (AMD RDNA in Exynos; the GLES name reads "ANGLE (Samsung Xclipse 960 ...)"). */
    static boolean isXclipse(String gpu) {
        return gpu != null && gpu.toLowerCase(Locale.ROOT).contains("xclipse");
    }

    static boolean isMali(String gpu) {
        return gpu != null && gpu.toLowerCase(Locale.ROOT).contains("mali");
    }

    /** The number after "Mali-G" (52 for "Mali-G52 MC2", 615 for "Mali-G615 MC2"), or 0. */
    static int maliModel(String gpu) {
        if (!isMali(gpu)) return 0;
        final String g = gpu.toLowerCase(Locale.ROOT);
        final int at = g.indexOf("mali-g");
        if (at < 0) return 0;
        int i = at + 6, n = 0;
        while (i < g.length() && Character.isDigit(g.charAt(i)) && n < 10000) n = n * 10 + (g.charAt(i++) - '0');
        return n;
    }

    /**
     * B4S, 2026-12-10 (agent RES2K, docs/research/res-2k-2026-12-10.md): a flagship GPU, the ones the 1080p preset is
     * offered on (AppFiles.presetOffered, with the RAM rule; 2K has its own, narrower rule since the owner's decision:
     * twoKGpu): Adreno 740-799 (Snapdragon 8 Gen 2, 8 Gen 3) and 825 or
     * newer (8s Gen 4, 8 Elite and later; 810 is a midrange part), an Immortalis or a Mali-G720/G925-class part with 10
     * cores or more (Dimensity 9300, 9400, 9500: "Mali-G925-Immortalis MC11"), a Samsung Xclipse 940 or newer (Exynos 2400,
     * 2500, 2600). Not the Adreno 730/735 (8 Gen 1, 8s Gen 3), the Mali-G720 MC7/MC8 (Dimensity 8400/8450) or the Xclipse
     * 540/920: Tinggi is their top. Inferred from the GPU classes, not measured at 1080p/2K on any phone.
     */
    static boolean highResGpu(String gpu) {
        if (gpu == null || gpu.isEmpty()) return false;
        final String g = gpu.toLowerCase(Locale.ROOT);
        if (isAdreno(gpu)) {
            final int model = adrenoModel(gpu);
            return (model >= 740 && model < 800) || (model >= 825 && model < 1000);
        }
        if (g.contains("immortalis")) return maliModel(gpu) == 0 || maliModel(gpu) >= 715;
        if (isMali(gpu)) {
            final java.util.regex.Matcher mc = java.util.regex.Pattern.compile("mc(\\d+)").matcher(g);
            return maliModel(gpu) >= 720 && mc.find() && Integer.parseInt(mc.group(1)) >= 10;
        }
        if (isXclipse(gpu)) return xclipseModel(gpu) >= 940;
        return false;
    }

    /**
     * B4S, 2026-12-10 (owner's decision on docs/research/res-2k-2026-12-10.md §13): the GPUs the 2K preset is offered on,
     * a narrower set than highResGpu's (which stays 1080p's): the Snapdragon 8 Gen 3 class and newer, Adreno 750-799 and
     * 825 or newer (8s Gen 4, 8 Gen 5's 829, 8 Elite's 830, 840), not the 740 (8 Gen 2: ~19-26 fps expected at 2K);
     * an Immortalis-G720 with 12 cores or more (Dimensity 9300) or a G925 (Immortalis, Dimensity 9400/9500); a Samsung
     * Xclipse 950 or newer (Exynos 2500, the S26's 960), not the 940. AppFiles adds the RAM floor and the Mali driver rule.
     */
    static boolean twoKGpu(String gpu) {
        if (gpu == null || gpu.isEmpty()) return false;
        if (isAdreno(gpu)) {
            final int model = adrenoModel(gpu);
            return (model >= 750 && model < 800) || (model >= 825 && model < 1000);
        }
        if (isArmGpu(gpu)) {
            final int model = armGpuModel(gpu);
            return model >= 925 || (model >= 720 && maliCores(gpu) >= 12);
        }
        if (isXclipse(gpu)) return xclipseModel(gpu) >= 950;
        return false;
    }

    /** B4S, 2026-12-10: an Arm GPU by its name: "Mali-…" or an "Immortalis-…" name without "Mali". */
    static boolean isArmGpu(String gpu) {
        return isMali(gpu) || (gpu != null && gpu.toLowerCase(Locale.ROOT).contains("immortalis"));
    }

    /** B4S, 2026-12-10: the number after "Mali-G" or "Immortalis-G" (720 for "Immortalis-G720 MC12"), or 0. */
    static int armGpuModel(String gpu) {
        final int mali = maliModel(gpu);
        if (mali > 0 || gpu == null) return mali;
        final java.util.regex.Matcher m = java.util.regex.Pattern.compile("immortalis-g(\\d{2,4})")
                .matcher(gpu.toLowerCase(Locale.ROOT));
        return m.find() ? Integer.parseInt(m.group(1)) : 0;
    }

    /** B4S, 2026-12-10: the core count of an Arm GPU ("MC2" in "Mali-G57 MC2"), or 0 when the name has none. */
    static int maliCores(String gpu) {
        if (gpu == null) return 0;
        final java.util.regex.Matcher mc = java.util.regex.Pattern.compile("mc(\\d+)").matcher(gpu.toLowerCase(Locale.ROOT));
        return mc.find() ? Integer.parseInt(mc.group(1)) : 0;
    }

    /**
     * B4S, 2026-12-11 (Recommendation table 4): this phone's SoC model as the system names it: Build.SOC_MODEL on Android
     * 12+ ("MT6895Z_B/TCZA" on a Xiaomi 12T, "SM8450"; device.txt's "soc:" line), else ro.board.platform ("mt6895"),
     * else Build.HARDWARE; "" when none says anything.
     */
    static String socModel() {
        String s = Build.VERSION.SDK_INT >= 31 ? Build.SOC_MODEL : null;
        if (s == null || s.trim().isEmpty() || "unknown".equalsIgnoreCase(s.trim())) {
            try {
                final Object v = Class.forName("android.os.SystemProperties").getMethod("get", String.class)
                        .invoke(null, "ro.board.platform");
                s = v instanceof String ? (String) v : null;
            } catch (ReflectiveOperationException | RuntimeException e) {
                s = null;
            }
        }
        if (s == null || s.trim().isEmpty()) s = Build.HARDWARE;
        return s == null ? "" : s.trim();
    }

    /** B4S, 2026-12-11: a Dimensity 8000/8100 (MediaTek MT6895: "MT6895Z_B/TCZA", "mt6895"; Mali-G610 MC6) by its SoC model. */
    static boolean dimensity8100(String soc) {
        return soc != null && soc.toLowerCase(Locale.ROOT).contains("mt6895");
    }

    /** B4S, 2026-12-11: a Dimensity 9000/9000+ (MediaTek MT6983; Mali-G710 MC10) by its SoC model. */
    static boolean dimensity9000(String soc) {
        return soc != null && soc.toLowerCase(Locale.ROOT).contains("mt6983");
    }

    /**
     * B4S, 2026-12-11 (owner, Recommendation table 4): a SoC whose Mali kernel driver (kbase) malisx2 cannot use: it
     * stops at vkCreateDevice with ErrorOutOfDeviceMemory (Xiaomi 12T, Dimensity 8100; bmdhacks/malisx2 #111, #106, #92).
     * The Dimensity 8000/8100 and 9000/9000+; not the 8200/8300 (MT6896/MT6897: the GT 20 Pro runs malisx2). The
     * Dimensity 8020/8050 are Mali-G77 chips with other numbers (the Infinix X6739's 8050 reads MT6893), not caught.
     */
    static boolean oldMaliKernelSoc(String soc) {
        return dimensity8100(soc) || dimensity9000(soc);
    }

    /** B4S, 2026-12-10: the number of a Samsung Xclipse ("Xclipse 960" -> 960), or 0. */
    static int xclipseModel(String gpu) {
        if (!isXclipse(gpu)) return 0;
        final java.util.regex.Matcher m = java.util.regex.Pattern.compile("xclipse\\s*(\\d{3})").matcher(gpu.toLowerCase(Locale.ROOT));
        return m.find() ? Integer.parseInt(m.group(1)) : 0;
    }

    /**
     * B4S, 2026-12-10 (owner's decision on docs/research/lowend-2026-12-10.md §8 q4): the GPUs the launcher suggests Kentang
     * for, in both editions: the Bifrost Malis (G52, G76: 4-13 fps at Ultra Ringan), the Mali-G57 with one or two cores
     * (Helio G99/G100, Dimensity 6xxx: 9-25 fps depending on the driver) and the Adreno below the 630 (610, 612, 613, 616,
     * 618, 619, 620: Snapdragon 6xx and 720G/732G, CPU-bound at 20-30 fps). A G57 MC3 and the other small Malis keep Super
     * Ringan.
     */
    static boolean potatoGpu(String gpu) {
        if (bifrostMali(gpu)) return true;
        if (maliModel(gpu) == 57) {
            final int cores = maliCores(gpu);
            return cores >= 1 && cores <= 2;
        }
        final int adreno = adrenoModel(gpu);
        return adreno >= 600 && adreno < 630;
    }

    /**
     * B4S, 2026-12-08: a Mali of the 5th generation and up (G720, G725, G925 and later) with 6 cores or more. A POCO
     * X7 Pro (Mali-G720 MC7, JimVulkan r10) held 30 fps with shadows on Ringan, Seimbang and Kualitas in the Osaka
     * battle (p10 29.8 / 30.0 / 29.1), its thermal headroom at most 0.40.
     */
    static boolean bigNewMali(String gpu) {
        if (maliModel(gpu) < 720) return false;
        final java.util.regex.Matcher mc = java.util.regex.Pattern.compile("mc(\\d+)").matcher(gpu.toLowerCase(Locale.ROOT));
        return mc.find() && Integer.parseInt(mc.group(1)) >= 6;
    }

    /**
     * B4S, 2026-12-07: a Mali of the Bifrost generation (G31, G51, G52, G71, G72, G76). With PanVK there (a Mali-G52 tester,
     * faux123 v1.1.9) the GPU hung entering every battle until the swapchain ran FIFO without the low-latency minimum
     * image count; GameActivity sets that for these.
     */
    static boolean bifrostMali(String gpu) {
        final int m = maliModel(gpu);
        return m == 31 || m == 51 || m == 52 || m == 71 || m == 72 || m == 76;
    }

    /**
     * The CPU feature the native code needs and this phone lacks, as /proc/cpuinfo names it, or null when it can run
     * (also when /proc/cpuinfo cannot be read or names no features: unknown, let it try; the bridge checks the module
     * again with getauxval). Every "Features" line must have it. The ARMv8.0 build (BuildConfig.CPU_V80) does not ask.
     * - B4S, 2026-12-07: "atomics" (LSE, ARMv8.1): libmain, FEXCore and the module are built with -march=armv8.2-a. A
     *   Snapdragon 680 (Cortex-A73/A53, ARMv8.0) died with SIGILL in libmain as the game started.
     * - B4S, 2026-12-10 (docs/research/rcpc-2026-12-10.md): what librecomp.so declares (moduleNeeds): "lrcpc" for a module
     *   built with MARCH=armv8.2-a+rcpc (LDAPR, ARMv8.3 RCpc). Cortex-A55/A75 and every later Cortex core have it;
     *   Samsung's own cores (CPU implementer 0x53: Exynos 9810/9820/9825/990) do not, so a core of theirs counts as
     *   missing it even if the kernel were to report the little cores' features.
     */
    static String cpuMissing(Context c) {
        final java.util.List<String> need = new java.util.ArrayList<>();
        need.add("atomics");
        need.addAll(moduleNeeds(new File(c.getApplicationInfo().nativeLibraryDir, "librecomp.so")));
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader("/proc/cpuinfo"))) {
            boolean samsungCore = false;
            for (String line; (line = r.readLine()) != null; ) {
                final String value = line.substring(line.indexOf(':') + 1).trim();
                if (line.startsWith("CPU implementer") && value.equalsIgnoreCase("0x53")) samsungCore = true;
                if (!line.startsWith("Features")) continue;
                for (String n : need) {
                    if (!(" " + value + " ").contains(" " + n + " ")) return n;
                }
            }
            return samsungCore && need.contains("lrcpc") ? "lrcpc" : null;
        } catch (java.io.IOException | RuntimeException e) {
            return null;
        }
    }

    /**
     * B4S, 2026-12-10 (docs/research/rcpc-2026-12-10.md): the CPU features a module declares it needs beyond LSE:
     * tools/recomp/build_module.sh exports one b4s_recomp_needs_NAME per feature (MARCH=armv8.2-a+rcpc:
     * b4s_recomp_needs_lrcpc), NAME as /proc/cpuinfo spells it. Read from the module's dynamic string table (ELF64
     * little-endian: the section headers, then the SHT_DYNSYM section's sh_link), a few KB at the start and end of the
     * file. Empty when there is no module or it cannot be read.
     */
    static java.util.List<String> moduleNeeds(File so) {
        final java.util.List<String> out = new java.util.ArrayList<>();
        if (!so.isFile()) return out;
        try (java.io.RandomAccessFile f = new java.io.RandomAccessFile(so, "r")) {
            final byte[] eh = new byte[64];
            f.readFully(eh);
            final java.nio.ByteBuffer h = java.nio.ByteBuffer.wrap(eh).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            if (h.getInt(0) != 0x464c457f || eh[4] != 2 || eh[5] != 1) return out; // \x7fELF, ELFCLASS64, little-endian
            final long shoff = h.getLong(0x28);
            final int shentsize = h.getShort(0x3a) & 0xffff, shnum = h.getShort(0x3c) & 0xffff;
            if (shoff <= 0 || shoff >= f.length() || shentsize != 64 || shnum == 0 || shnum > 4096) return out;
            final byte[] sh = new byte[shentsize * shnum];
            f.seek(shoff);
            f.readFully(sh);
            final java.nio.ByteBuffer s = java.nio.ByteBuffer.wrap(sh).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            for (int i = 0; i < shnum; i++) {
                if (s.getInt(i * shentsize + 4) != 11) continue; // sh_type SHT_DYNSYM
                final int link = s.getInt(i * shentsize + 40);   // sh_link: its string table
                if (link <= 0 || link >= shnum) break;
                final long off = s.getLong(link * shentsize + 24), size = s.getLong(link * shentsize + 32);
                if (off <= 0 || size <= 0 || size > (1 << 20)) break;
                final byte[] str = new byte[(int) size];
                f.seek(off);
                f.readFully(str);
                for (int k = 0, start = 0; k < str.length; k++) {
                    if (str[k] != 0) continue;
                    final String name = new String(str, start, k - start, java.nio.charset.StandardCharsets.US_ASCII);
                    if (name.startsWith("b4s_recomp_needs_") && name.length() > 17) out.add(name.substring(17));
                    start = k + 1;
                }
                break;
            }
        } catch (java.io.IOException | RuntimeException e) {
            out.clear();
        }
        return out;
    }

    /**
     * B4S, 2026-12-10: the first core's feature list from /proc/cpuinfo ("fp asimd ... atomics ..."), "?" when unreadable,
     * for device.txt: the ARMv8.0 build needs crc32 (FEXCore is built with it) and uses atomics/aes/pmull where present.
     */
    static String cpuFeatures() {
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader("/proc/cpuinfo"))) {
            for (String line; (line = r.readLine()) != null; ) {
                if (line.startsWith("Features")) return line.substring(line.indexOf(':') + 1).trim();
            }
            return "?";
        } catch (java.io.IOException | RuntimeException e) {
            return "?";
        }
    }

    /**
     * B4S, 2026-12-07: a small Mali, the G31-G78 parts with 1-3 cores ("Mali-G57 MC2" in the Helio G99/G100;
     * "MC" gives the core count), or any Mali with 1-2 cores. Bigger Malis (G610/G615/G710 and later, or the
     * older ones with 4 cores and up) are not.
     */
    static boolean smallMali(String gpu) {
        if (!isMali(gpu)) return false;
        final String g = gpu.toLowerCase(Locale.ROOT);
        final java.util.regex.Matcher mc = java.util.regex.Pattern.compile("mc(\\d+)").matcher(g);
        final int cores = mc.find() ? Integer.parseInt(mc.group(1)) : 0;
        final java.util.regex.Matcher model = java.util.regex.Pattern.compile("g(\\d{2,3})").matcher(g);
        final int number = model.find() ? Integer.parseInt(model.group(1)) : 0;
        return (number > 0 && number < 100 && cores <= 3) || (cores > 0 && cores <= 2);
    }

    /**
     * The bundled Turnip is verified on this GPU: an Adreno 6xx or 7xx (the a6xx/a7xx generations; the
     * X6's 710 is the tested one). Adreno 8xx (Mesa's young a8xx support stalled on an 830), any other GPU
     * and an unknown name are not.
     */
    static boolean turnipVerified(String gpu) {
        final int model = adrenoModel(gpu);
        return model >= 600 && model < 800;
    }

    /** The Adreno model number (710), or 0. */
    static int adrenoModel(String gpu) {
        if (!isAdreno(gpu)) return 0;
        final java.util.regex.Matcher m = java.util.regex.Pattern.compile("(\\d{3,4})").matcher(gpu);
        return m.find() ? Integer.parseInt(m.group(1)) : 0;
    }

    /** The phone's own Vulkan version {major, minor}, {0, 0} without Vulkan. */
    static int[] systemVulkan(Context c) {
        int best = 0;
        for (FeatureInfo f : c.getPackageManager().getSystemAvailableFeatures()) {
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name)) best = Math.max(best, f.version);
        }
        return new int[] {best >>> 22, (best >>> 12) & 0x3ff};
    }

    /** The phone's own driver has the Vulkan 1.3 the renderer needs. */
    static boolean systemVulkanUsable(Context c) {
        final int[] vk = systemVulkan(c);
        return vk[0] > 1 || (vk[0] == 1 && vk[1] >= 3);
    }

    static long ramMb(Context c) {
        final ActivityManager am = c.getSystemService(ActivityManager.class);
        if (am == null) return 0;
        final ActivityManager.MemoryInfo info = new ActivityManager.MemoryInfo();
        am.getMemoryInfo(info);
        return info.totalMem >> 20;
    }

    /**
     * Why the game probably can't run on this GPU, for a notice before Play (null: nothing known against it).
     * The renderer needs Vulkan 1.3 with features the bundled Turnip gives Adreno 6xx/7xx; other GPUs need
     * the phone's own driver to have them.
     */
    static String gpuProblem(Context c, String gpu) {
        final int[] vk = systemVulkan(c);
        if (isAdreno(gpu)) {
            final int model = adrenoModel(gpu);
            if (model > 0 && model < 600) {
                return Lang.t(R.string.device_gpu_too_old, gpu);
            }
            if (turnipVerified(gpu)) return null; // the bundled Turnip gives Vulkan 1.3+
            if (model >= 800) {
                return Lang.t(R.string.device_gpu_adreno8, gpu, vk[0], vk[1]);
            }
        }
        // B4S, 2026-12-07: which PanVK build the testers' Malis showed a picture with.
        if (isMali(gpu)) {
            final int m = maliModel(gpu);
            // B4S, 2026-12-10 (dev14): the first driver of Recommendation's table (malisx2 0.7.0 on the G57-G720 since table 3).
            final String driver = m == 925 ? "PanVK G925 v0.003 (adesyaefull)" : Recommendation.forThisPhone(gpu).driver().name;
            return Lang.t(bifrostMali(gpu) ? R.string.device_gpu_mali_bifrost : R.string.device_gpu_mali, gpu, driver) + " "
                    + Lang.t(R.string.device_gpu_mali_no_system);
        }
        // B4S, 2026-12-09: a Galaxy S26 (Xclipse 960) with JimVulkan's radv-xclipse v1.9.0 played Tinggi at 60 fps (battle
        // median 59.9), 26 minutes without a stall. Cutscenes went black at 1-2 fps for a while there (BC7/BC4 images the
        // driver refused), so it is the suggestion, not a promise; Samsung's own driver is untested.
        if (isXclipse(gpu)) {
            return Lang.t(R.string.device_gpu_xclipse, gpu);
        }
        if (vk[0] == 0) return Lang.t(R.string.device_no_vulkan);
        if (vk[0] == 1 && vk[1] < 3) {
            return Lang.t(R.string.device_vulkan_old, vk[0], vk[1]);
        }
        return (gpu.isEmpty() ? Lang.t(R.string.device_gpu_untested_unknown) : Lang.t(R.string.device_gpu_untested, gpu)) + " "
                + Lang.t(R.string.device_gpu_untested_note);
    }

    /** device.txt: the phone, the app and every launcher setting, one per line. */
    static String report(Context c) {
        final StringBuilder s = new StringBuilder();
        String version = BuildConfig.VERSION_NAME + " (" + BuildConfig.VERSION_CODE + ")";
        s.append("app: B4S-Android ").append(version).append(", ").append(BuildConfig.BUILD_TYPE)
                .append(BuildConfig.CPU_V80 ? ", ARMv8.0 build" : "").append('\n');
        s.append("device: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append(" (").append(Build.DEVICE)
                .append(")\n");
        s.append("soc: ").append(Build.VERSION.SDK_INT >= 31 ? Build.SOC_MANUFACTURER + " " + Build.SOC_MODEL : Build.HARDWARE)
                .append(", ").append(Runtime.getRuntime().availableProcessors()).append(" cores\n");
        s.append("android: ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT).append("), ")
                .append(Build.DISPLAY).append('\n');
        s.append("abi: ").append(String.join(",", Build.SUPPORTED_ABIS)).append('\n');
        s.append("cpu features: ").append(cpuFeatures()).append('\n');
        s.append("ram: ").append(ramMb(c)).append(" MB\n");
        final String gpu = AppFiles.prefs(c).getString("gpu_name", "?");
        final int[] vk = systemVulkan(c);
        s.append("gpu: ").append(gpu).append(", system vulkan ").append(vk[0]).append('.').append(vk[1]).append('\n');
        s.append("gpu driver: ").append(AppFiles.driverChoice(c)).append(" -> ").append(AppFiles.driverDescription(c)).append('\n');
        final Recommendation rec = Recommendation.forThisPhone(gpu);
        s.append("recommendation: ").append(rec.describe()).append('\n'); // B4S, 2026-12-10 (dev14)
        // B4S, 2026-12-11 (table 3): which of the row's entries the driver in force is, and whether Beranda counts it as fine
        // (the first entry, or another one tested on this GPU: Recommendation.driverAcceptable).
        s.append("recommendation in force: ").append(rec.inForceDescription(c)).append('\n');
        if (AppFiles.hasFileAccess()) {
            for (DriverManager.Installed i : DriverManager.list()) s.append("installed driver: ").append(i.logLabel()).append('\n');
        }
        final File recomp = new File(c.getApplicationInfo().nativeLibraryDir, "librecomp.so");
        s.append("frame rate: ").append(AppFiles.frameRateDescription(c)).append('\n');
        // B4S, 2026-12-11 (tester, POCO F4 Adreno 650): "Turunkan FPS saat HP panas" in force and who decided.
        s.append("thermal governor: ").append(AppFiles.thermalGovernorDescription(c)).append('\n');
        s.append("graphics preset: ").append(AppFiles.presetDescription(c)).append('\n');
        s.append("1080p/2K presets: ").append(AppFiles.highResDescription(c)).append('\n'); // B4S, 2026-12-10 (agent RES2K)
        // B4S, 2026-12-09 (docs/research/fit-stretch-2026-12-09.md): Resolusi layar and Isi layar.
        s.append("display: ").append(Lang.indonesian(AppFiles.DISPLAY_NAMES[AppFiles.display(c)])).append("; fit: ").append(AppFiles.fitDescription(c))
                .append('\n');
        s.append("texture quality: ").append(AppFiles.texMemDescription(c)).append('\n');
        final java.util.List<String> needs = moduleNeeds(recomp); // B4S, 2026-12-10: "needs lrcpc" (docs/research/rcpc-2026-12-10.md)
        s.append("native code: ").append(AppFiles.safeMode(c) ? "OFF (Mode aman: FEX only)" : "on")
                .append(", librecomp.so ").append(recomp.isFile() ? recomp.length() + " bytes" : "missing")
                .append(needs.isEmpty() ? "" : ", needs " + String.join(" ", needs)).append('\n');
        s.append("game source: ").append(GameSource.load(c).describeForLog(c)).append('\n');
        if (AppFiles.hasFileAccess()) {
            s.append("free space: /sdcard ").append(String.format(Locale.ROOT, "%.1f GB",
                    AppFiles.dataDir().getUsableSpace() / 1e9)).append('\n');
            s.append("env.txt: ").append(AppFiles.readEnvFile()).append('\n');
        }
        s.append("settings:");
        final Map<String, ?> all = new TreeMap<>(AppFiles.prefs(c).getAll());
        for (Map.Entry<String, ?> e : all.entrySet()) {
            if (e.getKey().startsWith("source_")) continue; // the picked files' addresses (in game source above)
            s.append(' ').append(e.getKey()).append('=').append(e.getValue());
        }
        s.append('\n');
        s.append("written: ").append(new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT).format(new java.util.Date()))
                .append('\n');
        return s.toString();
    }
}
