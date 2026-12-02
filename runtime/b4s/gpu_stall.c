/* B4S-Android (GPL-2.0-or-later): "GPU macet", a wait for the GPU over 3 s (gpu_stall.h).
 *
 * The game's waits for a GPU label (b4s/label_wait.c) and the renderer's waits for a submission
 * (gpu/.../vk_semaphore.cpp) call b4s_gpu_stall_note once a wait passes B4S_GPU_STALL_NS. A tester's
 * Adreno 830 with the bundled Turnip (Mesa's young a8xx support) stalled 3.5-11.6 s at a time before the
 * first movie (2026-12-02): this says so in one clear line with the driver in use, and leaves
 * <B4S_PRIVATE_DIR>/gpu_stall.txt (pid, driver, what, seconds, count) for the launcher, which suggests
 * the other driver at its next start (CrashReport.java). Waits that span a trip to the background do not
 * count: there the game holds its frames on purpose (gpu/shim/window.cpp WaitWhileBackground). */
#define _GNU_SOURCE
#include "gpu_stall.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* gpu/shim/window.cpp: the app's background trips * 2, plus 1 while in the background (absent in the adb
 * test binaries without the renderer). */
extern uint32_t bbgpu_android_background_epoch(void) __attribute__((weak));

static _Atomic uint32_t stalls;
static _Atomic uint64_t worst_ns;
static _Atomic uint64_t progress;

void b4s_gpu_progress(void) {
    atomic_fetch_add_explicit(&progress, 1, memory_order_relaxed);
}

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

uint32_t b4s_gpu_stall_epoch(void) {
    return bbgpu_android_background_epoch ? bbgpu_android_background_epoch() : 0;
}

int b4s_gpu_stall_counts(uint32_t epoch_at_start) {
    const uint32_t now = b4s_gpu_stall_epoch();
    return now == epoch_at_start && !(now & 1);
}

/* "Turnip (libvulkan_freedreno.so)", a custom driver, or the phone's own. */
static const char *driver(char *buf, size_t size, const char **kind) {
    const char *path = getenv("B4S_GPU_DRIVER");
    if (!path || !*path) {
        *kind = "system";
        snprintf(buf, size, "the phone's own driver");
        return buf;
    }
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    *kind = !strncmp(name, "custom_", 7) ? "custom" : "turnip";
    snprintf(buf, size, "%s (%s)", !strncmp(name, "custom_", 7) ? "a custom driver" : "the bundled Turnip", name);
    return buf;
}

static void write_marker(const char *what, const char *kind, const char *label, uint64_t waited_ns, uint32_t count) {
    const char *dir = getenv("B4S_PRIVATE_DIR");
    if (!dir || !*dir) return;
    char path[1024], tmp[1100];
    snprintf(path, sizeof path, "%s/gpu_stall.txt", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    uint64_t worst = atomic_load(&worst_ns);
    if (waited_ns > worst) worst = waited_ns;
    fprintf(f, "pid=%d\ndriver=%s\ndriver_name=%s\nwhat=%s\nseconds=%.1f\ncount=%u\n", (int)getpid(), kind, label, what,
            (double)worst / 1e9, (unsigned)count);
    fclose(f);
    rename(tmp, path);
}

void b4s_gpu_stall_note(const char *what, uint64_t waited_ns) {
    const uint32_t n = atomic_fetch_add(&stalls, 1) + 1;
    uint64_t worst = atomic_load(&worst_ns);
    while (waited_ns > worst && !atomic_compare_exchange_weak(&worst_ns, &worst, waited_ns)) {
    }
    char label[300];
    const char *kind;
    driver(label, sizeof label, &kind);
    if (n <= 3 || n % 10 == 0) {
        printf("GPU macet (GPU stall %u): %s has taken %.1f s so far; driver: %s. If this repeats, try the other "
               "GPU driver (launcher: Pengaturan > Driver GPU)\n",
               (unsigned)n, what, (double)waited_ns / 1e9, label);
        fflush(stdout);
    }
    write_marker(what, kind, label, waited_ns, n);
}

void b4s_stall_watch_begin(B4sStallWatch *w) {
    w->epoch = b4s_gpu_stall_epoch();
    w->start_ns = w->window_ns = now_ns();
    w->window_count = atomic_load_explicit(&progress, memory_order_relaxed);
    w->noted = 0;
}

/* A window of 3 s with no progress, the app in front all along, is a stall. Progress (or a trip to the
 * background) starts a new window. */
int b4s_stall_watch_check(B4sStallWatch *w, const char *what) {
    if (w->noted) return 0;
    const uint64_t now = now_ns();
    if (now - w->window_ns < B4S_GPU_STALL_NS) return 0;
    const uint64_t count = atomic_load_explicit(&progress, memory_order_relaxed);
    if (count == w->window_count && b4s_gpu_stall_counts(w->epoch)) {
        w->noted = 1;
        b4s_gpu_stall_note(what, now - w->start_ns);
        return 1;
    }
    w->epoch = b4s_gpu_stall_epoch();
    w->window_ns = now;
    w->window_count = count;
    return 0;
}

void b4s_stall_watch_end(const B4sStallWatch *w, const char *what) {
    if (w->noted) b4s_gpu_stall_recovered(what, now_ns() - w->start_ns);
}

void b4s_gpu_stall_recovered(const char *what, uint64_t waited_ns) {
    static _Atomic uint32_t told;
    if (atomic_fetch_add(&told, 1) < 3) {
        printf("GPU macet: %s went on after %.1f s\n", what, (double)waited_ns / 1e9);
        fflush(stdout);
    }
    uint64_t worst = atomic_load(&worst_ns);
    while (waited_ns > worst && !atomic_compare_exchange_weak(&worst_ns, &worst, waited_ns)) {
    }
    char label[300];
    const char *kind;
    driver(label, sizeof label, &kind);
    write_marker(what, kind, label, waited_ns, atomic_load(&stalls)); /* the stall's full length */
}
