/* B4S-Android (GPL-2.0-or-later): input -> screen latency per frame ("Input latency:" line) and B4S_INPUT_JIT.
 * See input_latency.h and docs/research/input-latency-2026-12-10.md.
 *
 * B4S, 2026-12-10 (agent INPUTLAT). Cheap by design: a ring of 64 frame records written with relaxed atomics by the
 * thread of each stage (the game's main thread at its read and its SubmitAndFlip, the GPU path at the flip, the
 * VideoOut present thread at the cap, the swap thread at the present and at display timing, the GPU watch), sums
 * and maxima added when a frame completes a stage, one line every 5 s from the present thread. No lock on any of
 * those paths except B4S_INPUT_JIT's own (a few times a frame, never contended for long).
 *
 * B4S, 2026-12-11 (docs/research/input-latency-2026-12-11.md): B4S_INPUT_JIT is on by default as a part of low latency
 * mode (B4S_LOW_LATENCY; B4S_INPUT_JIT=0 or B4S_LOW_LATENCY_OFF=jit leaves it out), behind a guard (input_jit.h
 * B4sJitGuard): 5 s windows with over 5 % of the frames late after a read that waited pause the waits for 30 s, the
 * third such window within 10 minutes turns the JIT off for the session. B4S_INPUT_JIT_GUARD=0: no guard (A/B).
 *
 * B4S, 2026-12-11 (docs/research/input-latency-2026-12-11b.md): 1.1.1-dev17 never waited on a phone (POCO F4 at its
 * 30 cap: "waited 0.0 ms a read" in 212 of 212 windows, lead 96-114 ms): the lead held the queue it was meant to drain.
 * Now the lead is the work alone (input_jit.h b4s_jit_lead): the guest's waits for the GPU queue between a pass's read
 * and its SubmitAndFlip are taken out (b4s_lat_note_guest_wait from gnmdriver.cpp WaitPreviousFrame / WaitGpuIdle and
 * label_wait.c), the low-latency hold is left out (the frame's ready time, b4s_lat_note_ready, not its queued time), and
 * the GPU watch gets the frame at PrepareFrame, before the hold and the cap (driver.cpp), not at its present. The JIT's
 * numbers have a line of their own ("Input JIT:"), the "Input latency:" line keeps the wait. */
#define _GNU_SOURCE
#include "input_latency.h"
#include "input_jit.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RING 64u

typedef struct {
    _Atomic uint32_t seq;
    _Atomic int64_t read;      /* the read this frame carries (the second submit after it) */
    _Atomic int64_t pass_read; /* the read of the pass that submits this frame (before the submit) */
    _Atomic int64_t press;     /* the earliest event time of a press first reported by `read` (0: none) */
    _Atomic int64_t submit, ready, queued, release, present_start, present_end, gpu_done;
    _Atomic int32_t late;
    _Atomic int32_t noted; /* bit 0: the JIT's margin saw it */
    _Atomic int32_t pass_waited; /* B4S, 2026-12-11: the read of the pass that submits it waited (the JIT's guard) */
    /* B4S, 2026-12-11 (b): the guest's queue waits (b4s_lat_note_guest_wait) up to its pass's read, then those between
     * that read and its SubmitAndFlip */
    _Atomic int64_t pass_wait0, blocked;
} FrameRec;

static FrameRec ring[RING];

int64_t b4s_lat_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

#define LD(x) atomic_load_explicit(&(x), memory_order_relaxed)
#define ST(x, v) atomic_store_explicit(&(x), (v), memory_order_relaxed)

static FrameRec *rec(uint32_t seq) {
    if (!seq) return NULL;
    FrameRec *r = &ring[seq % RING];
    return LD(r->seq) == seq ? r : NULL;
}

