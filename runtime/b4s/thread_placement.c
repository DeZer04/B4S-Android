/* B4S: big-core placement of the threads on the critical path of a frame.
 *
 * Phones pair a few fast cores with slower ones (Poco X6: 4x Cortex-A78 at up to 2.4 GHz, 4x A55 at
 * 1.96 GHz; Poco X7 Pro: Cortex-A725 at 3.25, 3x 3.0 and 4x 2.1 GHz). The scheduler moves a thread
 * that is busy only half of the time onto the slow cores, where the GPU command processor (~18 us of
 * CPU per draw in battle) runs 2-3x slower. Threads whose names are listed are kept on the fast
 * cores (sched_setaffinity over all of them; the scheduler still balances among them). The others
 * stay where the scheduler puts them.
 *
 * B4S_BIG_THREADS=<names, comma separated; "name*" matches a prefix>, "none" turns it off. Default:
 * the GPU command processor, the Vulkan recording thread, the game's main thread and its render
 * thread. Names are the 15-character Linux thread names.
 * B4S_BIG_NICE=<nice> (experiment, default 0: unchanged) also raises their priority (Android's
 * URGENT_DISPLAY is -8): in battle these threads were preempted 350-530 times a second.
 *
 * B4S, 2026-12-02 (docs/research/big-core-placement.md): in the app (runs D-F of 2026-12-01) no
 * thread was ever placed, while the adb runs placed all four. An app's threads live in the cpuset
 * Android gives its process (/dev/cpuset/top-app, foreground, background, ...): sched_setaffinity
 * keeps only the CPUs of that cpuset and fails with EINVAL when none of the asked ones are in it, and
 * on the cgroup-v1 kernels of these phones (5.15) moving the process to another cpuset resets every
 * thread's affinity to the new cpuset's CPUs. So the placement is now
 *  - asked within the thread's cpuset (the big cores it allows; none: the thread waits),
 *  - kept: the perf monitor (b4s/perf_android.c) calls b4s_thread_placement_tick() once a second,
 *    which places again threads that failed or whose affinity a cpuset move reset
 *    (B4S_PLACE_RECHECK=0 turns that off),
 *  - logged with the cpuset, its CPUs and the error, once per change.
 * B4S_UCLAMP_MIN=<0..1024> (experiment, default off) also asks a minimum utilisation clamp for the
 * listed threads (sched_setattr); Android kernels refuse it to apps (EPERM), the log says so. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "log.h"

#define DEFAULT_THREADS "shadPS4:GpuComm,bb:VkRecorder,main,rendering"
#define MAX_PLACED 16

static pthread_once_t once = PTHREAD_ONCE_INIT;
static cpu_set_t big;
static int big_count;
static char list[512];
static int nice_value, recheck, uclamp_min = -1;

/* The listed threads seen so far, for the monitor's checks. */
enum { WAITING, PLACED, FAILED };
static struct {
    pid_t tid;
    char name[16];
    int state, error, placements;
    char cpuset[48];
} placed[MAX_PLACED];
static int placed_count;
static pthread_mutex_t placed_lock = PTHREAD_MUTEX_INITIALIZER;

static long max_freq(int cpu) {
    char path[96];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", cpu);
    FILE *f = fopen(path, "r");
    long khz = 0;
    if (f) {
        if (fscanf(f, "%ld", &khz) != 1) khz = 0;
        fclose(f);
    }
    return khz;
}

/* "0-3,6" for a CPU set. */
static void format_cpus(const cpu_set_t *set, char *out, size_t size) {
    size_t used = 0;
    out[0] = 0;
    for (int c = 0; c < CPU_SETSIZE && used < size; ++c) {
        if (!CPU_ISSET(c, set)) continue;
        int last = c;
        while (last + 1 < CPU_SETSIZE && CPU_ISSET(last + 1, set)) ++last;
        int n = last > c ? snprintf(out + used, size - used, "%s%d-%d", used ? "," : "", c, last)
                         : snprintf(out + used, size - used, "%s%d", used ? "," : "", c);
        if (n < 0) break;
        used += (size_t)n;
        c = last;
    }
    if (!out[0]) snprintf(out, size, "none");
}

