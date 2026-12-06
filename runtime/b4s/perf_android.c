/* B4S: sustained clocks on the phone (docs/research/android-heavy-games-techniques.md §2.1).
 *
 *  - ADPF performance hints: one hint session over the threads b4s/thread_placement.c keeps on
 *    the big cores (the GPU command processor, the Vulkan recorder, the game's main and render
 *    threads), with the frame's target time; every presented frame reports how long it took, so
 *    the power HAL (on Snapdragon: Qualcomm's QAPE) can raise clocks before the frame rate drops
 *    instead of ~200 ms later. NDK API 33 (34 for setThreads), looked up at run time: on older
 *    systems or without vendor support there is no session and nothing changes.
 *    B4S_ADPF=0 turns it off; B4S_ADPF_TARGET_MS overrides the target (default: the frame cap's
 *    period, else 33.3 ms, the game's battle rate).
 *  - A monitor thread logs once a second the big cores' clock limit and clock (cpufreq, readable
 *    by apps), the frame rate and the mean frame time; every 10 s the thermal headroom
 *    (AThermal_getThermalHeadroom, API 31; it returns NaN when asked more often). B4S_PERF_LOG=0
 *    turns the lines off.
 *  - B4S_THERMAL_GOV=1: a governor on that headroom (or on the big cores' clock limit when the
 *    system gives no headroom, see monitor_main). At B4S_GOV_HOT (default 0.85) or above it
 *    steps the frame cap down (none or above 30 -> 30 -> B4S_GOV_MIN_FPS, default 25) before the
 *    system throttles; after three cool readings in a row (B4S_GOV_COOL, default 0.70) it steps
 *    back up. The cap is the renderer's (bbgpu_set_frame_cap: flips held to that rate, presents
 *    paced); the game keeps its speed through its frame-step limit (b4s/loader.c). */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "log.h"

/* The renderer's frame cap (gpu/shadps4/core/libraries/videoout/driver.cpp); absent in the
 * adb binary without a renderer. */
extern unsigned bbgpu_frame_cap(void) __attribute__((weak));
extern void bbgpu_set_frame_cap(unsigned fps) __attribute__((weak));
void b4s_thread_placement_tick(void); /* b4s/thread_placement.c */
void b4s_mem_tick(unsigned tick);       /* b4s/mem_pressure.c: memory pressure stats, B4S_MEM_HEADROOM_MB */

typedef struct APerformanceHintManager APerformanceHintManager;
typedef struct APerformanceHintSession APerformanceHintSession;
typedef struct AThermalManager AThermalManager;

static struct {
    APerformanceHintManager *(*get_manager)(void);
    APerformanceHintSession *(*create_session)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
    int64_t (*preferred_rate)(APerformanceHintManager *);
    int (*update_target)(APerformanceHintSession *, int64_t);
    int (*report_actual)(APerformanceHintSession *, int64_t);
    void (*close_session)(APerformanceHintSession *);
    int (*set_threads)(APerformanceHintSession *, const int32_t *, size_t);
    AThermalManager *(*thermal_acquire)(void);
    float (*thermal_headroom)(AThermalManager *, int);
    int (*thermal_status)(AThermalManager *);
} api;

#define MAX_HINT_THREADS 8
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static int32_t hint_tids[MAX_HINT_THREADS];
static size_t hint_count, session_count; /* threads known / threads the session has */
static APerformanceHintSession *session;
static int adpf_enabled, adpf_failed, log_enabled;
static int64_t target_ns;

/* Frames, from the presenter's thread (b4s_perf_frame). */
static _Atomic uint64_t frames_shown, frame_ns_total;
/* The game time those frames moved: the game's frame timer step (sMain mDeltaTime +0x60, in frames
 * of mFps +0x30) read at each presented frame. Game time / real time below 100 % is slow motion
 * (the step clamped at mDeltaTimeLimite +0x68, b4s/loader.c). */
extern uintptr_t b4s_smain_slot __attribute__((weak)); /* b4s/loader.c */
static _Atomic uint64_t game_ns_total;
static _Atomic uint32_t last_step_bits, last_limit_bits;
static uint64_t last_frame_ns;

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

/* The fastest core (its cpufreq policy speaks for its cluster): cpu4 on the Poco X6. */
static int big_cpu(void) {
    const int cpus = (int)sysconf(_SC_NPROCESSORS_CONF);
    int best = -1;
    long top = 0;
    for (int c = 0; c < cpus; ++c) {
        char path[96];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
        const long khz = read_long(path);
        if (khz > top) {
            top = khz;
            best = c;
        }
    }
    return best;
}

