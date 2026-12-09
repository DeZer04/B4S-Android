/* B4S-Android: the BGM that went silent after a track change (docs/research/bgm-restart-2026-12-09.md), replayed against
 * the Ngs2 sound graph (runtime/pcport/runtime_ngs2_graph.c) on a Linux PC. tools/bench/ngs2_restart_test.sh runs it with
 * the default build and with B4S_NGS2_SETUP_RESET=off.
 *
 * The game's ATRAC9 stream object (v1.02 eboot, class with vtable 0x13ec530) is modelled field by field:
 *   - clear 0xe01dc0 (vtable +0x10, called at creation and by the request's release after Stop): every counter 0;
 *   - start 0xe02040 (+0x30, stream thread): sampler setup (VoiceControl 0x10000000), then active (+0x264) = 1;
 *   - load 0xe02790 (+0xd0, stream thread, every 50 ms): while the ring holds less than 32 KiB, read the file into it
 *     (64 KiB ring, 4 KiB kept free), then fill (+0x248) += bytes;
 *   - update 0xe02980 (+0xd8, audio thread, every grain): submit what was loaded and not yet submitted as waveform
 *     blocks (flags bit 0 = more follows, bit 1 = continuation), then GetState: the growth of decodedDataSize since the
 *     last read (+0x244), if positive, is played: read position += it, pending (+0x240) and fill -= it;
 *   - Stop 0xe00fe0 (+0x40): event 1. The request's release (0xde8a80 / 0xde9e10): Stop again, then clear.
 * The voice is PCM16 here (no ATRAC9 data in the repo); the streamer only reads byte counts, the same for both formats.
 *
 * Sequence (the tester's ngs2.log of 2026-12-09, Infinix GT 20 Pro): track A on voice 0 (new) for 17.7 s, track B on
 * voice 1 (new) crossfades in, A stops (event 1 twice) and is released; 9 s later A starts again on voice 0. On the phone
 * the audio thread's update ran once between A's setup and the end of the loader's first read (start -> first chunk took
 * 7 ms, a grain is 5.3 ms). That update read voice 0's old decodedDataSize. Three orders of the restart are run:
 *   no_race:      start, load, update (no read in between);
 *   during_read:  start, the loader picks its first chunk, an update runs, the loader adds the chunk (the phone's case:
 *                 one 61,440-byte chunk, then nothing - "starved" at 3.4 s);
 *   before_read:  start, an update, then the loader (no chunk at all).
 * Each must play 10 s of A after the restart; a fresh voice and a reused one must report the same state after setup.
 *
 *   ngs2_restart_test           exit 0: every case plays
 *   ngs2_restart_test expect-starve   exit 0: during_read and before_read starve (the old behaviour reproduced) */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

ssize_t compat_read_own_memory(void *out, const void *source, size_t size) {
    memcpy(out, source, size);
    return (ssize_t)size;
}
uint64_t b4s_guest_call(uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    (void)a1, (void)a2, (void)a3, (void)a4, (void)a5;
    if (fn) ((void (*)(void *))(uintptr_t)fn)((void *)(uintptr_t)a0);
    return 0;
}
#define B4S_GUEST_CALL1(fn, a) b4s_guest_call((uint64_t)(uintptr_t)(fn), (uint64_t)(uintptr_t)(a), 0, 0, 0, 0, 0)
#include "runtime.h"
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(table[i].name, nid)) return (uintptr_t)table[i].function;
    return 0;
}
int64_t runtime_file_open(const char *path, int flags, int mode) { (void)path, (void)flags, (void)mode; return -1; }
int64_t runtime_file_close(int fd) { (void)fd; return 0; }
int64_t runtime_file_pread(int fd, void *buffer, uint64_t size, int64_t offset) {
    (void)fd, (void)buffer, (void)size, (void)offset;
    return -1;
}
#include "runtime_ngs2_graph.c"

