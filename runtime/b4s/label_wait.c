/* B4S, 2026-12-02: the game's waits for a GPU label, asleep instead of spinning.
 *
 * The main thread keeps one frame in flight: before it submits a frame it waits until the GPU has
 * written the previous frame's number to the frame label (sRender+0x11008c8 == +0x11008d0), in a
 * bare loop (mov edx, [rax]; cmp edx, ecx; jne) that was 67 % of its CPU in battle (B4S_JIT_PROFILE,
 * 2026-12-02): a big core at full clock doing nothing, heat that the frames then miss.
 * b4s/loader.c (sleep_on_gpu_labels) turns each such loop into a call of b4s_label_wait() through an
 * HLE stub. It returns once the 32-bit label equals the expected value (the loop's test exactly):
 * it re-reads the label for up to B4S_LABEL_SPIN_US (default 20 us; the label is often written
 * already or within microseconds), then sleeps on a futex on the label's address, B4S_LABEL_TIMEOUT_US
 * (default 1000 us) at a time, so a write nobody announces costs at most that much.
 * The renderer announces its EOP label writes: gpu/shadps4/video_core/amdgpu/liverpool.cpp SignalEop
 * calls b4s_label_written() after each one (a weak reference: builds without this file skip it),
 * and the adb test binary's fake GPU (b4s/gpu_headless.c) does the same. The futex is woken only
 * while someone waits (a counter), so EOP writes cost a fence and a load otherwise.
 * Every 5 s while waits happen, one log line: waits (already done / ended in the spin / slept /
 * "late": ended after a futex timeout, i.e. the write came without a wake), mean and max wait,
 * the share of the time spent waiting, and the wakes the writers issued.
 * B4S_LABEL_SLEEP=0 (b4s/loader.c) leaves the game's loops alone. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <limits.h>
#include <linux/futex.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "b4s_cpu.h"
#include "gpu_stall.h"
#include "log.h"
#include "input_latency.h" /* B4S, 2026-12-11 (b): b4s_lat_note_guest_wait */

static _Atomic int enabled;                      /* set once the stub exists, before the guest runs */
static uint64_t spin_ns = 20000, timeout_ns = 1000000;
static _Atomic uint32_t waiters;                 /* threads past the spin, in or about to enter the futex */

/* Since the last report. */
static _Atomic uint64_t st_waits, st_ready, st_spun, st_slept, st_late, st_wait_ns, st_max_ns;
static _Atomic uint64_t st_wakes, st_woken;
static _Atomic uint64_t next_report_ns, last_report_ns;
static _Atomic int futex_broken;

/* B4S, 2026-12-08: the waits past the spin now, for the stall snapshot (b4s_label_stall_report, gpu_stall.h). */
typedef struct {
    _Atomic int tid;
    const volatile uint32_t *_Atomic label;
    _Atomic uint32_t expected;
    _Atomic uint64_t since_ns, site;
} ActiveWait;
static ActiveWait active_waits[8];
/* cpu_fex.cpp: the import this thread is in and the guest address that called it (weak: test binaries). */
extern const char *b4s_cpu_current_hle(uint64_t *guest_call_site) __attribute__((weak));

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static long futex(const volatile uint32_t *address, int op, uint32_t value, const struct timespec *timeout) {
    return syscall(SYS_futex, address, op, value, timeout, NULL, 0);
}

static void report(uint64_t now) {
    uint64_t due = atomic_load_explicit(&next_report_ns, memory_order_relaxed);
    if (now < due || !atomic_compare_exchange_strong(&next_report_ns, &due, now + 5000000000ull)) return;
    const uint64_t since = atomic_exchange(&last_report_ns, now);
    const uint64_t waits = atomic_exchange(&st_waits, 0), ready = atomic_exchange(&st_ready, 0),
                   spun = atomic_exchange(&st_spun, 0), slept = atomic_exchange(&st_slept, 0),
                   late = atomic_exchange(&st_late, 0), wait_ns = atomic_exchange(&st_wait_ns, 0),
                   max_ns = atomic_exchange(&st_max_ns, 0), wakes = atomic_exchange(&st_wakes, 0),
                   woken = atomic_exchange(&st_woken, 0);
    if (!since || !waits) return; /* the first call only starts the clock */
    const double seconds = (double)(now - since) / 1e9;
    LOG_INFO("label",
             "GPU label waits: %llu in %.1f s (%llu already written, %llu in the spin, %llu slept, %llu late), "
             "mean %.2f ms, max %.2f ms, %.0f%% of the time; %llu wakes (%llu woke a thread)",
             (unsigned long long)waits, seconds, (unsigned long long)ready, (unsigned long long)spun,
             (unsigned long long)slept, (unsigned long long)late, (double)wait_ns / (double)waits / 1e6,
             (double)max_ns / 1e6, 100.0 * (double)wait_ns / 1e9 / seconds, (unsigned long long)wakes,
             (unsigned long long)woken);
}