static int64_t frame_target_ns(void) {
    const double ms = env_double("B4S_ADPF_TARGET_MS", 0.0);
    if (ms > 0.0) return (int64_t)(ms * 1e6);
    const unsigned cap = bbgpu_frame_cap ? bbgpu_frame_cap() : 0;
    return cap ? (int64_t)(1000000000ull / cap) : 33333333;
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
    api.thermal_acquire = dlsym(lib, "AThermal_acquireManager");
    api.thermal_headroom = dlsym(lib, "AThermal_getThermalHeadroom");
    api.thermal_status = dlsym(lib, "AThermal_getCurrentThermalStatus");
}

/* Under `lock`: a session over the known threads (a new one, or setThreads on the old one). */
static void update_session(void) {
    if (!adpf_enabled || adpf_failed || hint_count == 0 || hint_count == session_count) return;
    if (!api.get_manager || !api.create_session || !api.report_actual) {
        adpf_failed = 1;
        LOG_INFO("perf", "ADPF: no performance hint API on this system (needs Android 13)");
        return;
    }
    APerformanceHintManager *manager = api.get_manager();
    if (!manager) {
        adpf_failed = 1;
        LOG_INFO("perf", "ADPF: no performance hint manager");
        return;
    }
    if (session && api.set_threads && api.set_threads(session, hint_tids, hint_count) == 0) {
        session_count = hint_count;
        LOG_INFO("perf", "ADPF: hint session now on %zu threads", hint_count);
        return;
    }
    if (session && api.close_session) api.close_session(session);
    target_ns = frame_target_ns();
    session = api.create_session(manager, hint_tids, hint_count, target_ns);
    if (!session) {
        adpf_failed = 1;
        LOG_INFO("perf", "ADPF: createSession refused (no vendor support): no hints");
        return;
    }
    session_count = hint_count;
    const int64_t rate = api.preferred_rate ? api.preferred_rate(manager) : -1;
    LOG_INFO("perf", "ADPF: hint session on %zu threads, target %.1f ms, preferred update every %.1f ms",
             hint_count, target_ns / 1e6, rate > 0 ? rate / 1e6 : -1.0);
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
    const int governor = env_on("B4S_THERMAL_GOV", 0) && bbgpu_set_frame_cap && bbgpu_frame_cap;
    const double hot = env_double("B4S_GOV_HOT", 0.85), cool = env_double("B4S_GOV_COOL", 0.70);
    const unsigned min_fps = (unsigned)env_double("B4S_GOV_MIN_FPS", 25);
    const unsigned start_cap = bbgpu_frame_cap ? bbgpu_frame_cap() : 0;
    unsigned cool_reads = 0;
    float headroom = NAN;
    LOG_INFO("perf", "monitor: big cores from cpu%d, thermal API %s, governor %s (hot %.2f, cool %.2f, floor %u fps)",
             cpu, thermal && api.thermal_headroom ? "yes" : "no", governor ? "on" : "off", hot, cool, min_fps);
    /* B4S, 2026-12-01: HyperOS on the Poco X6 answers the headroom with NaN every time (and refuses an
     * ADPF session). Without a headroom the governor reads the big cores' clock limit instead: the
     * policy lowers it as the phone heats up (2.4 -> 1.9 -> 1.5 GHz), so a limit at or below
     * B4S_GOV_CAP_HOT_MHZ (default 1600) over the last 10 s counts as hot, and one at or above
     * B4S_GOV_CAP_COOL_MHZ (default 2000) as cool. */
    const long cap_hot = (long)env_double("B4S_GOV_CAP_HOT_MHZ", 1600) * 1000;
    const long cap_cool = (long)env_double("B4S_GOV_CAP_COOL_MHZ", 2000) * 1000;
    long window_min_khz = 0;
    uint64_t last_frames = 0, last_total = 0, last_game = 0;
    for (unsigned tick = 1;; ++tick) {
        sleep(1);
        b4s_thread_placement_tick(); /* B4S: places again what failed or a cpuset move reset */
        b4s_mem_tick(tick);          /* B4S, 2026-12-06: docs/research/battle-stutter.md */
        const uint64_t frames = atomic_load(&frames_shown), total = atomic_load(&frame_ns_total);
        const uint64_t n = frames - last_frames;
        const double mean_ms = n ? (double)(total - last_total) / (double)n / 1e6 : 0.0;
        const uint64_t game = atomic_load(&game_ns_total);
        const double speed = total > last_total ? 100.0 * (double)(game - last_game) / (double)(total - last_total) : 0.0;
        last_game = game;
        last_frames = frames;
        last_total = total;
        const long limit_khz = max_path[0] ? read_long(max_path) : -1;
        if (limit_khz > 0 && (!window_min_khz || limit_khz < window_min_khz)) window_min_khz = limit_khz;
        /* At most once in 10 s, or the API answers NaN: every 11 s. */
        if (tick % 11 == 0 && thermal && api.thermal_headroom) {
            headroom = api.thermal_headroom(thermal, 10);
            const int status = api.thermal_status ? api.thermal_status(thermal) : -1;
            if (log_enabled)
                LOG_INFO("perf", "thermal headroom %.2f (10 s forecast; 1.0 = severe), status %d", headroom, status);
        }
        if (governor && tick % 10 == 0) {
            const int have_headroom = !isnan(headroom);
            const int is_hot = have_headroom ? headroom >= hot : window_min_khz > 0 && window_min_khz <= cap_hot;
            const int is_cool = have_headroom ? headroom <= cool : window_min_khz >= cap_cool;
            const unsigned cap = bbgpu_frame_cap();
            if (is_hot) {
                cool_reads = 0;
                const unsigned next = cap == 0 || cap > 30 ? 30 : cap > min_fps ? min_fps : cap;
                if (next != cap) {
                    bbgpu_set_frame_cap(next);
                    LOG_INFO("perf", "governor: %s, frame cap %u -> %u fps", have_headroom ? "headroom high" : "big cores capped", cap, next);
                }
            } else if (is_cool && cap != start_cap && ++cool_reads >= 3) {
                cool_reads = 0;
                const unsigned next = cap < 30 ? 30 : start_cap;
                bbgpu_set_frame_cap(next);
                LOG_INFO("perf", "governor: %s, frame cap %u -> %u fps", have_headroom ? "headroom low" : "big cores free", cap, next);
            } else if (!is_cool) {
                cool_reads = 0;
            }
            window_min_khz = 0;
        }
        if (log_enabled) {
            const long cur_khz = cur_path[0] ? read_long(cur_path) : -1;
            if (&b4s_smain_slot && b4s_smain_slot) {
                const uint32_t step_bits = atomic_load(&last_step_bits), limit_bits = atomic_load(&last_limit_bits);
                float step, limit;
                memcpy(&step, &step_bits, sizeof step);
                memcpy(&limit, &limit_bits, sizeof limit);
                LOG_INFO("perf", "big cores: limit %ld MHz, now %ld MHz; %.1f fps, mean frame %.1f ms; game speed %.0f%% (step %.2f, limit %.0f)",
                         limit_khz / 1000, cur_khz / 1000, (double)n, mean_ms, speed, step, limit);
            } else {
                LOG_INFO("perf", "big cores: limit %ld MHz, now %ld MHz; %.1f fps, mean frame %.1f ms",
                         limit_khz / 1000, cur_khz / 1000, (double)n, mean_ms);
            }
        }
        /* The target follows the frame cap (the governor, or a cap set later). */
        pthread_mutex_lock(&lock);
        if (session && api.update_target) {
            const int64_t want = frame_target_ns();
            if (want != target_ns && api.update_target(session, want) == 0) target_ns = want;
        }
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

static void init(void) {
    load_api();
    adpf_enabled = env_on("B4S_ADPF", 1);
    log_enabled = env_on("B4S_PERF_LOG", 1);
    pthread_t thread;
    if (pthread_create(&thread, NULL, monitor_main, NULL) == 0) pthread_detach(thread);
}

/* A thread that b4s/thread_placement.c keeps on the big cores. */
void b4s_perf_thread(int32_t tid) {
    pthread_once(&once, init);
    pthread_mutex_lock(&lock);
    if (hint_count < MAX_HINT_THREADS) {
        int known = 0;
        for (size_t i = 0; i < hint_count; ++i) known |= hint_tids[i] == tid;
        if (!known) hint_tids[hint_count++] = tid;
    }
    pthread_mutex_unlock(&lock);
}

/* One presented game frame (the presenter's thread, gpu/.../vk_presenter.cpp). */
void b4s_perf_frame(void) {
    pthread_once(&once, init);
    const uint64_t now = now_ns();
    const uint64_t last = last_frame_ns;
    last_frame_ns = now;
    if (!last || now - last > 1000000000ull) return; /* the first frame, or after a pause/load */
    const int64_t took = (int64_t)(now - last);
    atomic_fetch_add(&frames_shown, 1);
    atomic_fetch_add(&frame_ns_total, (uint64_t)took);
    if (&b4s_smain_slot && b4s_smain_slot) {
        const uint64_t main = *(const volatile uint64_t *)b4s_smain_slot;
        if (main) {
            const volatile float *timer = (const volatile float *)main;
            const float fps = timer[0x30 / 4], step = timer[0x60 / 4], limit = timer[0x68 / 4];
            if (fps > 1.0f && fps < 1000.0f && step >= 0.0f && step < 1000.0f) {
                atomic_fetch_add(&game_ns_total, (uint64_t)((double)step / fps * 1e9));
                uint32_t bits;
                memcpy(&bits, &step, sizeof bits);
                atomic_store(&last_step_bits, bits);
                memcpy(&bits, &limit, sizeof bits);
                atomic_store(&last_limit_bits, bits);
            }
        }
    }
    pthread_mutex_lock(&lock);
    update_session();
    if (session) api.report_actual(session, took);
    pthread_mutex_unlock(&lock);
}