/* Only the game's main thread claims a record (at a read or at its submit); everyone else writes it after. */
static FrameRec *claim(uint32_t seq) {
    FrameRec *r = &ring[seq % RING];
    if (LD(r->seq) == seq) return r;
    ST(r->read, 0);
    ST(r->pass_read, 0);
    ST(r->press, 0);
    ST(r->submit, 0);
    ST(r->ready, 0);
    ST(r->queued, 0);
    ST(r->release, 0);
    ST(r->present_start, 0);
    ST(r->present_end, 0);
    ST(r->gpu_done, 0);
    ST(r->late, 0);
    ST(r->noted, 0);
    ST(r->pass_waited, 0);
    ST(r->pass_wait0, 0);
    ST(r->blocked, 0);
    atomic_store_explicit(&r->seq, seq, memory_order_release);
    return r;
}

/* A sum, a count and a maximum (ns), added to from any thread and taken by the report. */
typedef struct {
    _Atomic int64_t sum, max;
    _Atomic uint32_t n;
} Acc;

static void acc_add(Acc *a, int64_t v) {
    if (v < 0) v = 0;
    atomic_fetch_add_explicit(&a->sum, v, memory_order_relaxed);
    atomic_fetch_add_explicit(&a->n, 1, memory_order_relaxed);
    int64_t m = LD(a->max);
    while (v > m && !atomic_compare_exchange_weak_explicit(&a->max, &m, v, memory_order_relaxed, memory_order_relaxed)) {
    }
}

typedef struct {
    double mean, max;
    uint32_t n;
} Taken;

static Taken acc_take(Acc *a) {
    Taken t;
    t.n = atomic_exchange_explicit(&a->n, 0, memory_order_relaxed);
    const int64_t s = atomic_exchange_explicit(&a->sum, 0, memory_order_relaxed);
    t.max = (double)atomic_exchange_explicit(&a->max, 0, memory_order_relaxed) / 1e6;
    t.mean = t.n ? (double)s / t.n / 1e6 : 0.0;
    return t;
}

/* The chain, per frame (read: the read the frame carries). */
static Acc a_read_submit, a_submit_ready, a_ready_queued, a_queued_release, a_release_present, a_present_shown;
static Acc a_read_present, a_read_shown, a_ahead;
/* Presses. */
static Acc a_press_read, a_press_present, a_press_shown;
/* B4S_INPUT_JIT. */
static Acc a_wait;
static _Atomic uint32_t c_reads, c_late, c_frames_jit;
static _Atomic uint32_t c_late_waited; /* B4S, 2026-12-11: late frames whose pass's read waited (the guard) */
/* B4S, 2026-12-11 (b): the guest's waits for the GPU queue, all threads (ns), and per frame: blocked between the read and
 * the SubmitAndFlip, and the lead's two parts */
static _Atomic int64_t guest_wait_total;
static Acc a_blocked, a_lead_main, a_lead_path;

static _Atomic uint32_t submits, released, presented, last_presented;
static _Atomic int64_t next_slot, slot_period;
static char read_thread[32] = "?", submit_thread[32] = "?";
/* The thread that submits the frames (the game's main loop, 0x13f0, also reads the pad): only its reads wait. */
static _Atomic uintptr_t submit_tid;
static _Atomic int thread_names_differ;
static _Atomic unsigned long long total_frames, total_shown;
static _Atomic int64_t total_read_shown, total_read_present;

static __thread uint32_t t_flip;
static __thread int64_t t_event_ns;
static __thread int32_t t_waited; /* B4S, 2026-12-11: this thread's last read waited (b4s_lat_read_begin) */