/* ---- VoiceControl helpers (as tools/bench/ngs2_lean_test.c) ---- */
typedef struct { unsigned char bytes[64]; } Param;
static Param param(uint32_t id, const void *payload, uint16_t payload_size) {
    Param p = {{0}};
    const uint16_t size = (uint16_t)(8 + payload_size);
    memcpy(p.bytes, &size, 2);
    memcpy(p.bytes + 4, &id, 4);
    memcpy(p.bytes + 8, payload, payload_size);
    return p;
}
static void control(uintptr_t voice, Param p) {
    if (ngs2_voice_control(voice, p.bytes) != ORBIS_OK) { fprintf(stderr, "VoiceControl failed\n"); exit(1); }
}
static void event(uintptr_t v, uint32_t e) {
    uint32_t payload[2] = {e, 0};
    control(v, param(0x06, payload, 8));
}
static void setup(uintptr_t v, uint32_t type, uint32_t channels, uint32_t rate) {
    uint32_t s[4] = {type, channels, rate, 0};
    control(v, param(0x10000000, s, 16));
}
static void blocks(uintptr_t v, const void *data, uint32_t flags, const Ngs2Block *list, uint32_t count) {
    unsigned char b[24] = {0};
    memcpy(b, &data, 8);
    memcpy(b + 8, &flags, 4);
    memcpy(b + 12, &count, 4);
    memcpy(b + 16, &list, 8);
    control(v, param(0x10000001, b, 24));
}
typedef struct { uint32_t flags; float envelope, peak; uint32_t reserved; uint64_t samples, bytes, user; const void *data; } State;
static State get_state(uintptr_t v) {
    State s;
    memset(&s, 0xcc, sizeof s);
    if (ngs2_voice_state(v, (unsigned char *)&s, sizeof s) != ORBIS_OK) { fprintf(stderr, "GetState failed\n"); exit(1); }
    return s;
}

/* ---- the game's stream object ---- */
#define RING 0x10000u
#define CHANNELS 2u
#define RATE 6000u /* PCM16 stereo at 6 kHz: 24,000 bytes a second, about the BGM's ATRAC9 rate (18 KB/s) */
typedef struct {
    uintptr_t voice;                 /* +0x10 */
    const unsigned char *file;       /* the track: one waveform block, played once (no loop in this test) */
    uint32_t file_size;
    unsigned char *ring;             /* +0x218, 64 KiB */
    uint32_t load_block, load_offset, load_pos;  /* +0x228, +0x230, +0x23c */
    uint32_t submit_block, submit_offset;        /* +0x22c, +0x234 */
    uint32_t read_pos, pending, last_bytes;      /* +0x238, +0x240, +0x244 */
    uint32_t fill;                               /* +0x248 */
    int active;                                  /* +0x264 */
    unsigned submits;
} Stream;
static void stream_clear(Stream *s) { /* 0xe01dc0 */
    s->load_block = s->load_offset = s->load_pos = 0;
    s->submit_block = s->submit_offset = 0;
    s->read_pos = s->pending = s->last_bytes = 0;
    s->fill = 0;
    s->active = 0;
}
static void stream_start(Stream *s) { /* 0xe02040: setup, then active */
    setup(s->voice, 0x12, CHANNELS, RATE);
    s->active = 1;
}
/* 0xe02790, one iteration of its loop: the chunk it reads now (0: nothing to load). */
static uint32_t stream_load_pick(const Stream *s) {
    if (s->fill >= RING / 2 || s->load_block >= 1) return 0;
    uint32_t n = RING - s->load_pos, room = RING - s->fill - 0x1000u, left = s->file_size - s->load_offset;
    if (room < n) n = room;
    if (left < n) n = left;
    return n;
}
static void stream_load_read(Stream *s, uint32_t n) {
    memcpy(s->ring + s->load_pos, s->file + s->load_offset, n);
    s->load_offset += n;
    if (s->load_offset >= s->file_size) { ++s->load_block; s->load_offset = 0; }
    s->load_pos = (s->load_pos + n) % RING;
}
static void stream_load(Stream *s) {
    for (uint32_t n; s->active && (n = stream_load_pick(s)) != 0;) {
        stream_load_read(s, n);
        s->fill += n;
    }
}
static void stream_update(Stream *s) { /* 0xe02980 */
    if (!s->active) return;
    while (s->submit_block < 1) {
        const uint32_t at = (s->pending + s->read_pos) % RING;
        uint32_t n = s->fill - s->pending, left = s->file_size - s->submit_offset;
        if (left < n) n = left;
        if (RING - at < n) n = RING - at;
        if ((int32_t)n <= 0) break;
        const uint32_t more = s->submit_offset + n < s->file_size ? 1u : 0u; /* one block, no repeat */
        const uint32_t flags = s->submit_offset ? more + 2u : more;
        Ngs2Block b = {0, n, 0, 0, s->file_size / (2 * CHANNELS), 0, 0};
        blocks(s->voice, s->ring + at, flags, &b, 1);
        ++s->submits;
        s->pending += n;
        s->submit_offset += n;
        if (s->submit_offset >= s->file_size) { ++s->submit_block; s->submit_offset = 0; }
    }
    const uint32_t bytes = (uint32_t)get_state(s->voice).bytes;
    if (bytes > s->last_bytes) {
        const uint32_t played = bytes - s->last_bytes;
        s->last_bytes = bytes;
        s->read_pos = (s->read_pos + played) % RING;
        s->pending -= played;
        s->fill -= played;
    }
}
static void stream_stop(Stream *s) { event(s->voice, 1); }               /* 0xe00fe0 */
static void stream_release(Stream *s) { stream_stop(s); stream_clear(s); } /* 0xde8a80: Stop, routing, clear */

