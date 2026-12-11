/* B4S-Android (GPL-2.0-or-later): B4S_INPUT_JIT, the decision core (docs/research/input-latency-2026-12-10.md).
 *
 * B4S, 2026-12-10 (agent INPUTLAT). With a frame cap the game's main thread runs up to three frames ahead of the
 * display: it reads the pad (scePadReadState, once per pass of its main loop), and the frame of that read reaches the
 * cap only after the frames already queued in front of it (the game's own SubmitDone gate, the GPU path held at the
 * flip by B4S_LOW_LATENCY, the flip waiting for its cap slot). Each queued frame is a frame of input latency.
 *
 * B4S_INPUT_JIT moves that waiting to just before the read: the read waits until the frame submitted after it can
 * still reach its cap slot, and no longer. The slot is the cap's next release plus one period per frame already
 * submitted and not released; the lead is the recent maximum of read -> frame ready (the rest of the pass, the game's
 * SubmitAndFlip, the GPU path's own work, the GPU's work on the frame); the margin grows when a flip misses its slot or
 * its GPU work ends after the release, and shrinks slowly while none does. A wait never stretches the gap between two reads by more than `stretch_pm` per mille of the period, so the
 * queue drains over many frames (the game's variable time step sees slightly long steps) instead of in one long step.
 * No cap, a cap that does not bind (the phone is slower than it) or an unknown slot: no wait.
 *
 * Header only: runtime/b4s/input_latency.c (the runtime) and tools/bench/input_jit_sim.cpp (the host test) use the
 * same code. Times are CLOCK_MONOTONIC nanoseconds. */
#ifndef B4S_INPUT_JIT_H
#define B4S_INPUT_JIT_H

#include <stdint.h>

typedef struct {
    int64_t now;        /* the read, before any wait */
    int64_t prev_read;  /* the previous read (after its wait); 0: none */
    int64_t next_slot;  /* the cap's next release time; 0: unknown */
    int64_t period;     /* the cap's period; 0: no cap */
    int32_t ahead;      /* frames submitted by the game (SubmitAndFlip) and not released by the cap yet */
    int64_t lead;       /* read -> the frame submitted after this read is ready: flipped and its GPU work done (recent
                         * maximum) */
    int64_t margin;     /* safety on top of the lead */
    int32_t binding;    /* the cap held the recent flips (few arrived after their slot) */
    int32_t stretch_pm; /* how far a wait may stretch the gap between two reads beyond the period, per mille */
    int64_t max_wait;   /* never more than this */
} B4sJitIn;

/* How long the read should wait (ns, 0: none). */
static inline int64_t b4s_jit_wait_ns(const B4sJitIn *in) {
    if (in->period <= 0 || !in->binding || in->next_slot <= 0 || in->ahead < 0 || in->ahead > 8) return 0;
    /* A slot in the past: nothing waits at the cap now, so the next flip goes out when it arrives (no gain). */
    if (in->next_slot < in->now) return 0;
    const int64_t slot = in->next_slot + (int64_t)in->ahead * in->period;
    int64_t wait = slot - in->lead - in->margin - in->now;
    if (wait <= 0) return 0;
    if (in->prev_read > 0 && in->prev_read <= in->now) {
        const int64_t limit = in->prev_read + in->period + in->period * in->stretch_pm / 1000 - in->now;
        if (wait > limit) wait = limit;
    }
    if (wait > in->max_wait) wait = in->max_wait;
    return wait > 0 ? wait : 0;
}

/* B4S, 2026-12-11 (docs/research/input-latency-2026-12-11b.md): one frame's lead, the work alone. 1.1.1-dev17 measured
 * the lead as read -> SubmitAndFlip plus SubmitAndFlip -> max(queued, GPU work seen done), on phones (POCO F4, POCO X3
 * NFC) 96-119 ms against a slot ~80 ms away, so no read ever waited. Three queue waits were inside it:
 *  - the game's own wait for the frame before to retire (gnmdriver.cpp WaitPreviousFrame: its third submission of a pass
 *    and later ones wait, BB_SUBMIT_AHEAD 2), between its pad read and its SubmitAndFlip: ~25-30 ms of the ~30;
 *  - the B4S_LOW_LATENCY hold (queued - ready);
 *  - the cap's wait: the GPU watch was handed the frame at its present, after the cap released it, and noted "done" when
 *    it woke there (every frame looked late on the GPU, the margin went to its ceiling).
 * Each wait shrinks as the reads wait, but a lead holding them never lets a read wait. Now: the main thread's part less
 * the guest's queue waits in it (`blocked`), then the GPU path from its turn (the SubmitAndFlip, or the previous frame
 * queued) to the frame ready (PrepareFrame, before the hold) or its GPU work done (watched from PrepareFrame on). */
static inline int64_t b4s_jit_lead(int64_t pass_read, int64_t submit, int64_t blocked, int64_t prev_queued, int64_t ready,
                                   int64_t gpu_done) {
    int64_t main_part = submit - pass_read - blocked;
    if (main_part < 0) main_part = 0;
    const int64_t free_at = prev_queued > submit ? prev_queued : submit;
    const int64_t done = gpu_done > ready ? gpu_done : ready;
    const int64_t path = done > free_at ? done - free_at : 0;
    return main_part + path;
}