/* B4S_INPUT_JIT ------------------------------------------------------------------------------------------------- */
static pthread_once_t jit_once = PTHREAD_ONCE_INIT;
static int jit_on;
static pthread_mutex_t jit_lock = PTHREAD_MUTEX_INITIALIZER;
static B4sJitMargin jit_margin;   /* under jit_lock */
static B4sJitBinding jit_binding; /* under jit_lock */
static _Atomic int64_t jit_lead[B4S_JIT_WINDOW];
static _Atomic uint32_t jit_lead_n;
static int64_t jit_prev_read; /* game's main thread only */
static _Atomic int64_t jit_last_lead, jit_last_margin;
static B4sJitGuard jit_guard; /* B4S, 2026-12-11: under jit_lock */
static int jit_guard_on = 1;
static int64_t jit_off_at;    /* under jit_lock: when the guard turned it off */
static int64_t jit_start_ns;
/* B4S, 2026-12-11: the cap binds now (and the guard has not turned the JIT off): only then does the GPU watch run
 * (b4s_lat_jit_watch_gpu), so a phone slower than its cap never starts it; each time the cap starts to bind again the
 * leads are measured afresh (a scene's leads are not carried into the next one), and no read waits before
 * B4S_JIT_MIN_LEADS of them. */
static _Atomic int jit_watching;
#define B4S_JIT_MIN_LEADS 16u

/* B4S, 2026-12-11: on by default with low latency mode (the launcher's "Mode latensi rendah", B4S_LOW_LATENCY), as its
 * part "jit"; B4S_INPUT_JIT=0/1 decides on its own. Never with frame generation (its presents pace the frames). */
static void jit_init(void) {
    const char *v = getenv("B4S_INPUT_JIT");
    const char *fg = getenv("B4S_FRAMEGEN");
    const char *ll = getenv("B4S_LOW_LATENCY");
    const char *parts_off = getenv("B4S_LOW_LATENCY_OFF");
    const int framegen = fg && fg[0] == '1';
    const char *why;
    int want;
    if (v && *v) {
        want = v[0] == '1';
        why = want ? "B4S_INPUT_JIT=1" : "B4S_INPUT_JIT=0";
    } else if (ll && ll[0] == '0') {
        want = 0;
        why = "low latency mode off, B4S_LOW_LATENCY=0";
    } else if (parts_off && strstr(parts_off, "jit")) {
        want = 0;
        why = "B4S_LOW_LATENCY_OFF names jit";
    } else {
        want = 1;
        why = "a part of low latency mode; B4S_INPUT_JIT=0 or B4S_LOW_LATENCY_OFF=jit leaves it out";
    }
    jit_on = want && !framegen;
    const char *g = getenv("B4S_INPUT_JIT_GUARD");
    jit_guard_on = !(g && g[0] == '0');
    jit_start_ns = b4s_lat_now();
    if (jit_on)
        printf("B4S: B4S_INPUT_JIT on (%s): with a frame cap that binds, the game's pad read waits until the frame "
               "submitted after it can still make its cap slot (the frames queued in front of it drain; \"Input "
               "latency:\" line); guard %s\n", why,
               jit_guard_on ? "on (5 s with over 5 % of the frames late after a waiting read: the waits rest 30 s; the "
                              "third time within 10 min: off for the session; B4S_INPUT_JIT_GUARD=0 turns the guard off)"
                            : "off (B4S_INPUT_JIT_GUARD=0)");
    else
        printf("B4S: B4S_INPUT_JIT off (%s)\n", want ? "not with frame generation: its presents pace the frames" : why);
}

int b4s_lat_jit_enabled(void) {
    pthread_once(&jit_once, jit_init);
    return jit_on;
}

int b4s_lat_jit_watch_gpu(void) {
    return b4s_lat_jit_enabled() && LD(jit_watching);
}

static void jit_note_late(FrameRec *r) {
    /* Once per frame, when both its release and its GPU work are known. */
    const int64_t release = LD(r->release), gpu = LD(r->gpu_done);
    if (!release || !gpu) return;
    if (atomic_fetch_or_explicit(&r->noted, 1, memory_order_relaxed) & 1) return;
    const int late = LD(r->late) || gpu > release + 500000;
    if (late) atomic_fetch_add_explicit(&c_late, 1, memory_order_relaxed);
    if (late && LD(r->pass_waited)) atomic_fetch_add_explicit(&c_late_waited, 1, memory_order_relaxed);
    pthread_mutex_lock(&jit_lock);
    b4s_jit_margin_note(&jit_margin, late, LD(slot_period));
    pthread_mutex_unlock(&jit_lock);
}

