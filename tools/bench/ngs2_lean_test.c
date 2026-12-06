/* B4S-Android: B4S_AUDIO_LEAN=1 against the default render of the Ngs2 sound graph (runtime/pcport/runtime_ngs2_graph.c),
 * bit for bit, on a Linux PC (tools/bench/ngs2_lean_test.sh runs it twice, with and without the variable, and
 * compares). A scripted session on the graph the game builds (three sampler racks, submixers with effect callbacks,
 * a wet rack, two mastering voices into two render buffers): PCM16 stereo and mono voices at the system rate (the
 * lean run path) and pitched, float PCM, one-shots that end inside a render, repeats, a streaming voice fed in
 * chunks that runs dry, matrix and mono-to-stereo sends, pauses, stops and resumes, pitch changes, a submixer
 * re-patched, channel counts changed, and an effect callback that starts and stops voices from inside the render.
 * Every render's buffers and, every 16 renders, every sampler's GetState are hashed (FNV-1a over the bits).
 * ATRAC9 voices are left out (no data); their path is the default one in both modes.
 *
 *   ngs2_lean_test [renders, default 6000] [timing renders, default 20000]
 *
 * Prints "hash <16 hex digits>" and the time per render of a battle-like mix (60 playing PCM voices of 861). */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>

ssize_t compat_read_own_memory(void *out, const void *source, size_t size) {
    memcpy(out, source, size);
    return (ssize_t)size;
}
/* The effect callbacks are native functions here: fn(context). */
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

/* The graph reads the clock when a voice starts (its twin search pairs voices started within 50 ms): a clock that
 * moves 5.333 ms per render keeps both runs on the same decisions however fast they render. */
static uint64_t fake_ns = 1000000000ull;
static int fake_clock_gettime(clockid_t id, struct timespec *t) {
    (void)id;
    t->tv_sec = (time_t)(fake_ns / 1000000000ull);
    t->tv_nsec = (long)(fake_ns % 1000000000ull);
    return 0;
}
static uint64_t real_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
#define clock_gettime fake_clock_gettime
#include "runtime_ngs2_graph.c"
#undef clock_gettime