/* ---- the two threads ---- */
static void *g_system;
static float g_out[NGS2_MAX_GRAIN * 2];
static unsigned g_grain;
static Stream g_a, g_b;
static void grain(void) { /* the audio thread: the streamers' update, then SystemRender */
    stream_update(&g_a);
    stream_update(&g_b);
    Ngs2RenderBuffer buffer = {g_out, 256 * 2 * sizeof(float), 0, 2}; /* one grain: 256 stereo frames */
    ngs2_render(g_system, &buffer, 1);
    if (++g_grain % 9 == 0) { stream_load(&g_a); stream_load(&g_b); } /* the stream thread: every 50 ms */
}
static void grains(unsigned n) { while (n--) grain(); }
static unsigned ms(double t) { return (unsigned)(t * 48000.0 / 256.0 / 1000.0 + 0.5); }

/* The game sends events 5 and 0 about 170 ms after the first chunk (ngs2.log 18.409 -> 18.577). */
static void play_after_first_chunk(Stream *s) {
    for (unsigned guard = 0; !s->submits && guard < 1000; ++guard) grain();
    grains(ms(170));
    event(s->voice, 5);
    event(s->voice, 0);
}

static unsigned char *make_track(uint32_t bytes, int16_t level) {
    unsigned char *t = malloc(bytes);
    for (uint32_t i = 0; i + 1 < bytes; i += 2) {
        const int16_t v = (int16_t)(((i / 2) % 40 < 20) ? level : -level);
        memcpy(t + i, &v, 2);
    }
    return t;
}

typedef enum { NO_RACE, DURING_READ, BEFORE_READ } Order;
static const char *const order_names[] = {"no_race", "during_read", "before_read"};

/* One run of the tester's sequence; returns the bytes A played in the 10 s after its restart. */
static uint64_t run(Order order, unsigned *submits_after, uint32_t *last_bytes_seen) {
    static unsigned char ring_a[RING], ring_b[RING];
    unsigned char option[40] = {0};
    const uint32_t grain_size = 256, rate = 48000;
    memcpy(option + 32, &grain_size, 4);
    memcpy(option + 36, &rate, 4);
    g_system = NULL;
    ngs2_system_create(option, NULL, &g_system);
    unsigned char rack_option[64] = {0};
    const uint32_t voices = 4;
    memcpy(rack_option + 32, &voices, 4);
    void *rack = NULL;
    ngs2_rack_create(g_system, 0x1000, rack_option, NULL, &rack);
    uintptr_t v0 = 0, v1 = 0;
    ngs2_rack_voice(rack, 0, &v0);
    ngs2_rack_voice(rack, 1, &v1);
    const uint32_t track = 60u * RATE * CHANNELS * 2u; /* 60 s */
    memset(&g_a, 0, sizeof g_a), memset(&g_b, 0, sizeof g_b);
    g_a.voice = v0, g_a.file = make_track(track, 8000), g_a.file_size = track, g_a.ring = ring_a;
    g_b.voice = v1, g_b.file = make_track(track, 6000), g_b.file_size = track, g_b.ring = ring_b;
    stream_clear(&g_a), stream_clear(&g_b);
    g_grain = 0;

    /* A on voice 0 (new): 17.7 s. */
    stream_start(&g_a);
    stream_load(&g_a);
    play_after_first_chunk(&g_a);
    grains(ms(15600));
    /* B on voice 1 (new) crossfades in; A stops 0.3 s after B starts, released 54 ms later. */
    stream_start(&g_b);
    stream_load(&g_b);
    play_after_first_chunk(&g_b);
    grains(ms(310));
    stream_stop(&g_a);
    grains(ms(54));
    stream_release(&g_a);
    grains(ms(9200));
    /* A again on voice 0. */
    stream_start(&g_a);
    if (order == BEFORE_READ) stream_update(&g_a); /* the audio thread's update between setup and the read */
    if (order == DURING_READ) {
        const uint32_t n = stream_load_pick(&g_a);
        stream_load_read(&g_a, n);
        stream_update(&g_a); /* while the loader is in its read: fill not raised yet */
        g_a.fill += n;
    }
    stream_load(&g_a);
    const unsigned submits0 = g_a.submits;
    play_after_first_chunk(&g_a);
    const uint64_t at_play = get_state(v0).bytes;
    grains(ms(2000)); /* B stops 2 s later (event 1 twice), as on the phone */
    stream_stop(&g_b);
    grains(ms(54));
    stream_release(&g_b);
    grains(ms(8000));
    const State after = get_state(v0);
    *submits_after = g_a.submits - submits0;
    *last_bytes_seen = g_a.last_bytes;
    free((void *)g_a.file), free((void *)g_b.file);
    ngs2_rack_destroy(rack, NULL);
    ngs2_system_destroy(g_system, NULL);
    return after.bytes - at_play;
}