/* Called from guest code (the HLE stub): returns when *label == expected. */
uint64_t b4s_label_wait(const volatile uint32_t *label, uint32_t expected) {
    const volatile _Atomic uint32_t *word = (const volatile _Atomic uint32_t *)label;
    atomic_fetch_add_explicit(&st_waits, 1, memory_order_relaxed);
    if (atomic_load_explicit(word, memory_order_acquire) == expected) {
        atomic_fetch_add_explicit(&st_ready, 1, memory_order_relaxed);
        report(now_ns());
        return expected;
    }
    const uint64_t start = now_ns();
    int spun = 0;
    for (unsigned n = 1;; ++n) {
        __asm__ volatile("yield" ::: "memory");
        if (atomic_load_explicit(word, memory_order_acquire) == expected) {
            spun = 1;
            break;
        }
        if (!(n & 31) && now_ns() - start >= spin_ns) break;
    }
    if (spun) {
        atomic_fetch_add_explicit(&st_spun, 1, memory_order_relaxed);
    } else {
        atomic_fetch_add_explicit(&st_slept, 1, memory_order_relaxed);
        /* Announce the waiter before the last look at the label; the writer stores, fences, then
         * reads the counter (b4s_label_written), so one of the two sees the other. */
        atomic_fetch_add_explicit(&waiters, 1, memory_order_seq_cst);
        atomic_thread_fence(memory_order_seq_cst);
        int timed_out = 0;
        /* B4S, 2026-12-08: this wait in the stall snapshot's list. */
        ActiveWait *mine = NULL;
        for (unsigned i = 0; i < sizeof active_waits / sizeof active_waits[0] && !mine; ++i) {
            int none = 0;
            if (atomic_compare_exchange_strong(&active_waits[i].tid, &none, -1)) mine = &active_waits[i];
        }
        if (mine) {
            uint64_t site = 0;
            if (b4s_cpu_current_hle) b4s_cpu_current_hle(&site);
            atomic_store(&mine->label, label);
            atomic_store(&mine->expected, expected);
            atomic_store(&mine->since_ns, start);
            atomic_store(&mine->site, site);
            atomic_store(&mine->tid, (int)gettid());
        }
        /* B4S: 3 s without any GPU progress, the app in front, is a GPU stall ("GPU macet", gpu_stall.c). */
        B4sStallWatch watch;
        b4s_stall_watch_begin(&watch);
        for (;;) {
            const uint32_t seen = atomic_load_explicit(word, memory_order_seq_cst);
            if (seen == expected) break;
            b4s_stall_watch_check(&watch, "a GPU label the game waits for");
            if (atomic_load_explicit(&futex_broken, memory_order_relaxed)) {
                const struct timespec nap = {0, 100000}; /* 0.1 ms polls */
                nanosleep(&nap, NULL);
                continue;
            }
            const struct timespec timeout = {(time_t)(timeout_ns / 1000000000ull), (long)(timeout_ns % 1000000000ull)};
            timed_out = 0;
            if (futex(label, FUTEX_WAIT_PRIVATE, seen, &timeout) == -1) {
                if (errno == ETIMEDOUT) {
                    timed_out = 1;
                } else if (errno != EAGAIN && errno != EINTR) { /* EFAULT, EINVAL (unaligned), ENOSYS */
                    if (!atomic_exchange(&futex_broken, 1))
                        LOG_WARN("label", "futex wait on %p failed (errno %d): polling every 0.1 ms instead", (const void *)label,
                                 errno);
                }
            }
        }
        atomic_fetch_sub_explicit(&waiters, 1, memory_order_release);
        if (timed_out) atomic_fetch_add_explicit(&st_late, 1, memory_order_relaxed);
        if (mine) atomic_store(&mine->tid, 0);
        b4s_stall_watch_end(&watch, "a GPU label the game waits for");
    }
    const uint64_t now = now_ns(), waited = now - start;
    atomic_fetch_add_explicit(&st_wait_ns, waited, memory_order_relaxed);
    b4s_lat_note_guest_wait((int64_t)waited); /* B4S, 2026-12-11 (b): a wait for the GPU, out of B4S_INPUT_JIT's lead */
    uint64_t max = atomic_load_explicit(&st_max_ns, memory_order_relaxed);
    while (waited > max && !atomic_compare_exchange_weak(&st_max_ns, &max, waited)) {
    }
    report(now);
    return expected;
}

