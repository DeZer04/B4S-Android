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
 * listed threads (sched_setattr); Android kernels refuse it to apps (EPERM), the log says so.
 *
 * B4S, 2026-12-06: thread roles for the "CPU contention" line, and B4S_THREAD_BUDGET (below, before
 * b4s_thread_placed; docs/research/thread-budget.md).
 *
 * B4S, 2026-12-07 (docs/research/thread-budget.md §9): the fast cores come from b4s/cpu_cores.c (cpu_capacity
 * when the kernel gives it, B4S_CORE_CLASS=freq: the clock only, as before), shared with the perf and memory
 * monitors. With few fast cores (below, narrow_init) the helpers are kept off them. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cpu_cores.h"
#include "log.h"

#define DEFAULT_THREADS "shadPS4:GpuComm,bb:VkRecorder,main,rendering"
#define MAX_PLACED 48

static pthread_once_t once = PTHREAD_ONCE_INIT;
static cpu_set_t big;
static int big_count;
static char list[512];
static int nice_value, recheck, uclamp_min = -1;

/* The listed threads seen so far, for the monitor's checks (kept on the big cores, or with few fast cores
 * the helpers kept on the other ones). */
enum { WAITING, PLACED, FAILED };
static struct {
    pid_t tid;
    char name[16];
    int state, error, placements, other;
    char cpuset[48];
} placed[MAX_PLACED];
static int placed_count;
static pthread_mutex_t placed_lock = PTHREAD_MUTEX_INITIALIZER;

static int env_int(const char *name, int fallback) {
    const char *v = getenv(name);
    return v && *v ? atoi(v) : fallback;
}