static int64_t jit_wait(int64_t now) {
    const int64_t period = LD(slot_period), slot = LD(next_slot);
    int64_t lead = 0;
    const uint32_t n = LD(jit_lead_n) < B4S_JIT_WINDOW ? LD(jit_lead_n) : B4S_JIT_WINDOW;
    for (uint32_t i = 0; i < n; ++i) {
        const int64_t v = LD(jit_lead[i]);
        if (v > lead) lead = v;
    }
    B4sJitIn in;
    memset(&in, 0, sizeof in);
    in.now = now;
    in.prev_read = jit_prev_read;
    in.next_slot = slot;
    in.period = period;
    in.ahead = (int32_t)(LD(submits) - LD(released));
    in.lead = lead;
    pthread_mutex_lock(&jit_lock);
    if (jit_margin.margin < b4s_jit_margin_floor(period)) jit_margin.margin = b4s_jit_margin_floor(period);
    in.margin = jit_margin.margin;
    in.binding = b4s_jit_binding(&jit_binding);
    const int allowed = b4s_jit_guard_allows(&jit_guard, now); /* B4S, 2026-12-11: resting or off: no wait */
    pthread_mutex_unlock(&jit_lock);
    if (!allowed) return 0;
    in.stretch_pm = 60;
    in.max_wait = period > 0 && 2 * period < 50000000 ? 2 * period : 50000000;
    ST(jit_last_lead, lead);
    ST(jit_last_margin, in.margin);
    if (lead <= 0 || LD(jit_lead_n) < B4S_JIT_MIN_LEADS) return 0; /* not enough frames measured yet */
    return b4s_jit_wait_ns(&in);
}

/* Stages ---------------------------------------------------------------------------------------------------------- */
uint32_t b4s_lat_note_submit(void) {
    const uint32_t seq = atomic_fetch_add_explicit(&submits, 1, memory_order_relaxed) + 1;
    FrameRec *r = claim(seq);
    const int64_t now = b4s_lat_now();
    ST(r->submit, now);
    if (LD(r->pass_read)) { /* B4S, 2026-12-11 (b): the guest's queue waits since the pass's read */
        int64_t blocked = LD(guest_wait_total) - LD(r->pass_wait0);
        if (blocked < 0) blocked = 0;
        if (blocked > now - LD(r->pass_read)) blocked = now - LD(r->pass_read);
        ST(r->blocked, blocked);
        acc_add(&a_blocked, blocked);
    }
    const int64_t read = LD(r->read);
    if (read) acc_add(&a_read_submit, now - read);
    if (submit_thread[0] == '?') {
#if defined(__ANDROID__) || defined(__linux__)
        pthread_getname_np(pthread_self(), submit_thread, sizeof submit_thread);
#endif
    }
    ST(submit_tid, (uintptr_t)pthread_self());
    return seq;
}

void b4s_lat_set_flip(uint32_t seq) { t_flip = seq; }

uint32_t b4s_lat_take_flip(void) {
    const uint32_t seq = t_flip;
    t_flip = 0;
    return seq;
}

void b4s_lat_note_ready(uint32_t seq, int64_t ready_ns) {
    FrameRec *r = rec(seq);
    if (r) ST(r->ready, ready_ns);
}

void b4s_lat_note_guest_wait(int64_t ns) {
    if (ns > 0) atomic_fetch_add_explicit(&guest_wait_total, ns, memory_order_relaxed);
}

