/* B4S: sustained clocks on the phone (docs/research/android-heavy-games-techniques.md §2.1).
 *
 *  - ADPF performance hints (B4S, 2026-12-07: docs/research/adpf.md). One hint session over the frame's threads
 *    (B4S_ADPF_THREADS; default the GPU command processor, the Vulkan recorders, the game's main thread and its
 *    render thread), its target the frame period: the frame cap's, or the game's own rate (sMain mMaxFps) when that
 *    is slower; 33.3 ms at the 30 cap. Every presented frame reports the busiest of those threads' work in that
 *    frame: its time running plus its time waiting for a CPU (/proc/self/task/<tid>/schedstat; B4S_ADPF_WORK=cpu:
 *    running only; without schedstat its CPU clock), not the time it blocked on the GPU or on another thread. A
 *    frame that came late (over 1.2 targets) while that thread was busy for at least B4S_ADPF_LATE percent of it
 *    (default 60; 0: off) reports the frame's length instead, at most two targets: the power HAL raises the clocks
 *    when the CPU makes frames late and may lower them when the GPU does. With Android 15 a second session holds
 *    the helper threads (B4S_ADPF_HELPERS; default the draw-preparation workers and their scanner, "none": off),
 *    set to prefer power efficiency; it reports once a second. The monitor below follows thread restarts
 *    (setThreads, API 34; a new session on API 33), the cap and the game's rate (updateTargetWorkDuration), and
 *    logs every 5 s the sessions, their target, the mean reported time and each thread's busy time per frame, or
 *    why there is no session. The NDK API (33; 34 setThreads, 35 setPreferPowerEfficiency) is looked up at run
 *    time: on older systems or without vendor support there is no session and nothing else changes.
 *    B4S_ADPF=0 turns it off; B4S_ADPF_TARGET_MS overrides the target.
 *  - A monitor thread logs once a second the big cores' clock limit and clock (cpufreq, readable
 *    by apps), the frame rate and the mean frame time; every 10 s the thermal headroom forecast
 *    (AThermal_getThermalHeadroom, API 31). B4S, 2026-12-07: read every 5 s. The system samples the skin
 *    sensors once a second only while the calls come less than 10 s apart, and forecasts only from 3 samples
 *    (ThermalManagerService: INACTIVITY_THRESHOLD_MILLIS, MINIMUM_SAMPLE_COUNT); the former 11 s reads restarted
 *    it every time, so they returned the current headroom, never a forecast. B4S_PERF_LOG=0 turns the lines off.
 *    With the game's frame timer found, the line ends with the game speed: the game clock against real time
 *    (game_timer_at_present; docs/research/slow-motion.md).
 *  - B4S_THERMAL_GOV=1: a governor on that forecast (or on the big cores' clock limit when the system gives no
 *    headroom, see monitor_main). A 10 s forecast at B4S_GOV_HOT or above (default 0.85, or the phone's
 *    moderate-throttling threshold when Android 15 gives a lower one) steps the frame cap down one rung, at most
 *    once in 10 s, before the system throttles; after B4S_GOV_COOL_S seconds (default 30) at or below
 *    B4S_GOV_COOL (default 0.15 under hot: 0.70) it steps back up one rung, never above the player's lock.
 *    B4S, 2026-12-09 (custom FPS lock): the rungs are whole numbers of the panel's refresh periods from the
 *    player's lock down to B4S_GOV_MIN_FPS (default 20): 120 Hz 60 -> 40 -> 30 -> 24 -> 20, 60 Hz 60 -> 30 -> 20,
 *    90 Hz 45 -> 30, then the floor 20 (not whole there, but no rung is left above it; gov_down); before, none or
 *    above 30 -> 30 -> 25. B4S, 2026-12-10 (B4S_GOV_STEADY, gov_tick): hot from the clock limit needs half of a 10 s
 *    window in 2 of the last 3 windows, and a step down soon after a step up doubles the cool period. The cap is the
 *    renderer's
 *    (bbgpu_set_frame_cap: flips held to that rate, presents paced); the game keeps its speed through its
 *    variable time step and frame-step limit (b4s/loader.c).
 *  - B4S_FPS_AUTO=1 (B4S, 2026-12-10; the launcher's "Otomatis (paling rata)", docs/research/fps-rata-2026-12-10.md):
 *    the cap moves along the panel's even rates from the player's lock down to 20 (120 Hz: 30 -> 24 -> 20) when the
 *    battle does not hold one, and back up one rate at a loading screen when it would (fps_auto_tick). */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include "b4s_hud.h"
#include "cpu_cores.h"
#include "log.h"

/* The renderer's frame cap (gpu/shadps4/core/libraries/videoout/driver.cpp); absent in the
 * adb binary without a renderer. */
extern unsigned bbgpu_frame_cap(void) __attribute__((weak));
extern void bbgpu_set_frame_cap(unsigned fps) __attribute__((weak));
/* B4S, 2026-12-08 (docs/research/a6xx-13min-2026-12-08.md): the a6xx watch's parts: KGSL's chip id and its census of
 * this process's GPU allocations (b4s/vk_driver.c), the renderer's timelines (vk_semaphore.cpp). */
extern unsigned b4s_kgsl_chip(void) __attribute__((weak));
extern int b4s_kgsl_census(char *out, size_t size, int list_crossing) __attribute__((weak));
extern void bbgpu_timeline_line(char *out, size_t size) __attribute__((weak));
extern void bbgpu_pool_line(char *out, size_t size) __attribute__((weak)); /* vk_resource_pool.cpp */
void b4s_thread_placement_tick(void); /* b4s/thread_placement.c */
void b4s_mem_tick(unsigned tick);       /* b4s/mem_pressure.c: memory pressure stats, B4S_MEM_HEADROOM_MB */

typedef struct APerformanceHintManager APerformanceHintManager;
typedef struct APerformanceHintSession APerformanceHintSession;
typedef struct AThermalManager AThermalManager;
typedef struct {
    float headroom;
    int status; /* AThermalStatus: 1 light, 2 moderate, 3 severe, ... */
} ThermalThreshold; /* AThermalHeadroomThreshold */

static struct {
    APerformanceHintManager *(*get_manager)(void);
    APerformanceHintSession *(*create_session)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
    int64_t (*preferred_rate)(APerformanceHintManager *);
    int (*update_target)(APerformanceHintSession *, int64_t);
    int (*report_actual)(APerformanceHintSession *, int64_t);
    void (*close_session)(APerformanceHintSession *);
    int (*set_threads)(APerformanceHintSession *, const int32_t *, size_t); /* API 34 */
    int (*prefer_efficiency)(APerformanceHintSession *, bool);             /* API 35 */
    AThermalManager *(*thermal_acquire)(void);
    float (*thermal_headroom)(AThermalManager *, int);
    int (*thermal_status)(AThermalManager *);
    int (*thermal_thresholds)(AThermalManager *, const ThermalThreshold **, size_t *); /* API 35 */
} api;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static int adpf_enabled, log_enabled;

/* Frames, from the presenter's thread (b4s_perf_frame). */
static _Atomic uint64_t frames_shown, frame_ns_total;
/* B4S, 2026-12-06 (docs/research/slow-motion.md): the game time those frames moved, from the game's
 * frame timer (MT Framework sMain, b4s/loader.c find_frame_timer; v1.02 update 0xdabe40, called once
 * per pass of the main loop 0x13f0). Each update measures the real time since the last one with
 * sceKernelReadTsc, in frames of mFps; the frames it hands to the game (the step, clamped at
 * mDeltaTimeLimite; the rest carries over) are added to a 64-bit total, +0x48, in TSC ticks x mFps.
 * That total's growth between two presents is the game time of every update in between, however
 * many there were. Game time / real time below 100 % is slow motion (the step clamped for long,
 * b4s/loader.c raise_delta_limit).
 * Until 0.1.3 the line summed mDeltaTime (+0x60) read once per present instead. That reads a partial
 * step whenever the game waits in its own frame limiter (0xdac08e..0xdac19e: while the step is below
 * mFps/mMaxFps it stores the step so far to +0x60, sleeps, then spins storing it on every pass). A
 * phone fast enough to wait there presents the previous frame during that wait, so the sum showed
 * 5-55 % while the game ran at full speed (the 8 Elite's "slow motion" lines). B4S_SPEED_SAMPLED=1
 * prints that old reading as well, for comparison. */
extern uintptr_t b4s_smain_slot __attribute__((weak)); /* b4s/loader.c */
enum {
    SMAIN_FPS = 0x30,       /* float mFps: the step's unit (60, or 29.97 in the game's 30 fps mode) */
    SMAIN_MAX_FPS = 0x34,   /* float mMaxFps: the limiter waits until the step reaches mFps/mMaxFps */
    SMAIN_FIXED = 0x38,     /* byte: fixed step, one frame per update and no catching up (0xdac2ab) */
    SMAIN_LOOP_RATE = 0x3c, /* float: the game's own count of updates per second (1 s windows) */
    SMAIN_USED = 0x48,      /* int64: game time handed out so far, TSC ticks x mFps */
    SMAIN_STEP = 0x60,      /* float mDeltaTime */
    SMAIN_LIMIT = 0x68,     /* float mDeltaTimeLimite */
    SMAIN_FACTOR = 0x6c,    /* float: the step's last factor (mDeltaTime = step x factor) */
    SMAIN_DROPPED = 0x70,   /* float: frames dropped when a step passed mDeltaTimeBorder (+0x64, 100) */
    SMAIN_TSC_HZ = 0x579a8, /* uint64: sceKernelGetTscFrequency, the timer's unit */
};
typedef struct {
    float fps, max_fps, loop_rate, step, limit, factor, dropped;
    int fixed;
    int64_t used;
    uint64_t hz;
} GameTimer;
static _Atomic uint64_t game_ns_total, game_mframes_total; /* game time; the same in 1/1000 frames */
static _Atomic uint64_t presents_timed, presents_in_limiter, factor_milli_total, dropped_ns_total;
static int sampled_enabled;                       /* B4S_SPEED_SAMPLED=1 */
static _Atomic uint64_t sampled_ns_total;         /* the old reading */
static _Atomic uint32_t last_step_bits;
static uint64_t last_frame_ns;
static uintptr_t timer_seen; /* presenter thread: the timer object and its total at the last present */
static int64_t used_seen;
static float dropped_seen;

static uintptr_t game_timer_object(void) {
    if (!&b4s_smain_slot || !b4s_smain_slot) return 0;
    return (uintptr_t)*(const volatile uint64_t *)b4s_smain_slot;
}

/* The timer's fields, read while the game's main thread updates them (each an aligned load). */
static int read_game_timer(uintptr_t object, GameTimer *t) {
    const volatile unsigned char *m = (const volatile unsigned char *)object;
    t->fps = *(const volatile float *)(m + SMAIN_FPS);
    t->max_fps = *(const volatile float *)(m + SMAIN_MAX_FPS);
    t->fixed = m[SMAIN_FIXED] != 0;
    t->loop_rate = *(const volatile float *)(m + SMAIN_LOOP_RATE);
    t->used = *(const volatile int64_t *)(m + SMAIN_USED);
    t->step = *(const volatile float *)(m + SMAIN_STEP);
    t->limit = *(const volatile float *)(m + SMAIN_LIMIT);
    t->factor = *(const volatile float *)(m + SMAIN_FACTOR);
    t->dropped = *(const volatile float *)(m + SMAIN_DROPPED);
    t->hz = *(const volatile uint64_t *)(m + SMAIN_TSC_HZ);
    return t->fps > 1.0f && t->fps < 1000.0f && t->hz >= 1000000ull && t->hz <= 20000000000ull;
}

/* At each present: the game time handed out since the previous one (counted: that interval is in
 * frame_ns_total too), and whether the game's main thread is in its frame limiter right now. */
static void game_timer_at_present(int counted) {
    const uintptr_t object = game_timer_object();
    GameTimer t;
    if (!object || !read_game_timer(object, &t)) {
        timer_seen = 0;
        return;
    }
    if (counted && object == timer_seen) {
        /* After a stall of more than mDeltaTimeBorder frames the update moves the total up to the
         * measured time but hands out one frame and adds the rest to +0x70 (0xdac1bd): not game time.
         * The frame rate setter's reset (0xdabd10) zeroes +0x70 and moves the total up by the pending
         * time, well under a frame. */
        const int64_t used = t.used - used_seen;
        const double dropped = t.dropped > dropped_seen ? (double)(t.dropped - dropped_seen) : 0.0;
        double frames = (double)used / (double)t.hz - dropped;
        if (frames < 0.0) frames = 0.0;
        if (used >= 0 && frames < 10.0 * t.fps) { /* else a torn read: skipped */
            atomic_fetch_add(&game_ns_total, (uint64_t)(frames / t.fps * 1e9));
            atomic_fetch_add(&game_mframes_total, (uint64_t)(frames * 1000.0));
            if (dropped > 0.0 && dropped < 1e6) atomic_fetch_add(&dropped_ns_total, (uint64_t)(dropped / t.fps * 1e9));
        }
    }
    timer_seen = object;
    used_seen = t.used;
    dropped_seen = t.dropped;
    if (!counted) return;
    atomic_fetch_add(&presents_timed, 1);
    /* The step an update hands out is at least mFps/mMaxFps (times its factor) unless fixed: one
     * below that is the limiter's count so far, so the main thread is waiting there. */
    const float least = t.max_fps > 0.0f ? t.fps / t.max_fps * t.factor : 0.0f;
    if (!t.fixed && t.step >= 0.0f && t.step < 0.98f * least) atomic_fetch_add(&presents_in_limiter, 1);
    if (t.factor >= 0.0f && t.factor < 100.0f) atomic_fetch_add(&factor_milli_total, (uint64_t)(t.factor * 1000.0f));
    if (sampled_enabled && t.step >= 0.0f && t.step < 1000.0f)
        atomic_fetch_add(&sampled_ns_total, (uint64_t)((double)t.step / t.fps * 1e9));
    uint32_t bits;
    memcpy(&bits, &t.step, sizeof bits);
    atomic_store(&last_step_bits, bits);
}

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static double env_double(const char *name, double fallback) {
    const char *v = getenv(name);
    return v && *v ? atof(v) : fallback;
}

static int env_on(const char *name, int fallback) {
    const char *v = getenv(name);
    return v && *v ? v[0] == '1' : fallback;
}

static long read_long(const char *path) {
    FILE *f = fopen(path, "r");
    long value = -1;
    if (f) {
        if (fscanf(f, "%ld", &value) != 1) value = -1;
        fclose(f);
    }
    return value;
}

/* The fastest core (its cpufreq policy speaks for its cluster): cpu4 on the Poco X6, cpu6 on the Helio G99.
 * B4S, 2026-12-07: from b4s/cpu_cores.c (the largest cpu_capacity, else the highest clock), as the placement. */
static int big_cpu(void) { return b4s_cores()->top_cpu; }

/* ---- ADPF hint sessions (B4S, 2026-12-07: docs/research/adpf.md) ------------------------------------------- */

enum { FRAME, HELPER, GROUPS };
#define GROUP_MAX 12   /* threads per session */
#define MAX_FAILURES 3 /* createSession refusals before a session is given up */
#define DEFAULT_FRAME_THREADS "shadPS4:GpuComm,bb:VkRecorder*,main,rendering"
#define DEFAULT_HELPER_THREADS "bb:DrawPrep*,bb:DrawScan"

typedef struct {
    int32_t tid;
    char name[16];
    int fd;             /* its /proc/self/task/<tid>/schedstat, -1: its CPU clock */
    uint64_t base;      /* busy time at the last report */
    uint64_t window_ns; /* busy time over the log window's frames */
} HintThread;

