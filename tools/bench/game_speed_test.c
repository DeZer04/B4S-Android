/* B4S-Android: host test of the perf log's game speed (runtime/b4s/perf_android.c,
 * docs/research/slow-motion.md) on a Linux PC. A fake MT Framework frame timer (sMain) is updated as
 * the game's update does it (v1.02 0xdabe40, the variable step path: the TSC-measured step in frames
 * of mFps, the frame limiter that stores its partial step while it sleeps and spins, the clamp at
 * mDeltaTimeLimite with carry-over, the drop past mDeltaTimeBorder), by a main loop that works
 * WORK_MS per pass, and a presenter that presents each frame GPU_MS after its submission, optionally
 * on a frame cap that holds the loop (the game waits for its previous frame). perf_android.c is
 * compiled into the test (PERF_C) and fed through b4s_perf_frame like the renderer does.
 *
 *   game_speed_test <scenario>    fast30 | slow30 | cap60 | tooslow; exit status 1 on a wrong reading
 *
 * Built and run by game_speed_test.sh. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include PERF_C

void b4s_thread_placement_tick(void) {}
void b4s_mem_tick(unsigned tick) { (void)tick; }
void log_write(LogLevel level, const char *sub, const char *fmt, ...) {
    (void)level;
    va_list ap;
    va_start(ap, fmt);
    printf("  [%s] ", sub);
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}
uintptr_t b4s_smain_slot;

static unsigned char object[0x57a00] __attribute__((aligned(16)));
static uint64_t object_pointer;
#define F32(off) (*(volatile float *)(object + (off)))
#define I64(off) (*(volatile int64_t *)(object + (off)))
#define U64(off) (*(volatile uint64_t *)(object + (off)))

static const uint64_t HZ = 19200000; /* cntvct_el0 on Snapdragon: sceKernelReadTsc */
static uint64_t tsc(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * HZ + (uint64_t)t.tv_nsec * HZ / 1000000000ull;
}
static void sleep_ms(double ms) {
    if (ms <= 0) return;
    struct timespec t = {(time_t)(ms / 1000), (long)((ms - (double)(time_t)(ms / 1000) * 1000) * 1e6)};
    nanosleep(&t, NULL);
}

static double work_ms, gpu_ms, cap_ms;
static atomic_int frames_submitted, frames_presented;
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t c = PTHREAD_COND_INITIALIZER;
static volatile int stop;

/* The game's sMain update, variable step path (0xdac03e..0xdac212). */
static int64_t accum, prev;
static unsigned window_count;
static uint64_t window_start;
static void smain_update(void) {
    const float fps = F32(0x30), max_fps = F32(0x34);
    uint64_t now = tsc();
    if (!prev) prev = now;
    ++window_count;
    if (now - window_start > HZ) { /* +0x3c: updates per second, 1 s windows (0xdabef2) */
        F32(0x3c) = (float)window_count * (float)HZ / (float)(now - window_start);
        window_count = 0;
        window_start = now;
    }
    accum += (int64_t)((double)(now - prev) * fps);
    prev = now;
    float step = (float)((double)(accum - I64(0x48)) / (double)HZ);
    F32(0x60) = step; /* 0xdac08e: the partial step, before the limiter's sleep */
    const float least = fps / max_fps;
    const float remaining = 1000.0f / fps * (least - step);
    if (remaining >= 2.0f) sleep_ms((int)remaining - 1); /* sceKernelUsleep */
    while (least > step) {                               /* 0xdac0f0: the spin, storing each pass */
        now = tsc();
        accum += (int64_t)((double)(now - prev) * fps);
        prev = now;
        step = (float)((double)(accum - I64(0x48)) / (double)HZ);
        F32(0x60) = step;
    }
    if (step < 0) step = 0;
    if (step > F32(0x64)) { /* 0xdac1bd: past the border the backlog is dropped */
        F32(0x70) += step - 1.0f;
        I64(0x48) = accum;
        step = 1.0f;
    }
    if (step > F32(0x68)) step = F32(0x68);
    I64(0x48) += (int64_t)((double)HZ * step);
    F32(0x60) = step * F32(0x6c);
}

static void *game_main(void *arg) {
    (void)arg;
    while (!stop) {
        smain_update();
        sleep_ms(work_ms);
        pthread_mutex_lock(&m);
        atomic_fetch_add(&frames_submitted, 1);
        pthread_cond_broadcast(&c);
        /* with a cap the game waits for its previous frame, so the cap holds the loop */
        while (cap_ms > 0 && atomic_load(&frames_presented) < atomic_load(&frames_submitted) - 1 && !stop)
            pthread_cond_wait(&c, &m);
        pthread_mutex_unlock(&m);
    }
    return NULL;
}