void b4s_lat_note_flip(uint32_t seq, int64_t ready_ns, int64_t queued_ns) {
    FrameRec *r = rec(seq);
    if (!r) return;
    ST(r->ready, ready_ns);
    ST(r->queued, queued_ns);
    const int64_t submit = LD(r->submit);
    if (submit) acc_add(&a_submit_ready, ready_ns - submit);
    acc_add(&a_ready_queued, queued_ns - ready_ns);
}

void b4s_lat_note_release(uint32_t seq, int64_t release_ns, int late) {
    if (!seq) return;
    atomic_fetch_add_explicit(&released, 1, memory_order_relaxed);
    FrameRec *r = rec(seq);
    if (!r) return;
    ST(r->late, late);
    ST(r->release, release_ns);
    const int64_t queued = LD(r->queued);
    if (queued) acc_add(&a_queued_release, release_ns - queued);
    if (b4s_lat_jit_enabled()) {
        pthread_mutex_lock(&jit_lock);
        b4s_jit_binding_note(&jit_binding, late);
        const int watch = b4s_jit_binding(&jit_binding) && !jit_guard.off;
        pthread_mutex_unlock(&jit_lock);
        if (watch && !LD(jit_watching)) ST(jit_lead_n, 0); /* B4S, 2026-12-11: the cap binds again: fresh leads */
        ST(jit_watching, watch);
        jit_note_late(r);
    }
}

void b4s_lat_note_slot(int64_t next_slot_ns, int64_t period_ns) {
    ST(next_slot, next_slot_ns);
    ST(slot_period, period_ns);
}

void b4s_lat_note_present(uint32_t seq, int64_t start_ns, int64_t end_ns) {
    if (!seq) return;
    atomic_fetch_add_explicit(&presented, 1, memory_order_relaxed);
    ST(last_presented, seq);
    FrameRec *r = rec(seq);
    if (!r) return;
    ST(r->present_start, start_ns);
    ST(r->present_end, end_ns);
    const int64_t release = LD(r->release), read = LD(r->read), press = LD(r->press);
    if (release) acc_add(&a_release_present, end_ns - release);
    if (read) {
        acc_add(&a_read_present, end_ns - read);
        atomic_fetch_add_explicit(&total_frames, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&total_read_present, end_ns - read, memory_order_relaxed);
    }
    if (press) acc_add(&a_press_present, end_ns - press);
}

void b4s_lat_note_gpu_done(uint32_t seq, int64_t ns) {
    FrameRec *r = rec(seq);
    if (!r) return;
    ST(r->gpu_done, ns);
    /* The JIT's lead, the work alone (input_jit.h b4s_jit_lead; B4S, 2026-12-11 (b)): the pass's read -> its submit less
     * the guest's queue waits in it, then the GPU path's turn (the submit, or the previous frame queued) -> ready (before
     * the hold) or its GPU work done. */
    const int64_t pass_read = LD(r->pass_read), submit = LD(r->submit), ready = LD(r->ready);
    if (pass_read && submit && ready) {
        FrameRec *p = rec(seq - 1);
        const int64_t prev_queued = p ? LD(p->queued) : 0, blocked = LD(r->blocked);
        const int64_t lead = b4s_jit_lead(pass_read, submit, blocked, prev_queued, ready, ns);
        acc_add(&a_lead_main, submit - pass_read - blocked);
        acc_add(&a_lead_path, lead - (submit - pass_read - blocked > 0 ? submit - pass_read - blocked : 0));
        if (lead > 0 && lead < 500000000) {
            const uint32_t i = atomic_fetch_add_explicit(&jit_lead_n, 1, memory_order_relaxed);
            ST(jit_lead[i % B4S_JIT_WINDOW], lead);
            /* the counter only says how many slots are filled */
            if (i + 1 > 2 * B4S_JIT_WINDOW) atomic_fetch_sub_explicit(&jit_lead_n, B4S_JIT_WINDOW, memory_order_relaxed);
        }
    }
    jit_note_late(r);
}