typedef struct {
    const char *what;    /* "frame", "helper" */
    char names[256];     /* B4S_ADPF_THREADS / B4S_ADPF_HELPERS */
    int enabled;         /* threads are followed (and measured) */
    HintThread t[GROUP_MAX];
    int count;
    int changed;         /* threads joined or left since the session got its list */
    APerformanceHintSession *session;
    int failures;        /* createSession refusals */
    int64_t target_ns;
    char why[160];       /* no session: why */
    /* The log window (reset every 5 s). */
    uint64_t frames, reports, reported_ns, late, errors;
    int last_error;
} HintGroup;

static HintGroup groups[GROUPS] = {{.what = "frame"}, {.what = "helper"}};
static pthread_once_t lists_once = PTHREAD_ONCE_INIT;
static int api_level, work_wait = 1, late_pct = 60, schedstat_failed;
static int64_t target_override_ns, hal_rate_ns = -2; /* -2: not asked yet */
static APerformanceHintManager *manager;
static _Atomic unsigned frames_unreported; /* presents the presenter could not report (lock busy) */
static _Atomic int rebase_wanted;          /* a pause or load: the next report starts the counts anew */
/* B4S, 2026-12-10 (FPSRATA, B4S_FPS_AUTO's controller below): what the presenter and the frame report gather for it, the
 * monitor takes once a second. Each present's interval in 1 ms bins (the last one 127 ms or more), while it runs; the
 * busiest frame thread's busy time per frame (frame_report: running + waiting for a CPU, as the hint session's). */
#define AUTO_BINS 128
static _Atomic uint32_t auto_bins[AUTO_BINS];
static volatile int auto_counting;
static _Atomic uint64_t auto_cpu_ns, auto_cpu_frames;

static void lists_init(void) {
    const char *v = getenv("B4S_ADPF_THREADS");
    snprintf(groups[FRAME].names, sizeof groups[FRAME].names, "%s", v && *v ? v : DEFAULT_FRAME_THREADS);
    v = getenv("B4S_ADPF_HELPERS");
    snprintf(groups[HELPER].names, sizeof groups[HELPER].names, "%s", v && *v ? v : DEFAULT_HELPER_THREADS);
}

