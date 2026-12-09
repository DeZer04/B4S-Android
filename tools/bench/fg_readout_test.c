/* B4S-Android: host test of frame generation's readout in the overlays (runtime/b4s/b4s_fg_readout.h: the corner FPS
 * counter's one-second window and the "30/60" / "FG x2" texts, gpu/shim/bbport_overlay.cpp; the performance bar's
 * numbers and text, b4s/perf_android.c hud_tick) on a Linux PC. A model of the framegen hook
 * (gpu/shim/b4s_framegen.cpp BeforePresent) presents real frames at the game's rate and, after each, the generated
 * frames that found a swapchain image, counting them in the totals the overlays read (b4s_framegen_totals, faked
 * here); the corner counter's window sees every real frame before its present, as Render does. perf_android.c is
 * compiled into the test (PERF_C) for hud_tick.
 *
 *   fg_readout_test    every case; exit status 1 when a reading or a text differs from the expectation
 *
 * Built and run by fg_readout_test.sh; takes ~2 s (the bar's monitor tick is a real second). */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include PERF_C

void b4s_thread_placement_tick(void) {}
void b4s_mem_tick(unsigned tick) { (void)tick; }
void log_write(LogLevel level, const char *sub, const char *fmt, ...) { (void)level; (void)sub; (void)fmt; }

static struct B4sFramegenTotals fake; /* what b4s_framegen.cpp has counted so far */
void b4s_framegen_totals(struct B4sFramegenTotals *out) { *out = fake; }

static int failures;
static void check(int ok, const char *what, const char *got) {
    printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", what, got ? ": " : "", got ? got : "");
    if (!ok) ++failures;
}

/* The hook after one real frame: `gens` generated frames wanted, `missed` of them without a swapchain image (not
 * presented, not counted), each real frame's generation timed at gen_us. */
static void present(unsigned gens, unsigned missed, unsigned gen_us) {
    if (gens > missed) {
        fake.generated += gens - missed;
        fake.mult = gens + 1;
    }
    if (gens && gen_us) {
        fake.gen_us += gen_us;
        ++fake.gen_timed;
    }
}

/* `seconds` of real frames every period_ns from *t: the window sees each frame, then the hook presents it. */
static void run(struct B4sFramegenWindow *w, uint64_t *t, double seconds, uint64_t period_ns, unsigned gens,
                unsigned missed_every, unsigned gen_us) {
    const uint64_t end = *t + (uint64_t)(seconds * 1e9);
    for (unsigned n = 1; *t < end; ++n, *t += period_ns) {
        b4s_fg_window_frame(w, *t, &fake);
        present(gens, missed_every && n % missed_every == 0 ? 1 : 0, gen_us);
    }
}

static void expect_window(const struct B4sFramegenWindow *w, const char *what, const char *fps, const char *tag,
                          const char *tag_ms) {
    char got[128], a[32] = "-", b[32] = "-", c[32] = "-";
    if (w->shown.mult) {
        b4s_fg_fps_text(a, sizeof a, &w->shown);
        b4s_fg_tag_text(b, sizeof b, &w->shown, 0);
        b4s_fg_tag_text(c, sizeof c, &w->shown, 1);
    }
    snprintf(got, sizeof got, "\"%s\" \"%s\" \"%s\"", a, b, c);
    check(!strcmp(a, fps) && !strcmp(b, tag) && !strcmp(c, tag_ms), what, got);
}

static void sleep_s(double s) {
    struct timespec t = {(time_t)s, (long)((s - (double)(time_t)s) * 1e9)};
    nanosleep(&t, NULL);
}

