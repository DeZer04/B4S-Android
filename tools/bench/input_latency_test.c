/* B4S-Android: host test for runtime/b4s/input_latency.c (docs/research/input-latency-2026-12-10.md): the read ->
 * frame association (a read's frame is the second SubmitAndFlip after it), every stage of the "Input latency:" line
 * from known times, the display-timing match by the present's call, a press's event time, and B4S_INPUT_JIT's wait
 * against a cap slot. The stages' times are set by the test (the GPU path, the cap, the present and the display), the
 * reads and submits run on real time with short sleeps, like the game's main thread. ~1 s; exit status 1 on a failure.
 *
 *   bash tools/bench/input_latency_test.sh */
#define _GNU_SOURCE
#include "input_latency.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int checks, failed;

static void check(int ok, const char *what) {
    ++checks;
    if (!ok) {
        ++failed;
        printf("FAILED: %s\n", what);
    }
}

static void sleep_ms(double ms) {
    struct timespec ts = {(time_t)(ms / 1000), (long)(fmod(ms, 1000.0) * 1e6)};
    nanosleep(&ts, NULL);
}

/* The report line, captured from stdout. */
static char line[4096];
static void report(double seconds) {
    fflush(stdout);
    char path[] = "/tmp/input_latency_testXXXXXX";
    const int fd = mkstemp(path);
    const int saved = dup(1);
    dup2(fd, 1);
    b4s_lat_report(seconds);
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    lseek(fd, 0, SEEK_SET);
    const ssize_t n = read(fd, line, sizeof line - 1);
    line[n > 0 ? n : 0] = 0;
    close(fd);
    unlink(path);
}

static double field(const char *after) {
    const char *p = strstr(line, after);
    if (!p) return -1.0;
    return atof(p + strlen(after));
}

#define MS 1000000LL

