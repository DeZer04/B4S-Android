/* B4S-Android: host test of the pad's press/release latch (runtime/pcport/runtime_pad.c, B4S_PAD_BUFFERED,
 * docs/research/input-path.md) on a Linux PC. runtime_pad.c is compiled into the test (PAD_C) and the headless
 * SDL (runtime/b4s/sdl_headless.c) linked beside it; the test plays the game's part (one scePadReadState per "frame") and feeds presses
 * from every source between the reads: the on-screen controls (runtime_pad_set_touch), the gamepad and the
 * keyboard (SDL events handed to the event watch), and the pad file (written while its poller runs).
 *
 *   pad_latch_test latch    the default (B4S_PAD_BUFFERED=1): every press and release reaches a read
 *   pad_latch_test plain    B4S_PAD_BUFFERED=0: the same presses are missed, and counted as missed
 *
 * Built and run by pad_latch_test.sh; exit status 1 when a read differs from the expectation. */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include PAD_C /* its static functions are what this test drives; the headless SDL is linked beside it */

void log_write(LogLevel level, const char *sub, const char *fmt, ...) { (void)level; (void)sub; (void)fmt; }
int bbgpu_overlay_captures_input(void) { return 0; }
int bbgpu_pad_rescan_take(void) { return 0; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(table[i].name, nid)) return (uintptr_t)table[i].function;
    return 0;
}

static int latch, failures, checks;
static char pad_path[256];

static void ms(int n) {
    const struct timespec t = {n / 1000, (n % 1000) * 1000000L};
    nanosleep(&t, NULL);
}
static PadData rd(void) {
    PadData d;
    if (pad_read_state(PAD_HANDLE, &d) != 0) { printf("FAIL: scePadReadState refused the handle\n"); exit(1); }
    return d;
}
/* want: the buttons this read must show with the latch (want_latch) and without it (want_plain). */
static void expect(const char *what, const PadData *d, uint32_t want_latch, uint32_t want_plain) {
    const uint32_t want = latch ? want_latch : want_plain;
    ++checks;
    if (d->buttons != want) {
        ++failures;
        printf("FAIL: %s: buttons 0x%x, expected 0x%x\n", what, d->buttons, want);
    } else {
        printf("ok:   %s: 0x%x\n", what, d->buttons);
    }
}
static void gamepad_event(Uint32 type, int button, bool down) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = type;
    e.gbutton.which = 7;
    e.gbutton.button = (Uint8)button;
    e.gbutton.down = down;
    pad_event_watch(NULL, &e);
}
static void trigger_event(int axis, Sint16 value) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
    e.gaxis.which = 7;
    e.gaxis.axis = (Uint8)axis;
    e.gaxis.value = value;
    pad_event_watch(NULL, &e);
}
static void key_event(SDL_Scancode sc, bool down) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.scancode = sc;
    e.key.down = down;
    pad_event_watch(NULL, &e);
}
static void pad_file(const char *text) {
    FILE *f = fopen(pad_path, "w");
    if (!f) { perror(pad_path); exit(1); }
    fputs(text, f);
    fclose(f);
}

