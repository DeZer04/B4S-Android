# Big-core placement in the app (2026-12-02, offline)

## Problem

`b4s/thread_placement.c` keeps four threads on the Cortex-A78 cores: `shadPS4:GpuComm`, `bb:VkRecorder`, the game's main thread (`b4s_thread_placed("main")` from `loader.c`; Linux name `SDLThread` in the app), and `rendering`.

- **adb runs** (`build/gpu-20261125-*.log`, `gpu-20261130-*.log`): all four logged `kept on the big cores` within 7 s of start.
- **App runs D–F** (`build/phone-logs/20261201-*/game.log`): none did.

In the same app runs:

- `fast cores: 4 (fastest 2400 MHz)` was logged, so big-core detection works.
- `'AudioOutThread' at nice -10 (sound)` was logged. That line comes from the same function, so `b4s_thread_placed` ran in the app and its name matching works. `rendering` is a guest thread that goes through the same path.

Until 2026-12-01 the code logged only success. So `sched_setaffinity` must have returned an error in the app.

## Cause (most likely; the logging build confirms it on the phone)

The only ways `sched_setaffinity(0, mask)` fails on a thread's own call are below.

- **EPERM:** the owner check (it is the same thread, so it passes) or SELinux `process setsched`. `setpriority` needs the same SELinux permission, and it succeeded in the same runs (`nice -10`), so EPERM is unlikely.
- **EINVAL:** the mask has no CPU in the thread's cpuset. The kernel keeps only the CPUs of the task's cpuset ([sched_setaffinity(2)][man]; [cgroup-v1 cpusets][cpusets]).
  - An app process sits in the cpuset Android gives its state ([cgroup abstraction / task profiles][cgroups]): `top-app` usually has all CPUs, while `background`, `system-background` and `restricted` usually have only little cores.
  - A new `:game` process creates its critical threads within a second of starting. If Android has not yet moved it to `top-app` (the move goes through task profiles, after the process has started), the four calls ask for CPUs 4–7 inside a little-core cpuset. That is EINVAL.
  - The code never tried again.
- **Moves may wipe placement.** On cgroup-v1 kernels before Linux 6.2, moving a task into another cpuset sets its affinity to that cpuset's CPUs. Preserving a user's affinity (`user_cpus_ptr`) only arrived with the 2022 series ([Keep user set cpus affinity][keepaffinity]). I did not check the stock kernel version of the Poco X6 (garnet, SM7435); `adb shell uname -r` shows it. On an older kernel, even a successful placement is undone every time the process changes cpuset, for example when the user switches to Telegram and comes back. The tick below handles both cases.

Other levers:

| Lever | Status for an app |
|---|---|
| **uclamp** (`sched_setattr` with `SCHED_FLAG_UTIL_CLAMP_MIN`) | Android's kernel returns EPERM for any util-clamp request from an unprivileged task ([ANDROID: sched: Make uclamp changes depend on CAP_SYS_NICE][uclamp]). Kept only as a logged experiment. |
| **ADPF** | Refused on this phone (no vendor support). |
| **Process.setThreadPriority** | Equals `setpriority`, which native code already does. |
| **Vendor hook** (`android_vh_sched_setaffinity_early`, added for OEM affinity features by a Xiaomi engineer) | Can make the call skip, but it returns 0 then ([vendor hook commit][hook]). It does not explain an error. Not seen in any log. |

## What changed (`runtime/b4s/thread_placement.c`, `runtime/b4s/perf_android.c`)

1. **Ask within the cpuset.** For each listed thread, read its cpuset (`/proc/self/task/<tid>/cpuset`) and that cpuset's CPUs (`/dev/cpuset/<group>/cpus`), then ask for big ∩ allowed.
   - If the cpuset has no big core, the thread waits, and the log says so.
2. **Keep it.** The perf monitor thread calls `b4s_thread_placement_tick()` once a second. The tick places again every listed thread that failed, waited, or whose affinity a cpuset move reset.
   - Placement is checked with `sched_getaffinity`, so nothing is done when it is already right.
   - Threads that ended are dropped.
   - `B4S_PLACE_RECHECK=0` gives the old place-once behaviour.
3. **Log what happens, once per change:**
   - `fast cores: 4 (cpus 4-7, ...); process cpuset /...`
   - `process cpuset /top-app (cpus 0-7)` whenever it changes
   - `'<name>' kept on the big cores (cpus 4-7, cpuset /top-app)`, then `placed again (n times; its affinity was reset ...)`
   - `waits for the big cores: cpuset /background allows cpus 0-3`
   - `not kept on the big cores: sched_setaffinity(4-7): <error> (cpuset ... allows cpus ...)`
4. **`B4S_UCLAMP_MIN=<0..1024>`** (experiment, off by default): asks for a minimum utilisation clamp on the listed threads and logs whether it was refused. The expected answer is EPERM.

The build on rn4qsla had 0 warnings (libmain.so sha256 5f6ad2c4…, 22:27, which includes the other forks' sources). The app's Java was not changed: the one-second tick covers the move to top-app, so no hook from `onResume` is needed.

## Phone check

1. Start the game and read `grep "\[threads \]" game.log`:
   - the first lines show the process cpuset at start, and whether the four threads failed (EINVAL, cpuset without big cores) or waited;
   - within about a second of `process cpuset /top-app (cpus 0-7)`, all four should log `kept on the big cores`.
2. Switch to another app and back. Expect `placed again`, which proves cpuset moves reset affinity on this kernel.
3. Battle fps against `B4S_PLACE_RECHECK=0` (cool start, same route). The adb benchmark with placement reached ~28 fps; the app without it, 15–19 fps when warm.
4. Optionally run `B4S_UCLAMP_MIN=512` once to record the kernel's answer.
5. If the top-app cpuset itself has no big cores (HyperOS game handling), the log shows `waits for the big cores` for the whole run. The only remaining way is the system's own game settings (Game Turbo performance mode).

## Sources

- [man]: https://man7.org/linux/man-pages/man2/sched_setaffinity.2.html
- [cpusets]: https://docs.kernel.org/6.8/admin-guide/cgroup-v1/cpusets.html
- [cgroups]: https://source.android.com/docs/core/perf/cgroups
- [keepaffinity]: https://lkml.indiana.edu/hypermail/linux/kernel/2208.2/01411.html
- [uclamp]: https://android.googlesource.com/kernel/common-patches/+/18dcf7a0b55ecc7e289cee22751367969b8dafcb/android-mainline/ANDROID-sched-Make-uclamp-changes-depend-on-CAP_SYS_NICE.patch
- [hook]: https://git.evolution-x.org/Evolution-X-Devices/kernel_xiaomi_garnet/commit/50aa353c6957
- Android guidance (affinity superseded by ADPF): https://developer.android.com/agi/sys-trace/threads-scheduling

[man]: https://man7.org/linux/man-pages/man2/sched_setaffinity.2.html
[cpusets]: https://docs.kernel.org/6.8/admin-guide/cgroup-v1/cpusets.html
[cgroups]: https://source.android.com/docs/core/perf/cgroups
[keepaffinity]: https://lkml.indiana.edu/hypermail/linux/kernel/2208.2/01411.html
[uclamp]: https://android.googlesource.com/kernel/common-patches/+/18dcf7a0b55ecc7e289cee22751367969b8dafcb/android-mainline/ANDROID-sched-Make-uclamp-changes-depend-on-CAP_SYS_NICE.patch
[hook]: https://git.evolution-x.org/Evolution-X-Devices/kernel_xiaomi_garnet/commit/50aa353c6957