/* ---- helpers (as tools/bench/ngs2_bench.c) ---- */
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
static void control_u32(uintptr_t voice, uint32_t id, uint32_t a, uint32_t b) {
    uint32_t payload[2] = {a, b};
    control(voice, param(id, payload, 8));
}
static void control_f(uintptr_t voice, uint32_t id, uint32_t a, float b) {
    unsigned char payload[8];
    memcpy(payload, &a, 4);
    memcpy(payload + 4, &b, 4);
    control(voice, param(id, payload, 8));
}
static void *rack(void *system, uint32_t id, uint32_t voices) {
    unsigned char option[64] = {0};
    memcpy(option + 32, &voices, 4);
    void *out = NULL;
    if (ngs2_rack_create(system, id, option, NULL, &out) != ORBIS_OK) { fprintf(stderr, "RackCreate failed\n"); exit(1); }
    return out;
}
static uintptr_t voice(void *r, uint32_t index) {
    uintptr_t out = 0;
    ngs2_rack_voice(r, index, &out);
    return out;
}
static void patch(uintptr_t from, uint32_t port, uintptr_t to) {
    unsigned char payload[16] = {0};
    memcpy(payload, &port, 4);
    memcpy(payload + 8, &to, 8);
    control(from, param(0x05, payload, 16));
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
static void pitch(uintptr_t v, float ratio) { control(v, param(0x10000005, &ratio, 4)); }
static void event(uintptr_t v, uint32_t e) { control_u32(v, 0x06, e, 0); }
static void matrix(uintptr_t v, uint32_t id, const float *levels, uint32_t count) {
    unsigned char b[16] = {0};
    memcpy(b, &id, 4);
    memcpy(b + 4, &count, 4);
    memcpy(b + 8, &levels, 8);
    control(v, param(0x01, b, 16));
}
static void fx(uintptr_t v, uint32_t id, void (*fn)(void *), uint64_t data0) {
    unsigned char b[32] = {0};
    const uintptr_t f = (uintptr_t)fn;
    memcpy(b, &f, 8);
    memcpy(b + 8, &data0, 8);
    control(v, param(id, b, 32));
}
static uint64_t fnv(uint64_t h, const void *data, size_t size) {
    const unsigned char *p = data;
    for (size_t i = 0; i < size; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}
static uint32_t rng = 12345;
static uint32_t next_random(void) {
    rng = rng * 1664525u + 1013904223u;
    return rng >> 8;
}

/* ---- the effect callbacks ---- */
static uintptr_t fx_toggle_voice;
static uint32_t fx_calls;
/* A submixer effect: a gain and a one-pole filter per channel (state in the voice's user data), and every 97th call
 * it stops or starts a sampler voice from inside the render (the game's effects call VoiceControl too). */
static float fx_state[8][8];
static void effect(void *arg) {
    Ngs2UserFxContext *c = arg;
    const uint32_t slot = (uint32_t)c->data[0] & 7;
    for (uint32_t ch = 0; ch < c->channel_count && ch < 8; ++ch) {
        float *x = c->channels[ch], s = fx_state[slot][ch];
        for (uint32_t f = 0; f < c->grain; ++f) {
            s = s * 0.75f + x[f] * 0.25f;
            x[f] = x[f] * 0.9f + s * 0.1f;
        }
        fx_state[slot][ch] = s;
    }
    /* channels past the count must arrive cleared */
    for (uint32_t ch = c->channel_count; ch < 8; ++ch)
        for (uint32_t f = 0; f < c->grain; ++f)
            if (c->channels[ch][f] != 0.0f) { fprintf(stderr, "effect: channel %u not cleared\n", ch); exit(2); }
    if (++fx_calls % 97 == 0 && fx_toggle_voice) event(fx_toggle_voice, fx_calls % 194 ? NGS2_EVENT_STOP : NGS2_EVENT_RESET);
}

int main(int argc, char **argv) {
    const uint32_t renders = argc > 1 ? (uint32_t)atoi(argv[1]) : 6000;
    const uint32_t timing = argc > 2 ? (uint32_t)atoi(argv[2]) : 20000;
    unsigned char option[40] = {0};
    const uint32_t grain = 256, rate = 48000;
    memcpy(option + 32, &grain, 4);
    memcpy(option + 36, &rate, 4);
    void *system = NULL;
    ngs2_system_create(option, NULL, &system);
    void *samplers[3] = {rack(system, 0x1000, 287), rack(system, 0x1000, 287), rack(system, 0x1000, 287)};
    void *submix = rack(system, 0x2000, 24), *wet = rack(system, 0x2001, 4), *master = rack(system, 0x3000, 2);
    const uintptr_t mix0 = voice(submix, 0), mix1 = voice(submix, 1), mix2 = voice(submix, 2);
    const uintptr_t out0 = voice(master, 0), out1 = voice(master, 1);
    control_u32(mix0, 0x20000000, 2, 0);
    control_u32(mix1, 0x20000000, 8, 0);
    control_u32(mix2, 0x20000000, 2, 0);
    control_u32(out0, 0x30000000, 2, 0);
    control_u32(out0, 0x30000005, 0, 0);
    control_u32(out1, 0x30000000, 8, 0);
    control_u32(out1, 0x30000005, 1, 0);
    fx(mix0, 0x20000004, effect, 1);
    fx(mix1, 0x20000004, effect, 2);
    patch(mix0, 0, out0);
    patch(mix1, 0, out1);
    patch(mix2, 0, mix0); /* a submixer into a submixer: levels */
    const float mix1_levels[16] = {1, 0, 0.5f, 0.25f, 0, 1, 0.5f, 0.25f, 0.7f, 0.7f, 0, 0, 0, 0, 0.3f, 0.3f};
    matrix(mix1, 0, mix1_levels, 16);
    control_u32(mix1, 0x03, 0, 0); /* port 0 through matrix 0 */
    const uintptr_t wet0 = voice(wet, 0);
    control_u32(wet0, 0x20010000, 2, 0);
    patch(wet0, 0, out0);
    event(mix0, 0), event(mix1, 0), event(mix2, 0), event(wet0, 0), event(out0, 0), event(out1, 0);

    /* Sound data: 1.5 s of stereo PCM16, mono PCM16, stereo float. */
    const uint32_t frames = 72000;
    int16_t *pcm = malloc((size_t)frames * 2 * sizeof *pcm), *mono = malloc((size_t)frames * sizeof *mono);
    float *flt = malloc((size_t)frames * 2 * sizeof *flt);
    for (uint32_t f = 0; f < frames * 2; ++f) {
        pcm[f] = (int16_t)(next_random() & 0xffff);
        flt[f] = (float)(int32_t)(next_random() & 0xffff) / 40000.0f - 0.8f;
    }
    for (uint32_t f = 0; f < frames; ++f) mono[f] = (int16_t)((f % 64 < 32 ? 1 : -1) * (int)(f * 37 % 30000)) ;
    mono[100] = 0, mono[101] = -1; /* zeros and small values next to each other */
    Ngs2Block loop_stereo = {0, frames * 4, 0xffffffffu, 0, frames, 0, 0};
    Ngs2Block loop_mono = {0, frames * 2, 0xffffffffu, 0, frames, 0, 0};
    Ngs2Block loop_float = {0, frames * 8, 0xffffffffu, 0, frames, 0, 0};
    Ngs2Block shot = {4000, 3001 * 4, 0, 0, 3001, 0, 7}; /* ends inside a render */
    Ngs2Block twice = {0, 999 * 2, 1, 0, 999, 0, 0};    /* mono, played twice */

    /* The voices: 3 racks x 20 of each kind, routed into the submixers (and the wet rack on port 1). */
    enum { KINDS = 6 };
    uintptr_t all[3 * 40];
    uint32_t kinds[3 * 40], count = 0;
    for (uint32_t r = 0; r < 3; ++r)
        for (uint32_t k = 0; k < 40; ++k) {
            const uintptr_t v = voice(samplers[r], 3 + k * 7);
            const uint32_t kind = k % KINDS;
            switch (kind) {
            case 0: setup(v, 0x12, 2, rate); blocks(v, pcm, 0, &loop_stereo, 1); break;                 /* run path */
            case 1: setup(v, 0x12, 1, rate); blocks(v, mono, 0, &loop_mono, 1); break;                  /* run path, mono */
            case 2: setup(v, 0x12, 2, rate); blocks(v, pcm, 0, &loop_stereo, 1); pitch(v, 1.0f + (float)k / 97.0f); break;
            case 3: setup(v, 0x13, 2, 44100); blocks(v, flt, 0, &loop_float, 1); break;                 /* resampled float */
            case 4: setup(v, 0x12, 2, rate); blocks(v, pcm, 0, &shot, 1); break;                        /* one-shot */
            case 5: setup(v, 0x12, 1, 24000); blocks(v, mono, 0, &twice, 1); break;                     /* repeats, half rate */
            }
            patch(v, 0, k % 3 == 0 ? mix0 : k % 3 == 1 ? mix1 : mix2);
            if (k % 5 == 0) patch(v, 1, wet0);
            control_f(v, 0x02, 0, 0.3f + (float)(k % 4) * 0.2f);
            all[count] = v;
            kinds[count++] = kind;
        }
    for (uint32_t i = 0; i < count; i += 2) event(all[i], NGS2_EVENT_RESET);
    fx_toggle_voice = all[7];
    /* A streaming voice fed 4096-frame chunks, two at a time, every 40 renders: it runs dry in between. */
    const uintptr_t stream = voice(samplers[2], 286);
    setup(stream, 0x12, 2, rate);
    patch(stream, 0, mix0);
    Ngs2Block chunks[2] = {{0, 4096 * 4, 0, 0, 4096, 0, 1}, {4096 * 4, 4096 * 4, 0, 0, 4096, 0, 2}};

    float *buffer0 = calloc(grain * 2, sizeof *buffer0), *buffer1 = calloc(grain * 8, sizeof *buffer1);
    Ngs2RenderBuffer rb[2] = {{buffer0, grain * 2 * sizeof *buffer0, 0, 2}, {buffer1, grain * 8 * sizeof *buffer1, 0, 8}};
    uint64_t hash = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < renders; ++i) {
        /* the script */
        if (i % 40 == 0) {
            blocks(stream, pcm, i ? 3 : 1, chunks, 2);
            if (i == 0) event(stream, NGS2_EVENT_RESET);
        }
        if (i % 13 == 0) {
            const uint32_t at = next_random() % count;
            switch (next_random() % 6) {
            case 0: event(all[at], NGS2_EVENT_RESET); break;
            case 1: event(all[at], NGS2_EVENT_STOP); break;
            case 2: event(all[at], NGS2_EVENT_PAUSE); break;
            case 3: event(all[at], NGS2_EVENT_RESUME_A); break;
            case 4: if (kinds[at] == 0 || kinds[at] == 2) pitch(all[at], next_random() % 3 ? 1.0f : 1.0f + (float)(next_random() % 50) / 113.0f); break;
            case 5: control_f(all[at], 0x02, 0, (float)(next_random() % 9) * 0.1f); break;
            }
        }
        if (i % 500 == 250) { event(mix2, NGS2_EVENT_PAUSE); }
        if (i % 500 == 300) { event(mix2, NGS2_EVENT_RESUME_A); }
        if (i == renders / 3) { patch(mix2, 0, mix1); control_u32(mix1, 0x20000000, 6, 0); }
        if (i == renders / 2) { event(out1, NGS2_EVENT_STOP); }
        if (i == renders / 2 + 200) { event(out1, NGS2_EVENT_RESET); control_u32(mix0, 0x20000000, 4, 0); }
        if (ngs2_render(system, rb, 2) != ORBIS_OK) { fprintf(stderr, "render failed\n"); return 1; }
        fake_ns += 5333333;
        hash = fnv(hash, buffer0, grain * 2 * sizeof *buffer0);
        hash = fnv(hash, buffer1, grain * 8 * sizeof *buffer1);
        if (i % 16 == 0) {
            for (uint32_t k = 0; k < count; ++k) {
                unsigned char state[48];
                ngs2_voice_state(all[k], state, sizeof state);
                hash = fnv(hash, state, 32); /* flags, envelope, peak, samples, bytes, user data (not the data pointer) */
                uint32_t flags = 0;
                ngs2_voice_flags(all[k], &flags);
                hash = fnv(hash, &flags, 4);
            }
            unsigned char state[48];
            ngs2_voice_state(stream, state, sizeof state);
            hash = fnv(hash, state, 32);
        }
    }
    printf("lean %d: %u renders, hash %016llx, %u effect calls\n", ngs2_lean, renders, (unsigned long long)hash, fx_calls);

    /* Timing: a battle-like mix, ~60 voices playing of 861. */
    for (uint32_t i = 0; i < count; ++i) event(all[i], i < 60 ? NGS2_EVENT_RESET : NGS2_EVENT_STOP);
    for (uint32_t i = 0; i < 200; ++i) ngs2_render(system, rb, 2);
    const uint64_t t0 = real_now_ns();
    for (uint32_t i = 0; i < timing; ++i) {
        if (i % 64 == 0) event(all[i / 64 % 60], NGS2_EVENT_RESET); /* the one-shots come back */
        ngs2_render(system, rb, 2);
        fake_ns += 5333333;
    }
    const double us = (double)(real_now_ns() - t0) / timing / 1000.0;
    printf("lean %d: %.2f us per render, %.1f ms per second of sound\n", ngs2_lean, us, us * (rate / (double)grain) / 1000.0);
    return 0;
}