/* A thread's cpuset ("/top-app"), from /proc; "" when unreadable. */
static void thread_cpuset(pid_t tid, char *out, size_t size) {
    char path[64];
    snprintf(path, sizeof path, "/proc/self/task/%d/cpuset", (int)tid);
    out[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (!fgets(out, (int)size, f)) out[0] = 0;
    fclose(f);
    out[strcspn(out, "\n")] = 0;
}

/* The CPUs of a cpuset ("/top-app" -> /dev/cpuset/top-app/cpus, "0-7"); 0 when read. */
static int cpuset_cpus(const char *group, cpu_set_t *out) {
    char path[128], text[128];
    snprintf(path, sizeof path, "/dev/cpuset%s/cpus", strcmp(group, "/") ? group : "");
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    const int ok = fgets(text, sizeof text, f) != NULL;
    fclose(f);
    if (!ok) return -1;
    CPU_ZERO(out);
    for (char *p = text; *p && *p != '\n';) {
        char *end;
        const long a = strtol(p, &end, 10);
        if (end == p) return -1;
        long b = a;
        if (*end == '-') b = strtol(end + 1, &end, 10);
        for (long c = a; c <= b && c < CPU_SETSIZE; ++c) CPU_SET((int)c, out);
        p = *end == ',' ? end + 1 : end;
    }
    return 0;
}

static void init(void) {
    const char *nice_env = getenv("B4S_BIG_NICE");
    nice_value = nice_env ? atoi(nice_env) : 0;
    const char *recheck_env = getenv("B4S_PLACE_RECHECK");
    recheck = !(recheck_env && recheck_env[0] == '0');
    const char *uclamp_env = getenv("B4S_UCLAMP_MIN");
    if (uclamp_env) {
        const int value = atoi(uclamp_env);
        uclamp_min = value < 0 ? 0 : value > 1024 ? 1024 : value;
    }
    const char *env = getenv("B4S_BIG_THREADS");
    snprintf(list, sizeof list, "%s", env ? env : DEFAULT_THREADS);
    if (!strcmp(list, "none")) return;
    const int cpus = (int)sysconf(_SC_NPROCESSORS_CONF);
    long top = 0, low = 0;
    for (int c = 0; c < cpus && c < CPU_SETSIZE; ++c) {
        const long khz = max_freq(c);
        if (khz > top) top = khz;
        if (khz && (!low || khz < low)) low = khz;
    }
    if (!top || top == low) return; /* one cluster (or unknown): nothing to choose */
    /* The fast cores: within 85 % of the fastest, so a prime core and the big ones together
     * (Poco X7 Pro: 3.25 + 3x 3.0 GHz; Poco X6: 4x 2.4 GHz, not the 1.96 GHz ones). */
    CPU_ZERO(&big);
    for (int c = 0; c < cpus && c < CPU_SETSIZE; ++c)
        if (max_freq(c) * 100 >= top * 85) {
            CPU_SET(c, &big);
            ++big_count;
        }
    char cpus_text[64], group[48];
    format_cpus(&big, cpus_text, sizeof cpus_text);
    thread_cpuset(gettid(), group, sizeof group);
    LOG_INFO("threads", "fast cores: %d (cpus %s, fastest %ld MHz); kept on them: %s; process cpuset %s%s",
             big_count, cpus_text, top / 1000, list, group[0] ? group : "(unreadable)",
             recheck ? "" : " (B4S_PLACE_RECHECK=0: placed once)");
}

static int listed_in(const char *p, const char *name) {
    while (*p) {
        const char *end = strchr(p, ',');
        const size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n && p[n - 1] == '*' ? !strncmp(name, p, n - 1) : (strlen(name) == n && !strncmp(name, p, n)))
            return 1;
        if (!end) break;
        p = end + 1;
    }
    return 0;
}

/* B4S_UCLAMP_MIN: sched_setattr with only the minimum utilisation clamp (bionic has no wrapper). */
struct b4s_sched_attr {
    uint32_t size, sched_policy;
    uint64_t sched_flags;
    int32_t sched_nice;
    uint32_t sched_priority;
    uint64_t sched_runtime, sched_deadline, sched_period;
    uint32_t sched_util_min, sched_util_max;
};
static void ask_uclamp(int index) {
#ifdef __NR_sched_setattr
    struct b4s_sched_attr attr;
    memset(&attr, 0, sizeof attr);
    attr.size = sizeof attr;
    attr.sched_flags = 0x08 | 0x10 | 0x20; /* SCHED_FLAG_KEEP_POLICY | KEEP_PARAMS | UTIL_CLAMP_MIN */
    attr.sched_util_min = (uint32_t)uclamp_min;
    if (syscall(__NR_sched_setattr, placed[index].tid, &attr, 0) == 0)
        LOG_INFO("threads", "'%s' minimum utilisation clamp %d", placed[index].name, uclamp_min);
    else
        LOG_INFO("threads", "'%s' minimum utilisation clamp %d refused: %s", placed[index].name, uclamp_min,
                 strerror(errno));
#else
    (void)index;
#endif
}

