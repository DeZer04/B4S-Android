/* B4S, 2026-12-09: frame generation in the overlays (B4S_FRAMEGEN=1, gpu/shim/b4s_framegen.cpp), shown as Lossless
 * Scaling shows it: the game's own frames a second and the frames on screen a second, generated ones included
 * ("30/60"), with a small "FG x2" tag. Read by the corner FPS counter and the performance bar (B4S_HUD,
 * gpu/shim/bbport_overlay.cpp, b4s/perf_android.c). Header only, so tools/bench/fg_readout_test.c tests it on a PC.
 *
 * Frames on screen = the real frames presented + the generated frames presented. A generated frame that found no
 * swapchain image is not presented and not counted ("generated not shown" in the framegen log line); a frame shown
 * for two refreshes (120 Hz) counts once. While frame generation presents nothing (off, blocked on this GPU, still
 * building, nothing to generate at this rate) the readout is inactive and the overlays show what they always did. */
#ifndef B4S_FG_READOUT_H
#define B4S_FG_READOUT_H

#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Running totals since the start, kept by b4s_framegen.cpp on the presenting thread (relaxed atomics, no lock). */
struct B4sFramegenTotals {
    unsigned long long generated; /* generated frames presented */
    unsigned long long gen_us;    /* the generation's GPU time summed, microseconds (input copied -> first
                                     generated frame in its swapchain image, as in the log line) */
    unsigned long long gen_timed; /* the real frames that time covers */
    unsigned mult;                /* the multiplier of the last real frame with generated frames (2..4), 0: none yet */
};

/* void b4s_framegen_totals(struct B4sFramegenTotals *out) (b4s_framegen.cpp) copies the totals. Its users declare
 * it weak themselves (tools link the monitor or the overlay without the renderer). */

/* One reading: mult 0 = inactive (no generated frame shown in the window). */
struct B4sFramegenReadout {
    float real_fps;  /* the game's frames a second */
    float shown_fps; /* the frames on screen a second: real + generated presented */
    float gen_ms;    /* the generation's GPU time per real frame, below 0: not measured */
    int mult;        /* 2, 3 or 4 */
};

/* The reading between two totals `seconds` apart, the real frames' rate over the same time given. Returns 1 when
 * generated frames were presented in between (out is a reading), 0 otherwise (out cleared: show as without frame
 * generation). A window over 2.5 s (the overlay switched on again, a pause) gives no reading. */
static inline int b4s_fg_readout(const struct B4sFramegenTotals *before, const struct B4sFramegenTotals *now,
                                 double real_fps, double seconds, struct B4sFramegenReadout *out) {
    memset(out, 0, sizeof *out);
    if (!(seconds > 0.0 && seconds <= 2.5) || now->generated <= before->generated || now->mult < 2) return 0;
    out->real_fps = (float)real_fps;
    out->shown_fps = (float)(real_fps + (double)(now->generated - before->generated) / seconds);
    out->mult = now->mult > 4 ? 4 : (int)now->mult;
    out->gen_ms = now->gen_timed > before->gen_timed && now->gen_us >= before->gen_us
                      ? (float)((double)(now->gen_us - before->gen_us) / 1000.0 /
                                (double)(now->gen_timed - before->gen_timed))
                      : -1.0f;
    return 1;
}

/* A one-second window over the real frames, for a counter drawn with each of them (the corner FPS counter). */
struct B4sFramegenWindow {
    unsigned long long start_ns;    /* 0: not started */
    struct B4sFramegenTotals start; /* the totals then */
    unsigned frames;                /* real frames since */
    struct B4sFramegenReadout shown; /* the last full window's reading (mult 0: inactive) */
};

/* One real frame at now_ns (a monotonic clock), the totals read then. Every second the window's reading goes to
 * w->shown; a gap of more than 2 s (a pause, the menu open, a load) restarts the window and clears the reading.
 * Returns 1 while w->shown is a frame generation reading. */
static inline int b4s_fg_window_frame(struct B4sFramegenWindow *w, unsigned long long now_ns,
                                      const struct B4sFramegenTotals *now) {
    if (!w->start_ns || now_ns < w->start_ns || now_ns - w->start_ns > 2000000000ull) {
        w->start_ns = now_ns ? now_ns : 1;
        w->start = *now;
        w->frames = 0;
        memset(&w->shown, 0, sizeof w->shown);
        return 0;
    }
    ++w->frames;
    const double seconds = (double)(now_ns - w->start_ns) / 1e9;
    if (seconds >= 1.0) {
        b4s_fg_readout(&w->start, now, (double)w->frames / seconds, seconds, &w->shown);
        w->start_ns = now_ns;
        w->start = *now;
        w->frames = 0;
    }
    return w->shown.mult != 0;
}

/* "30/60": the game's frames / the frames on screen. */
static inline int b4s_fg_fps_text(char *out, size_t size, const struct B4sFramegenReadout *r) {
    return snprintf(out, size, "%.0f/%.0f", (double)r->real_fps, (double)r->shown_fps);
}

/* "FG x2", and with_ms "FG x2 3.8ms" when the generation was timed. */
static inline int b4s_fg_tag_text(char *out, size_t size, const struct B4sFramegenReadout *r, int with_ms) {
    if (with_ms && r->gen_ms >= 0.0f) return snprintf(out, size, "FG x%d %.1fms", r->mult, (double)r->gen_ms);
    return snprintf(out, size, "FG x%d", r->mult);
}

#ifdef __cplusplus
}
#endif

#endif