/* The margin: +2 ms when a flip missed its slot (at most half a period), -0.25 ms after 64 flips in a row on time
 * (not below the floor: 2 ms or a tenth of the period). */
typedef struct {
    int64_t margin;
    uint32_t on_time;
} B4sJitMargin;

static inline int64_t b4s_jit_margin_floor(int64_t period) {
    const int64_t tenth = period / 10;
    return tenth > 2000000 ? tenth : 2000000;
}

static inline void b4s_jit_margin_note(B4sJitMargin *m, int late, int64_t period) {
    const int64_t floor = b4s_jit_margin_floor(period), ceil = period > 0 ? period / 2 : 16000000;
    if (m->margin < floor) m->margin = floor;
    if (late) {
        m->margin += 2000000;
        if (m->margin > ceil) m->margin = ceil > floor ? ceil : floor;
        m->on_time = 0;
        return;
    }
    if (++m->on_time >= 64) {
        m->on_time = 0;
        m->margin -= 250000;
        if (m->margin < floor) m->margin = floor;
    }
}

/* A window of the last 64 values (about 2 s at 30 fps): their maximum. A rare slow frame (one in 20) stays in it
 * long enough that the next one is covered. */
#define B4S_JIT_WINDOW 64
typedef struct {
    int64_t v[B4S_JIT_WINDOW];
    uint32_t n;
} B4sJitWindow;

static inline void b4s_jit_window_add(B4sJitWindow *w, int64_t value) {
    w->v[w->n++ % B4S_JIT_WINDOW] = value;
}

static inline int64_t b4s_jit_window_max(const B4sJitWindow *w) {
    const uint32_t n = w->n < B4S_JIT_WINDOW ? w->n : B4S_JIT_WINDOW;
    int64_t m = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (w->v[i] > m) m = w->v[i];
    return m;
}

/* Whether the cap binds: of the last 32 releases, at most 4 came after their slot (a phone slower than the cap
 * has most of them late, and then no read waits). */
typedef struct {
    uint32_t late_bits; /* bit i: the release i back was late */
    uint32_t count;
} B4sJitBinding;

static inline void b4s_jit_binding_note(B4sJitBinding *b, int late) {
    b->late_bits = (b->late_bits << 1) | (late ? 1u : 0u);
    if (b->count < 32) ++b->count;
}

static inline int b4s_jit_binding(const B4sJitBinding *b) {
    return b->count >= 16 && __builtin_popcount(b->late_bits) <= 4;
}

/* B4S, 2026-12-11 (docs/research/input-latency-2026-12-11.md): the guard that lets B4S_INPUT_JIT be on by default. The
 * margin and the binding test answer single late frames; the guard answers a pattern: a 5 s window in which the reads
 * waited (1 ms a read or more on average) and over 5 % of the frames (4 at least) reached the cap after their slot or
 * finished on the GPU after their release although the read of the pass that submitted them waited is a trip (frames
 * late after a read that did not wait are the work's own: a burst the phone cannot hold is late with or without the
 * JIT). A trip pauses the waits for 30 s (the queue refills: the old
 * latency, the old smoothness); the third trip within 10 minutes of the one before turns the JIT off for the session.
 * Caught this way: a phone that hovers at the cap (the binding test would switch the waits on and off every few dozen
 * frames), a driver whose GPU work the watch misreads (the lead too short: frames late however large the margin), a
 * scheduler that oversleeps. */
#define B4S_JIT_GUARD_REST_NS 30000000000LL   /* 30 s */
#define B4S_JIT_GUARD_FORGET_NS 600000000000LL /* 10 min without a trip: the count starts over */
#define B4S_JIT_GUARD_TRIPS 3
typedef struct {
    int64_t rest_until; /* no waits before this */
    int64_t last_trip;
    uint32_t trips;
    int32_t off;        /* off for the session */
} B4sJitGuard;

/* One report window: `frames` presented, `late` of them late after a read that waited, `mean_wait` the reads' mean
 * wait (ns). 0: nothing, 1: a trip (the waits rest), 2: the trip that turned the JIT off. */
static inline int b4s_jit_guard_window(B4sJitGuard *g, int64_t now, uint32_t frames, uint32_t late, int64_t mean_wait) {
    if (g->off || frames < 20 || mean_wait < 1000000) return 0;
    if (late < 4 || (uint64_t)late * 20 <= frames) return 0;
    if (g->trips && now - g->last_trip > B4S_JIT_GUARD_FORGET_NS) g->trips = 0;
    g->last_trip = now;
    if (++g->trips >= B4S_JIT_GUARD_TRIPS) {
        g->off = 1;
        return 2;
    }
    g->rest_until = now + B4S_JIT_GUARD_REST_NS;
    return 1;
}

static inline int b4s_jit_guard_allows(const B4sJitGuard *g, int64_t now) {
    return !g->off && now >= g->rest_until;
}

#endif
