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
 *    turns the lines off. With the game's frame timer found, the line ends with the game speed: the
 *    game clock against real time (game_timer_at_present; docs/research/slow-motion.md).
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
    sampled_enabled = env_on("B4S_SPEED_SAMPLED", 0);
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
    const int counted = last && now - last <= 1000000000ull; /* not the first frame, nor after a pause/load */
    game_timer_at_present(counted);
    if (!counted) return;
    const int64_t took = (int64_t)(now - last);
    atomic_fetch_add(&frames_shown, 1);
    atomic_fetch_add(&frame_ns_total, (uint64_t)took);
    pthread_mutex_lock(&lock);
    update_session();
    if (session) api.report_actual(session, took);
    pthread_mutex_unlock(&lock);
}