/* A voice that played and was stopped, then set up again, against a new voice set up the same way. */
static int compare_fresh_and_reused(void) {
    unsigned char option[40] = {0};
    void *system = NULL, *rack = NULL;
    ngs2_system_create(option, NULL, &system);
    unsigned char rack_option[64] = {0};
    const uint32_t voices = 2;
    memcpy(rack_option + 32, &voices, 4);
    ngs2_rack_create(system, 0x1000, rack_option, NULL, &rack);
    uintptr_t used = 0, fresh = 0;
    ngs2_rack_voice(rack, 0, &used);
    ngs2_rack_voice(rack, 1, &fresh);
    static unsigned char data[RING];
    memset(data, 0x11, sizeof data);
    Ngs2Block b = {0, RING - 0x1000u, 0, 0, 1000000, 0, 0};
    setup(used, 0x12, CHANNELS, RATE);
    blocks(used, data, 1, &b, 1);
    event(used, 5), event(used, 0);
    float out[NGS2_MAX_GRAIN * 2];
    Ngs2RenderBuffer buffer = {out, 256 * 2 * sizeof(float), 0, 2};
    for (int i = 0; i < 400; ++i) ngs2_render(system, &buffer, 1);
    event(used, 1), event(used, 1);
    setup(used, 0x12, CHANNELS, RATE);
    setup(fresh, 0x12, CHANNELS, RATE);
    const State a = get_state(used), f = get_state(fresh);
    uint32_t fa = 0, ff = 0;
    ngs2_voice_flags(used, &fa), ngs2_voice_flags(fresh, &ff);
    const int same = !memcmp(&a, &f, sizeof a) && fa == ff;
    printf("after setup: reused voice samples=%llu bytes=%llu flags=%#x, new voice samples=%llu bytes=%llu flags=%#x: %s\n",
           (unsigned long long)a.samples, (unsigned long long)a.bytes, fa, (unsigned long long)f.samples,
           (unsigned long long)f.bytes, ff, same ? "same" : "DIFFERENT");
    ngs2_rack_destroy(rack, NULL);
    ngs2_system_destroy(system, NULL);
    return same;
}

int main(int argc, char **argv) {
    const int expect_starve = argc > 1 && !strcmp(argv[1], "expect-starve");
    const char *mode = getenv("B4S_NGS2_SETUP_RESET");
    printf("B4S_NGS2_SETUP_RESET=%s\n", mode ? mode : "(unset: setup resets)");
    const uint64_t want = 10u * RATE * CHANNELS * 2u; /* 10 s of A after the restart */
    int failures = 0, starved = 0;
    for (Order order = NO_RACE; order <= BEFORE_READ; ++order) {
        unsigned submits = 0;
        uint32_t last = 0;
        const uint64_t played = run(order, &submits, &last);
        const int ok = played >= want * 9 / 10;
        printf("%-12s A after its restart: played %llu bytes of %llu (%.1f s), %u chunks submitted, streamer's last read %u: %s\n",
               order_names[order], (unsigned long long)played, (unsigned long long)want,
               (double)played / (RATE * CHANNELS * 2), submits, last, ok ? "plays" : "STARVED");
        if (!ok) { ++failures; if (order != NO_RACE) ++starved; }
    }
    const int same = compare_fresh_and_reused();
    if (expect_starve) {
        const int reproduced = starved == 2 && failures == 2 && !same;
        printf("%s\n", reproduced ? "REPRODUCED: the old behaviour starves both racing orders" : "NOT REPRODUCED");
        return reproduced ? 0 : 1;
    }
    const int pass = !failures && same;
    printf("%s\n", pass ? "PASS: every order keeps playing, a reused voice reads like a new one" : "FAIL");
    return pass ? 0 : 1;
}