void b4s_lat_note_shown(int64_t returned_ns, int64_t shown_ns) {
    /* The present whose call contained the swapchain's return time: one of the last few presented. */
    const uint32_t last = LD(last_presented);
    for (uint32_t k = 0; k < 8 && last > k; ++k) {
        FrameRec *r = rec(last - k);
        if (!r) continue;
        const int64_t s = LD(r->present_start), e = LD(r->present_end);
        if (!s || returned_ns < s || returned_ns > e) continue;
        acc_add(&a_present_shown, shown_ns - e);
        const int64_t read = LD(r->read), press = LD(r->press);
        if (read) {
            acc_add(&a_read_shown, shown_ns - read);
            atomic_fetch_add_explicit(&total_shown, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&total_read_shown, shown_ns - read, memory_order_relaxed);
        }
        if (press) acc_add(&a_press_shown, shown_ns - press);
        return;
    }
}

/* The read ------------------------------------------------------------------------------------------------------ */
int64_t b4s_lat_read_begin(void) {
    int64_t now = b4s_lat_now();
    /* Only the reads of the thread that also submits the frames: the model behind the wait (a read, the rest of the
     * pass, the next pass's SubmitAndFlip) holds there; a read from another thread never waits. */
    if (b4s_lat_jit_enabled() && LD(submit_tid) == (uintptr_t)pthread_self()) {
        const int64_t wait = jit_wait(now);
        if (wait > 0) {
            const int64_t until = now + wait;
            struct timespec ts = {(time_t)(until / 1000000000), (long)(until % 1000000000)};
            while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {
            }
            now = b4s_lat_now();
        }
        t_waited = wait > 500000;
        acc_add(&a_wait, wait);
        atomic_fetch_add_explicit(&c_frames_jit, 1, memory_order_relaxed);
        jit_prev_read = now;
    }
    return now;
}

void b4s_lat_note_read(int64_t read_ns, const int64_t *press_event_ns, int presses) {
    atomic_fetch_add_explicit(&c_reads, 1, memory_order_relaxed);
    const uint32_t c = LD(submits);
    FrameRec *pass = claim(c + 1); /* submitted at the end of this pass: the previous pass's read */
    ST(pass->pass_read, read_ns);
    ST(pass->pass_waited, t_waited); /* B4S, 2026-12-11: this read's wait is what can make that frame late */
    ST(pass->pass_wait0, LD(guest_wait_total)); /* B4S, 2026-12-11 (b): the queue waits from here count as blocked */
    t_waited = 0;
    FrameRec *own = claim(c + 2); /* this read's frame */
    if (!LD(own->read)) ST(own->read, read_ns);
    int64_t earliest = 0;
    for (int i = 0; i < presses; ++i) {
        const int64_t e = press_event_ns[i] && press_event_ns[i] <= read_ns ? press_event_ns[i] : read_ns;
        acc_add(&a_press_read, read_ns - e);
        if (!earliest || e < earliest) earliest = e;
    }
    if (earliest && (!LD(own->press) || earliest < LD(own->press))) ST(own->press, earliest);
    acc_add(&a_ahead, (int64_t)(c - LD(presented)) * 1000000); /* frames, in the ms field's unit */
    if (read_thread[0] == '?') {
#if defined(__ANDROID__) || defined(__linux__)
        pthread_getname_np(pthread_self(), read_thread, sizeof read_thread);
#endif
    }
    if (submit_thread[0] != '?' && strcmp(read_thread, submit_thread) != 0) ST(thread_names_differ, 1);
}

void b4s_lat_set_event_time(int64_t event_ns) { t_event_ns = event_ns; }

int64_t b4s_lat_take_event_time(int64_t now_ns) {
    const int64_t e = t_event_ns;
    t_event_ns = 0;
    return e > 0 && e <= now_ns && now_ns - e < 100000000 ? e : now_ns;
}