/* Keeps placed[index] on the big cores its cpuset allows; logs only changes. placed_lock held. */
static void place(int index) {
    const pid_t tid = placed[index].tid;
    const char *name = placed[index].name;
    char group[48], allowed_text[64], want_text[64];
    cpu_set_t want = big, allowed;
    thread_cpuset(tid, group, sizeof group);
    const int have_allowed = group[0] && cpuset_cpus(group, &allowed) == 0;
    if (have_allowed) CPU_AND(&want, &want, &allowed);
    format_cpus(&want, want_text, sizeof want_text);
    if (have_allowed) format_cpus(&allowed, allowed_text, sizeof allowed_text);
    else snprintf(allowed_text, sizeof allowed_text, "unknown");
    const int moved = strcmp(group, placed[index].cpuset) != 0;
    snprintf(placed[index].cpuset, sizeof placed[index].cpuset, "%s", group);
    if (CPU_COUNT(&want) == 0) { /* the cpuset has no big core now (background): wait */
        if (placed[index].state != WAITING || moved)
            LOG_INFO("threads", "'%s' waits for the big cores: cpuset %s allows cpus %s", name,
                     group[0] ? group : "(unreadable)", allowed_text);
        placed[index].state = WAITING;
        return;
    }
    cpu_set_t current;
    if (placed[index].state == PLACED && sched_getaffinity(tid, sizeof current, &current) == 0 &&
        CPU_EQUAL(&current, &want))
        return; /* still where it was put */
    if (sched_setaffinity(tid, sizeof want, &want) == 0) {
        ++placed[index].placements;
        if (placed[index].placements == 1 || placed[index].state != PLACED || moved)
            LOG_INFO("threads", "'%s' kept on the big cores (cpus %s, cpuset %s)%s", name, want_text,
                     group[0] ? group : "(unreadable)", placed[index].placements > 1 ? ", again" : "");
        else if (placed[index].placements <= 8 || placed[index].placements % 64 == 0)
            LOG_INFO("threads", "'%s' placed again (%d times; its affinity was reset, cpuset %s)", name,
                     placed[index].placements, group[0] ? group : "(unreadable)");
        placed[index].state = PLACED;
        placed[index].error = 0;
        if (placed[index].placements == 1 && uclamp_min >= 0) ask_uclamp(index);
        return;
    }
    const int error = errno;
    if (placed[index].state != FAILED || placed[index].error != error || moved)
        LOG_INFO("threads", "'%s' not kept on the big cores: sched_setaffinity(%s): %s (cpuset %s allows cpus %s)%s",
                 name, want_text, strerror(error), group[0] ? group : "(unreadable)", allowed_text,
                 recheck ? "; tried again every second" : "");
    placed[index].state = FAILED;
    placed[index].error = error;
}

void b4s_perf_thread(int32_t tid); /* b4s/perf_android.c: the ADPF hint session's threads */

/* B4S, 2026-12-01: the game's sound threads ahead of the others wherever they run. They need little
 * CPU but must not wait: sceAudioOutOutput's 5.3 ms periods and the Ngs2 mix are on them, and in
 * battle (15-19 fps, big cores capped at 1.5 GHz) every core is busy. B4S_AUDIO_THREADS=<names>
 * ("none": off), B4S_AUDIO_NICE=<nice> (default -10; Android lets an app go down to -20). */
static void audio_priority(const char *name) {
    static int nice_audio = 1, logged;
    static char audio_list[256];
    if (nice_audio == 1) {
        const char *env = getenv("B4S_AUDIO_THREADS");
        snprintf(audio_list, sizeof audio_list, "%s", env ? env : "AudioOutThread,sSound::Update*");
        const char *n = getenv("B4S_AUDIO_NICE");
        nice_audio = n ? atoi(n) : -10;
        if (!strcmp(audio_list, "none")) nice_audio = 0;
    }
    if (!nice_audio || !listed_in(audio_list, name)) return;
    if (setpriority(PRIO_PROCESS, (id_t)gettid(), nice_audio) == 0)
        LOG_INFO("threads", "'%s' at nice %d (sound)", name, nice_audio);
    else if (!logged++)
        LOG_INFO("threads", "'%s': nice %d refused", name, nice_audio);
}

