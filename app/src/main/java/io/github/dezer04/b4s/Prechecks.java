package io.github.dezer04.b4s;

import android.content.Context;

import java.util.ArrayList;
import java.util.List;

/**
 * B4S, 2026-12-10 (dev14, agent LAUNCHER2; docs/research/launcher-ux-2026-12-10.md §3): the first-run flow's "Cek HP":
 * what this phone is and what it means for the game, from the checks the launcher already makes (DeviceInfo.cpuMissing,
 * systemVulkan, the GPU's name, RAM, Recommendation's warning, the free space), each one line with a verdict. Only the
 * CPU check can block (the normal APK on an ARMv8.0 CPU, or a module that needs LRCPC: the ARMv8.0 APK is the way).
 */
final class Prechecks {
    static final int OK = 0, WARN = 1, BAD = 2;

    static final class Check {
        final int status;
        final String title, note;

        Check(int status, String title, String note) {
            this.status = status;
            this.title = title;
            this.note = note;
        }
    }

    private Prechecks() {}

    /** Whether the CPU cannot run this APK's native code (normal APK only; the ARMv8.0 build asks nothing). */
    static String cpuMissing(Context c) {
        return BuildConfig.CPU_V80 ? null : DeviceInfo.cpuMissing(c);
    }

    /** The checks in order: CPU, GPU and its driver, RAM, Android, free space. Reads /proc and the system: not on the main thread. */
    static List<Check> run(Context c) {
        final List<Check> out = new ArrayList<>();
        final String cpu = cpuMissing(c);
        out.add(cpu == null ? new Check(OK, Lang.t(R.string.pre_cpu_ok), android.os.Build.VERSION.SDK_INT >= 31
                ? android.os.Build.SOC_MANUFACTURER + " " + android.os.Build.SOC_MODEL : android.os.Build.HARDWARE)
                : new Check(BAD, Lang.t(R.string.launch_cpu_v80_title),
                        Lang.t("lrcpc".equals(cpu) ? R.string.launch_cpu_rcpc_text : R.string.launch_cpu_v80_text)));
        final String gpu = AppFiles.prefs(c).getString("gpu_name", null);
        final int[] vk = DeviceInfo.systemVulkan(c);
        if (gpu == null) {
            out.add(new Check(WARN, Lang.t(R.string.home_driver_checking), null));
        } else {
            final Recommendation rec = Recommendation.forThisPhone(gpu);
            final String vulkan = Lang.t(R.string.pre_gpu_vulkan, vk[0], vk[1]);
            out.add(new Check(rec.warning != null ? WARN : OK, gpu.isEmpty() ? Lang.t(R.string.set_drv_gpu_unknown) : gpu,
                    rec.warning != null ? vulkan + "\n" + rec.warning : vulkan + "\n" + Lang.t(R.string.pre_gpu_driver, rec.driver().name)));
        }
        final long ram = DeviceInfo.ramMb(c);
        out.add(new Check(ram > 0 && ram < 3800 ? WARN : OK, Lang.t(R.string.pre_ram, GameSource.gb(ram << 20)),
                ram > 0 && ram < 3800 ? Lang.t(R.string.pre_ram_low) : null));
        out.add(new Check(OK, "Android " + android.os.Build.VERSION.RELEASE, null)); // minSdk 30
        final long free = android.os.Environment.getExternalStorageDirectory().getUsableSpace();
        out.add(new Check(free < (2L << 30) ? WARN : OK, Lang.t(R.string.pre_space, GameSource.gb(free)),
                Lang.t(free < (32L << 30) ? R.string.pre_space_read_only : R.string.pre_space_any)));
        return out;
    }

    /** The verdict line over the checks. */
    static String verdict(List<Check> checks) {
        int worst = OK;
        for (Check k : checks) worst = Math.max(worst, k.status);
        return Lang.t(worst == BAD ? R.string.pre_verdict_bad : worst == WARN ? R.string.pre_verdict_warn : R.string.pre_verdict_ok);
    }
}