int main(void) {
    const uint64_t p30 = 33333333; /* the game at 30 fps */
    uint64_t t = 1000000000ull;
    struct B4sFramegenWindow w;

    /* Frame generation off (or blocked on this GPU): nothing is ever generated, no reading. */
    memset(&w, 0, sizeof w);
    memset(&fake, 0, sizeof fake);
    run(&w, &t, 3.0, p30, 0, 0, 0);
    expect_window(&w, "off: as before", "-", "-", "-");

    /* 30 fps on a 60 Hz panel: the real frame and one generated, each shown one refresh. */
    run(&w, &t, 3.0, p30, 1, 0, 3800);
    expect_window(&w, "x2 at 60 Hz", "30/60", "FG x2", "FG x2 3.8ms");

    /* A pause (the menu, a load): the reading goes at the first frame after it, and is back a second later. */
    t += 3000000000ull;
    run(&w, &t, 0.5, p30, 1, 0, 3800);
    expect_window(&w, "after a 3 s pause, 0.5 s in", "-", "-", "-");
    run(&w, &t, 1.0, p30, 1, 0, 3800);
    expect_window(&w, "after a 3 s pause, 1.5 s in", "30/60", "FG x2", "FG x2 3.8ms");

    /* 30 fps on a 90 Hz panel: two generated per real frame; no timestamps on the queue (no generation time). */
    memset(&w, 0, sizeof w);
    run(&w, &t, 3.0, p30, 2, 0, 0);
    expect_window(&w, "x3 at 90 Hz, untimed", "30/90", "FG x3", "FG x3");

    /* Generated but not shown (no free swapchain image, one in ten real frames): not counted on screen. */
    memset(&w, 0, sizeof w);
    run(&w, &t, 3.0, p30, 1, 10, 4100);
    expect_window(&w, "x2, 1 in 10 generated not shown", "30/57", "FG x2", "FG x2 4.1ms");

    /* The game below its cap (24 fps, x2 each one refresh at 60 Hz with gaps): the real rate as measured. */
    memset(&w, 0, sizeof w);
    run(&w, &t, 3.0, 41666667, 1, 0, 5000);
    expect_window(&w, "x2 at 24 fps", "24/48", "FG x2", "FG x2 5.0ms");

    /* Nothing to generate any more (the game reaches the panel's rate): the reading goes after one window. */
    run(&w, &t, 2.5, 16666667, 0, 0, 0);
    expect_window(&w, "stopped generating", "-", "-", "-");

    /* The readout's own limits. */
    {
        struct B4sFramegenTotals a = {100, 0, 0, 2}, b = {130, 0, 0, 5};
        struct B4sFramegenReadout r;
        check(b4s_fg_readout(&a, &b, 30.0, 3.0, &r) == 0 && r.mult == 0, "a window over 2.5 s gives no reading", NULL);
        check(b4s_fg_readout(&a, &b, 30.0, 1.0, &r) == 1 && r.mult == 4 && r.gen_ms < 0.0f,
              "multiplier at most 4, untimed generation below 0", NULL);
        check(b4s_fg_readout(&b, &b, 30.0, 1.0, &r) == 0, "no generated frame: no reading", NULL);
    }

    /* The performance bar (perf_android.c hud_tick, one call a second from the monitor): its numbers and its text.
     * The first tick has no previous totals; the second sees 30 generated frames in its second; the third none. */
    hud_on = 1;
    memset(&fake, 0, sizeof fake);
    struct B4sHud v;
    char text[256];
    hud_tick(30.0, 33.3, 0.0, -1, 0);
    b4s_hud_text(text, sizeof text);
    check(!strncmp(text, "30 FPS  33.3 ms\n", 16), "bar, first tick: as before", text);
    for (int k = 0; k < 30; ++k) present(1, 0, 3800);
    sleep_s(1.0);
    hud_tick(30.0, 33.3, 0.0, -1, 0);
    b4s_hud_values(&v);
    b4s_hud_text(text, sizeof text);
    char numbers[96];
    snprintf(numbers, sizeof numbers, "fps %.0f, fg %.0f/%.0f x%d %.1f ms", (double)v.fps, (double)v.fg.real_fps,
             (double)v.fg.shown_fps, v.fg.mult, (double)v.fg.gen_ms);
    check(v.fg.mult == 2 && v.fps == 30.0f && v.fg.shown_fps > 59.0f && v.fg.shown_fps < 60.5f &&
              v.fg.gen_ms > 3.75f && v.fg.gen_ms < 3.85f,
          "bar values with frame generation", numbers);
    check(!strncmp(text, "30/60 FPS  33.3 ms  FG x2\n", 26), "bar text with frame generation", text);
    sleep_s(0.2);
    hud_tick(30.0, 33.3, 0.0, -1, 0);
    b4s_hud_values(&v);
    b4s_hud_text(text, sizeof text);
    check(v.fg.mult == 0 && !strncmp(text, "30 FPS  33.3 ms\n", 16), "bar after generation stopped: as before", text);
    hud_tick(29.0, 34.5, 92.0, -1, 1);
    b4s_hud_text(text, sizeof text);
    check(!strncmp(text, "29 FPS  34.5 ms  speed 92%\n", 27), "bar with the game speed: as before", text);

    printf("%s\n", failures ? "fg_readout_test: FAILED" : "fg_readout_test: all passed");
    return failures ? 1 : 0;
}