/* B4S, 2026-12-06 (docs/research/battle-stutter.md): in the battle phases where the kernel's memory
 * reclaim had the big cores (27-28 fps down to 10-14 for up to a minute), the frame's threads were
 * preempted twice as often and waited runnable for most of their frame. B4S_CRIT_NICE=<nice> (default 0:
 * unchanged; the app's threads run at -4) puts the threads named in B4S_CRIT_THREADS (default below:
 * the GPU command processor, the Vulkan recorder, the game's main, render and job threads, the guest-copy
 * and draw-preparation helpers) at that nice, so a nice-0 competitor on their core gets ~10 % of it at -10
 * instead of ~25 % at -4. B4S_BIG_NICE, when also set, wins for the threads it covers. */
#define CRIT_THREADS "shadPS4:GpuComm,bb:VkRecorder,main,rendering*,JobThread,bb:Copy*,bb:DrawPrep*"
static pthread_once_t crit_once = PTHREAD_ONCE_INIT;
static int crit_nice;
static char crit_list[256];
static void crit_init(void) {
    const char *n = getenv("B4S_CRIT_NICE");
    crit_nice = n ? atoi(n) : 0;
    const char *env = getenv("B4S_CRIT_THREADS");
    snprintf(crit_list, sizeof crit_list, "%s", env && *env ? env : CRIT_THREADS);
    if (crit_nice) LOG_INFO("threads", "B4S_CRIT_NICE=%d for %s", crit_nice, crit_list);
}
static void crit_priority(const char *name) {
    pthread_once(&crit_once, crit_init);
    if (!crit_nice || !listed_in(crit_list, name)) return;
    if (setpriority(PRIO_PROCESS, (id_t)gettid(), crit_nice) == 0)
        LOG_INFO("threads", "'%s' at nice %d (B4S_CRIT_NICE)", name, crit_nice);
    else
        LOG_INFO("threads", "'%s': nice %d refused (errno %d)", name, crit_nice, errno);
}

/* Called by the calling thread once it has its name. */
void b4s_thread_placed(const char *name) {
    pthread_once(&once, init);
    if (name) audio_priority(name);
    if (name) crit_priority(name);
    if (!big_count || !name || !listed_in(list, name)) return;
    b4s_perf_thread((int32_t)gettid());
    pthread_mutex_lock(&placed_lock);
    int index = -1;
    for (int i = 0; i < placed_count; ++i)
        if (placed[i].tid == gettid()) index = i;
    if (index < 0 && placed_count < MAX_PLACED) {
        index = placed_count++;
        placed[index].tid = gettid();
        placed[index].state = FAILED;
        placed[index].error = 0;
        placed[index].placements = 0;
        placed[index].cpuset[0] = 0;
    }
    if (index >= 0) {
        snprintf(placed[index].name, sizeof placed[index].name, "%s", name);
        place(index);
    }
    pthread_mutex_unlock(&placed_lock);
    if (nice_value && setpriority(PRIO_PROCESS, (id_t)gettid(), nice_value) == 0)
        LOG_INFO("threads", "'%s' at nice %d", name, nice_value);
}

/* Once a second from the perf monitor (b4s/perf_android.c): places again the listed threads whose
 * placement failed or was reset, drops the ones that ended, and logs the process's cpuset when it
 * changes (top-app while in front; background, restricted, ... otherwise). */
void b4s_thread_placement_tick(void) {
    pthread_once(&once, init);
    if (!big_count) return;
    static char last_group[48];
    char group[48];
    thread_cpuset(getpid(), group, sizeof group);
    if (group[0] && strcmp(group, last_group)) {
        cpu_set_t allowed;
        char text[64] = "unknown";
        if (cpuset_cpus(group, &allowed) == 0) format_cpus(&allowed, text, sizeof text);
        LOG_INFO("threads", "process cpuset %s (cpus %s)", group, text);
        snprintf(last_group, sizeof last_group, "%s", group);
    }
    if (!recheck) return;
    pthread_mutex_lock(&placed_lock);
    for (int i = 0; i < placed_count;) {
        char path[64];
        snprintf(path, sizeof path, "/proc/self/task/%d", (int)placed[i].tid);
        if (access(path, F_OK) != 0) { /* the thread ended */
            placed[i] = placed[--placed_count];
            continue;
        }
        place(i);
        ++i;
    }
    pthread_mutex_unlock(&placed_lock);
}