static void *presenter(void *arg) {
    (void)arg;
    int shown = 0;
    uint64_t next = 0;
    while (!stop) {
        pthread_mutex_lock(&m);
        while (atomic_load(&frames_submitted) == shown && !stop) pthread_cond_wait(&c, &m);
        shown = atomic_load(&frames_submitted);
        pthread_mutex_unlock(&m);
        sleep_ms(gpu_ms);
        if (cap_ms > 0) { /* slots one period apart, as videoout/driver.cpp's next_flip */
            struct timespec t;
            clock_gettime(CLOCK_MONOTONIC, &t);
            const uint64_t now = (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
            const uint64_t period = (uint64_t)(cap_ms * 1e6);
            if (!next) next = now;
            if (now < next) sleep_ms((double)(next - now) / 1e6);
            next = next + period > now - period ? next + period : now - period;
        }
        b4s_perf_frame();
        pthread_mutex_lock(&m);
        atomic_store(&frames_presented, shown);
        pthread_cond_broadcast(&c);
        pthread_mutex_unlock(&m);
    }
    return NULL;
}

int main(int argc, char **argv) {
    const char *scenario = argc > 1 ? argv[1] : "fast30";
    float mode = 29.97f;
    double speed_lo = 97, speed_hi = 103, waiting_lo = 0, waiting_hi = 100, sampled_hi = 1000;
    cap_ms = 1000.0 / 30;
    gpu_ms = 5;
    if (!strcmp(scenario, "fast30")) { /* the 8 Elite in the game's 30 fps mode: the old line read ~24 % */
        work_ms = 8;
        waiting_lo = 80;
        sampled_hi = 50;
    } else if (!strcmp(scenario, "slow30")) { /* the Poco: 22 fps, no wait in the limiter */
        work_ms = 45;
        waiting_hi = 5;
    } else if (!strcmp(scenario, "cap60")) { /* the 60 fps mode held at 30 by the frame cap */
        work_ms = 10;
        mode = 60.0f;
        waiting_hi = 5;
    } else if (!strcmp(scenario, "tooslow")) { /* 6 fps in the 60 fps mode, limit 4: real slow motion */
        work_ms = 160;
        mode = 60.0f;
        speed_lo = 30;
        speed_hi = 50;
    } else {
        fprintf(stderr, "unknown scenario %s\n", scenario);
        return 2;
    }
    F32(0x30) = mode;
    F32(0x34) = mode;
    F32(0x64) = 100.0f;
    F32(0x68) = 4.0f;
    F32(0x6c) = 1.0f;
    U64(0x579a8) = HZ;
    window_start = tsc();
    object_pointer = (uint64_t)(uintptr_t)object;
    b4s_smain_slot = (uintptr_t)&object_pointer;
    printf("%s: work %.0f ms, GPU %.0f ms, the game's %.2f fps mode, cap 30 fps\n", scenario, work_ms, gpu_ms, mode);
    fflush(stdout);
    pthread_t a, b;
    pthread_create(&a, NULL, game_main, NULL);
    pthread_create(&b, NULL, presenter, NULL);
    sleep(1); /* the first second: the loop settles */
    const uint64_t g0 = atomic_load(&game_ns_total), f0 = atomic_load(&frame_ns_total),
                   t0 = atomic_load(&presents_timed), w0 = atomic_load(&presents_in_limiter),
                   s0 = atomic_load(&sampled_ns_total);
    sleep(3);
    const uint64_t g = atomic_load(&game_ns_total) - g0, f = atomic_load(&frame_ns_total) - f0,
                   t = atomic_load(&presents_timed) - t0, w = atomic_load(&presents_in_limiter) - w0,
                   s = atomic_load(&sampled_ns_total) - s0;
    stop = 1;
    const double speed = f ? 100.0 * (double)g / (double)f : 0, waiting = t ? 100.0 * (double)w / (double)t : 0,
                 sampled = f ? 100.0 * (double)s / (double)f : 0;
    const int ok = speed >= speed_lo && speed <= speed_hi && waiting >= waiting_lo && waiting <= waiting_hi &&
                   sampled <= sampled_hi;
    printf("%s: game speed %.1f%% (expected %.0f-%.0f), in the limiter at %.0f%% of presents (expected %.0f-%.0f), "
           "old per-present reading %.1f%%: %s\n",
           scenario, speed, speed_lo, speed_hi, waiting, waiting_lo, waiting_hi, sampled, ok ? "ok" : "WRONG");
    fflush(stdout);
    _exit(ok ? 0 : 1);
}