/* "name" in a comma-separated list; "name*" matches a prefix (as b4s/thread_placement.c). */
static int listed_in(const char *p, const char *name) {
    if (!strcmp(p, "none")) return 0;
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

static int read_api_level(void) {
    char value[PROP_VALUE_MAX] = "";
    return __system_property_get("ro.build.version.sdk", value) > 0 ? atoi(value) : 0;
}

/* A thread's busy time so far: from schedstat its time on a CPU plus its time runnable in a run queue
 * (B4S_ADPF_WORK=cpu: on a CPU only), else its CPU clock. 0: the thread is gone or unreadable. */
static uint64_t busy_ns(const HintThread *t) {
    if (t->fd >= 0) {
        char buf[96];
        const ssize_t n = pread(t->fd, buf, sizeof buf - 1, 0);
        if (n <= 0) return 0;
        buf[n] = 0;
        unsigned long long run = 0, wait = 0;
        if (sscanf(buf, "%llu %llu", &run, &wait) != 2) return 0;
        return run + (work_wait ? wait : 0);
    }
    /* MAKE_THREAD_CPUCLOCK(tid, CPUCLOCK_SCHED): any thread of this process. */
    const clockid_t clock = (clockid_t)(((~(uint32_t)t->tid) << 3) | 6u);
    struct timespec ts;
    if (clock_gettime(clock, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* Under `lock`. */
static void drop_thread(HintGroup *g, int i) {
    if (g->t[i].fd >= 0) close(g->t[i].fd);
    g->t[i] = g->t[--g->count];
    g->changed = 1;
}

static void add_thread(HintGroup *g, int32_t tid, const char *name) {
    for (int i = 0; i < g->count; ++i)
        if (g->t[i].tid == tid) {
            snprintf(g->t[i].name, sizeof g->t[i].name, "%s", name);
            return;
        }
    if (g->count >= GROUP_MAX) return;
    HintThread *t = &g->t[g->count];
    memset(t, 0, sizeof *t);
    t->tid = tid;
    snprintf(t->name, sizeof t->name, "%s", name);
    t->fd = -1;
    if (!schedstat_failed) {
        char path[64];
        snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", (int)tid);
        t->fd = open(path, O_RDONLY | O_CLOEXEC);
        const int error = t->fd < 0 ? errno : 0;
        if (t->fd >= 0 && !busy_ns(t)) {
            close(t->fd);
            t->fd = -1;
        }
        if (t->fd < 0) {
            /* No CONFIG_SCHED_INFO, or refused: the CPU clocks (time running only) for every thread from now. The
             * threads read before keep their schedstat, so a mixed group is possible but not expected. */
            schedstat_failed = 1;
            LOG_INFO("perf", "ADPF: no schedstat for '%s' (%s): work times from the threads' CPU clocks", name,
                     error ? strerror(error) : "unreadable");
        }
    }
    t->base = busy_ns(t);
    ++g->count;
    g->changed = 1;
}

/* The frame period the hint sessions aim at: the frame cap's, or the game's own rate (mMaxFps: 60, or 29.97 in
 * its 30 fps scenes) when that is slower; 33.3 ms when neither is known. */
static int64_t frame_target_ns(void) {
    if (target_override_ns > 0) return target_override_ns;
    const unsigned cap = bbgpu_frame_cap ? bbgpu_frame_cap() : 0;
    int64_t period = cap ? (int64_t)(1000000000ull / cap) : 0;
    const uintptr_t object = game_timer_object();
    GameTimer t;
    if (object && read_game_timer(object, &t) && t.max_fps >= 10.0f && t.max_fps <= 240.0f) {
        const int64_t game = (int64_t)(1e9 / (double)t.max_fps);
        if (game > period) period = game;
    }
    return period ? period : 33333333;
}

static void load_api(void) {
    void *lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return;
    api.get_manager = dlsym(lib, "APerformanceHint_getManager");
    api.create_session = dlsym(lib, "APerformanceHint_createSession");
    api.preferred_rate = dlsym(lib, "APerformanceHint_getPreferredUpdateRateNanos");
    api.update_target = dlsym(lib, "APerformanceHint_updateTargetWorkDuration");
    api.report_actual = dlsym(lib, "APerformanceHint_reportActualWorkDuration");
    api.close_session = dlsym(lib, "APerformanceHint_closeSession");
    api.set_threads = dlsym(lib, "APerformanceHint_setThreads");
    api.prefer_efficiency = dlsym(lib, "APerformanceHint_setPreferPowerEfficiency");
    api.thermal_acquire = dlsym(lib, "AThermal_acquireManager");
    api.thermal_headroom = dlsym(lib, "AThermal_getThermalHeadroom");
    api.thermal_status = dlsym(lib, "AThermal_getCurrentThermalStatus");
    api.thermal_thresholds = dlsym(lib, "AThermal_getThermalHeadroomThresholds");
}

static const char *thread_list(const HintGroup *g, char *out, size_t size) {
    size_t used = 0;
    out[0] = 0;
    for (int i = 0; i < g->count && used < size; ++i) {
        const int n = snprintf(out + used, size - used, "%s%s", i ? ", " : "", g->t[i].name);
        if (n < 0) break;
        used += (size_t)n;
    }
    return out;
}

/* Under `lock`, from the monitor while frames are presented: a session over the group's threads (setThreads on
 * the one it has, else a new one). */
static void configure(HintGroup *g, int index) {
    if (!g->enabled || !g->count || (g->session && !g->changed)) return;
    if (!api.get_manager || !api.create_session || !api.report_actual || !api.update_target || !api.close_session) {
        snprintf(g->why, sizeof g->why, "the performance hint API needs Android 13 (API 33)");
        return;
    }
    if (index == HELPER && !api.prefer_efficiency) {
        snprintf(g->why, sizeof g->why, "setPreferPowerEfficiency needs Android 15 (API 35)");
        return;
    }
    if (!g->session && g->failures >= MAX_FAILURES) return;
    if (!manager) manager = api.get_manager();
    if (!manager) {
        snprintf(g->why, sizeof g->why, "no performance hint manager");
        return;
    }
    if (hal_rate_ns == -2) hal_rate_ns = api.preferred_rate ? api.preferred_rate(manager) : -1;
    int32_t tids[GROUP_MAX];
    char names[GROUP_MAX * 18];
    for (int i = 0; i < g->count; ++i) tids[i] = g->t[i].tid;
    thread_list(g, names, sizeof names);
    if (g->session) {
        const int r = api.set_threads ? api.set_threads(g->session, tids, (size_t)g->count) : ENOSYS;
        if (r == 0) {
            g->changed = 0;
            LOG_INFO("perf", "ADPF: %s session now on %d threads (%s)", g->what, g->count, names);
            return;
        }
        LOG_INFO("perf", "ADPF: %s session: setThreads %s: a new session", g->what,
                 r == ENOSYS ? "needs Android 14" : strerror(r));
        api.close_session(g->session);
        g->session = NULL;
    }
    g->changed = 0;
    g->target_ns = frame_target_ns();
    g->session = api.create_session(manager, tids, (size_t)g->count, g->target_ns);
    char rate[48];
    if (hal_rate_ns > 0) snprintf(rate, sizeof rate, "HAL update rate %.1f ms", hal_rate_ns / 1e6);
    else snprintf(rate, sizeof rate, "no HAL update rate: no vendor support");
    if (!g->session) {
        ++g->failures;
        snprintf(g->why, sizeof g->why, "createSession refused, %d of %d tries; %s", g->failures, MAX_FAILURES, rate);
        LOG_INFO("perf", "ADPF: %s session on %d threads (%s) refused (try %d of %d; %s)", g->what, g->count, names,
                 g->failures, MAX_FAILURES, rate);
        return;
    }
    g->why[0] = 0;
    int efficient = -1;
    if (index == HELPER) efficient = api.prefer_efficiency(g->session, true);
    LOG_INFO("perf", "ADPF: %s session on %d threads (%s), target %.1f ms, %s%s%s", g->what, g->count, names,
             g->target_ns / 1e6, rate,
             efficient == 0 ? ", prefers power efficiency" : efficient > 0 ? ", setPreferPowerEfficiency failed: " : "",
             efficient > 0 ? strerror(efficient) : "");
}

/* Under `lock`: a report, its statistics. */
static void report(HintGroup *g, int64_t actual) {
    const int r = api.report_actual(g->session, actual);
    ++g->reports;
    g->reported_ns += (uint64_t)actual;
    if (r) {
        ++g->errors;
        g->last_error = r;
        if (r == EPIPE) g->changed = 1; /* the system service is gone: a new session at the next tick */
    }
}

/* Presenter thread, once per presented game frame (counted: not the first, nor after a pause or load). */
static void frame_report(int counted, int64_t took) {
    HintGroup *g = &groups[FRAME];
    if (!g->enabled) return;
    if (counted) atomic_fetch_add(&frames_unreported, 1);
    else atomic_store(&rebase_wanted, 1);
    if (pthread_mutex_trylock(&lock) != 0) return; /* the monitor is busy with the session: the next frame reports */
    const unsigned frames = atomic_exchange(&frames_unreported, 0);
    const int rebase = atomic_exchange(&rebase_wanted, 0);
    uint64_t busiest = 0;
    for (int i = 0; i < g->count; ++i) {
        HintThread *t = &g->t[i];
        const uint64_t now = busy_ns(t);
        if (!now) continue; /* ended: the monitor drops it */
        const uint64_t delta = now > t->base ? now - t->base : 0;
        t->base = now;
        if (rebase || !frames) continue;
        t->window_ns += delta;
        if (delta / frames > busiest) busiest = delta / frames;
    }
    if (!rebase && frames) {
        g->frames += frames;
        if (busiest > 0 && auto_counting) { /* B4S, 2026-12-10: B4S_FPS_AUTO's CPU time a frame */
            atomic_fetch_add(&auto_cpu_ns, busiest * frames);
            atomic_fetch_add(&auto_cpu_frames, frames);
        }
        if (g->session && busiest > 0) {
            int64_t actual = (int64_t)busiest;
            /* Late, and the busiest thread was busy for most of the frame: the CPU made it late. */
            if (late_pct && frames == 1 && took * 5 > g->target_ns * 6 && busiest * 100 >= (uint64_t)late_pct * (uint64_t)took) {
                const int64_t at_most = 2 * g->target_ns;
                if (took > actual) actual = took < at_most ? took : at_most;
                ++g->late;
            }
            report(g, actual);
        }
    }
    pthread_mutex_unlock(&lock);
}

/* Monitor thread, once a second, under `lock`: threads that ended, sessions, targets, the helpers' report. */
static void adpf_tick(uint64_t frames_this_tick) {
    for (int k = 0; k < GROUPS; ++k) {
        HintGroup *g = &groups[k];
        for (int i = 0; i < g->count;) {
            char path[48];
            snprintf(path, sizeof path, "/proc/self/task/%d", (int)g->t[i].tid);
            if (access(path, F_OK) != 0) drop_thread(g, i);
            else ++i;
        }
        if (adpf_enabled && frames_this_tick) configure(g, k);
        if (g->session) {
            const int64_t want = frame_target_ns();
            const int64_t diff = want > g->target_ns ? want - g->target_ns : g->target_ns - want;
            if (diff * 100 > g->target_ns) {
                const int r = api.update_target(g->session, want);
                if (r == 0) {
                    LOG_INFO("perf", "ADPF: %s session target %.1f -> %.1f ms", g->what, g->target_ns / 1e6, want / 1e6);
                    g->target_ns = want;
                } else if (r == EPIPE) {
                    g->changed = 1;
                }
            }
        }
    }
    /* The helpers: their busiest thread's mean work per frame over the second. */
    HintGroup *h = &groups[HELPER];
    uint64_t busiest = 0;
    for (int i = 0; i < h->count; ++i) {
        HintThread *t = &h->t[i];
        const uint64_t now = busy_ns(t);
        if (!now) continue;
        const uint64_t delta = now > t->base ? now - t->base : 0;
        t->base = now;
        if (!frames_this_tick) continue;
        t->window_ns += delta;
        if (delta / frames_this_tick > busiest) busiest = delta / frames_this_tick;
    }
    h->frames += frames_this_tick;
    if (h->session && busiest > 0) report(h, (int64_t)busiest);
}

/* Under `lock`, every 5 s while frames are presented: one line for both sessions, then a new window. */
static void adpf_log(void) {
    char line[1024];
    size_t used = 0;
#define ADD(...)                                                                 \
    do {                                                                         \
        if (used < sizeof line) {                                                \
            const int n_ = snprintf(line + used, sizeof line - used, __VA_ARGS__); \
            if (n_ > 0) used += (size_t)n_;                                      \
        }                                                                        \
    } while (0)
    ADD("ADPF (Android API %d): ", api_level);
    for (int k = 0; k < GROUPS; ++k) {
        HintGroup *g = &groups[k];
        if (k) ADD("; ");
        if (!g->enabled) {
            ADD("%s threads: %s", g->what,
                !adpf_enabled ? "off" : !strcmp(g->names, "none") ? "none" : "need Android 15 (setPreferPowerEfficiency)");
            continue;
        }
        if (g->session)
            ADD("%s session on %d threads, target %.1f ms, mean reported %.1f ms over %llu reports (%llu frames%s",
                g->what, g->count, g->target_ns / 1e6, g->reports ? (double)g->reported_ns / (double)g->reports / 1e6 : 0.0,
                (unsigned long long)g->reports, (unsigned long long)g->frames, k == FRAME ? ", late " : "");
        else
            ADD("no %s session (%s; %llu frames", g->what,
                g->why[0] ? g->why : g->count ? "waiting for frames" : "no thread yet", (unsigned long long)g->frames);
        if (g->session && k == FRAME) ADD("%llu", (unsigned long long)g->late);
        if (g->errors) ADD(", %llu report errors: %s", (unsigned long long)g->errors, strerror(g->last_error));
        ADD(")");
        if (g->count && g->frames) {
            ADD("; busy per frame (%s):", schedstat_failed || !work_wait ? "CPU time" : "running + waiting for a CPU");
            for (int i = 0; i < g->count; ++i)
                ADD("%s %s %.1f", i ? "," : "", g->t[i].name, (double)g->t[i].window_ns / (double)g->frames / 1e6);
            ADD(" ms");
        }
        g->frames = g->reports = g->reported_ns = g->late = g->errors = 0;
        for (int i = 0; i < g->count; ++i) g->t[i].window_ns = 0;
    }
#undef ADD
    LOG_INFO("perf", "%s", line);
}

/* ---- the monitor ---------------------------------------------------------------------------------------------- */

static void init(void);

/* ---- B4S, 2026-12-07: the performance overlay (B4S_HUD=1, "Overlay performa") ------------------------------
 * Filled here once a second, from the numbers this monitor already has plus a few cheap reads (/proc/self/stat,
 * /proc/self/statm, /proc/meminfo, the GPU's and the battery's sysfs files where the app may read them). The
 * presenter's overlay (gpu/shim/bbport_overlay.cpp) copies the two lines when the sequence number moves: no
 * work per frame here, no thread of its own. */
static volatile int hud_on; /* B4S, 2026-12-07: also switched from the in-game menu (b4s_hud_set) */
static int hud_gpu_searched;
static pthread_mutex_t hud_lock = PTHREAD_MUTEX_INITIALIZER;
static char hud_text[256];
static struct B4sHud hud_values; /* the same numbers for the overlay's bar (b4s_hud.h) */
static _Atomic unsigned hud_seq;
static char hud_gpu_busy[96], hud_gpu_clock[96], hud_gpu_kind; /* 'p': a percentage file, 'b': a busy/total pair */

static int read_text(const char *path, char *buf, size_t size) {
    FILE *f = fopen(path, "re");
    if (!f) return -1;
    const size_t got = fread(buf, 1, size - 1, f);
    fclose(f);
    buf[got] = 0;
    return (int)got;
}

static void hud_find_gpu(void) {
    static const char *const busy[] = {
        "/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", "/sys/kernel/gpu/gpu_busy", "/sys/class/misc/mali0/device/utilization",
        "/sys/class/kgsl/kgsl-3d0/gpubusy",
    };
    static const char *const clock[] = {
        "/sys/class/kgsl/kgsl-3d0/clock_mhz", "/sys/kernel/gpu/gpu_clock", "/sys/class/kgsl/kgsl-3d0/gpuclk",
    };
    char buf[64];
    for (size_t i = 0; i < sizeof busy / sizeof *busy; ++i) {
        if (read_text(busy[i], buf, sizeof buf) > 0) {
            snprintf(hud_gpu_busy, sizeof hud_gpu_busy, "%s", busy[i]);
            hud_gpu_kind = strstr(busy[i], "gpubusy") ? 'b' : 'p';
            break;
        }
    }
    for (size_t i = 0; i < sizeof clock / sizeof *clock; ++i) {
        if (read_text(clock[i], buf, sizeof buf) > 0) {
            snprintf(hud_gpu_clock, sizeof hud_gpu_clock, "%s", clock[i]);
            break;
        }
    }
    LOG_INFO("perf", "overlay (B4S_HUD=1): GPU load from %s, GPU clock from %s",
             hud_gpu_busy[0] ? hud_gpu_busy : "nowhere readable", hud_gpu_clock[0] ? hud_gpu_clock : "nowhere readable");
}

/* The process's CPU time (user + system) in clock ticks, or -1. */
static long long hud_cpu_ticks(void) {
    char buf[1024];
    if (read_text("/proc/self/stat", buf, sizeof buf) <= 0) return -1;
    const char *p = strrchr(buf, ')');
    if (!p) return -1;
    ++p;
    for (int field = 0; field < 11; ++field) { /* state ... cmajflt: utime is the 12th field after the name */
        while (*p == ' ') ++p;
        while (*p && *p != ' ') ++p;
    }
    char *end = NULL;
    const long long utime = strtoll(p, &end, 10);
    const long long stime = strtoll(end, NULL, 10);
    return utime + stime;
}

static long hud_meminfo_kb(const char *key) {
    char buf[2048];
    if (read_text("/proc/meminfo", buf, sizeof buf) <= 0) return -1;
    const char *at = strstr(buf, key);
    return at ? strtol(at + strlen(key), NULL, 10) : -1;
}

/* Appends to the overlay's second line. */
static void hud_add(char *line, size_t size, size_t *used, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const int w = vsnprintf(line + *used, size - *used, fmt, args);
    va_end(args);
    if (w > 0 && (size_t)w < size - *used) *used += (size_t)w;
}

/* B4S, 2026-12-09: frame generation's totals (gpu/shim/b4s_framegen.cpp; weak: tools link the monitor alone). */
void b4s_framegen_totals(struct B4sFramegenTotals *out) __attribute__((weak));

static void hud_tick(double fps, double mean_ms, double speed, long big_khz, int have_speed) {
    static long long last_ticks = -1, last_busy, last_total;
    static uint64_t last_ns;
    const uint64_t now = now_ns();
    /* B4S, 2026-12-09: with frame generation presenting, the frames on screen beside the game's ("30/60 FPS"). */
    static struct B4sFramegenTotals fg_last;
    static uint64_t fg_ns;
    struct B4sFramegenTotals fg_now = {0, 0, 0, 0};
    if (b4s_framegen_totals) b4s_framegen_totals(&fg_now);
    struct B4sFramegenReadout fg;
    b4s_fg_readout(&fg_last, &fg_now, fps, fg_ns ? (double)(now - fg_ns) / 1e9 : 0.0, &fg);
    fg_last = fg_now;
    fg_ns = now;
    const long long ticks = hud_cpu_ticks();
    double cpu_pct = -1.0;
    if (ticks >= 0 && last_ticks >= 0 && now > last_ns) {
        const double cores = (double)sysconf(_SC_NPROCESSORS_CONF), hz = (double)sysconf(_SC_CLK_TCK);
        if (cores > 0 && hz > 0) cpu_pct = 100.0 * (double)(ticks - last_ticks) / hz / ((double)(now - last_ns) / 1e9) / cores;
    }
    last_ticks = ticks;
    last_ns = now;
    struct B4sHud v = {(float)fps, (float)mean_ms, have_speed ? (float)speed : -1.0f, (float)cpu_pct,
                       big_khz > 0 ? (float)((double)big_khz / 1e6) : -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, fg};
    char line[192] = "";
    size_t used = 0;
    if (cpu_pct >= 0.0) hud_add(line, sizeof line, &used, "CPU %.0f%%", cpu_pct);
    if (big_khz > 0) hud_add(line, sizeof line, &used, " %.1fGHz", (double)big_khz / 1e6);
    char buf[96];
    if (hud_gpu_busy[0] && read_text(hud_gpu_busy, buf, sizeof buf) > 0) {
        if (hud_gpu_kind == 'b') {
            /* B4S, 2026-12-07: some kgsl kernels restart the pair every devfreq window instead of counting up (a
             * Redmi Note 13 Pro's HUD showed GPU 283%); a total that does not grow over a HUD second marks those,
             * and their own ratio is the load. */
            static int per_window;
            long long b = 0, t = 0;
            if (sscanf(buf, "%lld %lld", &b, &t) == 2) {
                if (last_total && t <= last_total) per_window = 1;
                double pct = -1.0;
                if (per_window) {
                    if (t > 0 && b >= 0 && b <= t) pct = 100.0 * (double)b / (double)t;
                } else if (t > last_total && b >= last_busy) {
                    pct = 100.0 * (double)(b - last_busy) / (double)(t - last_total);
                }
                if (pct >= 0.0) {
                    v.gpu_pct = (float)(pct > 100.0 ? 100.0 : pct);
                    hud_add(line, sizeof line, &used, "  GPU %.0f%%", (double)v.gpu_pct);
                }
                last_busy = b;
                last_total = t;
            }
        } else {
            long p = strtol(buf, NULL, 10);
            v.gpu_pct = (float)(p < 0 ? 0 : p > 100 ? 100 : p);
            hud_add(line, sizeof line, &used, "  GPU %.0f%%", (double)v.gpu_pct);
        }
    }
    if (hud_gpu_clock[0] && read_text(hud_gpu_clock, buf, sizeof buf) > 0) {
        long mhz = strtol(buf, NULL, 10);
        if (mhz > 100000) mhz /= 1000000; /* Hz -> MHz */
        if (mhz > 0) {
            v.gpu_mhz = (float)mhz;
            hud_add(line, sizeof line, &used, " %ldMHz", mhz);
        }
    }
    char statm[128];
    long size = 0, resident = 0;
    if (read_text("/proc/self/statm", statm, sizeof statm) > 0 && sscanf(statm, "%ld %ld", &size, &resident) == 2) {
        v.ram_gb = (float)((double)resident * (double)getpagesize() / 1e9);
        hud_add(line, sizeof line, &used, "  RAM %.1fG", (double)v.ram_gb);
    }
    const long avail = hud_meminfo_kb("MemAvailable:");
    if (avail > 0) {
        v.free_gb = (float)((double)avail / 1e6);
        hud_add(line, sizeof line, &used, " (free %.1fG)", (double)v.free_gb);
    }
    if (read_text("/sys/class/power_supply/battery/temp", buf, sizeof buf) > 0) {
        const long t = strtol(buf, NULL, 10);
        if (t > 0 && t < 1000) {
            v.temp_c = (float)t / 10.0f;
            hud_add(line, sizeof line, &used, "  %ldC", t / 10);
        }
    }
    char text[sizeof hud_text], fps_text[48]; /* 48: with the 192 of `line` within the 256 */
    if (fg.mult) { /* "30/60 FPS  33.3 ms  FG x2" */
        char tag[32];
        const int w = b4s_fg_fps_text(fps_text, sizeof fps_text, &fg);
        b4s_fg_tag_text(tag, sizeof tag, &fg, 0);
        if (w > 0 && (size_t)w < sizeof fps_text)
            snprintf(fps_text + w, sizeof fps_text - (size_t)w, " FPS  %.1f ms  %s", mean_ms, tag);
    } else {
        snprintf(fps_text, sizeof fps_text, "%.0f FPS  %.1f ms", fps, mean_ms);
    }
    if (have_speed) {
        snprintf(text, sizeof text, "%s  speed %.0f%%\n%s", fps_text, speed, line);
    } else {
        snprintf(text, sizeof text, "%s\n%s", fps_text, line);
    }
    pthread_mutex_lock(&hud_lock);
    memcpy(hud_text, text, sizeof hud_text);
    hud_values = v;
    pthread_mutex_unlock(&hud_lock);
    atomic_fetch_add(&hud_seq, 1);
}

/* The overlay bar's numbers while B4S_HUD is on (b4s_hud.h). */
unsigned b4s_hud_values(struct B4sHud *out) {
    if (!hud_on || !out) return 0;
    const unsigned seq = atomic_load(&hud_seq);
    if (!seq) return 0;
    pthread_mutex_lock(&hud_lock);
    *out = hud_values;
    pthread_mutex_unlock(&hud_lock);
    return seq;
}

/* The overlay's two lines while B4S_HUD is on: copies them and returns their sequence number (0: off or none yet). */
unsigned b4s_hud_text(char *out, size_t size) {
    if (!hud_on || !size) return 0;
    const unsigned seq = atomic_load(&hud_seq);
    if (!seq) return 0;
    pthread_mutex_lock(&hud_lock);
    snprintf(out, size, "%s", hud_text);
    pthread_mutex_unlock(&hud_lock);
    return seq;
}

int b4s_hud_enabled(void) {
    pthread_once(&once, init);
    return hud_on;
}

/* B4S, 2026-12-07: the in-game menu's "Performance overlay" switch (gpu/shim/bbport_overlay.cpp); the bar shows from
 * the monitor's next second on. Not saved: the launcher's "Overlay performa" (B4S_HUD) decides at the next start. */
void b4s_hud_set(int on) {
    pthread_once(&once, init);
    hud_on = on != 0;
}

/* B4S, 2026-12-07: B4S_CHEAT_TRACE=1 with a test patches-cheats.bin (make_cheats.py --trace, or a life-write probe
 * file): 32 dword counters on the flags' page from the flags + 0x10, printed every 5 s. */
unsigned char *b4s_cheat_flags(void) __attribute__((weak));

static void cheat_trace(void) {
    static int on = -1;
    if (on < 0) on = env_on("B4S_CHEAT_TRACE", 0);
    unsigned char *flags = on && b4s_cheat_flags ? b4s_cheat_flags() : NULL;
    if (!flags) return;
    uint32_t c[32];
    memcpy(c, flags + 0x10, sizeof c);
    char line[400];
    int n = 0;
    for (int k = 0; k < 32 && n >= 0 && n < (int)sizeof line; ++k) n += snprintf(line + n, sizeof line - (size_t)n, " %u", c[k]);
    LOG_INFO("cheat", "onehit trace (counters 0..31, see make_cheats.py TRACE or the profile's list):%s", line);
}

/* B4S, 2026-12-11 (docs/research/cheat-invincible-2026-12-11.md): "Kebal" kept a human player's life (the caves count
 * each life they keep in the dword at the flags + 0x90, make_cheats.py LIFE_KEPT). Every 5 s, while Kebal is on (or
 * B4S_CHEAT_TRACE=1): one line when the count went up, game.log's proof that a hit came and the life stayed. With
 * B4S_CHEAT_TRACE=1 and a Trigger mode on (BASARA or Drive) a line every 5 s also gives each player slot's life and
 * maximum as the trigger cave saw them in the last battle frame (flags + 0xa0 + 16 slot: +0 maximum, +12 life), so a
 * scripted run can check that the life never drops (env.txt B4S_CHEATS=invincible,drive_trigger and B4S_CHEAT_TRACE=1;
 * the control run without invincible). */
static void cheat_kebal(void) {
    static uint32_t last;
    static int trace = -1;
    if (trace < 0) trace = env_on("B4S_CHEAT_TRACE", 0);
    unsigned char *flags = b4s_cheat_flags ? b4s_cheat_flags() : NULL;
    if (!flags) return;
    const uint32_t kept = __atomic_load_n((uint32_t *)(flags + 0x90), __ATOMIC_RELAXED), hits = kept - last;
    last = kept;
    const int on = __atomic_load_n(&flags[3], __ATOMIC_RELAXED) != 0;
    if (!on && !trace) return;
    char lives[96] = "";
    const unsigned char basara = __atomic_load_n(&flags[1], __ATOMIC_RELAXED), drive = __atomic_load_n(&flags[2], __ATOMIC_RELAXED);
    if (trace && (basara == 2 || drive == 2)) {
        int n = 0;
        for (int slot = 0; slot < 2 && n >= 0 && n < (int)sizeof lives; ++slot) {
            int32_t top, life;
            memcpy(&top, flags + 0xa0 + 16 * slot, sizeof top);
            memcpy(&life, flags + 0xa0 + 16 * slot + 12, sizeof life);
            if (top > 0) n += snprintf(lives + n, sizeof lives - (size_t)n, "; slot %d life %d of %d", slot, life, top);
        }
    }
    if (hits || lives[0])
        LOG_INFO("cheat", "Kebal %s: %u hits on the players left their life as it was in the last 5 s (%u since the start)%s",
                 on ? "on" : "off", hits, kept, lives);
}

/* B4S, 2026-12-08 (docs/research/a6xx-13min-2026-12-08.md): the a6xx watch. The realme RMX3363 (Adreno 642L) lost the
 * Vulkan device after ~13 minutes; every loss with the bundled Turnip (v4.6 and v4.8, 8 of 8) came while Android
 * reported thermal status 3 (severe), none in ~33 minutes at status 0. On an Adreno 6xx (KGSL chip id 0x06xxxxxx;
 * B4S_A6XX_WATCH=1 on any phone, =0 never), every B4S_A6XX_WATCH_S seconds (default 60) four lines: the wall clock,
 * the thermal status and headroom, the GPU's load (kgsl gpubusy: the window's mean and its busiest second) and the
 * frame cap; KGSL's census of this process's GPU allocations (the highest address, the command streams, anything
 * across a 4 GiB line, where the firmware's IB rollover bug lives); the renderer's timelines; its pools. A change of
 * the thermal status is logged when it is read (every 5 s). b4s_a6xx_watch_at_loss prints the same at a device loss,
 * on any phone, with the allocations across a 4 GiB line. Costs: one sysfs read a second; the census, a few
 * thousand ioctls a minute (a few ms on the monitor thread). */
static int watch_on;
static _Atomic int watch_status = -1, watch_busy_last = -1;
static _Atomic float watch_headroom = NAN;
static uint64_t watch_start_ns;

static void watch_clock(char *out, size_t size) {
    const time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(out, size, "%H:%M:%S", &tm);
}

/* The GPU's load over the last second from kgsl's gpubusy pair (busy, total), in %; -1 when unreadable. Some kernels
 * restart the pair every devfreq window instead of counting up (see hud_tick): their own ratio is the load. */
static int watch_gpu_busy(void) {
    static long long last_b, last_t;
    static int per_window, unreadable;
    char buf[64];
    if (unreadable) return -1;
    if (read_text("/sys/class/kgsl/kgsl-3d0/gpubusy", buf, sizeof buf) <= 0) {
        unreadable = 1;
        return -1;
    }
    long long b = 0, t = 0;
    if (sscanf(buf, "%lld %lld", &b, &t) != 2) return -1;
    double pct = -1.0;
    if (last_t && t <= last_t) per_window = 1;
    if (per_window) {
        if (t > 0 && b >= 0 && b <= t) pct = 100.0 * (double)b / (double)t;
    } else if (last_t && t > last_t && b >= last_b) {
        pct = 100.0 * (double)(b - last_b) / (double)(t - last_t);
    }
    last_b = b;
    last_t = t;
    return pct < 0.0 ? -1 : (int)(pct > 100.0 ? 100.0 : pct + 0.5);
}

/* The watch's lines; `busy` the GPU load part, `list_crossing` names the allocations across a 4 GiB line. */
static void watch_print(const char *when, const char *busy, int list_crossing) {
    char clock[16], text[1400];
    watch_clock(clock, sizeof clock);
    const double up_s = watch_start_ns ? (double)(now_ns() - watch_start_ns) / 1e9 : 0.0;
    printf("a6xx watch %s at %s (%.0f s): thermal status %d, headroom %.2f; GPU load %s; frame cap %u\n", when, clock,
           up_s, atomic_load(&watch_status), (double)atomic_load(&watch_headroom), busy,
           bbgpu_frame_cap ? bbgpu_frame_cap() : 0);
    if (b4s_kgsl_census) {
        b4s_kgsl_census(text, sizeof text, list_crossing);
        printf("a6xx watch: %s\n", text);
    }
    if (bbgpu_timeline_line) {
        bbgpu_timeline_line(text, sizeof text);
        printf("a6xx watch: %s\n", text);
    }
    if (bbgpu_pool_line) {
        bbgpu_pool_line(text, sizeof text);
        printf("a6xx watch: %s\n", text);
    }
    fflush(stdout);
}

/* B4S, 2026-12-08: called from the device-lost report (vk_breadcrumbs.cpp), once, on any phone. */
void b4s_a6xx_watch_at_loss(const char *where) {
    char busy[48] = "n/a";
    const int last = atomic_load(&watch_busy_last);
    if (last >= 0) snprintf(busy, sizeof busy, "%d %% in the last second", last);
    char when[160];
    snprintf(when, sizeof when, "at the device loss (%s)", where ? where : "?");
    watch_print(when, busy, 1);
}

/* B4S, 2026-12-09 (custom FPS lock, docs/research/fps-lock-2026-12-09.md): the thermal governor's ladder. Its rungs
 * are the panel's refresh H divided by a whole n, kept when that is a whole fps within 1.5 % (a 121.38 Hz panel counts
 * as 120), the same test the frame cap's pacing uses (gpu/shim/b4s_pacing.cpp WholePeriods): every rung is a whole
 * number of refresh periods, so a lowered cap stays even. 120 Hz: 60, 40, 30, 24, 20; 90 Hz: 45, 30; 60 Hz: 30, 20;
 * 144 Hz: 48, 36, 29, 24. H is the display's own (bbgpu_display_refresh_ns: VK_GOOGLE_display_timing or the
 * Choreographer), else the launcher's B4S_PANEL_HZ (the mode it asked for), else 60. Until 1.1.1 the steps were
 * none/above 30 -> 30 -> B4S_GOV_MIN_FPS (25), and 25 divides neither 60 nor 120 Hz. */
extern uint64_t bbgpu_display_refresh_ns(void) __attribute__((weak)); /* gpu/shim/b4s_pacing.cpp */
static _Atomic unsigned user_cap_request; /* the player's new lock + 1 (0: none pending): the in-game menu */

/* B4S, 2026-12-09: the player changed the lock in the in-game menu (b4s/app_android.c nativeSetFrameCap, which also set
 * the cap itself): the governor steps up to it from now on, and down from it. */
void b4s_perf_set_user_cap(unsigned fps) {
    atomic_store(&user_cap_request, fps + 1);
}

static double gov_refresh_hz(const char **source) {
    const uint64_t ns = bbgpu_display_refresh_ns ? bbgpu_display_refresh_ns() : 0;
    if (ns >= 1000000 && ns <= 100000000) {
        *source = "display";
        return 1e9 / (double)ns;
    }
    const double hint = env_double("B4S_PANEL_HZ", 0.0);
    if (hint >= 20.0 && hint <= 500.0) {
        *source = "launcher's B4S_PANEL_HZ";
        return hint;
    }
    *source = "assumed";
    return 60.0;
}

/* Rung n of the ladder: hz / n as a whole fps, or 0 when it is not one. */
static unsigned gov_rung(double hz, unsigned n) {
    const double r = hz / n;
    const unsigned whole = (unsigned)(r + 0.5);
    return whole && fabs(r - whole) <= 0.015 * whole ? whole : 0;
}

/* One step down from `cap` (0: none, the game's own 60 at most): the highest rung at least 10 % under it (25 -> 20, not
 * 24, at 120 Hz) and at or above `floor`. With no rung there (90 Hz from 30: 22.5 is not whole, 18 is under the floor)
 * the floor itself when it is under the cap, as before (uneven, but the step still cools); else `cap`: no step. */
static unsigned gov_down(double hz, unsigned cap, unsigned floor) {
    const unsigned top = cap ? cap : 61;
    for (unsigned n = 1; n <= 64; ++n) {
        const unsigned r = gov_rung(hz, n);
        if (!r || r * 10 > top * 9) continue;
        if (r >= floor) return r;
        break;
    }
    return floor < top ? floor : cap;
}

/* One step up from `cap`: the lowest rung over it and at least 10 % under the player's lock `user` (0: none), else
 * `user` itself. */
static unsigned gov_up(double hz, unsigned cap, unsigned user) {
    const unsigned top = user ? user : 61;
    unsigned best = user;
    for (unsigned n = 1; n <= 64; ++n) { /* the rungs fall as n grows: the last one kept is the lowest */
        const unsigned r = gov_rung(hz, n);
        if (r > cap && r * 10 <= top * 9) best = r;
    }
    return best;
}

/* "60 > 40 > 30 > 24 > 20" for the log: the player's lock, then every step down to the floor. */
static void gov_ladder(double hz, unsigned user, unsigned floor, char *out, size_t size) {
    size_t used = 0;
    unsigned cap = user;
    out[0] = 0;
    for (int i = 0; i < 12 && used < size; ++i) {
        char rung[16];
        if (cap) snprintf(rung, sizeof rung, "%u", cap);
        else snprintf(rung, sizeof rung, "none");
        const int w = snprintf(out + used, size - used, "%s%s", i ? " > " : "", rung);
        if (w < 0) break;
        used += (size_t)w;
        const unsigned next = gov_down(hz, cap, floor);
        if (next == cap || next == 0) break;
        cap = next;
    }
}

/* B4S, 2026-12-10 (FPSRATA, docs/research/fps-rata-2026-12-10.md): B4S_FPS_AUTO=1, "Otomatis (paling rata)" in the
 * launcher's Batas FPS. Testers found a 24 lock on a 120 Hz panel smoother than a 30 lock on phones that cannot hold 30:
 * at 60 Hz such a 30 alternates 33 and 50 ms frames; 24 at 120 Hz is 5 refreshes every frame. The frame cap moves along a
 * ladder of even rates, from the player's lock (the ceiling: 30 or 60 from the launcher) down to B4S_FPS_AUTO_MIN (20).
 *  - The ladder (auto_build): the panel mode (B4S_PANEL_MODES) with the most rates that last a whole number of its
 *    refresh periods (2 or more; 60 at 60 Hz too) from the floor to the ceiling, the higher top rate and then the lower
 *    refresh on a tie: 120 Hz 60/40/30/24/20, 60 Hz 60/30/20, 90 Hz 45/30. Another mode's rate more than 20 % from every
 *    rate on it joins with that mode (45 at 90 Hz beside 60/30/20 on a 60/90 Hz panel). The launcher asks the surface for
 *    the ladder's mode at the start (FpsLock.autoSurfaceRate, the same rules): a step within it is a cap change alone.
 *  - Measured: battle seconds (300 draws a frame or more, the game's 60 fps mode, the first 5 s of a stretch left out)
 *    at the controller's own cap (not while the thermal governor holds it lower), and each present's interval in 1 ms
 *    bins (b4s_perf_frame). A frame is late at rate r when it lasted over 1/r plus half a refresh period: it showed one
 *    refresh or more longer than r's period.
 *  - Down, at once: 10 battle s that do not hold the rung (over 40 % of the frames late, or the median under it by
 *    max(1.5, r/12): 55 at 60, 27.5 at 30), or a display that does not show it evenly (a skin kept 60 Hz for 24). To the
 *    largest lower rung those 10 s would hold (5 % late or less at its period), else the floor. Also one rung down after
 *    60 battle s with over 8 % late: a steady judder, where a short burst is not one (the host test: with 10 % in 10 s a
 *    40 the X7 Pro holds dropped to 30 for one heavy 10 s with 12 %, and a 30 an Adreno 610 held at median 30 dropped to
 *    20 for a burst with 22 %). The rung left is not tried again for its back-off (3 min, doubled by every failed try,
 *    at most 24 min).
 *  - Up, one rung, only at a loading screen (3 s under 120 draws a frame) and only when all hold: 60 battle s at the rung
 *    with 2 % of the frames late or less; 120 s since the last step; the rung above past its back-off; and, where
 *    measured, the busiest frame thread's CPU time and the GPU's busy time (KGSL, scaled to its top clock) with a 15 %
 *    margin within the rung above's period. A rung tried that way is confirmed by 60 clean battle s; not held before, it
 *    goes back down and its back-off doubles. Never up within a battle, never two steps up in a row without a dwell.
 *  - The thermal governor keeps its say: it steps down from the rung and back up to it at most (monitor_main's `top`); the
 *    controller measures only at its own cap and steps up only from it.
 * Game speed stays 100 % at every rung (the battle's variable time step; B4S_DELTA_LIMIT's 6 frames is 3 at 20 fps). Off
 * with B4S_FPS30 (the game's own 30 fps mode keeps 30) and with frame generation. The in-game menu turns it on or off
 * (b4s_perf_set_fps_auto). Until this date B4S_FPS_AUTO=1 only stepped a 60 lock down to 40/45/30 and back to 60 at every
 * loading screen (fps-auto-2026-12-10.md); this is that controller generalised.
 * B4S, 2026-12-11 (owner; docs/research/fps-rata-2026-12-10.md §14): a panel mode the system did not grant. A POCO X3 NFC
 * (MIUI, modes 30/50/60/90/120) kept 60 Hz although the surface asked for 120: its ladder 30 > 24 > 20 at 120 Hz then
 * tried 24 from 20 (uneven at 60 Hz, back to 20 after 10 battle s, the back-off doubled), and 30 was never tried again
 * because a step up is one rung: 20 for the last ~14 minutes of the session with the big cores free. Now the display's
 * own refresh (VK_GOOGLE_display_timing) is checked at the first measured battle second at least AUTO_GRANT_S after
 * each request (the start's B4S_FRAME_RATE, a step's surface rate): when it is not the mode asked for and a rung of that
 * mode does not last whole periods at the refresh it kept, the mode is refused for the session (auto_refuse), its
 * uneven rungs are left out of every later step (auto_rung_usable: 30 > 20 at 60 Hz there; up from 20 is 30), and a
 * rung in force that the display does not show evenly steps down at once. The 10 s uneven rule refuses the mode too.
 * The step-up line says again why it waits whenever the reason changes. */
extern unsigned long long bbgpu_draws_total(void) __attribute__((weak));    /* gpu/.../videoout/driver.cpp */
extern void bbgpu_set_surface_frame_rate(float fps) __attribute__((weak)); /* gpu/shim/window.cpp */
#define AUTO_WINDOW 10       /* battle seconds the down rule reads */
#define AUTO_LONG 60         /* clean battle seconds before a step up, and to confirm a rung tried */
#define AUTO_DWELL 120       /* seconds since the last step before a step up */
#define AUTO_BACKOFF 180     /* seconds before a rung that was not held is tried again; doubled by every failed try */
#define AUTO_BACKOFF_MAX 1440
#define AUTO_RUNGS 16
#define AUTO_MARGIN 1.15     /* measured work per frame against the rung above's period */
#define AUTO_OFF 1000u       /* auto_request: off */
#define AUTO_GRANT_S 5       /* B4S, 2026-12-11: seconds after a surface request before the display's refresh is checked */
/* A battle second: 300 draws a frame or more in the game's 60 fps mode; a loading screen: 3 s in a row under 120. Tester
 * logs (Frame stats' draws/frame): menus 10-170, loading 40-100, battle 300-800 on Super Ringan (Adreno 610, Mali-G57)
 * and 700-1,800 on Seimbang (Poco X6). The 600 of fps-auto-2026-12-10.md missed most battle seconds on the light
 * presets, the phones Otomatis is for. */
#define AUTO_BATTLE_DRAWS 300.0
#define AUTO_LOADING_DRAWS 120.0

typedef struct {
    unsigned fps;
    double hz;         /* the panel mode it is even on */
    unsigned retry_at; /* monitor tick before which it is not tried again from below */
    unsigned backoff;  /* seconds */
} AutoRung;

static _Atomic unsigned auto_request;         /* the in-game menu: ceiling + 1 (on), AUTO_OFF; 0: none pending */
static _Atomic uint32_t auto_request_surface; /* float bits: the surface rate the menu asked for with it */

static struct {
    int on, mode_count, rungs, at, trial, up_ready;
    double modes[8]; /* ascending */
    double home;     /* the ladder's own panel mode */
    AutoRung rung[AUTO_RUNGS]; /* descending: rung[0] the ceiling's, rung[rungs - 1] the floor's */
    unsigned ceiling, floor, tick, last_step;
    float surface_start; /* what the surface asked for at the start (B4S_FRAME_RATE) or with the menu's switch */
    unsigned battle_run, loading_run, filled, window_cap;
    unsigned long long draws_seen;
    float fps[AUTO_WINDOW];
    uint16_t bins[AUTO_WINDOW][AUTO_BINS];
    /* the long window: battle seconds at the rung in force since the last step or check */
    unsigned long_s, long_gpu_n;
    uint64_t long_frames, long_late, long_cpu_ns, long_cpu_frames;
    double long_gpu;
    /* B4S, 2026-12-11: panel modes the system did not grant this session; the mode last asked for and not yet checked
     * (0: none) and when; why the step up waits, as last logged (0: not said; auto_long_window) */
    double refused[8];
    int refused_n;
    double asked_hz;
    unsigned asked_tick;
    int up_why;
} fps_auto;

static int cmp_float(const void *a, const void *b) {
    const float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

/* Whole refresh periods a frame of `fps` lasts at `hz`, or 0: 1/fps within 1.5 % of n periods, the pacing's own test
 * (gpu/shim/b4s_pacing.cpp WholePeriods; 60 at a 121.38 Hz display is 2, where gov_rung(121.38, 2) rounds to 61). */
static unsigned whole_periods(double hz, unsigned fps) {
    if (!fps) return 0;
    const double q = hz / fps;
    const unsigned n = (unsigned)(q + 0.5);
    return n && fabs(q - n) <= 0.015 * n ? n : 0;
}

/* The rates `hz` divides into whole refresh periods (gov_rung), 2 or more of them or 60 at 60 Hz, from `ceiling` down to
 * `floor`, descending; their count. */
static int auto_rates(double hz, unsigned ceiling, unsigned floor, unsigned *out, int max) {
    int k = 0;
    for (unsigned n = 1; n <= 64 && k < max; ++n) {
        const unsigned r = gov_rung(hz, n);
        if (!r || r > ceiling) continue;
        if (r < floor) break;
        if (n == 1 && r != 60) continue;
        if (k && out[k - 1] == r) continue;
        out[k++] = r;
    }
    return k;
}

/* The ladder for `ceiling` (fps_auto.rung) and its panel mode (fps_auto.home). FpsLock.autoLadder is the same in Java. */
static void auto_build(unsigned ceiling) {
    double now_hz[1];
    const double *modes = fps_auto.modes;
    int count = fps_auto.mode_count;
    if (!count) { /* no B4S_PANEL_MODES (an older APK): the display's refresh now */
        const char *source;
        now_hz[0] = gov_refresh_hz(&source);
        modes = now_hz;
        count = 1;
    }
    unsigned best[AUTO_RUNGS];
    int best_n = 0;
    double home = 0.0;
    for (int i = 0; i < count; ++i) { /* ascending: on a full tie the lower refresh stays */
        unsigned r[AUTO_RUNGS];
        const int n = auto_rates(modes[i], ceiling, fps_auto.floor, r, AUTO_RUNGS);
        if (n > best_n || (n && n == best_n && r[0] > best[0])) {
            memcpy(best, r, sizeof best);
            best_n = n;
            home = modes[i];
        }
    }
    fps_auto.rungs = 0;
    for (int k = 0; k < best_n; ++k) fps_auto.rung[fps_auto.rungs++] = (AutoRung){best[k], home, 0, AUTO_BACKOFF};
    for (int i = 0; i < count; ++i) {
        if (modes[i] == home) continue;
        unsigned r[AUTO_RUNGS];
        const int n = auto_rates(modes[i], ceiling, fps_auto.floor, r, AUTO_RUNGS);
        for (int k = 0; k < n && fps_auto.rungs < AUTO_RUNGS; ++k) {
            int far = 1;
            for (int j = 0; j < fps_auto.rungs && far; ++j) {
                const double hi = r[k] > fps_auto.rung[j].fps ? r[k] : fps_auto.rung[j].fps;
                if (fabs((double)r[k] - fps_auto.rung[j].fps) <= 0.2 * hi) far = 0;
            }
            if (!far) continue;
            int at = fps_auto.rungs++;
            for (; at > 0 && fps_auto.rung[at - 1].fps < r[k]; --at) fps_auto.rung[at] = fps_auto.rung[at - 1];
            fps_auto.rung[at] = (AutoRung){r[k], modes[i], 0, AUTO_BACKOFF};
        }
    }
    fps_auto.home = home;
    fps_auto.ceiling = ceiling;
}

/* "30 > 24 > 20 fps at 120 Hz" (a rung on another mode: "45 (90 Hz)"). */
static void auto_ladder_text(char *out, size_t size) {
    size_t used = 0;
    out[0] = 0;
    for (int i = 0; i < fps_auto.rungs && used < size; ++i) {
        const AutoRung *r = &fps_auto.rung[i];
        const int w = fabs(r->hz - fps_auto.home) < 0.5
                          ? snprintf(out + used, size - used, "%s%u", i ? " > " : "", r->fps)
                          : snprintf(out + used, size - used, "%s%u (%.0f Hz)", i ? " > " : "", r->fps, r->hz);
        if (w < 0) return;
        used += (size_t)w;
    }
    if (used < size) snprintf(out + used, size - used, " fps at %.0f Hz", fps_auto.home);
}

/* B4S, 2026-12-11: a panel mode the system did not grant this session (auto_refuse). */
static int auto_mode_refused(double hz) {
    for (int i = 0; i < fps_auto.refused_n; ++i)
        if (fabs(fps_auto.refused[i] - hz) < 0.5) return 1;
    return 0;
}

/* Rung j can be shown evenly: its mode was not refused, or the display's refresh now (`hz`, read from the display itself
 * when `display`) lasts it whole periods (30 of a refused 120 Hz at 60 Hz). */
static int auto_rung_usable(int j, double hz, int display) {
    const AutoRung *r = &fps_auto.rung[j];
    return !auto_mode_refused(r->hz) || (display && whole_periods(hz, r->fps));
}

/* The next step up from rung `at`: the nearest usable rung above it, -1 none. */
static int auto_rung_above(int at, double hz, int display) {
    for (int j = at - 1; j >= 0; --j)
        if (auto_rung_usable(j, hz, display)) return j;
    return -1;
}

/* The ladder in use: "30 > 20 fps at 60.00 Hz". */
static void auto_usable_text(char *out, size_t size, double hz, int display) {
    size_t used = 0;
    out[0] = 0;
    for (int j = 0; j < fps_auto.rungs && used < size; ++j) {
        if (!auto_rung_usable(j, hz, display)) continue;
        const int w = snprintf(out + used, size - used, "%s%u", used ? " > " : "", fps_auto.rung[j].fps);
        if (w < 0) return;
        used += (size_t)w;
    }
    if (used < size) snprintf(out + used, size - used, " fps at %.2f Hz", hz);
}

/* The surface was asked for panel mode `hz` (the start, auto_step): fps_auto_tick checks what the display runs at the first
 * measured battle second AUTO_GRANT_S or more later. */
static void auto_asked(double hz) {
    fps_auto.asked_hz = hz;
    fps_auto.asked_tick = fps_auto.tick;
}

/* The display kept `hz` where mode `mode` was asked for: when a rung of `mode` does not last whole refresh periods at `hz`,
 * the mode is refused for the session (left out of every later step) and the line says which rungs went and the ladder
 * in use. 1 when the mode is refused (now or before), 0 when nothing is lost (the display is in it, or divides its rungs
 * too: 120 Hz kept where 60 was asked). */
static int auto_refuse(double mode, double hz, const char *how) {
    if (fabs(mode - hz) < 0.5) return 0;
    char left[64] = "";
    size_t used = 0;
    for (int j = 0; j < fps_auto.rungs; ++j) {
        const AutoRung *r = &fps_auto.rung[j];
        if (fabs(r->hz - mode) >= 0.5 || whole_periods(hz, r->fps)) continue;
        const int w = snprintf(left + used, sizeof left - used, "%s%u", used ? ", " : "", r->fps);
        if (w < 0 || (size_t)w >= sizeof left - used) break;
        used += (size_t)w;
    }
    if (!used) return 0;
    if (auto_mode_refused(mode)) return 1;
    if (fps_auto.refused_n < (int)(sizeof fps_auto.refused / sizeof fps_auto.refused[0]))
        fps_auto.refused[fps_auto.refused_n++] = mode;
    char ladder[128];
    auto_usable_text(ladder, sizeof ladder, hz, 1);
    LOG_INFO("perf", "fps auto: %s: the display kept %.2f Hz, not the %.0f Hz asked for (the system did not grant it): %s fps "
             "left out for this session (not whole refresh periods at %.2f Hz); ladder in use %s", how, hz, mode, left, hz,
             ladder);
    return 1;
}

/* Frames in `bins` that showed one refresh or more longer than rate r's period: over 1/r + half a refresh period. */
static uint64_t auto_late(const uint32_t *bins, unsigned r, double refresh_ms) {
    const double limit = 1000.0 / r + refresh_ms / 2.0;
    uint64_t late = 0;
    for (int b = 0; b < AUTO_BINS; ++b)
        if (b + 0.5 > limit) late += bins[b];
    return late;
}

/* The GPU's load over the last second scaled to its top clock, 0..1 (KGSL: gpubusy, gpuclk, max_gpuclk); -1 unknown. A
 * GPU governor lowers the clock while there is room, so the load at the clock in use overstates the work. */
static double auto_gpu_load(void) {
    static long long last_b, last_t, max_hz;
    static int per_window, unreadable;
    char buf[64];
    if (unreadable) return -1.0;
    if (read_text("/sys/class/kgsl/kgsl-3d0/gpubusy", buf, sizeof buf) <= 0) {
        unreadable = 1;
        return -1.0;
    }
    long long b = 0, t = 0;
    if (sscanf(buf, "%lld %lld", &b, &t) != 2) return -1.0;
    double load = -1.0;
    if (last_t && t <= last_t) per_window = 1; /* some kernels restart the pair every devfreq window (watch_gpu_busy) */
    if (per_window) {
        if (t > 0 && b >= 0 && b <= t) load = (double)b / (double)t;
    } else if (last_t && t > last_t && b >= last_b) {
        load = (double)(b - last_b) / (double)(t - last_t);
    }
    last_b = b;
    last_t = t;
    if (load < 0.0) return -1.0;
    if (load > 1.0) load = 1.0;
    if (!max_hz && read_text("/sys/class/kgsl/kgsl-3d0/max_gpuclk", buf, sizeof buf) > 0) max_hz = atoll(buf);
    if (max_hz > 0 && read_text("/sys/class/kgsl/kgsl-3d0/gpuclk", buf, sizeof buf) > 0) {
        const long long hz = atoll(buf);
        if (hz > 0 && hz <= max_hz) load *= (double)hz / (double)max_hz;
    }
    return load;
}

static void auto_reset_windows_long(void) {
    fps_auto.long_s = fps_auto.long_gpu_n = 0;
    fps_auto.long_frames = fps_auto.long_late = fps_auto.long_cpu_ns = fps_auto.long_cpu_frames = 0;
    fps_auto.long_gpu = 0.0;
}

static void auto_reset_windows(void) {
    fps_auto.filled = 0;
    auto_reset_windows_long();
}

/* The cap moves to rung `to`; the surface asks for its mode when the display is not in one that divides it. */
static void auto_step(int to, const char *why) {
    const unsigned from = bbgpu_frame_cap();
    const AutoRung *r = &fps_auto.rung[to];
    const char *source;
    const double hz = gov_refresh_hz(&source);
    char how[160];
    if (whole_periods(hz, r->fps)) {
        snprintf(how, sizeof how, "%u refresh periods at %.2f Hz (%s)", whole_periods(hz, r->fps), hz, source);
    } else if (bbgpu_set_surface_frame_rate) {
        /* The ladder's own mode: what the start asked for. Another: the rate itself where the system's own pick for it
         * (the lowest mode it divides) is that mode, as the launcher asks (FpsLock.surfaceRate): 45 -> 90 Hz. */
        float ask = (float)r->hz;
        if (fabs(r->hz - fps_auto.home) < 0.5 && fps_auto.surface_start > 0.0f) {
            ask = fps_auto.surface_start;
        } else {
            double lowest = 0.0;
            for (int i = 0; i < fps_auto.mode_count && lowest == 0.0; ++i)
                if (whole_periods(fps_auto.modes[i], r->fps)) lowest = fps_auto.modes[i];
            if (fabs(lowest - r->hz) < 0.5) ask = (float)r->fps;
        }
        bbgpu_set_surface_frame_rate(ask);
        auto_asked(r->hz); /* B4S, 2026-12-11: what the display then runs is checked (fps_auto_tick) */
        snprintf(how, sizeof how, "%u refresh periods at %.0f Hz: the surface asks for %.0f (display %.2f Hz now; checked "
                 "after %u s)", whole_periods(r->hz, r->fps), r->hz, (double)ask, hz, AUTO_GRANT_S);
    } else {
        snprintf(how, sizeof how, "not a whole number of refresh periods at %.2f Hz: paced at 1/fps", hz);
    }
    bbgpu_set_frame_cap(r->fps);
    fps_auto.at = to;
    fps_auto.last_step = fps_auto.tick;
    fps_auto.up_ready = fps_auto.up_why = 0;
    auto_reset_windows();
    LOG_INFO("perf", "fps auto: %s: frame cap %u -> %u fps, %s", why, from, r->fps, how);
}

/* The controller starts on the ladder of `ceiling` (the player's lock; 0: none, the game's 60), at its top. */
static void fps_auto_start(unsigned ceiling, float surface, const char *why) {
    if (!ceiling || ceiling > 60) ceiling = 60;
    if (surface > 0.0f) fps_auto.surface_start = surface;
    auto_build(ceiling);
    char modes[64] = "the display's refresh now (no B4S_PANEL_MODES)";
    if (fps_auto.mode_count) {
        size_t used = 0;
        for (int i = 0; i < fps_auto.mode_count && used < sizeof modes; ++i) {
            const int w = snprintf(modes + used, sizeof modes - used, "%s%.0f", i ? "/" : "", fps_auto.modes[i]);
            if (w < 0) break;
            used += (size_t)w;
        }
        if (used < sizeof modes) snprintf(modes + used, sizeof modes - used, " Hz");
    }
    if (!fps_auto.rungs) {
        fps_auto.on = 0;
        auto_counting = 0;
        LOG_INFO("perf", "fps auto: off (%s): no even rate from %u down to %u fps on panel modes %s", why, ceiling,
                 fps_auto.floor, modes);
        return;
    }
    fps_auto.on = 1;
    fps_auto.at = 0;
    fps_auto.trial = -1;
    fps_auto.up_ready = fps_auto.up_why = 0;
    fps_auto.battle_run = fps_auto.loading_run = 0;
    fps_auto.last_step = fps_auto.tick;
    fps_auto.asked_hz = 0.0;
    /* B4S, 2026-12-11: the surface was asked for the ladder's mode with this start (the menu's switch here, the launcher's
     * B4S_FRAME_RATE in fps_auto_init): checked as a step's request is. A mode refused before stays refused. */
    if (surface > 0.0f) auto_asked(fps_auto.home);
    auto_reset_windows();
    auto_counting = 1;
    char ladder[128];
    auto_ladder_text(ladder, sizeof ladder);
    LOG_INFO("perf", "fps auto: on (%s), \"Otomatis\": ladder %s (panel modes %s; floor %u, B4S_FPS_AUTO_MIN); down when "
             "10 battle s do not hold a rate (over 40 %% of frames late or the median under it) or 60 s have over 8 %% late, up "
             "one rate only at a "
             "loading screen after %u clean battle s and %u s since the last step, a rate not held tried again after %u s "
             "(doubled by each failed try)", why, ladder, modes, fps_auto.floor, AUTO_LONG, AUTO_DWELL, AUTO_BACKOFF);
    const unsigned cap = bbgpu_frame_cap();
    if (cap != fps_auto.rung[0].fps) {
        bbgpu_set_frame_cap(fps_auto.rung[0].fps);
        LOG_INFO("perf", "fps auto: frame cap %u -> %u fps, the ladder's top under the lock %u", cap, fps_auto.rung[0].fps,
                 ceiling);
    }
}

static void fps_auto_init(unsigned user_cap) {
    const char *rate = getenv("B4S_FRAME_RATE");
    fps_auto.surface_start = rate && atof(rate) > 0.0 && atof(rate) <= 240.0 ? (float)atof(rate) : 0.0f;
    for (const char *p = getenv("B4S_PANEL_MODES"); p && *p && fps_auto.mode_count < 8;) {
        const double hz = atof(p);
        if (hz >= 20.0 && hz <= 500.0) fps_auto.modes[fps_auto.mode_count++] = hz;
        p = strchr(p, ',');
        if (p) ++p;
    }
    for (int i = 1; i < fps_auto.mode_count; ++i) /* ascending, whatever order the launcher gave */
        for (int j = i; j > 0 && fps_auto.modes[j] < fps_auto.modes[j - 1]; --j) {
            const double t = fps_auto.modes[j];
            fps_auto.modes[j] = fps_auto.modes[j - 1];
            fps_auto.modes[j - 1] = t;
        }
    const unsigned floor = (unsigned)env_double("B4S_FPS_AUTO_MIN", 20);
    fps_auto.floor = floor < 15 ? 15 : floor > 60 ? 60 : floor;
    const char *env = getenv("B4S_FPS_AUTO");
    if (!env) return; /* default off: no line */
    if (!env_on("B4S_FPS_AUTO", 0)) {
        LOG_INFO("perf", "fps auto: off (B4S_FPS_AUTO=%s)", env);
    } else if (!bbgpu_frame_cap || !bbgpu_set_frame_cap || !bbgpu_draws_total) {
        LOG_INFO("perf", "fps auto: off (B4S_FPS_AUTO=1; no renderer)");
    } else if (env_on("B4S_FRAMEGEN", 0)) {
        LOG_INFO("perf", "fps auto: off (B4S_FPS_AUTO=1; not with frame generation)");
    } else if (env_on("B4S_FPS30", 0)) {
        LOG_INFO("perf", "fps auto: off (B4S_FPS_AUTO=1; the game's own 30 fps mode, B4S_FPS30, keeps 30 fps)");
    } else {
        fps_auto_start(user_cap, 0.0f, "B4S_FPS_AUTO=1");
        /* B4S, 2026-12-11: the launcher asked the surface for the ladder's mode (FpsLock.autoSurfaceRate) */
        if (fps_auto.on && fps_auto.surface_start > 0.0f) auto_asked(fps_auto.home);
    }
}

/* B4S, 2026-12-10: the in-game menu's Batas FPS (b4s/app_android.c nativeSetFpsAuto): "Otomatis" up to `ceiling`, the
 * surface asked for `surface` (> 0) with it; 0: off, a fixed lock (nativeSetFrameCap sets it). Taken by the monitor. */
void b4s_perf_set_fps_auto(unsigned ceiling, float surface) {
    uint32_t bits;
    memcpy(&bits, &surface, sizeof bits);
    atomic_store(&auto_request_surface, bits);
    atomic_store(&auto_request, ceiling ? ceiling + 1 : AUTO_OFF);
}

/* A loading screen (3 s in a row under 120 draws a frame): the step up the battle earned, if any. */
static void auto_loading_screen(void) {
    if (!fps_auto.up_ready || fps_auto.at <= 0 || bbgpu_frame_cap() != fps_auto.rung[fps_auto.at].fps) return;
    /* B4S, 2026-12-11: the nearest rung the display can show evenly (over the rungs of a mode it was not granted) */
    const char *source;
    const double hz = gov_refresh_hz(&source);
    const int to = auto_rung_above(fps_auto.at, hz, !strcmp(source, "display"));
    if (to < 0) return;
    char why[224], skipped[64] = "";
    if (to < fps_auto.at - 1)
        snprintf(skipped, sizeof skipped, " (over %u fps: %.0f Hz not granted)", fps_auto.rung[fps_auto.at - 1].fps,
                 fps_auto.rung[fps_auto.at - 1].hz);
    snprintf(why, sizeof why, "loading screen (3 s under 120 draws a frame): a try of %u fps%s, kept after %u clean battle s",
             fps_auto.rung[to].fps, skipped, AUTO_LONG);
    auto_step(to, why);
    fps_auto.trial = to;
}

/* Every AUTO_LONG battle seconds at the rung: a step up earned for the next loading screen, or why not (once a rung). */
static void auto_long_window(void) {
    const unsigned mine = fps_auto.rung[fps_auto.at].fps;
    const double late_pct = fps_auto.long_frames ? 100.0 * (double)fps_auto.long_late / (double)fps_auto.long_frames : 0.0;
    const int clean = fps_auto.long_frames && fps_auto.long_late * 50 <= fps_auto.long_frames; /* 2 % */
    if (clean && fps_auto.trial == fps_auto.at) {
        fps_auto.trial = -1;
        fps_auto.rung[fps_auto.at].backoff = AUTO_BACKOFF;
        LOG_INFO("perf", "fps auto: %u fps held for %u battle s (%.1f %% of frames late): kept", mine, AUTO_LONG, late_pct);
    }
    const char *source;
    const double hz = gov_refresh_hz(&source);
    const int display = !strcmp(source, "display");
    if (fps_auto.long_late * 100 > fps_auto.long_frames * 8) { /* a steady judder: one rung down */
        int to = -1;
        for (int j = fps_auto.at + 1; j < fps_auto.rungs && to < 0; ++j)
            if ((!display || whole_periods(hz, fps_auto.rung[j].fps)) && auto_rung_usable(j, hz, display)) to = j;
        if (to < 0) return; /* the floor */
        AutoRung *left = &fps_auto.rung[fps_auto.at];
        const int failed_try = fps_auto.trial == fps_auto.at;
        if (failed_try) left->backoff = left->backoff * 2 > AUTO_BACKOFF_MAX ? AUTO_BACKOFF_MAX : left->backoff * 2;
        left->retry_at = fps_auto.tick + left->backoff;
        fps_auto.trial = -1;
        char why[160];
        snprintf(why, sizeof why, "%u battle s at %u fps with %.1f %% of frames late (over 8 %%)%s; %u fps tried again after "
                 "%u s", AUTO_LONG, mine, late_pct, failed_try ? ", the try failed" : "", mine, left->backoff);
        auto_step(to, why);
        return;
    }
    if (!clean || fps_auto.at == 0 || fps_auto.up_ready) return;
    /* B4S, 2026-12-11: the next step up is the nearest rung the display can show evenly: over the rungs of a mode the
     * system did not grant (20 -> 30 where 120 Hz was refused, not 20 -> 24 again and again). Why it waits is logged
     * whenever the reason changes (dwell, back-off, CPU, GPU, nothing above). */
    const int up = auto_rung_above(fps_auto.at, hz, display);
    const AutoRung *above = &fps_auto.rung[up >= 0 ? up : fps_auto.at - 1];
    const double period = 1000.0 / above->fps;
    const double cpu = fps_auto.long_cpu_frames ? (double)fps_auto.long_cpu_ns / (double)fps_auto.long_cpu_frames / 1e6 : -1.0;
    const double gpu = fps_auto.long_gpu_n ? fps_auto.long_gpu / fps_auto.long_gpu_n * 1000.0 / mine : -1.0;
    char c[24] = "n/a", g[24] = "n/a", work[80], wait[128] = "", skipped[64] = "";
    if (cpu >= 0.0) snprintf(c, sizeof c, "%.1f ms", cpu);
    if (gpu >= 0.0) snprintf(g, sizeof g, "%.1f ms", gpu);
    snprintf(work, sizeof work, "CPU %s, GPU %s a frame", c, g);
    if (up >= 0 && up < fps_auto.at - 1)
        snprintf(skipped, sizeof skipped, " (over %u fps: %.0f Hz not granted)", fps_auto.rung[fps_auto.at - 1].fps,
                 fps_auto.rung[fps_auto.at - 1].hz);
    int why = 0;
    if (up < 0) {
        why = 5;
        snprintf(wait, sizeof wait, "no rate above it the display shows evenly at %.2f Hz (%.0f Hz not granted)", hz,
                 fps_auto.rung[fps_auto.at - 1].hz);
    } else if (fps_auto.tick - fps_auto.last_step < AUTO_DWELL) {
        why = 1;
        snprintf(wait, sizeof wait, "%u s since the last step (%u needed)", fps_auto.tick - fps_auto.last_step, AUTO_DWELL);
    } else if (fps_auto.tick < above->retry_at) {
        why = 2;
        snprintf(wait, sizeof wait, "%u fps was not held %u s ago (tried again after %u s)", above->fps,
                 fps_auto.tick - (above->retry_at - above->backoff), above->backoff);
    } else if (cpu >= 0.0 && cpu * AUTO_MARGIN > period) {
        why = 3;
        snprintf(wait, sizeof wait, "the CPU's %.1f ms + 15 %% is over %u fps's %.1f ms", cpu, above->fps, period);
    } else if (gpu >= 0.0 && gpu * AUTO_MARGIN > period) {
        why = 4;
        snprintf(wait, sizeof wait, "the GPU's %.1f ms + 15 %% is over %u fps's %.1f ms", gpu, above->fps, period);
    }
    if (why) {
        if (fps_auto.up_why != why)
            LOG_INFO("perf", "fps auto: %u fps held for %u battle s (%.1f %% late; %s); %u fps%s not tried yet: %s", mine,
                     AUTO_LONG, late_pct, work, above->fps, skipped, wait);
        fps_auto.up_why = why;
        return;
    }
    fps_auto.up_ready = 1;
    fps_auto.up_why = 0;
    LOG_INFO("perf", "fps auto: %u fps held for %u battle s (%.1f %% late; %s): %u fps%s is tried at the next loading screen",
             mine, AUTO_LONG, late_pct, work, above->fps, skipped);
}

/* One monitor second: `n` frames presented, `mode60` the game's 60 fps mode (or no game clock), `gpu` auto_gpu_load. */
static void fps_auto_tick(unsigned tick, uint64_t n, int mode60, double gpu) {
    fps_auto.tick = tick;
    uint32_t sec[AUTO_BINS];
    for (int b = 0; b < AUTO_BINS; ++b) sec[b] = atomic_exchange_explicit(&auto_bins[b], 0, memory_order_relaxed);
    const uint64_t cpu_ns = atomic_exchange(&auto_cpu_ns, 0), cpu_frames = atomic_exchange(&auto_cpu_frames, 0);
    if (!fps_auto.on) return;
    const unsigned long long draws = bbgpu_draws_total();
    const double per_frame = n ? (double)(draws - fps_auto.draws_seen) / (double)n : 0.0;
    fps_auto.draws_seen = draws;
    if (n && per_frame < AUTO_LOADING_DRAWS) {
        if (++fps_auto.loading_run == 3) auto_loading_screen();
    } else if (n) {
        fps_auto.loading_run = 0;
    }
    if (!n || per_frame < AUTO_BATTLE_DRAWS || !mode60) { /* not battle: a pause, a menu, loading, the 29.97 fps scenes */
        fps_auto.battle_run = fps_auto.filled = 0;
        return;
    }
    /* The rung measured: the controller's own, or one under it on its ladder where the thermal governor holds the cap
     * (120 Hz: the governor's 24 under a rung of 30); not held either, the controller steps under it. The long window
     * (the step up) runs at its own rung only. Not measured: the first 5 s of a battle stretch, a cap off the ladder. */
    const unsigned cap = bbgpu_frame_cap();
    int cur = -1;
    for (int j = fps_auto.at; j < fps_auto.rungs && cur < 0; ++j)
        if (fps_auto.rung[j].fps == cap) cur = j;
    if (cap != fps_auto.window_cap) fps_auto.filled = 0;
    fps_auto.window_cap = cap;
    if (++fps_auto.battle_run <= 5 || cur < 0) {
        if (fps_auto.battle_run > 5) auto_reset_windows();
        fps_auto.filled = 0;
        return;
    }
    if (cur != fps_auto.at) auto_reset_windows_long();
    const unsigned mine = fps_auto.rung[cur].fps;
    const char *source;
    const double hz = gov_refresh_hz(&source);
    const double refresh_ms = 1000.0 / hz;
    /* B4S, 2026-12-11: the mode last asked for, checked at the first measured battle second AUTO_GRANT_S or more after
     * the request, on the display's own refresh. Refused, with the rung in force uneven at the refresh kept: down at once
     * to the nearest rung it shows evenly (the 10 s window below would take 10 battle s of judder for it). */
    if (fps_auto.asked_hz > 0.0 && tick - fps_auto.asked_tick >= AUTO_GRANT_S && !strcmp(source, "display")) {
        const double asked = fps_auto.asked_hz;
        char how[96];
        snprintf(how, sizeof how, "%u s after the surface asked for %.0f Hz", tick - fps_auto.asked_tick, asked);
        fps_auto.asked_hz = 0.0;
        if (auto_refuse(asked, hz, how) && !whole_periods(hz, mine)) {
            int to = -1;
            for (int j = cur + 1; j < fps_auto.rungs && to < 0; ++j)
                if (whole_periods(hz, fps_auto.rung[j].fps)) to = j;
            if (to >= 0) {
                AutoRung *left = &fps_auto.rung[cur];
                const int failed_try = fps_auto.trial == cur;
                left->retry_at = tick + left->backoff;
                fps_auto.trial = -1;
                char why[160];
                snprintf(why, sizeof why, "%u fps is not even at the %.2f Hz the display kept%s", mine, hz,
                         failed_try ? "; the try failed" : "");
                auto_step(to, why);
                return;
            }
        }
    }
    const int slot = (int)(fps_auto.filled++ % AUTO_WINDOW);
    fps_auto.fps[slot] = (float)n;
    for (int b = 0; b < AUTO_BINS; ++b) fps_auto.bins[slot][b] = (uint16_t)(sec[b] > 65535 ? 65535 : sec[b]);
    ++fps_auto.long_s;
    fps_auto.long_frames += n;
    fps_auto.long_late += auto_late(sec, mine, refresh_ms);
    fps_auto.long_cpu_ns += cpu_ns;
    fps_auto.long_cpu_frames += cpu_frames;
    if (gpu >= 0.0) {
        fps_auto.long_gpu += gpu;
        ++fps_auto.long_gpu_n;
    }
    if (fps_auto.filled >= AUTO_WINDOW) {
        uint32_t sum[AUTO_BINS] = {0};
        uint64_t frames = 0;
        for (int s = 0; s < AUTO_WINDOW; ++s)
            for (int b = 0; b < AUTO_BINS; ++b) sum[b] += fps_auto.bins[s][b];
        for (int b = 0; b < AUTO_BINS; ++b) frames += sum[b];
        float sorted[AUTO_WINDOW];
        memcpy(sorted, fps_auto.fps, sizeof sorted);
        qsort(sorted, AUTO_WINDOW, sizeof sorted[0], cmp_float);
        const double median = (sorted[AUTO_WINDOW / 2 - 1] + sorted[AUTO_WINDOW / 2]) / 2.0, p10 = sorted[AUTO_WINDOW / 10];
        const double slack = mine / 12.0 > 1.5 ? mine / 12.0 : 1.5;
        const uint64_t late = auto_late(sum, mine, refresh_ms);
        /* A rung the display does not show evenly, once it reports its refresh: a skin can keep 60 Hz for 24. */
        const int display = !strcmp(source, "display");
        const int uneven = display && !whole_periods(hz, mine);
        if (frames && (late * 5 > frames * 2 || median < mine - slack || uneven)) {
            /* B4S, 2026-12-11: the display kept a mode the rung's does not divide: that mode is refused for the session */
            if (uneven) auto_refuse(fps_auto.rung[cur].hz, hz, "10 battle s at a rung the display does not show evenly");
            int to = -1, last_even = -1;
            for (int j = cur + 1; j < fps_auto.rungs; ++j) {
                const AutoRung *r = &fps_auto.rung[j];
                if (uneven && !whole_periods(hz, r->fps)) continue; /* only what the display shows evenly */
                if (!auto_rung_usable(j, hz, display)) continue;   /* B4S, 2026-12-11: nor a refused mode's rung */
                last_even = j;
                const double ms = 1000.0 / (display && whole_periods(hz, r->fps) ? hz : r->hz);
                if (to < 0 && auto_late(sum, r->fps, ms) * 20 <= frames) to = j;
            }
            if (to < 0) to = last_even;
            if (to < 0 || to == cur) return; /* the floor: under it is the thermal governor's */
            AutoRung *left = &fps_auto.rung[cur];
            const int failed_try = fps_auto.trial == cur;
            if (failed_try) left->backoff = left->backoff * 2 > AUTO_BACKOFF_MAX ? AUTO_BACKOFF_MAX : left->backoff * 2;
            left->retry_at = tick + left->backoff;
            fps_auto.trial = -1;
            char why[224];
            if (uneven)
                snprintf(why, sizeof why, "%u fps is not even on the display at %.2f Hz (it kept a mode %u does not "
                         "divide)%s", mine, hz, mine, failed_try ? "; the try failed" : "");
            else
                snprintf(why, sizeof why, "battle at %u fps%s not held over 10 s: median %.1f, p10 %.1f fps, %.0f %% of "
                         "frames late (one refresh or more over its period)%s; %u fps tried again after %u s", mine,
                         cur != fps_auto.at ? " (the thermal governor's)" : "", median, p10,
                         100.0 * (double)late / (double)frames, failed_try ? ", the try failed" : "", mine, left->backoff);
            auto_step(to, why);
            return;
        }
    }
    if (cur == fps_auto.at && fps_auto.long_s >= AUTO_LONG) {
        auto_long_window();
        auto_reset_windows_long();
    }
}

/* B4S, 2026-12-10 (FPSRATA2, docs/research/fps-rata-2026-12-10.md §13): the thermal governor's second, apart from
 * monitor_main so the host test (tools/bench/fps_rata_sim.c) runs it on a log's readings.
 * The Poco X3 NFC (MIUI, headroom NaN) stepped 30 -> 20 -> 30 about every 70 s (13 times in 8 minutes): its big cores'
 * clock limit dips to 1.2-1.6 GHz for 2-6 s shortly after each step back up, and one reading at or under
 * B4S_GOV_CAP_HOT_MHZ in a 10 s window counted as hot; 30 s of free windows stepped up again. Testers felt the 20 as an
 * "automatic 20 lock". With B4S_GOV_STEADY (default 1):
 *  - Hot from the clock limit needs a sustained signal: a 10 s window is hot when the limit was at or under the mark
 *    for at least half of its readable seconds, and the cap steps down when 2 of the last 3 windows were hot.
 *  - A step down within GOV_FLAP_S (180 s) of the last step up doubles the cool period that steps up again (30 s, 60,
 *    120, 240 s at most), for the forecast and the clock limit alike; 10 minutes at the top (no step) bring it back
 *    to 1x. The forecast's hot side (a 10 s forecast at B4S_GOV_HOT, thermal status 3 on an Adreno 6xx) is as before.
 * B4S_GOV_STEADY=0: the 1.1.1 rules (one reading, a fixed cool period), for an A/B. The rungs are unchanged: whole refresh
 * periods of the display's refresh (gov_down / gov_up), so with Otomatis at 120 Hz the first step from 30 is 24. */
#define GOV_FLAP_S 180
#define GOV_BACKOFF_MAX 8
#define GOV_CALM_S 600

typedef struct {
    int a6xx, steady;
    double hot, cool;            /* the forecast's marks */
    unsigned cool_s, min_fps;
    long cap_hot, cap_cool;      /* the clock limit's marks, kHz */
    unsigned cool_reads, last_change, cool_since, last_up, backoff;
    unsigned win_s, win_hot_s;   /* the clock window (10 s): readable seconds, seconds at or under cap_hot */
    long win_min_khz;
    unsigned hot_hist;           /* the last clock windows' hot flags, bit 0 the newest */
    double ladder_hz;
    unsigned ladder_user;
} Governor;

static Governor gov;

static void gov_init(int a6xx, double hot, double cool, unsigned cool_s, unsigned min_fps, long cap_hot, long cap_cool) {
    memset(&gov, 0, sizeof gov);
    gov.a6xx = a6xx;
    gov.steady = env_on("B4S_GOV_STEADY", 1);
    gov.hot = hot;
    gov.cool = cool;
    gov.cool_s = cool_s;
    gov.min_fps = min_fps;
    gov.cap_hot = cap_hot;
    gov.cap_cool = cap_cool;
    gov.backoff = 1;
}

/* The player's lock changed (the in-game menu): cooling starts over. */
static void gov_lock_changed(void) {
    gov.cool_since = 0;
    gov.cool_reads = 0;
}

static unsigned gov_popcount3(unsigned bits) {
    return (bits & 1) + ((bits >> 1) & 1) + ((bits >> 2) & 1);
}

/* A step down: a flap when it comes within GOV_FLAP_S of the last step up (the cool period doubles). */
static void gov_step_down(unsigned tick, unsigned cap, unsigned down, const char *why) {
    bbgpu_set_frame_cap(down);
    char flap[128] = "";
    if (gov.steady && gov.last_up && tick - gov.last_up <= GOV_FLAP_S && gov.backoff < GOV_BACKOFF_MAX) {
        gov.backoff *= 2;
        snprintf(flap, sizeof flap, "; %u s after the last step up: the cool period doubles to %u s", tick - gov.last_up,
                 gov.cool_s * gov.backoff);
    }
    gov.last_change = tick;
    gov.cool_since = 0;
    gov.cool_reads = 0;
    LOG_INFO("perf", "governor: %s, frame cap %u -> %u fps%s", why, cap, down, flap);
}

static void gov_step_up(unsigned tick, unsigned cap, unsigned up, const char *why) {
    bbgpu_set_frame_cap(up);
    gov.last_change = tick;
    gov.last_up = tick;
    gov.cool_since = tick;
    gov.cool_reads = 0;
    LOG_INFO("perf", "governor: %s, frame cap %u -> %u fps", why, cap, up);
}

/* One monitor second. `top`: the player's lock, or Otomatis's rate; `headroom`: the last 10 s forecast (NaN: none),
 * `fresh` when read this second; `status`: the thermal status (-1 unknown); `limit_khz`: the big cores' clock limit
 * (-1 unreadable). */
static void gov_tick(unsigned tick, unsigned top, double headroom, int fresh, int status, long limit_khz) {
    if (limit_khz > 0) {
        ++gov.win_s;
        if (limit_khz <= gov.cap_hot) ++gov.win_hot_s;
        if (!gov.win_min_khz || limit_khz < gov.win_min_khz) gov.win_min_khz = limit_khz;
    }
    const unsigned cap = bbgpu_frame_cap();
    /* One rung of the ladder down or up (gov_down, gov_up: whole refresh periods, never above the lock).
     * B4S, 2026-12-10: nor above B4S_FPS_AUTO's step while it is in force. */
    const char *hz_source = "assumed";
    const double hz = gov_refresh_hz(&hz_source);
    const unsigned down = gov_down(hz, cap, gov.min_fps);
    const unsigned up = cap == top ? cap : gov_up(hz, cap, top);
    if ((down != cap || up != cap) && (fabs(hz - gov.ladder_hz) > 0.5 || gov.ladder_user != top)) {
        char ladder[96];
        gov_ladder(hz, top, gov.min_fps, ladder, sizeof ladder);
        gov.ladder_hz = hz;
        gov.ladder_user = top;
        LOG_INFO("perf", "governor: panel %.2f Hz (%s): steps %s fps (B4S_GOV_MIN_FPS floor %u)", hz, hz_source, ladder,
                 gov.min_fps);
    }
    /* Calm: 10 minutes at the top with no step bring the cool period back to 1x. */
    if (gov.backoff > 1 && cap == top && tick - gov.last_change >= GOV_CALM_S) {
        gov.backoff = 1;
        LOG_INFO("perf", "governor: %u s at %u fps without a step: the cool period is %u s again", GOV_CALM_S, cap,
                 gov.cool_s);
    }
    const unsigned cool_need = gov.cool_s * (gov.steady ? gov.backoff : 1);
    /* B4S, 2026-12-08: on an Adreno 6xx, thermal status 3 (severe) or above is hot whatever the forecast, and a status
     * of 2 or above is never cool. */
    const int severe = gov.a6xx && status >= 3, warm = gov.a6xx && status >= 2;
    if (!isnan(headroom) && fresh) {
        /* The forecast: down when hot (at most once in 10 s, so a step shows before the next), up after the cool
         * period of cool readings. */
        if (headroom >= gov.hot || severe) {
            gov.cool_since = 0;
            if (down != cap && (!gov.last_change || tick - gov.last_change >= 10)) {
                char why[96];
                snprintf(why, sizeof why, "headroom forecast %.2f (hot from %.2f), thermal status %d", headroom, gov.hot,
                         status);
                gov_step_down(tick, cap, down, why);
            }
        } else if (headroom <= gov.cool && !warm) {
            if (!gov.cool_since) gov.cool_since = tick;
            if (up != cap && tick - gov.cool_since >= cool_need && tick - gov.last_change >= cool_need) {
                char why[96];
                snprintf(why, sizeof why, "headroom forecast %.2f <= %.2f for %u s", headroom, gov.cool, cool_need);
                gov_step_up(tick, cap, up, why);
            }
        } else {
            gov.cool_since = 0;
        }
    } else if (isnan(headroom) && tick % 10 == 0) {
        /* The clock limit (B4S, 2026-12-01: HyperOS, MIUI). Steady: hot when the limit sat at or under the mark for
         * half the window or more, in 2 of the last 3 windows; before, one reading. Cool: every reading at or over
         * the cool mark, for the cool period's windows in a row. */
        const int window_hot = gov.steady ? gov.win_s && gov.win_hot_s * 2 >= gov.win_s
                                          : gov.win_min_khz > 0 && gov.win_min_khz <= gov.cap_hot;
        gov.hot_hist = ((gov.hot_hist << 1) | (window_hot ? 1u : 0u)) & 7u;
        const int is_hot = gov.steady ? window_hot && gov_popcount3(gov.hot_hist) >= 2 : window_hot;
        const int is_cool = gov.win_min_khz >= gov.cap_cool;
        const unsigned windows = (cool_need + 9) / 10;
        if (is_hot) {
            gov.cool_reads = 0;
            if (down != cap) {
                char why[128];
                if (gov.steady)
                    snprintf(why, sizeof why, "big cores capped (limit at or under %ld MHz for %u of %u s, 2 of the last 3 "
                             "windows of 10 s)", gov.cap_hot / 1000, gov.win_hot_s, gov.win_s);
                else
                    snprintf(why, sizeof why, "big cores capped");
                gov_step_down(tick, cap, down, why);
            }
        } else if (is_cool && up != cap && ++gov.cool_reads >= (windows ? windows : 1)) {
            char why[96];
            snprintf(why, sizeof why, "big cores free for %u s", (windows ? windows : 1) * 10);
            gov_step_up(tick, cap, up, why);
        } else if (!is_cool) {
            gov.cool_reads = 0;
        }
    }
    if (tick % 10 == 0) {
        gov.win_s = gov.win_hot_s = 0;
        gov.win_min_khz = 0;
    }
}

static void *monitor_main(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "b4s:perf");
    const int cpu = big_cpu();
    char max_path[96] = "", cur_path[96] = "";
    if (cpu >= 0) {
        snprintf(max_path, sizeof max_path, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", cpu);
        snprintf(cur_path, sizeof cur_path, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", cpu);
    }
    AThermalManager *thermal = api.thermal_acquire ? api.thermal_acquire() : NULL;
    /* B4S, 2026-12-08 (docs/research/a6xx-13min-2026-12-08.md): on an Adreno 6xx the governor is on unless
     * B4S_THERMAL_GOV=0 (the 642L's device losses all came at thermal status 3), and status 3 counts as hot too. */
    const int a6xx = b4s_kgsl_chip && (b4s_kgsl_chip() >> 24) == 6;
    const int governor = env_on("B4S_THERMAL_GOV", a6xx) && bbgpu_set_frame_cap && bbgpu_frame_cap;
    watch_on = env_on("B4S_A6XX_WATCH", a6xx);
    unsigned watch_s = (unsigned)env_double("B4S_A6XX_WATCH_S", 60);
    if (!watch_s) watch_s = 60;
    watch_start_ns = now_ns();
    int status_now = -1;
    double watch_busy_sum = 0.0;
    int watch_busy_max = -1;
    unsigned watch_busy_n = 0;
    if (watch_on)
        LOG_INFO("a6xx", "watch every %u s (B4S_A6XX_WATCH=0 turns it off, B4S_A6XX_WATCH_S sets the period); thermal "
                 "governor %s (B4S_THERMAL_GOV; on by default on an Adreno 6xx)", watch_s, governor ? "on" : "off");
    /* B4S, 2026-12-07 (docs/research/adpf.md §5): the headroom is linear in skin temperature, 0 at a fixed
     * distance under the severe threshold (AOSP: 30 C), 1.0 at it: 0.85 is ~4.5 C under severe, 0.70 ~9 C. Android
     * 15 gives the phone's own thresholds (light, moderate, ...); a moderate one under 0.85 becomes the hot mark
     * unless B4S_GOV_HOT is set, so the cap steps down before moderate throttling. */
    double hot = env_double("B4S_GOV_HOT", 0.85);
    char thresholds[160] = "not given (needs Android 15)";
    if (thermal && api.thermal_thresholds) {
        const ThermalThreshold *list = NULL; /* the manager's (cached) or a copy: read once, never freed */
        size_t n = 0;
        const int r = api.thermal_thresholds(thermal, &list, &n);
        if (r == 0 && list && n) {
            size_t used = 0;
            static const char *const names[] = {"none", "light", "moderate", "severe", "critical", "emergency", "shutdown"};
            thresholds[0] = 0;
            for (size_t i = 0; i < n && i < 8; ++i) {
                const int s = list[i].status;
                const int w = snprintf(thresholds + used, sizeof thresholds - used, "%s%s %.2f", i ? ", " : "",
                                       s >= 0 && s <= 6 ? names[s] : "?", (double)list[i].headroom);
                if (w < 0 || (size_t)w >= sizeof thresholds - used) break;
                used += (size_t)w;
                if (s == 2 && !getenv("B4S_GOV_HOT") && list[i].headroom > 0.5f && list[i].headroom < hot)
                    hot = list[i].headroom;
            }
        } else {
            snprintf(thresholds, sizeof thresholds, "not given (%s)", r ? strerror(r) : "empty");
        }
    }
    const double cool = env_double("B4S_GOV_COOL", hot - 0.15);
    const unsigned cool_s = (unsigned)env_double("B4S_GOV_COOL_S", 30);
    /* B4S, 2026-12-09: floor 20 (was 25): a whole number of periods at 60 and 120 Hz. */
    const unsigned min_fps = (unsigned)env_double("B4S_GOV_MIN_FPS", 20);
    /* The player's lock: B4S_FRAME_CAP at the start, the in-game menu later (b4s_perf_set_user_cap). */
    unsigned user_cap = bbgpu_frame_cap ? bbgpu_frame_cap() : 0;
    float headroom = NAN;
    LOG_INFO("perf", "monitor: big cores from cpu%d, thermal API %s (headroom thresholds: %s), governor %s (hot %.2f, cool "
             "%.2f for %u s, floor %u fps; steps of whole refresh periods from the player's lock, %u fps)",
             cpu, thermal && api.thermal_headroom ? "yes" : "no", thresholds, governor ? "on" : "off", hot, cool, cool_s,
             min_fps, user_cap);
    fps_auto_init(user_cap); /* B4S, 2026-12-10: B4S_FPS_AUTO ("Otomatis") */
    if (!adpf_enabled) LOG_INFO("perf", "ADPF (Android API %d): off (B4S_ADPF=0)", api_level);
    /* B4S, 2026-12-01: HyperOS on the Poco X6 answers the headroom with NaN every time (and refuses an
     * ADPF session). Without a headroom the governor reads the big cores' clock limit instead: the
     * policy lowers it as the phone heats up (2.4 -> 1.9 -> 1.5 GHz), so a limit at or below
     * B4S_GOV_CAP_HOT_MHZ (default 1600) over the last 10 s counts as hot, and one at or above
     * B4S_GOV_CAP_COOL_MHZ (default 2000) as cool. */
    const long cap_hot = (long)env_double("B4S_GOV_CAP_HOT_MHZ", 1600) * 1000;
    const long cap_cool = (long)env_double("B4S_GOV_CAP_COOL_MHZ", 2000) * 1000;
    gov_init(a6xx, hot, cool, cool_s, min_fps, cap_hot, cap_cool); /* B4S, 2026-12-10: gov_tick */
    if (governor)
        LOG_INFO("perf", "governor: %s", gov.steady
                 ? "steady (B4S_GOV_STEADY=1): hot from the clock limit when it sits at or under the mark for half of a "
                   "10 s window in 2 of the last 3 windows; a step down within 180 s of a step up doubles the cool period "
                   "(up to 8x), 10 minutes at the top bring it back"
                 : "B4S_GOV_STEADY=0: one clock reading at or under the mark is hot, a fixed cool period (the 1.1.1 rules)");
    uint64_t last_frames = 0, last_total = 0, last_game = 0, last_mframes = 0, last_timed = 0, last_waiting = 0,
             last_factor = 0, last_sampled = 0, last_dropped = 0;
    for (unsigned tick = 1;; ++tick) {
        sleep(1);
        b4s_thread_placement_tick(); /* B4S: places again what failed or a cpuset move reset */
        b4s_mem_tick(tick);          /* B4S, 2026-12-06: docs/research/battle-stutter.md */
        const uint64_t frames = atomic_load(&frames_shown), total = atomic_load(&frame_ns_total);
        const uint64_t n = frames - last_frames;
        const double mean_ms = n ? (double)(total - last_total) / (double)n / 1e6 : 0.0;
        const double shown_s = (double)(total - last_total) / 1e9; /* real time between counted presents */
        const uint64_t game = atomic_load(&game_ns_total), mframes = atomic_load(&game_mframes_total);
        const uint64_t timed = atomic_load(&presents_timed), waiting = atomic_load(&presents_in_limiter);
        const uint64_t factor_sum = atomic_load(&factor_milli_total), sampled = atomic_load(&sampled_ns_total);
        const uint64_t dropped_ns = atomic_load(&dropped_ns_total);
        const double dropped_s = (double)(dropped_ns - last_dropped) / 1e9;
        const double speed = total > last_total ? 100.0 * (double)(game - last_game) / (double)(total - last_total) : 0.0;
        const double sampled_speed =
            total > last_total ? 100.0 * (double)(sampled - last_sampled) / (double)(total - last_total) : 0.0;
        const double game_frames = (double)(mframes - last_mframes) / 1000.0;
        const uint64_t timed_n = timed - last_timed;
        const double waiting_pct = timed_n ? 100.0 * (double)(waiting - last_waiting) / (double)timed_n : 0.0;
        const double factor = timed_n ? (double)(factor_sum - last_factor) / 1000.0 / (double)timed_n : 1.0;
        last_game = game;
        last_mframes = mframes;
        last_timed = timed;
        last_waiting = waiting;
        last_factor = factor_sum;
        last_sampled = sampled;
        last_dropped = dropped_ns;
        last_frames = frames;
        last_total = total;
        const long limit_khz = max_path[0] ? read_long(max_path) : -1;
        if (hud_on) {
            if (!hud_gpu_searched) { hud_gpu_searched = 1; hud_find_gpu(); } /* once, when the overlay first shows */
            hud_tick((double)n, mean_ms, speed, cur_path[0] ? read_long(cur_path) : -1, game_timer_object() != 0);
        }
        if (tick % 5 == 0) {
            cheat_trace();
            cheat_kebal();
        }
        /* Every 5 s: under the service's 10 s inactivity limit, so its skin samples (one a second, 30 kept) carry
         * over and the 10 s forecast is a forecast. */
        int fresh = 0;
        if (tick % 5 == 0 && thermal && api.thermal_headroom) {
            headroom = api.thermal_headroom(thermal, 10);
            fresh = 1;
            /* B4S, 2026-12-08: the status every 5 s for the a6xx watch and governor, a change logged at once. */
            if ((watch_on || (governor && a6xx)) && api.thermal_status) {
                const int status = api.thermal_status(thermal);
                if (status != status_now && watch_on) {
                    char clock[16];
                    watch_clock(clock, sizeof clock);
                    LOG_INFO("a6xx", "thermal status %d -> %d at %s (%.0f s), headroom %.2f", status_now, status, clock,
                             (double)(now_ns() - watch_start_ns) / 1e9, headroom);
                }
                status_now = status;
                atomic_store(&watch_status, status);
            }
            atomic_store(&watch_headroom, headroom);
            if (log_enabled && tick % 10 == 0) {
                const int status = api.thermal_status ? api.thermal_status(thermal) : -1;
                LOG_INFO("perf", "thermal headroom %.2f (10 s forecast; 1.0 = severe, governor hot %.2f / cool %.2f), status %d",
                         headroom, hot, cool, status);
            }
        }
        if (watch_on) {
            const int busy = watch_gpu_busy();
            atomic_store(&watch_busy_last, busy);
            if (busy >= 0) {
                watch_busy_sum += busy;
                ++watch_busy_n;
                if (busy > watch_busy_max) watch_busy_max = busy;
            }
            if (tick % watch_s == 0) {
                char busy_text[64] = "n/a";
                if (watch_busy_n)
                    snprintf(busy_text, sizeof busy_text, "%.0f %% mean, %d %% busiest second",
                             watch_busy_sum / watch_busy_n, watch_busy_max);
                watch_print("(periodic)", busy_text, 1);
                watch_busy_sum = 0.0;
                watch_busy_n = 0;
                watch_busy_max = -1;
            }
        }
        /* B4S, 2026-12-09 (custom FPS lock): a lock changed in the in-game menu (which set the cap itself) is the
         * new top; cooling starts over from it. B4S, 2026-12-10 (FPSRATA): then the menu's "Otomatis" switch: on, the
         * controller starts on the ladder under its ceiling; off (a fixed lock), it stops and leaves the menu's cap. A
         * lock alone while it runs (env.txt's B4S_FPS_AUTO=1) is its new ceiling. */
        const unsigned auto_req = atomic_exchange(&auto_request, 0);
        const unsigned request = atomic_exchange(&user_cap_request, 0);
        if (request) {
            user_cap = request - 1;
            gov_lock_changed();
            if (governor) LOG_INFO("perf", "governor: the player's lock is now %u fps (in-game menu)", user_cap);
        }
        if (auto_req == AUTO_OFF) {
            if (fps_auto.on) {
                fps_auto.on = 0;
                auto_counting = 0;
                LOG_INFO("perf", "fps auto: off (the in-game menu: a fixed lock, %u fps)", user_cap);
            }
        } else if (auto_req) {
            uint32_t bits = atomic_load(&auto_request_surface);
            float surface;
            memcpy(&surface, &bits, sizeof surface);
            fps_auto.tick = tick;
            if (env_on("B4S_FRAMEGEN", 0) || env_on("B4S_FPS30", 0) || !bbgpu_draws_total)
                LOG_INFO("perf", "fps auto: not started from the in-game menu (frame generation, B4S_FPS30 or no renderer)");
            else
                fps_auto_start(auto_req - 1, surface, "the in-game menu");
        } else if (request && fps_auto.on && request - 1 != fps_auto.ceiling) {
            fps_auto.tick = tick;
            fps_auto_start(request - 1, 0.0f, "the player's lock changed in the in-game menu");
        }
        if (governor) /* B4S, 2026-12-10: never above B4S_FPS_AUTO's rate while it is in force */
            gov_tick(tick, fps_auto.on ? fps_auto.rung[fps_auto.at].fps : user_cap, headroom, fresh, status_now, limit_khz);
        { /* B4S, 2026-12-10: after the governor, which has the first say on this second's cap; every second, to empty
           * the presenter's bins */
            const uintptr_t object = game_timer_object();
            GameTimer t;
            fps_auto_tick(tick, n, !object || !read_game_timer(object, &t) || t.fps > 50.0f,
                          fps_auto.on ? auto_gpu_load() : -1.0);
        }
        if (log_enabled) {
            const long cur_khz = cur_path[0] ? read_long(cur_path) : -1;
            const uintptr_t object = game_timer_object();
            GameTimer t;
            if (object && read_game_timer(object, &t)) {
                /* game speed: the game clock against real time over the presented frames; the game's
                 * own update count (one per main loop pass, its 1 s average), the frames each update
                 * handed out on average, its frame rate setting (60, or 29.97 in its 30 fps mode) and
                 * step limit; how often a present found the main thread waiting in the game's frame
                 * limiter (spare time: the phone is faster than the game's frame rate). */
                const double loops = t.loop_rate > 0.0f && t.loop_rate < 10000.0f ? t.loop_rate : 0.0;
                const double per_loop = loops > 0.0 && shown_s > 0.0 ? game_frames / (loops * shown_s) : 0.0;
                char fixed[16] = "", scaled[64] = "", old_reading[64] = "";
                if (t.fixed) snprintf(fixed, sizeof fixed, ", fixed step");
                if (factor < 0.99 || factor > 1.01) snprintf(scaled, sizeof scaled, ", step factor %.2f", factor);
                if (dropped_s > 0.0)
                    snprintf(scaled + strlen(scaled), sizeof scaled - strlen(scaled), ", %.1f s dropped after a stall",
                             dropped_s);
                if (sampled_enabled) {
                    const uint32_t step_bits = atomic_load(&last_step_bits);
                    float step;
                    memcpy(&step, &step_bits, sizeof step);
                    snprintf(old_reading, sizeof old_reading, "; sampled per present %.0f%%, step %.2f",
                             sampled_speed, (double)step);
                }
                LOG_INFO("perf", "big cores: limit %ld MHz, now %ld MHz; %.1f fps, mean frame %.1f ms; game speed %.0f%% "
                         "(game clock: %.1f updates/s of %.2f frames at %.0f fps, limit %.0f%s%s; in its frame limiter "
                         "at %.0f%% of presents%s)",
                         limit_khz / 1000, cur_khz / 1000, (double)n, mean_ms, speed, loops, per_loop, (double)t.fps,
                         (double)t.limit, fixed, scaled, waiting_pct, old_reading);
            } else {
                LOG_INFO("perf", "big cores: limit %ld MHz, now %ld MHz; %.1f fps, mean frame %.1f ms",
                         limit_khz / 1000, cur_khz / 1000, (double)n, mean_ms);
            }
        }
        /* The hint sessions: threads, targets (after the governor, which may have moved the cap), the helpers'
         * report; the ADPF line every 5 s while frames are presented. */
        static unsigned presented_ticks;
        pthread_mutex_lock(&lock);
        adpf_tick(n);
        if (n && adpf_enabled && ++presented_ticks % 5 == 0 && log_enabled) adpf_log();
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

static void init(void) {
    pthread_once(&lists_once, lists_init);
    load_api();
    api_level = read_api_level();
    adpf_enabled = env_on("B4S_ADPF", 1);
    log_enabled = env_on("B4S_PERF_LOG", 1);
    hud_on = env_on("B4S_HUD", 0);
    sampled_enabled = env_on("B4S_SPEED_SAMPLED", 0);
    const char *work = getenv("B4S_ADPF_WORK");
    work_wait = !(work && !strcmp(work, "cpu"));
    late_pct = (int)env_double("B4S_ADPF_LATE", 60);
    if (late_pct < 0) late_pct = 0;
    if (late_pct > 100) late_pct = 100;
    target_override_ns = (int64_t)(env_double("B4S_ADPF_TARGET_MS", 0.0) * 1e6);
    groups[FRAME].enabled = adpf_enabled && strcmp(groups[FRAME].names, "none") != 0;
    groups[HELPER].enabled = adpf_enabled && strcmp(groups[HELPER].names, "none") != 0 && api.prefer_efficiency;
    pthread_t thread;
    if (pthread_create(&thread, NULL, monitor_main, NULL) == 0) pthread_detach(thread);
}

/* B4S, 2026-12-07: every thread that names itself (b4s/thread_placement.c b4s_thread_placed, on that thread):
 * the hint sessions take those named in their lists. The monitor starts with the first of them, as it did with
 * the first thread kept on the big cores. */
void b4s_perf_named_thread(const char *name) {
    if (!name || !*name) return;
    pthread_once(&lists_once, lists_init);
    int want = -1;
    for (int k = 0; k < GROUPS && want < 0; ++k)
        if (listed_in(groups[k].names, name)) want = k;
    if (want >= 0) pthread_once(&once, init);
    const int32_t tid = (int32_t)gettid();
    pthread_mutex_lock(&lock);
    for (int k = 0; k < GROUPS; ++k) { /* a thread renamed out of a list (or into the other one) */
        HintGroup *g = &groups[k];
        for (int i = 0; i < g->count; ++i)
            if (g->t[i].tid == tid && k != want) {
                drop_thread(g, i);
                break;
            }
    }
    if (want >= 0 && groups[want].enabled) add_thread(&groups[want], tid, name);
    pthread_mutex_unlock(&lock);
}

/* One presented game frame (the presenter's thread, gpu/.../vk_presenter.cpp). */
void b4s_perf_frame(void) {
    pthread_once(&once, init);
    const uint64_t now = now_ns();
    const uint64_t last = last_frame_ns;
    last_frame_ns = now;
    const int counted = last && now - last <= 1000000000ull; /* not the first frame, nor after a pause/load */
    game_timer_at_present(counted);
    const int64_t took = counted ? (int64_t)(now - last) : 0;
    if (counted) {
        atomic_fetch_add(&frames_shown, 1);
        atomic_fetch_add(&frame_ns_total, (uint64_t)took);
        if (auto_counting) { /* B4S, 2026-12-10: B4S_FPS_AUTO's late frames (fps_auto_tick) */
            const uint64_t ms = (uint64_t)took / 1000000ull;
            atomic_fetch_add_explicit(&auto_bins[ms < AUTO_BINS ? ms : AUTO_BINS - 1], 1, memory_order_relaxed);
        }
    }
    frame_report(counted, took);
}