/* The line --------------------------------------------------------------------------------------------------- */
void b4s_lat_report(double seconds) {
    const Taken rs = acc_take(&a_read_submit), sr = acc_take(&a_submit_ready), rq = acc_take(&a_ready_queued),
                qr = acc_take(&a_queued_release), rp = acc_take(&a_release_present), ps = acc_take(&a_present_shown),
                tp = acc_take(&a_read_present), ts = acc_take(&a_read_shown), ah = acc_take(&a_ahead),
                pr = acc_take(&a_press_read), pp = acc_take(&a_press_present), pz = acc_take(&a_press_shown),
                wt = acc_take(&a_wait), bl = acc_take(&a_blocked), lm = acc_take(&a_lead_main),
                lp = acc_take(&a_lead_path);
    const uint32_t reads = atomic_exchange_explicit(&c_reads, 0, memory_order_relaxed);
    const uint32_t late = atomic_exchange_explicit(&c_late, 0, memory_order_relaxed);
    const uint32_t jit_frames = atomic_exchange_explicit(&c_frames_jit, 0, memory_order_relaxed);
    const uint32_t late_waited = atomic_exchange_explicit(&c_late_waited, 0, memory_order_relaxed);
    if (!tp.n || seconds <= 0) return;
    /* B4S, 2026-12-11: the guard (input_jit.h B4sJitGuard) on this window */
    char guard[96] = "";
    if (b4s_lat_jit_enabled()) {
        const int64_t now = b4s_lat_now();
        int tripped = 0;
        uint32_t trips = 0;
        int64_t rest_s = 0;
        int off = 0;
        pthread_mutex_lock(&jit_lock);
        if (jit_guard_on) {
            tripped = b4s_jit_guard_window(&jit_guard, now, tp.n, late_waited, (int64_t)(wt.mean * 1e6));
            if (tripped == 2) jit_off_at = now;
        }
        trips = jit_guard.trips;
        off = jit_guard.off;
        rest_s = jit_guard.rest_until > now ? (jit_guard.rest_until - now + 999999999) / 1000000000 : 0;
        pthread_mutex_unlock(&jit_lock);
        if (tripped == 1)
            printf("B4S: B4S_INPUT_JIT guard: %u of %u frames late after a read that waited in %.1f s: the waits rest "
                   "for 30 s (trip %u; the third within 10 minutes turns it off)\n", late_waited, tp.n, seconds, trips);
        else if (tripped == 2)
            printf("B4S: B4S_INPUT_JIT guard: %u of %u frames late after a read that waited in %.1f s, trip %u within 10 "
                   "minutes: off for this session (%.0f s in); the frames queue as without it\n", late_waited, tp.n,
                   seconds, trips, (double)(now - jit_start_ns) / 1e9);
        if (off) snprintf(guard, sizeof guard, "; guard: off for the session");
        else if (rest_s) snprintf(guard, sizeof guard, "; guard: resting %lld s more (trip %u)", (long long)rest_s, trips);
        else if (!jit_guard_on) snprintf(guard, sizeof guard, "; guard off (B4S_INPUT_JIT_GUARD=0)");
    }
    const double period_ms = (double)LD(slot_period) / 1e6;
    const double frame_ms = period_ms > 0 ? period_ms : seconds * 1000.0 / tp.n;
    char shown[200], total[160], presses[220] = "", jit[80], line[1024];
    if (ps.n) {
        snprintf(shown, sizeof shown, "%.1f (max %.1f; display timing, %u frames)", ps.mean, ps.max, ps.n);
        snprintf(total, sizeof total, "read -> shown %.1f ms (max %.1f) = %.2f frames of %.1f ms", ts.mean, ts.max,
                 ts.mean / frame_ms, frame_ms);
    } else {
        snprintf(shown, sizeof shown, "n/a (no display timing)");
        snprintf(total, sizeof total, "read -> present %.1f ms (max %.1f) = %.2f frames of %.1f ms (+ the display)",
                 tp.mean, tp.max, tp.mean / frame_ms, frame_ms);
    }
    if (pr.n)
        snprintf(presses, sizeof presses, "; presses %u: event -> read %.1f ms (max %.1f), event -> %s %.1f ms (max %.1f)",
                 pr.n, pr.mean, pr.max, pz.n ? "shown" : "present", pz.n ? pz.mean : pp.mean, pz.n ? pz.max : pp.max);
    /* B4S, 2026-12-11 (b): the JIT's numbers on a line of their own ("Input JIT:"); both lines written at once (stdout is
     * unbuffered: one write each, never mixed with another thread's output) and under 1 KiB. */
    if (b4s_lat_jit_enabled())
        snprintf(jit, sizeof jit, "B4S_INPUT_JIT on: waited %.1f ms a read (the \"Input JIT:\" line)", wt.mean);
    else
        snprintf(jit, sizeof jit, "B4S_INPUT_JIT off");
    snprintf(line, sizeof line,
             "Input latency (%.1f s, %u frames): read -> game's submit %.1f ms (max %.1f) -> GPU path %.1f (max %.1f) -> "
             "low-latency hold %.1f (max %.1f) -> cap release %.1f (max %.1f) -> present returned %.1f (max %.1f) -> shown "
             "%s; %s; at a read %.1f frames submitted and not presented (max %.0f); a read's frame is the 2nd "
             "SubmitAndFlip after it; reads %.1f/s on %s, submits on %s%s%s; %s\n",
             seconds, tp.n, rs.mean, rs.max, sr.mean, sr.max, rq.mean, rq.max, qr.mean, qr.max, rp.mean, rp.max, shown,
             total, ah.mean, ah.max, reads / seconds, read_thread, submit_thread,
             LD(thread_names_differ) ? " (different threads)" : "", presses, jit);
    fputs(line, stdout);
    if (b4s_lat_jit_enabled()) {
        snprintf(line, sizeof line,
                 "Input JIT (%.1f s): waited %.1f ms a read (max %.1f, %u reads); lead %.1f ms (the work alone: the pass "
                 "%.1f + the GPU path %.1f, mean; the game blocked on the GPU queue %.1f ms a pass); margin %.1f ms; %u "
                 "frames late (cap slot or GPU), %u after a read that waited%s\n",
                 seconds, wt.mean, wt.max, jit_frames, (double)LD(jit_last_lead) / 1e6, lm.mean, lp.mean, bl.mean,
                 (double)LD(jit_last_margin) / 1e6, late, late_waited, guard);
        fputs(line, stdout);
    }
}

void b4s_lat_exit_report(void) {
    const unsigned long long n = LD(total_frames), s = LD(total_shown);
    if (b4s_lat_jit_enabled()) { /* B4S, 2026-12-11 */
        pthread_mutex_lock(&jit_lock);
        const uint32_t trips = jit_guard.trips;
        const int off = jit_guard.off;
        const int64_t off_at = jit_off_at;
        pthread_mutex_unlock(&jit_lock);
        if (off)
            printf("Runtime: B4S_INPUT_JIT: turned off by its guard %.0f s into the session\n",
                   (double)(off_at - jit_start_ns) / 1e9);
        else
            printf("Runtime: B4S_INPUT_JIT: on to the end, guard trips counted at the end %u (the count starts over "
                   "after 10 minutes without one)\n", trips);
    }
    if (!n) return;
    if (s)
        printf("Runtime: input latency over %llu frames: read -> present %.1f ms, read -> shown %.1f ms (%llu frames with "
               "display timing)\n", n, (double)LD(total_read_present) / n / 1e6, (double)LD(total_read_shown) / s / 1e6,
               s);
    else
        printf("Runtime: input latency over %llu frames: read -> present %.1f ms (no display timing)\n", n,
               (double)LD(total_read_present) / n / 1e6);
}
