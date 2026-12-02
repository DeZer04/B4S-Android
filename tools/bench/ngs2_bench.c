/* B4S-Android: a host benchmark of the Ngs2 sound graph's SystemRender (runtime/pcport/runtime_ngs2_graph.c).
 * It builds the graph the game uses (three sampler racks, two submixers, a mastering voice), plays PCM16 voices
 * through it and times renders of 256 frames. ATRAC9 voices and the game's effect callbacks are left out: the
 * first needs real ATRAC9 data, the second guest code. On a Linux PC (tools/bench/ngs2_bench.sh):
 *
 *   ngs2_bench [sampler voices per rack, default 128] [playing voices, default 24] [renders, default 20000]
 *
 * NGS2_SRC picks the graph source to build in (a copy of an older version, for before/after). */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>

/* What the graph needs from the runtime and FEX. */
ssize_t compat_read_own_memory(void *out, const void *source, size_t size) {
    memcpy(out, source, size);
    return (ssize_t)size;
}
uint64_t b4s_guest_call(uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    (void)fn, (void)a0, (void)a1, (void)a2, (void)a3, (void)a4, (void)a5;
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

#ifndef NGS2_SRC
#define NGS2_SRC "runtime_ngs2_graph.c"
#endif
#include NGS2_SRC

/* One parameter of a VoiceControl list: header {size, next, id} and its payload. */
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
static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

int main(int argc, char **argv) {
    const uint32_t per_rack = argc > 1 ? (uint32_t)atoi(argv[1]) : 128;
    const uint32_t playing = argc > 2 ? (uint32_t)atoi(argv[2]) : 24;
    const uint32_t renders = argc > 3 ? (uint32_t)atoi(argv[3]) : 20000;
    unsigned char option[40] = {0};
    const uint32_t grain = 256, rate = 48000;
    memcpy(option + 32, &grain, 4);
    memcpy(option + 36, &rate, 4);
    void *system = NULL;
    ngs2_system_create(option, NULL, &system);
    void *samplers[3] = {rack(system, 0x1000, per_rack), rack(system, 0x1000, per_rack), rack(system, 0x1000, per_rack)};
    void *submix = rack(system, 0x2000, 32), *wet = rack(system, 0x2001, 8), *master = rack(system, 0x3000, 1);
    const uintptr_t mix = voice(submix, 0), out = voice(master, 0);
    control_u32(mix, 0x20000000, 8, 0);
    control_u32(out, 0x30000000, 2, 0);
    control_u32(out, 0x30000005, 0, 0);
    patch(mix, 0, out);
    control_u32(voice(wet, 0), 0x20010000, 8, 0);
    /* One second of stereo PCM16 per voice, looping. */
    const uint32_t frames = 48000;
    int16_t *pcm = malloc((size_t)frames * 2 * sizeof *pcm);
    for (uint32_t f = 0; f < frames * 2; ++f) pcm[f] = (int16_t)((f * 2654435761u) >> 20);
    Ngs2Block block = {0, frames * 4, 0xffffffffu, 0, frames, 0, 0};
    for (uint32_t k = 0; k < playing; ++k) {
        const uintptr_t v = voice(samplers[k % 3], k / 3);
        uint32_t setup[4] = {0x12, 2, rate, 0};
        control(v, param(0x10000000, setup, 16));
        unsigned char blocks[24] = {0};
        const void *data = pcm, *list = &block;
        const uint32_t flags = 0, count = 1;
        memcpy(blocks, &data, 8);
        memcpy(blocks + 8, &flags, 4);
        memcpy(blocks + 12, &count, 4);
        memcpy(blocks + 16, &list, 8);
        control(v, param(0x10000001, blocks, 24));
        float pitch = 1.0f + (float)(k % 7) * 0.01f; /* a few voices off the system rate */
        control(v, param(0x10000005, &pitch, 4));
        patch(v, 0, mix);
        control_u32(v, 0x06, 0, 0); /* play */
    }
    control_u32(mix, 0x06, 0, 0);
    control_u32(out, 0x06, 0, 0);
    float *buffer = calloc(grain * 2, sizeof *buffer);
    Ngs2RenderBuffer rb = {buffer, grain * 2 * sizeof *buffer, 0, 2};
    double checksum = 0;
    for (uint32_t i = 0; i < 200; ++i) ngs2_render(system, &rb, 1); /* warm up */
    const uint64_t t0 = now_ns();
    for (uint32_t i = 0; i < renders; ++i) {
        ngs2_render(system, &rb, 1);
        checksum += buffer[(i * 7) % (grain * 2)];
    }
    const double us = (double)(now_ns() - t0) / renders / 1000.0;
    printf("%s: %u voices per sampler rack, %u playing: %.2f us per render (%.1f ms per second of sound), checksum %.6f\n",
           NGS2_SRC, per_rack, playing, us, us * (rate / (double)grain) / 1000.0, checksum);
    return 0;
}