int main(int argc, char **argv) {
    latch = argc < 2 || strcmp(argv[1], "plain");
    snprintf(pad_path, sizeof pad_path, "%s/pad.txt", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    pad_file("");
    setenv("BB_PAD_FILE", pad_path, 1);
    setenv("B4S_PAD_STATS_S", "1", 1);
    setenv("B4S_PAD_BUFFERED", latch ? "1" : "0", 1);
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (pad_init() || pad_open(1, 0, 0, NULL) != 1) { printf("FAIL: scePadInit/scePadOpen\n"); return 1; }
    ms(30); /* the pad file poller's first look */
    PadData d = rd();
    expect("idle", &d, 0, 0);

    /* 1. A tap of 40 ms between two reads (the on-screen controls). */
    runtime_pad_set_touch(BTN_CIRCLE, -1, -1, -1, -1); ms(40);
    runtime_pad_set_touch(0, -1, -1, -1, -1); ms(20);
    d = rd(); expect("on-screen tap between two reads", &d, BTN_CIRCLE, 0);
    d = rd(); expect("  then its release", &d, 0, 0);

    /* 2. A hold reads as before. */
    runtime_pad_set_touch(BTN_CIRCLE, -1, -1, -1, -1);
    d = rd(); expect("hold", &d, BTN_CIRCLE, BTN_CIRCLE);
    ms(30);
    d = rd(); expect("  still held", &d, BTN_CIRCLE, BTN_CIRCLE);
    runtime_pad_set_touch(0, -1, -1, -1, -1);
    d = rd(); expect("  let go", &d, 0, 0);

    /* 3. Released and pressed again between two reads while held: one read up, then down. */
    runtime_pad_set_touch(BTN_CIRCLE, -1, -1, -1, -1);
    d = rd(); expect("held", &d, BTN_CIRCLE, BTN_CIRCLE);
    runtime_pad_set_touch(0, -1, -1, -1, -1); ms(40);
    runtime_pad_set_touch(BTN_CIRCLE, -1, -1, -1, -1); ms(10);
    d = rd(); expect("  released and pressed again between two reads", &d, 0, BTN_CIRCLE);
    d = rd(); expect("  the second press", &d, BTN_CIRCLE, BTN_CIRCLE);
    runtime_pad_set_touch(0, -1, -1, -1, -1);
    d = rd(); expect("  let go", &d, 0, 0);

    /* 4. A 3 ms blip (a thumb on a button's edge) is not latched. */
    runtime_pad_set_touch(BTN_CROSS, -1, -1, -1, -1); ms(3);
    runtime_pad_set_touch(0, -1, -1, -1, -1); ms(30);
    d = rd(); expect("3 ms blip ignored", &d, 0, 0);

    /* 5. Two buttons tapped one after the other between two reads, the second still held. */
    runtime_pad_set_touch(BTN_CIRCLE, -1, -1, -1, -1); ms(30);
    runtime_pad_set_touch(BTN_CROSS, -1, -1, -1, -1); ms(30);
    d = rd(); expect("circle tapped, then cross held", &d, BTN_CIRCLE | BTN_CROSS, BTN_CROSS);
    d = rd(); expect("  cross still held", &d, BTN_CROSS, BTN_CROSS);
    runtime_pad_set_touch(0, -1, -1, -1, -1);
    d = rd(); expect("  let go", &d, 0, 0);

    /* 6. The gamepad (SDL events of port 1's pad, instance 7 here): Circle is EAST; L2 the left trigger. */
    atomic_store(&watch_pad_id, 7);
    gamepad_event(SDL_EVENT_GAMEPAD_BUTTON_DOWN, SDL_GAMEPAD_BUTTON_EAST, true); ms(40);
    gamepad_event(SDL_EVENT_GAMEPAD_BUTTON_UP, SDL_GAMEPAD_BUTTON_EAST, false); ms(20);
    d = rd(); expect("gamepad tap between two reads", &d, BTN_CIRCLE, 0);
    d = rd(); expect("  then its release", &d, 0, 0);
    trigger_event(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32767); ms(40);
    trigger_event(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0); ms(20);
    d = rd(); expect("left trigger tap between two reads", &d, BTN_L2, 0);
    if (latch && d.l2 != 255) { ++failures; printf("FAIL: the latched L2 press has l2=%u\n", d.l2); }
    d = rd(); expect("  then its release", &d, 0, 0);
    { /* another pad's events (instance 8) do not count */
        SDL_Event e;
        memset(&e, 0, sizeof e);
        e.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN; e.gbutton.which = 8; e.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
        e.gbutton.down = true;
        pad_event_watch(NULL, &e); ms(40);
        e.type = SDL_EVENT_GAMEPAD_BUTTON_UP; e.gbutton.down = false;
        pad_event_watch(NULL, &e); ms(20);
    }
    d = rd(); expect("a pad that is not port 1's is not latched", &d, 0, 0);

    /* 7. The keyboard (LShift is Circle). */
    key_event(SDL_SCANCODE_LSHIFT, true); ms(40);
    key_event(SDL_SCANCODE_LSHIFT, false); ms(20);
    d = rd(); expect("key tap between two reads", &d, BTN_CIRCLE, 0);
    d = rd(); expect("  then its release", &d, 0, 0);

    /* 8. The pad file, written and emptied between two reads (its poller looks every 10 ms). */
    pad_file("circle\n"); ms(60);
    pad_file(""); ms(40);
    d = rd(); expect("pad file press between two reads", &d, BTN_CIRCLE, 0);
    d = rd(); expect("  then its release", &d, 0, 0);
    pad_file("circle\n"); ms(40);
    d = rd(); expect("pad file press held", &d, BTN_CIRCLE, BTN_CIRCLE);
    pad_file(""); ms(40);
    d = rd(); expect("  released", &d, 0, 0);

    /* 9. A touchpad tap between two reads comes with its touch point (the game wants one). */
    runtime_pad_set_touch(BTN_TOUCHPAD, -1, -1, -1, -1); ms(40);
    runtime_pad_set_touch(0, -1, -1, -1, -1); ms(20);
    d = rd(); expect("touchpad tap between two reads", &d, BTN_TOUCHPAD, 0);
    if (latch && d.touch_count != 1) { ++failures; printf("FAIL: the latched touchpad press has %u touches\n", d.touch_count); }
    d = rd(); expect("  then its release", &d, 0, 0);

    /* 10. The stats window (1 s here) and the totals. */
    ms(1100);
    d = rd(); /* closes the stats window: its "Pad input" line */
    runtime_pad_report();
    const unsigned long long want_missed = 8; /* without the latch: the taps of 1, 3 (a re-press), 5, 6 (2), 7, 8, 9 */
    printf("%s: %d checks, %d failed; presses received %llu, seen %llu, kept %llu, missed %llu\n",
           latch ? "latch" : "plain", checks, failures, pad_totals.received, pad_totals.seen, pad_totals.kept,
           pad_totals.missed);
    if (latch ? pad_totals.kept != want_missed || pad_totals.missed != 0 : pad_totals.missed != want_missed) {
        ++failures;
        printf("FAIL: totals (expected %s %llu)\n", latch ? "kept" : "missed", want_missed);
    }
    return failures ? 1 : 0;
}