/* A CPU mask of b4s/cpu_cores.c as a cpu_set_t. */
static void mask_set(uint64_t mask, cpu_set_t *set) {
    CPU_ZERO(set);
    for (int c = 0; c < B4S_CORES_MAX && c < CPU_SETSIZE; ++c)
        if (mask >> c & 1) CPU_SET(c, set);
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

/* B4S, 2026-12-07 (docs/research/thread-budget.md §9): few fast cores. Helio G99/G100, Snapdragon 732G/695,
 * Dimensity 6xxx/7xxx and the like pair 2 big cores (Cortex-A76/A78) with 6 in-order A55s. The kept threads
 * (in a Poco X6 battle, % of one of its big cores: GPU command processor 74, the game's main thread 46, the
 * Vulkan recorder 46: 1.66 cores, more on slower big cores) about fill two such cores; the helpers the scheduler
 * may put next to them (guest copies 2x 16, job threads 4x 13, sound 22, draw preparation 4x 11-12, render
 * workers 2x 7-8: ~1.7 cores) then queue there too. With at most 2 fast cores and the slowest cluster
 * efficiency-class (at most B4S_BUDGET_SLOW_MHZ, default 2200, MHz: not the 8 Elite's 3.5 GHz cores), the
 * threads named in B4S_NARROW_OTHER (default below; "none": off) are kept on the cores that are not fast, the
 * same way as the kept ones (within the cpuset, placed again every second, logged once per change);
 * B4S_NARROW_PLACE=0 turns that off. Either way the guest-copy and draw-preparation pools get the size the
 * unpinned CPUs give them (BB_COPY_THREADS = CPUs/4, BB_PREP_WORKERS = CPUs/2: 2 and 4 on 8 cores) unless set,
 * or sized by B4S_THREAD_BUDGET=1: they size themselves from their creating thread's affinity, 2 CPUs on a
 * kept thread. 3 fast cores or more: unchanged. */
#define NARROW_OTHER "bb:Copy*,bb:DrawPrep*,bb:DrawScan,JobThread,AudioOutThread,renderingSub"
static int narrow;
static cpu_set_t others;
static char other_list[256];
static void pool_default(const char *var, const char *budget_var, int fallback, char *text, size_t size);

static void narrow_init(const B4sCores *cores) {
    const long slow_limit_khz = (long)env_int("B4S_BUDGET_SLOW_MHZ", 2200) * 1000;
    if (big_count > 2 || !cores->slow_count || !cores->slow_khz || cores->slow_khz > slow_limit_khz) return;
    const char *names = getenv("B4S_NARROW_OTHER");
    snprintf(other_list, sizeof other_list, "%s", names && *names ? names : NARROW_OTHER);
    narrow = env_int("B4S_NARROW_PLACE", 1) != 0 && strcmp(other_list, "none") != 0;
    mask_set(cores->others, &others);
    char pools[160] = "pools sized by B4S_THREAD_BUDGET", others_text[64];
    const char *budget = getenv("B4S_THREAD_BUDGET");
    if (!(budget && budget[0] == '1')) {
        char copy[48], prep[48];
        const int cpus = cores->count;
        pool_default("BB_COPY_THREADS", NULL, cpus / 4 < 1 ? 1 : cpus / 4 > 4 ? 4 : cpus / 4, copy, sizeof copy);
        pool_default("BB_PREP_WORKERS", NULL, cpus / 2 < 1 ? 1 : cpus / 2 > 8 ? 8 : cpus / 2, prep, sizeof prep);
        snprintf(pools, sizeof pools, "pools as on %d unpinned CPUs: %s, %s", cpus, copy, prep);
    }
    format_cpus(&others, others_text, sizeof others_text);
    if (narrow)
        LOG_INFO("threads", "few fast cores (%d; the slowest at %ld MHz): kept on the other cores (cpus %s): %s "
                 "(B4S_NARROW_PLACE=0: off); %s", cores->fast_count, cores->slow_khz / 1000, others_text, other_list, pools);
    else
        LOG_INFO("threads", "few fast cores (%d; the slowest at %ld MHz): helpers left to the scheduler (B4S_NARROW_PLACE=0 "
                 "or B4S_NARROW_OTHER=none); %s", cores->fast_count, cores->slow_khz / 1000, pools);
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
    const B4sCores *cores = b4s_cores();
    if (cores->uniform) return; /* one class (or unknown): nothing to choose */
    /* B4S, 2026-12-08: when even the slowest cluster is fast (above B4S_BUDGET_SLOW_MHZ, default 2200), every core
     * is a good one and keeping the frame threads on the "fast" few only starves them. A tester's Xiaomi 15
     * (Snapdragon 8 Elite: 2x 4.32 + 6x 3.53 GHz) had GpuComm, VkRecorder, main and rendering, and the game threads
     * that inherit main's mask, on cpus 6-7 while those two sat capped at 1017 MHz. It had 5.6 threads waiting for a
     * CPU, game jobs 77-94 ms a frame waiting for one, and 22-26 fps at a 60 fps cap (tester log 20261208-144250).
     * An explicit B4S_BIG_THREADS list still applies. */
    if (!env && cores->slow_khz > (long)env_int("B4S_BUDGET_SLOW_MHZ", 2200) * 1000) {
        LOG_INFO("threads", "every cluster is fast (the slowest at %ld MHz): no thread kept on the fastest cores "
                 "(B4S_BIG_THREADS=<names> to keep some)", cores->slow_khz / 1000);
        return;
    }
    /* The fast cores: within 85 % of the largest (b4s/cpu_cores.c), so a prime core and the big ones together
     * (Poco X7 Pro: 3.25 + 3x 3.0 GHz; Poco X6: 4x 2.4 GHz, not the 1.96 GHz ones; Helio G99: the 2 A76s). */
    mask_set(cores->fast, &big);
    big_count = cores->fast_count;
    /* B4S, 2026-12-07: one fast core next to a middle cluster (Snapdragon 8 Gen 1: 1x X2 3.0 GHz, 3x A710
     * 2.5 GHz, 4x A510 1.8 GHz; also the SD 870 and Tensor chips). The 85 % rule keeps the prime core alone, and a
     * tester's Poco F4 GT ran GpuComm, VkRecorder, main and rendering all on cpu 7: its main thread waited for a
     * CPU 72-74 % of its busy time, the GPU path 42 %, the prime core throttled to 1.0-1.4 GHz, 21.5 fps in battle.
     * With fewer than 3 fast cores and a middle cluster, every core but the slowest cluster is kept (cpus 4-7
     * there). No middle cluster (Helio G99, SD 732G, 8 Elite) or 3 fast cores or more: unchanged.
     * B4S_KEEP_MIDDLE=0 turns it off. */
    const uint64_t middle = cores->others & ~cores->slow;
    const int widened = big_count < 3 && middle && env_int("B4S_KEEP_MIDDLE", 1) != 0;
    if (widened) {
        mask_set(cores->fast | middle, &big);
        big_count = CPU_COUNT(&big);
    }
    char cpus_text[64], group[48];
    format_cpus(&big, cpus_text, sizeof cpus_text);
    thread_cpuset(gettid(), group, sizeof group);
    LOG_INFO("threads", "fast cores: %d (cpus %s, fastest %ld MHz, by %s%s); kept on them: %s; process cpuset %s%s",
             big_count, cpus_text, cores->fast_khz / 1000, cores->by_capacity ? "cpu_capacity" : "cpuinfo_max_freq",
             widened ? ", with the middle cluster: B4S_KEEP_MIDDLE=0 for the fast cores alone" : "", list,
             group[0] ? group : "(unreadable)", recheck ? "" : " (B4S_PLACE_RECHECK=0: placed once)");
    narrow_init(cores);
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

/* Keeps placed[index] on the big cores (a helper with few fast cores: on the other ones) its cpuset allows;
 * logs only changes. placed_lock held. */
static void place(int index) {
    const pid_t tid = placed[index].tid;
    const char *name = placed[index].name;
    const char *where = placed[index].other ? "the other cores" : "the big cores";
    char group[48], allowed_text[64], want_text[64];
    cpu_set_t want = placed[index].other ? others : big, allowed;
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
            LOG_INFO("threads", "'%s' waits for %s: cpuset %s allows cpus %s", name, where,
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
            LOG_INFO("threads", "'%s' kept on %s (cpus %s, cpuset %s)%s", name, where, want_text,
                     group[0] ? group : "(unreadable)", placed[index].placements > 1 ? ", again" : "");
        else if (placed[index].placements <= 8 || placed[index].placements % 64 == 0)
            LOG_INFO("threads", "'%s' placed again (%d times; its affinity was reset, cpuset %s)", name,
                     placed[index].placements, group[0] ? group : "(unreadable)");
        placed[index].state = PLACED;
        placed[index].error = 0;
        if (placed[index].placements == 1 && uclamp_min >= 0 && !placed[index].other) ask_uclamp(index);
        return;
    }
    const int error = errno;
    if (placed[index].state != FAILED || placed[index].error != error || moved)
        LOG_INFO("threads", "'%s' not kept on %s: sched_setaffinity(%s): %s (cpuset %s allows cpus %s)%s",
                 name, where, want_text, strerror(error), group[0] ? group : "(unreadable)", allowed_text,
                 recheck ? "; tried again every second" : "");
    placed[index].state = FAILED;
    placed[index].error = error;
}

void b4s_perf_named_thread(const char *name); /* b4s/perf_android.c: the ADPF hint sessions pick their threads */

/* ---- B4S, 2026-12-06: thread roles and the thread budget (docs/research/thread-budget.md) ----------------------
 *
 * Every thread that names itself through b4s_thread_placed() gets a role from its name, kept with its tid, so the
 * "CPU contention" line (b4s/mem_pressure.c, b4s_thread_role) splits the run-queue waits by role, budget or not:
 *  - GPU path (B4S_BUDGET_GPU): the GPU command processor, the Vulkan recorder, the guest-copy threads (fences and
 *    labels wait for their copies), the presenter's two threads, the GPU signal and pending-op threads (they write
 *    the labels the game waits on), the optional texture-bind and draw-record helpers;
 *  - game main: the game's main thread ("main", b4s/loader.c; Linux calls it SDLThread);
 *  - sound: B4S_AUDIO_THREADS (AudioOutThread, sSound::Update*, uMovie sound*) and the AudioOut feeders once named
 *    (bb:AudioFeed<port>: B4S_AUDIO_LEAN=1 or B4S_THREAD_BUDGET=1, pcport/runtime_audio.c);
 *  - helpers: the draw-preparation workers and their scanner (speculative, SCHED_IDLE: vk_draw_prep.cpp);
 *  - background (B4S_BUDGET_BG): threads nothing waits on per frame;
 *  - other named: every other thread that names itself (the game's JobThread, renderingSub, loaders, ...; host
 *    threads such as bb:Uffd). Threads that never call it (Java, binder, Android's audio, the feeders unnamed) are
 *    "unnamed" (looked up by their Linux name in the lists above, else unnamed).
 *
 * B4S_THREAD_BUDGET=1 (default off) acts on the roles, sized from the cores read at start (b4s/cpu_cores.c since
 * 2026-12-07: cpu_capacity, else cpuinfo_max_freq; fast: within 85 % of the largest, as above; slow: the slowest
 * cluster):
 *  - GPU path at nice B4S_BUDGET_NICE_GPU (default -8, Android's URGENT_DISPLAY; the app's threads inherit -4,
 *    SDLThread's THREAD_PRIORITY_DISPLAY), and kept on the fast cores like B4S_BIG_THREADS;
 *  - game main at nice B4S_BUDGET_NICE_MAIN (default 0: unchanged), on the fast cores as before;
 *  - background at nice B4S_BUDGET_NICE_BG (default 10), asked onto the slow cores;
 *  - with 4 fast cores or fewer next to efficiency-class slow cores ("tight": the slowest cluster at most
 *    B4S_BUDGET_SLOW_MHZ, default 2200, MHz: Cortex-A55/A510/A520-class; the 8 Elite's 3.5 GHz second cluster is
 *    not), the pools' sizes unless their own variables are set: BB_PREP_WORKERS =
 *    B4S_BUDGET_PREP (default 2; the pool's own default is half the hardware threads, 4 on 8 cores) and
 *    BB_COPY_THREADS = B4S_BUDGET_COPY (default fast/2, at least 1, at most 2; the pool's own is a quarter of the
 *    hardware threads its creating thread may run on). They are set in the environment before the GPU starts
 *    (b4s_thread_budget_init from SDL_main); a negative value leaves the pool's default.
 * The game's other threads, the sound threads (B4S_AUDIO_NICE as before) and the helpers' policy are left alone.
 * One "thread budget" line at start gives the plan, one 20 s later what was applied and what the system refused
 * (HyperOS answers sched_setaffinity with EPERM a few seconds after the start: on the Poco X6 the nice values and
 * the pool sizes take effect, the core placement mostly not). */
enum { ROLE_UNNAMED, ROLE_GPU, ROLE_MAIN, ROLE_SOUND, ROLE_HELPER, ROLE_BACKGROUND, ROLE_OTHER, ROLE_COUNT };
static const char *const role_names[ROLE_COUNT] = {"unnamed", "GPU path", "game main", "sound",
                                                   "helpers", "background", "other named"};
#define GPU_ROLE "shadPS4:GpuComm,bb:VkRecorder*,bb:Copy*,bb:Present,shadPS4:Present,bb:GpuSignals,shadPS4:GpuSche," \
                 "bb:TexBind,bb:DrawRec"
#define HELPER_ROLE "bb:DrawPrep*,bb:DrawScan"
#define BACKGROUND_ROLE "DelayJobThread,Trophy registe*,Storage access*,shadPS4:Pipelin*,bbFreeCheck,bb:pgo,B4S:recomp," \
                        "b4s:perf,b4s:headroom,bb:TuTrace"
#define FEEDER_ROLE "bb:AudioFeed*"
/* B4S, 2026-12-07: with "uMovie sound*" (the game's 'uMovie soundDecodeThread', 15 characters "uMovie soundDec"): it
 * takes the movie's sound from AvPlayer, ~47 chunks a second, and refills the game's movie voice with it. At the
 * app's -4 it competed as an equal with the movie's busiest threads (main, AvDecoder, the GPU path) on a throttled
 * phone, and a late refill is a gap in the cutscene's sound. It needs little CPU. */
#define AUDIO_THREADS "AudioOutThread,sSound::Update*,uMovie sound*"

static pthread_once_t roles_once = PTHREAD_ONCE_INIT;
static char audio_list[256], gpu_list[384], bg_list[384];
static int nice_audio;
static void roles_init(void) {
    const char *env = getenv("B4S_AUDIO_THREADS");
    snprintf(audio_list, sizeof audio_list, "%s", env ? env : AUDIO_THREADS);
    const char *n = getenv("B4S_AUDIO_NICE");
    nice_audio = n ? atoi(n) : -10;
    if (!strcmp(audio_list, "none")) nice_audio = 0;
    env = getenv("B4S_BUDGET_GPU");
    snprintf(gpu_list, sizeof gpu_list, "%s", env && *env ? env : GPU_ROLE);
    env = getenv("B4S_BUDGET_BG");
    snprintf(bg_list, sizeof bg_list, "%s", env && *env ? env : BACKGROUND_ROLE);
}

/* A role from a thread's name (b4s_thread_placed's name, or its Linux name for threads never registered). */
static int role_by_name(const char *name, int registered) {
    pthread_once(&roles_once, roles_init);
    if (!name || !*name) return ROLE_UNNAMED;
    if (registered && !strcmp(name, "main")) return ROLE_MAIN;
    if (listed_in(gpu_list, name)) return ROLE_GPU;
    if (listed_in(audio_list, name) || listed_in(FEEDER_ROLE, name)) return ROLE_SOUND;
    if (listed_in(HELPER_ROLE, name)) return ROLE_HELPER;
    if (listed_in(bg_list, name)) return ROLE_BACKGROUND;
    return registered ? ROLE_OTHER : ROLE_UNNAMED;
}

/* tid -> role of every thread that registered (a slot is reused when full: tids of ended threads stay a while). */
#define MAX_ROLES 512
static struct {
    pid_t tid;
    unsigned char role;
} roles[MAX_ROLES];
static int role_entries, role_next;
static pthread_mutex_t role_lock = PTHREAD_MUTEX_INITIALIZER;
static void remember_role(pid_t tid, int role) {
    pthread_mutex_lock(&role_lock);
    int i = 0;
    while (i < role_entries && roles[i].tid != tid) ++i;
    if (i == role_entries) {
        if (role_entries < MAX_ROLES) ++role_entries;
        else i = role_next++ % MAX_ROLES;
    }
    roles[i].tid = tid;
    roles[i].role = (unsigned char)role;
    pthread_mutex_unlock(&role_lock);
}

/* b4s/mem_pressure.c: the role of a thread of this process (its tid, its Linux name for the unregistered). */
int b4s_thread_role(int tid, const char *comm) {
    int role = -1;
    pthread_mutex_lock(&role_lock);
    for (int i = 0; i < role_entries; ++i)
        if (roles[i].tid == tid) role = roles[i].role;
    pthread_mutex_unlock(&role_lock);
    return role >= 0 ? role : role_by_name(comm, 0);
}
const char *b4s_thread_role_name(int role) { return role >= 0 && role < ROLE_COUNT ? role_names[role] : "?"; }
int b4s_thread_role_count(void) { return ROLE_COUNT; }

/* The budget. */
static pthread_once_t budget_once = PTHREAD_ONCE_INIT;
static int budget_on, budget_tight, cpu_total, fast_count, slow_count;
static int nice_gpu = -8, nice_main = 0, nice_bg = 10;
static long fast_khz, slow_khz;
static cpu_set_t fast_set, slow_set;
static char prep_text[64], copy_text[64];
static _Atomic int applied_nice[ROLE_COUNT], refused_nice, slow_ok, slow_refused, slow_error;

/* A pool's size for the tight plan (or few fast cores: budget_var NULL): its own variable wins; else the budget's
 * value goes into the environment. */
static void pool_default(const char *var, const char *budget_var, int fallback, char *text, size_t size) {
    const char *own = getenv(var);
    if (own && *own) {
        snprintf(text, size, "%s=%s (set)", var, own);
        return;
    }
    const int value = budget_var ? env_int(budget_var, fallback) : fallback;
    if (value < 0) {
        snprintf(text, size, "%s: the pool's default", var);
        return;
    }
    char buf[16];
    snprintf(buf, sizeof buf, "%d", value);
    setenv(var, buf, 0);
    snprintf(text, size, "%s=%d", var, value);
}

static void budget_init(void) {
    pthread_once(&roles_once, roles_init);
    const char *on = getenv("B4S_THREAD_BUDGET");
    budget_on = on && on[0] == '1';
    nice_gpu = env_int("B4S_BUDGET_NICE_GPU", -8);
    nice_main = env_int("B4S_BUDGET_NICE_MAIN", 0);
    nice_bg = env_int("B4S_BUDGET_NICE_BG", 10);
    /* The cores, as init() has them (b4s/cpu_cores.c); the slow ones are the slowest cluster. */
    const B4sCores *cores = b4s_cores();
    cpu_total = cores->count;
    mask_set(cores->fast, &fast_set);
    mask_set(cores->slow, &slow_set);
    fast_count = cores->fast_count;
    slow_count = cores->slow_count;
    fast_khz = cores->fast_khz;
    slow_khz = cores->slow_khz;
    const long slow_limit_khz = (long)env_int("B4S_BUDGET_SLOW_MHZ", 2200) * 1000;
    budget_tight = fast_count > 0 && fast_count <= 4 && slow_count > 0 && slow_khz <= slow_limit_khz;
    char fast_text[64], slow_text[64];
    format_cpus(&fast_set, fast_text, sizeof fast_text);
    format_cpus(&slow_set, slow_text, sizeof slow_text);
    if (!budget_on) {
        LOG_INFO("threads", "thread budget off (B4S_THREAD_BUDGET=1: docs/research/thread-budget.md); %d cores by %s: fast "
                 "%d (cpus %s, %ld MHz), slow %d (cpus %s, %ld MHz)",
                 cpu_total, cores->by_capacity ? "cpu_capacity" : "cpuinfo_max_freq", fast_count, fast_text,
                 fast_khz / 1000, slow_count, slow_text, slow_khz / 1000);
        return;
    }
    if (budget_tight) {
        pool_default("BB_PREP_WORKERS", "B4S_BUDGET_PREP", 2, prep_text, sizeof prep_text);
        const int copies = fast_count / 2 < 1 ? 1 : fast_count / 2 > 2 ? 2 : fast_count / 2;
        pool_default("BB_COPY_THREADS", "B4S_BUDGET_COPY", copies, copy_text, sizeof copy_text);
    } else {
        snprintf(prep_text, sizeof prep_text, "draw preparation: the pool's default");
        snprintf(copy_text, sizeof copy_text, "copy threads: the pool's default");
    }
    LOG_INFO("threads", "thread budget (B4S_THREAD_BUDGET=1): %d cores, fast %d (cpus %s, %ld MHz), slow %d (cpus %s, "
             "%ld MHz)%s; GPU path (%s) at nice %d on the fast cores; game main: nice %s, on the fast cores; sound "
             "(%s, " FEEDER_ROLE ") at nice %d; helpers (" HELPER_ROLE ") %s, guest copies %s; background (%s) at nice "
             "%d on the slow cores; other threads unchanged",
             cpu_total, fast_count, fast_text, fast_khz / 1000, slow_count, slow_text, slow_khz / 1000,
             budget_tight ? ": tight (4 fast cores or fewer, efficiency cores), smaller pools" : ": not tight, pools as they are",
             gpu_list, nice_gpu,
             nice_main ? (nice_main < 0 ? "raised" : "lowered") : "unchanged", audio_list, nice_audio, prep_text,
             copy_text, bg_list, nice_bg);
    if (nice_main) LOG_INFO("threads", "thread budget: game main at nice %d (B4S_BUDGET_NICE_MAIN)", nice_main);
    if (narrow)
        LOG_INFO("threads", "thread budget with few fast cores: only the kept threads (%s) on the fast cores; the GPU path's "
                 "others keep their nice value, those in B4S_NARROW_OTHER go to the other cores", list);
}

/* SDL_main (b4s/app_android.c), before the loader starts the GPU: the pools read their sizes once, at creation
 * (the budget's when tight; with few fast cores, init's). */
void b4s_thread_budget_init(void) {
    pthread_once(&once, init);
    pthread_once(&budget_once, budget_init);
}

/* The calling thread's budget: its nice value, and the slow cores for background threads. */
static void budget_apply(const char *name, int role) {
    const int nice = role == ROLE_GPU ? nice_gpu : role == ROLE_MAIN ? nice_main : role == ROLE_BACKGROUND ? nice_bg : 0;
    if (nice) {
        if (setpriority(PRIO_PROCESS, (id_t)gettid(), nice) == 0) {
            atomic_fetch_add(&applied_nice[role], 1);
            LOG_INFO("threads", "'%s' at nice %d (thread budget: %s)", name, nice, role_names[role]);
        } else if (atomic_fetch_add(&refused_nice, 1) < 4) {
            LOG_INFO("threads", "'%s': nice %d refused (thread budget): %s", name, nice, strerror(errno));
        }
    }
    if (role != ROLE_BACKGROUND || !slow_count || slow_count >= cpu_total) return;
    if (sched_setaffinity(0, sizeof slow_set, &slow_set) == 0) {
        atomic_fetch_add(&slow_ok, 1);
    } else {
        const int error = errno;
        if (atomic_fetch_add(&slow_refused, 1) == 0) {
            slow_error = error;
            LOG_INFO("threads", "'%s' not moved to the slow cores (thread budget): %s; background threads keep their "
                     "nice value only", name, strerror(error));
        }
    }
}

/* Once, 20 s after the monitor started: what the budget did. */
static void budget_report(void) {
    int fast_ok = 0, fast_failed = 0, fast_waiting = 0, other_ok = 0, other_failed = 0;
    pthread_mutex_lock(&placed_lock);
    for (int i = 0; i < placed_count; ++i) {
        if (placed[i].other) {
            if (placed[i].state == PLACED) ++other_ok;
            else ++other_failed;
        } else if (placed[i].state == PLACED) ++fast_ok;
        else if (placed[i].state == WAITING) ++fast_waiting;
        else ++fast_failed;
    }
    pthread_mutex_unlock(&placed_lock);
    char other_text[64] = "";
    if (narrow) snprintf(other_text, sizeof other_text, "; helpers on the other cores %d kept, %d not", other_ok, other_failed);
    LOG_INFO("threads", "thread budget applied: nice %d on %d GPU-path threads, %d on %d background threads%s (%d "
             "refused); fast-core placement %d kept, %d refused, %d waiting (%s)%s; slow cores "
             "for background %d, refused %d%s%s; %s, %s",
             nice_gpu, atomic_load(&applied_nice[ROLE_GPU]), nice_bg, atomic_load(&applied_nice[ROLE_BACKGROUND]),
             nice_main ? ", main changed" : "", atomic_load(&refused_nice), fast_ok, fast_failed, fast_waiting,
             narrow ? "B4S_BIG_THREADS" : "GPU path and B4S_BIG_THREADS", other_text,
             atomic_load(&slow_ok), atomic_load(&slow_refused), atomic_load(&slow_refused) ? ": " : "",
             atomic_load(&slow_refused) ? strerror(slow_error) : "", prep_text, copy_text);
}

/* B4S, 2026-12-01: the game's sound threads ahead of the others wherever they run. They need little
 * CPU but must not wait: sceAudioOutOutput's 5.3 ms periods and the Ngs2 mix are on them, and in
 * battle (15-19 fps, big cores capped at 1.5 GHz) every core is busy. B4S_AUDIO_THREADS=<names>
 * ("none": off), B4S_AUDIO_NICE=<nice> (default -10; Android lets an app go down to -20).
 * B4S, 2026-12-06: the AudioOut feeders too once named (bb:AudioFeed*, B4S_AUDIO_LEAN / B4S_THREAD_BUDGET).
 * B4S, 2026-12-07: and the game's movie sound thread (AUDIO_THREADS). */
static void audio_priority(const char *name, int role) {
    static int logged;
    pthread_once(&roles_once, roles_init);
    if (!nice_audio || role != ROLE_SOUND) return;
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
    b4s_thread_budget_init(); /* the adb binaries have no SDL_main: their first named thread decides */
    const int role = role_by_name(name, 1);
    if (name) remember_role(gettid(), role);
    if (name) audio_priority(name, role);
    if (name) crit_priority(name);
    if (name && budget_on) budget_apply(name, role); /* after B4S_CRIT_NICE: the budget's value wins */
    /* B4S, 2026-12-07 (docs/research/adpf.md): the ADPF sessions take their threads by name (B4S_ADPF_THREADS,
     * B4S_ADPF_HELPERS), whether or not they are placed: phones with one class of cores get a session too. */
    if (name) b4s_perf_named_thread(name);
    if (!big_count || !name) return;
    /* With few fast cores only the kept list goes on them (not the budget's whole GPU path), and the helpers
     * named in B4S_NARROW_OTHER on the other cores (narrow_init). */
    const int keep = listed_in(list, name) || (budget_on && role == ROLE_GPU && !narrow);
    const int other = !keep && narrow && listed_in(other_list, name);
    if (!keep && !other) return;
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
        if (placed[index].other != other) placed[index].state = FAILED; /* renamed into the other list: place anew */
        placed[index].other = other;
        place(index);
    }
    pthread_mutex_unlock(&placed_lock);
    if (keep && nice_value && setpriority(PRIO_PROCESS, (id_t)gettid(), nice_value) == 0)
        LOG_INFO("threads", "'%s' at nice %d", name, nice_value);
}

/* Once a second from the perf monitor (b4s/perf_android.c): places again the listed threads whose
 * placement failed or was reset, drops the ones that ended, and logs the process's cpuset when it
 * changes (top-app while in front; background, restricted, ... otherwise). */
void b4s_thread_placement_tick(void) {
    pthread_once(&once, init);
    static unsigned ticks;
    if (++ticks == 20 && budget_on) budget_report();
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