/* B4S, 2026-12-08: for the stall snapshot (gpu_stall.c): each label wait in progress, the value it waits for and
 * the value there now. A label that never comes and the renderer's EOP labels (the "GPU:" part of the snapshot:
 * written, pending) together tell a label never queued from one queued and not reached. */
void b4s_label_stall_report(void) {
    const uint64_t now = now_ns();
    unsigned shown = 0;
    for (unsigned i = 0; i < sizeof active_waits / sizeof active_waits[0]; ++i) {
        const int tid = atomic_load(&active_waits[i].tid);
        if (tid <= 0) continue;
        const volatile uint32_t *label = atomic_load(&active_waits[i].label);
        const uint32_t expected = atomic_load(&active_waits[i].expected);
        uint32_t value = 0;
        const int readable = b4s_stall_peek((const void *)label, &value, sizeof value);
        const uint64_t since = atomic_load(&active_waits[i].since_ns);
        b4s_stall_printf("label wait: thread %d (guest call site 0x%llx) waits for the frame label at %p to read %u "
                         "(0x%x); it reads %s%u (0x%x), %s, for %.1f s",
                         tid, (unsigned long long)atomic_load(&active_waits[i].site), (const void *)label, expected, expected,
                         readable ? "" : "(unreadable) ", value, value,
                         value == expected ? "met (the wake was lost)"
                         : (int32_t)(expected - value) > 0 ? "behind: the frame before is not written yet"
                                                            : "past it (a later frame's)",
                         now > since ? (double)(now - since) / 1e9 : 0.0);
        ++shown;
    }
    b4s_stall_printf("label waits: %u in progress; %u waiters on the futex, futex %s; label writes woke threads %llu times "
                     "since the last 5 s report",
                     shown, (unsigned)atomic_load(&waiters), atomic_load(&futex_broken) ? "broken (polling)" : "fine",
                     (unsigned long long)atomic_load(&st_woken));
}

/* The renderer, after writing a label of num_bytes (4 or 8) at address. */
void b4s_label_written(void *address, uint32_t num_bytes) {
    b4s_gpu_progress(); /* a label the GPU side wrote (gpu_stall.c) */
    if (!atomic_load_explicit(&enabled, memory_order_relaxed)) return;
    atomic_thread_fence(memory_order_seq_cst); /* the label's store before the read of the counter */
    if (!atomic_load_explicit(&waiters, memory_order_relaxed)) return;
    long woken = futex((const volatile uint32_t *)address, FUTEX_WAKE_PRIVATE, INT_MAX, NULL);
    if (num_bytes == 8) { /* a 64-bit label: a waiter may watch either half */
        const long high = futex((const volatile uint32_t *)((char *)address + 4), FUTEX_WAKE_PRIVATE, INT_MAX, NULL);
        woken = woken > 0 ? woken + (high > 0 ? high : 0) : high;
    }
    atomic_fetch_add_explicit(&st_wakes, 1, memory_order_relaxed);
    if (woken > 0) atomic_fetch_add_explicit(&st_woken, (uint64_t)woken, memory_order_relaxed);
}

static uint64_t env_us(const char *name, uint64_t fallback, uint64_t low, uint64_t high) {
    const char *env = getenv(name);
    if (!env || !*env) return fallback;
    char *end;
    const unsigned long long value = strtoull(env, &end, 10);
    if (end == env) return fallback;
    return value < low ? low : value > high ? high : value;
}

/* For b4s/loader.c: the guest address of the stub that calls b4s_label_wait (0 if the stub table is
 * full). Reads the tunables; from then on the renderer's label writes wake waiters. */
uint64_t b4s_label_wait_stub(void) {
    static uint64_t stub;
    if (stub) return stub;
    spin_ns = env_us("B4S_LABEL_SPIN_US", 20, 0, 1000) * 1000;
    timeout_ns = env_us("B4S_LABEL_TIMEOUT_US", 1000, 100, 20000) * 1000;
    stub = b4s_host_stub((const void *)b4s_label_wait, "b4s_label_wait");
    b4s_stall_snapshot_selftest(); /* B4S, 2026-12-08: B4S_STALL_SNAPSHOT_AT (gpu_stall.h) */
    if (stub) {
        atomic_store(&enabled, 1);
        printf("B4S: GPU label wait: spin %llu us, then futex sleeps of %llu us (B4S_LABEL_SPIN_US, B4S_LABEL_TIMEOUT_US)\n",
               (unsigned long long)(spin_ns / 1000), (unsigned long long)(timeout_ns / 1000));
    }
    return stub;
}