int main(int argc, char **argv) {
    /* B4S, 2026-12-11: "default": print whether B4S_INPUT_JIT is in force with the environment given (the .sh runs it
     * with each combination: on by default with low latency mode, off with B4S_LOW_LATENCY=0, B4S_LOW_LATENCY_OFF=jit,
     * B4S_INPUT_JIT=0 or frame generation). */
    if (argc > 1 && !strcmp(argv[1], "default")) {
        const int on = b4s_lat_jit_enabled();
        fflush(stdout);
        fprintf(stderr, "jit=%d\n", on);
        return 0;
    }
    setenv("B4S_INPUT_JIT", "1", 1);
    /* A 30 fps cap with its slots 33 ms apart; the frames reach the cap 20 ms before their slot. */
    const int64_t period = 33 * MS;
    int64_t submit_at[64] = {0}, read_at[64] = {0};
    int press_frame = -1;
    int64_t press_event = 0;
    for (int i = 0; i < 40; ++i) {
        const int64_t r = b4s_lat_read_begin();
        if (i == 20) {
            press_event = r - 7 * MS; /* a tap 7 ms before this read */
            b4s_lat_note_read(r, &press_event, 1);
        } else {
            b4s_lat_note_read(r, NULL, 0);
        }
        read_at[i] = r;
        sleep_ms(2);
        const uint32_t seq = b4s_lat_note_submit(); /* this pass submits the previous pass's frame */
        submit_at[seq % 64] = b4s_lat_now();
        if (i == 20) press_frame = (int)seq + 1; /* the read's frame: the second submit after it */
        /* The GPU path, the cap, the present, the display, at known offsets from the submit. */
        const int64_t s = submit_at[seq % 64];
        const int64_t ready = s + 3 * MS, queued = ready + 2 * MS, release = queued + 20 * MS;
        b4s_lat_note_flip(seq, ready, queued);
        b4s_lat_note_gpu_done(seq, queued + 4 * MS);
        b4s_lat_note_slot(release + period, period);
        b4s_lat_note_release(seq, release, 0);
        b4s_lat_note_present(seq, release + MS / 10, release + MS);
        b4s_lat_note_shown(release + MS / 2, release + MS + 12 * MS);
        sleep_ms(1);
    }
    report(1.0);
    printf("%s", line);
    check(strstr(line, "Input latency") != NULL, "the line is printed");
    check(fabs(field("-> GPU path ") - 3.0) < 0.05, "submit -> GPU path 3 ms");
    check(fabs(field("-> low-latency hold ") - 2.0) < 0.05, "the hold 2 ms");
    check(fabs(field("-> cap release ") - 20.0) < 0.05, "queued -> cap release 20 ms");
    check(fabs(field("-> present returned ") - 1.0) < 0.05, "release -> present returned 1 ms");
    check(fabs(field("-> shown ") - 12.0) < 0.05, "present -> shown 12 ms (display timing matched to its present)");
    /* read -> submit of the read's frame: about two passes (each ~3+ ms here). */
    const double rs = field("read -> game's submit ");
    check(rs > 5.0 && rs < 30.0, "read -> the second submit after it: about two passes");
    /* read -> shown = read -> submit + 3 + 2 + 20 + 1 + 12. */
    const double total = field("read -> shown ");
    check(fabs(total - (rs + 38.0)) < 0.2, "read -> shown is the sum of the stages");
    check(strstr(line, "presses 1: event -> read 7.0 ms") != NULL, "the press counted from its event time");
    check(press_frame > 0, "the press's frame is known");
    check(field("B4S_INPUT_JIT on: waited ") >= 0.0, "B4S_INPUT_JIT reports its waits");

    /* B4S_INPUT_JIT: the next slot 60 ms away with no frame queued, a lead of about 2 + 3 + 2 + 4 ms: the read waits
     * until the frame submitted after it would still make the slot (minus the margin, 3.3 ms at 30 fps). The stretch
     * limit (the gap since the last read at most 1.06 periods) caps it. */
    {
        const int64_t now = b4s_lat_now();
        b4s_lat_note_slot(now + 60 * MS, period);
        const int64_t r = b4s_lat_read_begin();
        const double waited = (double)(r - now) / 1e6;
        printf("JIT: waited %.1f ms for a slot 60 ms away\n", waited);
        check(waited > 10.0 && waited < 40.0, "the read waits for a far slot, within the stretch limit");
        b4s_lat_note_read(r, NULL, 0);
        b4s_lat_note_slot(b4s_lat_now() - MS, period);
        const int64_t t0 = b4s_lat_now();
        const int64_t r2 = b4s_lat_read_begin();
        check(r2 - t0 < 2 * MS, "a slot in the past: no wait");
        b4s_lat_note_slot(0, 0);
        const int64_t t1 = b4s_lat_now();
        const int64_t r3 = b4s_lat_read_begin();
        check(r3 - t1 < 2 * MS, "no cap: no wait");
    }
    /* Late releases: the cap stops binding and the reads stop waiting. */
    {
        for (uint32_t k = 0; k < 20; ++k) {
            const uint32_t seq = b4s_lat_note_submit();
            const int64_t t = b4s_lat_now();
            b4s_lat_note_flip(seq, t, t);
            b4s_lat_note_release(seq, t, 1);
        }
        const int64_t now = b4s_lat_now();
        b4s_lat_note_slot(now + 60 * MS, period);
        const int64_t r = b4s_lat_read_begin();
        check(r - now < 2 * MS, "frames late at the cap: no wait");
    }
    /* B4S, 2026-12-11 (b, docs/research/input-latency-2026-12-11b.md): the lead is the work alone. 9 ms pass between the
     * read and the submit of which 8 ms the guest waited for the GPU queue (b4s_lat_note_guest_wait): the pass counts
     * ~1 ms. The frame is ready 3 ms after its submit (noted before the hold, b4s_lat_note_ready), its GPU work seen done
     * at +5 ms while the hold still runs, queued at +6: the GPU path counts 5 ms (1.1.1-dev17: no lead at all before the
     * hold ended, then the whole 9 ms pass and the hold). */
    {
        report(5.0); /* empties the window */
        for (int i = 0; i < 12; ++i) {
            const int64_t r = b4s_lat_read_begin();
            b4s_lat_note_read(r, NULL, 0);
            sleep_ms(9);
            b4s_lat_note_guest_wait(8 * MS);
            const uint32_t seq = b4s_lat_note_submit();
            const int64_t s = b4s_lat_now();
            b4s_lat_note_ready(seq, s + 3 * MS);
            b4s_lat_note_gpu_done(seq, s + 5 * MS); /* during the hold */
            b4s_lat_note_flip(seq, s + 3 * MS, s + 6 * MS);
            b4s_lat_note_release(seq, s + 7 * MS, 0);
            b4s_lat_note_present(seq, s + 8 * MS, s + 9 * MS);
        }
        report(5.0);
        printf("%s", line);
        const double pass = field("the work alone: the pass "), path = field("+ the GPU path "),
                     blocked = field("blocked on the GPU queue ");
        printf("lead parts: the pass %.2f ms, the GPU path %.2f ms, blocked %.2f ms\n", pass, path, blocked);
        check(pass > 0.3 && pass < 2.5, "the lead's pass: the guest's queue wait taken out (~1 of 9 ms)");
        check(path > 4.5 && path < 5.5, "the lead's GPU path: ready or GPU done, not the hold (5 ms)");
        check(blocked > 7.5 && blocked < 8.5, "the game blocked on the GPU queue: 8 ms a pass");
        check(strstr(line, "Input JIT (") != NULL, "the JIT's numbers on a line of their own");
    }
    /* B4S, 2026-12-11: the guard (input_jit.h B4sJitGuard, docs/research/input-latency-2026-12-11.md). The cap binds again
     * (frames on time, fresh leads), then frames reach the cap late after reads that waited: the 5 s window trips the
     * guard, the waits rest. Frames late after a read that did not wait (the cap no longer binding) do not count. */
    {
        report(5.0); /* empties the window */
        int waited = 0;
        for (int i = 0; i < 68; ++i) {
            const int late = i >= 60; /* 60 on time: the cap binds again and 16 fresh leads are measured */
            const int64_t before = b4s_lat_now();
            b4s_lat_note_slot(before + 60 * MS, period);
            const int64_t r = b4s_lat_read_begin();
            if (late && r - before > MS) ++waited;
            b4s_lat_note_read(r, NULL, 0);
            const uint32_t seq = b4s_lat_note_submit();
            const int64_t s = b4s_lat_now();
            b4s_lat_note_flip(seq, s + MS, s + 2 * MS);
            b4s_lat_note_gpu_done(seq, s + 3 * MS);
            b4s_lat_note_release(seq, s + 4 * MS, late);
            b4s_lat_note_present(seq, s + 5 * MS, s + 6 * MS);
        }
        report(5.0);
        printf("%s", line);
        printf("guard: %d late frames after reads that waited\n", waited);
        check(waited >= 4, "reads waited before late frames (the cap bound)");
        check(strstr(line, "B4S_INPUT_JIT guard:") != NULL && strstr(line, "rest for 30 s") != NULL,
              "frames late after reads that waited: the guard rests the waits");
        check(strstr(line, "guard: resting") != NULL, "the line says the guard rests");
        const int64_t before = b4s_lat_now();
        b4s_lat_note_slot(before + 60 * MS, period);
        const int64_t r = b4s_lat_read_begin();
        check(r - before < 2 * MS, "while the guard rests: no wait");
        b4s_lat_note_read(r, NULL, 0);
    }
    b4s_lat_exit_report();
    printf("input_latency_test: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
