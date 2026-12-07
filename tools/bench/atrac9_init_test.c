/* B4S-Android: b4s_atrac9_init (runtime/pcport/runtime_ngs2_graph.c) against LibAtrac9's own Atrac9InitDecoder, on a
 * Linux PC (tools/bench/atrac9_init_test.sh builds and runs it).
 *  1. Every config of a sweep (all 256 values of the rate/channel byte with a set of frame-size and superframe
 *     bytes, plus bad headers and validation bits): the same handle buffer is cleared and set up by the library, then
 *     cleared and set up by b4s_atrac9_init: return codes and every byte of the handle must be equal (the handle's
 *     own pointers then point at the same places). Channel configs 6-7 are left out: LibAtrac9 reads past its
 *     ChannelConfigs table there and may write past the handle; b4s_atrac9_init hands them to the library anyway.
 *  2. The library's global tables (IMDCT windows, sine/cosine, shuffle, every Huffman lookup) as the first
 *     InitDecoder of each frame size built them, against the same tables after the thousands of InitDecoder calls
 *     of the sweep rebuilt them: equal, so skipping the rebuild loses nothing.
 *  3. The time per decoder setup, the library's against b4s_atrac9_init's (with the calloc'ed handle of each).
 * Prints "SAME" or "DIFFERENT" lines and exits 1 on a difference. */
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
#include "runtime_ngs2_graph.c"
#include "third_party/LibAtrac9/C/src/huffCodes.h"

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

/* FNV-1a over the library's global tables. */
static uint64_t fnv(uint64_t h, const void *p, size_t n) {
    const unsigned char *b = p;
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}
static uint64_t hash_codebooks(uint64_t h, const HuffmanCodebook *books, int count) {
    for (int i = 0; i < count; ++i)
        if (books[i].Lookup && books[i].Length) h = fnv(h, books[i].Lookup, (size_t)1 << books[i].MaxBitSize);
    return h;
}
static uint64_t hash_tables(void) {
    uint64_t h = 0xcbf29ce484222325ull;
    h = fnv(h, MdctWindow, sizeof MdctWindow);
    h = fnv(h, ImdctWindow, sizeof ImdctWindow);
    h = fnv(h, SinTables, sizeof SinTables);
    h = fnv(h, CosTables, sizeof CosTables);
    h = fnv(h, ShuffleTables, sizeof ShuffleTables);
    h = hash_codebooks(h, HuffmanScaleFactorsUnsigned, 7);
    h = hash_codebooks(h, HuffmanScaleFactorsSigned, 6);
    h = hash_codebooks(h, &HuffmanSpectrum[0][0][0], 2 * 8 * 4);
    return h;
}

int main(void) {
    /* The first decoder of each frame size goes through InitDecoder (it builds the tables): 48 kHz (256 samples),
     * 24 kHz (128), 12 kHz (64), stereo. */
    static const unsigned char prime[3][4] = {{0xFE, 0x74, 0x17, 0xC8}, {0xFE, 0x44, 0x0B, 0xC8}, {0xFE, 0x14, 0x05, 0xC8}};
    for (int i = 0; i < 3; ++i) {
        void *h = Atrac9GetHandle();
        if (b4s_atrac9_init(h, (unsigned char *)prime[i])) { printf("prime %d failed\n", i); return 1; }
        Atrac9ReleaseHandle(h);
    }
    if (at9_tables_built != 7) { printf("tables not marked built (%#x)\n", at9_tables_built); return 1; }
    const uint64_t tables_first = hash_tables();

    /* 1. The sweep. */
    static const unsigned char byte2[] = {0x00, 0x01, 0x05, 0x13, 0x2F, 0x7F, 0x80, 0xFF};
    static const unsigned char byte3[] = {0x00, 0x08, 0x10, 0x18, 0x20, 0x3F, 0x5C, 0xC8, 0xE7, 0xF8, 0xFF};
    unsigned char *buffer = malloc(sizeof(Atrac9Handle)), *library = malloc(sizeof(Atrac9Handle));
    unsigned configs = 0, fast = 0, refused = 0, different = 0;
    for (int head = 0; head < 2; ++head)
        for (int b1 = 0; b1 < 256; ++b1) {
            if (((b1 >> 1) & 7) >= 6) continue;
            for (size_t i = 0; i < sizeof byte2; ++i)
                for (size_t k = 0; k < sizeof byte3; ++k) {
                    unsigned char config[4] = {head ? 0xFD : 0xFE, (unsigned char)b1, byte2[i], byte3[k]};
                    memset(buffer, 0, sizeof(Atrac9Handle));
                    const int rc_library = Atrac9InitDecoder(buffer, config);
                    memcpy(library, buffer, sizeof(Atrac9Handle));
                    memset(buffer, 0, sizeof(Atrac9Handle));
                    const int rc_ours = b4s_atrac9_init(buffer, config);
                    ++configs;
                    if (rc_library) ++refused;
                    else if (config[0] == 0xFE && !(config[1] & 1)) ++fast;
                    if (rc_library != rc_ours || memcmp(library, buffer, sizeof(Atrac9Handle))) {
                        if (different++ < 10)
                            printf("DIFFERENT handle: config %02x %02x %02x %02x, rc %#x vs %#x\n", config[0], config[1],
                                   config[2], config[3], (unsigned)rc_library, (unsigned)rc_ours);
                    }
                }
        }
    printf("%s: %u configs (%u set up without InitDecoder, %u refused by both), handle bytes %s\n",
           different ? "DIFFERENT" : "SAME", configs, fast, refused, different ? "differ" : "equal");

    /* 2. The tables after the sweep's InitDecoder calls rebuilt them. */
    const uint64_t tables_after = hash_tables();
    printf("%s: global tables as first built %016llx, after %u rebuilds %016llx\n",
           tables_first == tables_after ? "SAME" : "DIFFERENT", (unsigned long long)tables_first, configs,
           (unsigned long long)tables_after);

    /* 3. Time per decoder setup (calloc'ed handle, set up, released), as the graph does it. */
    enum { N = 20000 };
    unsigned char config[4] = {0xFE, 0x74, 0x17, 0xC8};
    uint64_t t0 = now_ns();
    for (int i = 0; i < N; ++i) {
        void *h = Atrac9GetHandle();
        if (Atrac9InitDecoder(h, config)) return 1;
        Atrac9ReleaseHandle(h);
    }
    const double library_us = (double)(now_ns() - t0) / N / 1000.0;
    t0 = now_ns();
    for (int i = 0; i < N; ++i) {
        void *h = Atrac9GetHandle();
        if (b4s_atrac9_init(h, config)) return 1;
        Atrac9ReleaseHandle(h);
    }
    const double ours_us = (double)(now_ns() - t0) / N / 1000.0;
    printf("decoder setup (handle %zu bytes, calloc and free included): InitDecoder %.2f us, b4s_atrac9_init %.2f us\n",
           sizeof(Atrac9Handle), library_us, ours_us);
    free(buffer);
    free(library);
    return different || tables_first != tables_after;
}
