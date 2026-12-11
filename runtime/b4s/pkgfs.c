/* B4S-Android (GPL-2.0-or-later): the game's files read straight from the player's .pkg files (pkgfs.h).
 *
 * The index ("B4SPKIX1", app/.../pkg/PkgIndex.java) holds what PkgFileSystem.java finds when it opens a
 * fake-signed package: the PFS image offset, the AES-XTS keys (HMAC-SHA256 of EKPFS and the image's seed),
 * the PFSC table of 64 KiB blocks, and every file's first block. A file is one run of blocks; block b is
 * stored at the PFSC offset + map[b] for map[b+1] - map[b] bytes (the block size: raw; less: zlib; more: raw
 * or zlib followed by an alignment gap), inside the PFS image, which is XTS-encrypted in 0x1000-byte
 * sectors numbered from its start. The steps follow PkgFileSystem.decode/decodeOne (and shadPS4's
 * pkg.cpp, GPL-2.0-or-later, which they were checked against).
 *
 * Reads decode whole runs of blocks straight into the caller's buffer and partial blocks through a cache of
 * decoded blocks; each thread has its own buffers and zlib stream. AES uses the ARMv8 crypto instructions when
 * the CPU has them (checked against the portable code at start), else the portable code (slow but correct).
 *
 * Loading speed (PKGFAST, 2026-12-06, docs/research/pkg-fast-read.md), each part switched by the environment:
 *  - B4S_PKG_STATS=1 (or BB_FRAME_STATS=1; =0 turns it off): every 5 s while the game reads, one "pkgfs stats"
 *    line splitting the read calls' time into I/O (pread of the package), AES, inflate, the disk cache and the
 *    rest, with the cache counters; after each loading burst (B4S_PKG_BURST_MBS, default 4, MB/s or more in
 *    1-s windows) one "pkgfs load" line: the scene load's bytes, wall time, phases and its biggest files.
 *    B4S_PKG_TRACE=1: one "pkgfs trace:" line per read (path, offset, size, time) for tools/bench/pkgfs_bench.c.
 *  - B4S_PKG_INFLATE=libdeflate (default when built with it, runtime/b4s/pkgfs.cmake) | zlib: compressed
 *    blocks inflated by libdeflate's whole-buffer decoder; anything it refuses goes through zlib as before, so
 *    the bytes are the same (checked at start and over the whole game, docs/research/pkg-fast-read.md).
 *  - B4S_PKG_THREADS=N (0-4, default 0): a pool of decode threads (on the little cores unless
 *    B4S_PKG_THREADS_CORES=big|any): a read of B4S_PKG_PARALLEL_MIN_KB (512) or more whose blocks are not
 *    cached is cut into B4S_PKG_PARALLEL_CHUNK_KB (256) pieces read, decrypted and inflated by the pool and the
 *    caller at once, each into its own place in the caller's buffer.
 *  - B4S_PKG_RAM_CACHE_MB=N (default 4): the decoded-block cache (4-way sets, least recently used out).
 *    Above 4 MB every decoded block is kept, not only the partly read ones.
 *  - B4S_PKG_READAHEAD_KB=N (default 0; starts one pool thread when B4S_PKG_THREADS is 0): a file read in
 *    order gets its next N KB decoded into the RAM cache by the pool while the game works on what it has.
 *  - B4S_PKG_FADVISE=sequential|random (default: no advice): posix_fadvise on the package descriptors (the
 *    kernel's own read-ahead on them doubled, or off).
 *  - B4S_PKG_DISK_CACHE=<folder> with B4S_PKG_DISK_CACHE_MB=N (the launcher's "Cache data game", app-private
 *    storage): decoded blocks are kept in one sparse file per package with a CRC-32 per block; the next load
 *    reads them from there (no AES, no inflate, no /sdcard). Least recently used blocks are punched out above
 *    the limit; the whole cache is dropped when a package's size, time, first 64 KiB or block table differ.
 *
 * B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): an index of version 2 may also have folder
 * layers (layer kind 1, no blocks): the player's extracted base game folder under an update .pkg, or an extracted update
 * folder over the base game .pkg (or both folders). The merged tree is the launcher's (OverlayFs: the update's files
 * win, folders merged once); a folder layer's file is read from "<folder>/<path>" (b4s_pkgfs_read: openat + pread; the
 * game's own opens go to the host file itself, pcport/runtime_file.c). Nothing is ever written there. */
#define _GNU_SOURCE
#include "pkgfs.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>
#ifdef B4S_HAVE_LIBDEFLATE
#include "libdeflate.h"
#endif

#if defined(__aarch64__)
#include <arm_neon.h>
#include <sys/auxv.h>
#ifndef HWCAP_AES
#define HWCAP_AES (1 << 3)
#endif
#elif defined(__x86_64__)
#include <immintrin.h> /* AES-NI: only for the PC tests (tools/app/pkgtest), which read 30 GB */
#endif

#ifndef PKGFS_PREAD
#define PKGFS_PREAD pread /* tools/bench/pkgfs_bench.c serves the packages from memory with its own */
#endif

#define SECTOR 0x1000u
#define MAX_BATCH 32u        /* whole blocks per pread and decode pass, as PkgFileSystem.MAX_BATCH */
#define MAX_BLOCK 0x10000u
#define MAX_RUN 1024u        /* blocks per fetch (64 MiB) */
#define WAYS 4u              /* RAM cache: entries per set */
#define RA_RUN 8u            /* read-ahead: blocks per pool job */

typedef struct {
    int fd;
    uint64_t pkg_size, pfs_off, pfsc_off, image_size;
    uint32_t bs, blocks;
    int encrypted;
    uint8_t data_ek[176];  /* data key: encryption schedule (the portable decryption runs it backwards) */
    uint8_t data_dk[176];  /* data key: equivalent inverse cipher schedule (ARMv8 AESD) */
    uint8_t tweak_ek[176];
    const uint8_t *map;    /* (blocks + 1) little-endian u64, inside the index */
    /* B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): a folder layer (index version 2, kind 1),
     * the player's extracted base game or update folder; fd is the folder (files opened with openat), root its path. */
    int folder;
    char *root;
} Layer;

struct B4sPkgNode {
    const char *path;
    uint32_t path_len, name_off; /* name = path + name_off */
    uint32_t parent, first_child, next_sibling, hash_next;
    uint8_t type, layer;         /* type 1 file, 2 folder */
    uint64_t size, mtime;
    int64_t first_block, entry_offset;
};

static uint8_t *index_data;
static Layer *layers;
static uint32_t layer_count;
static B4sPkgNode *nodes;
static uint32_t node_count;
static uint32_t *buckets, bucket_mask;
static int active, use_ce;
static pthread_key_t scratch_key;

#define NONE 0xFFFFFFFFu

static uint64_t le64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v; /* little-endian hosts only (arm64, x86-64) */
}
static uint32_t le32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
static uint64_t map_at(const Layer *l, uint32_t i) { return le64(l->map + 8 * (uint64_t)i); }

static uint64_t mono_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* ------------------------------------------------------------------------------------------- settings */

static struct {
    int stats, trace, fast_inflate, threads, cores; /* cores: 0 any, 1 little, 2 big */
    int ram_all;                                    /* every decoded block into the RAM cache */
    int fadvise;                                    /* posix_fadvise advice for the packages (0: none) */
    uint32_t ram_mb, ra_kb, par_min_kb, par_chunk_kb;
    double burst_mbs;
    uint64_t dc_mb;
    char dc_dir[512];
} cfg;

static long env_long(const char *name, long fallback) {
    const char *v = getenv(name);
    if (!v || !*v) return fallback;
    char *end;
    const long r = strtol(v, &end, 10);
    return end == v ? fallback : r;
}
static long clampl(long v, long lo, long hi) { return v < lo ? lo : v > hi ? hi : v; }

static void read_config(void) {
    const char *s = getenv("B4S_PKG_STATS");
    if (s && *s) cfg.stats = s[0] == '1';
    else {
        const char *f = getenv("BB_FRAME_STATS");
        cfg.stats = f && f[0] == '1';
    }
    s = getenv("B4S_PKG_TRACE");
    cfg.trace = s && s[0] == '1';
    s = getenv("B4S_PKG_INFLATE");
#ifdef B4S_HAVE_LIBDEFLATE
    cfg.fast_inflate = !(s && !strcmp(s, "zlib"));
#else
    cfg.fast_inflate = 0;
#endif
    cfg.threads = (int)clampl(env_long("B4S_PKG_THREADS", 0), 0, 4);
    s = getenv("B4S_PKG_THREADS_CORES");
    cfg.cores = !s || !*s || !strcmp(s, "little") ? 1 : !strcmp(s, "big") ? 2 : 0;
    cfg.ra_kb = (uint32_t)clampl(env_long("B4S_PKG_READAHEAD_KB", 0), 0, 65536);
    cfg.ram_mb = (uint32_t)clampl(env_long("B4S_PKG_RAM_CACHE_MB", 4), 1, 1024);
    cfg.ram_all = cfg.ram_mb > 4;
    if (cfg.ra_kb) {
        if (!cfg.threads) cfg.threads = 1;
        const uint32_t need = 16 + 4 * ((cfg.ra_kb + 1023) / 1024); /* a few files read in order at once */
        if (cfg.ram_mb < need) cfg.ram_mb = need;
        cfg.ram_all = 1;
    }
    s = getenv("B4S_PKG_FADVISE");
    cfg.fadvise = !s ? 0 : !strcmp(s, "sequential") ? POSIX_FADV_SEQUENTIAL : !strcmp(s, "random") ? POSIX_FADV_RANDOM : 0;
    cfg.par_min_kb = (uint32_t)clampl(env_long("B4S_PKG_PARALLEL_MIN_KB", 512), 64, 1 << 20);
    cfg.par_chunk_kb = (uint32_t)clampl(env_long("B4S_PKG_PARALLEL_CHUNK_KB", 256), 64, 1 << 16);
    s = getenv("B4S_PKG_BURST_MBS");
    cfg.burst_mbs = s && *s ? atof(s) : 4.0;
    if (cfg.burst_mbs <= 0) cfg.burst_mbs = 4.0;
    s = getenv("B4S_PKG_DISK_CACHE");
    cfg.dc_dir[0] = 0;
    if (s && *s && strlen(s) < sizeof cfg.dc_dir - 32) snprintf(cfg.dc_dir, sizeof cfg.dc_dir, "%s", s);
    cfg.dc_mb = (uint64_t)clampl(env_long("B4S_PKG_DISK_CACHE_MB", cfg.dc_dir[0] ? 2048 : 0), 0, 1 << 20);
    if (!cfg.dc_mb) cfg.dc_dir[0] = 0;
}

/* ------------------------------------------------------------------------------------------- counters */

/* All uint64_t, added with relaxed atomics; times are summed over the threads that did the work. */
typedef struct {
    uint64_t reads, read_bytes, read_ns;            /* b4s_pkgfs_read calls: bytes given, wall time inside */
    uint64_t io_calls, io_bytes, io_ns;             /* pread of the packages */
    uint64_t xts_bytes, xts_ns;                     /* AES-XTS */
    uint64_t infl_blocks, infl_ns, raw_blocks;      /* inflated blocks (and their time), stored blocks */
    uint64_t ram_hits, ram_waits, ram_misses;       /* blocks served by the RAM cache; waits for the pool */
    uint64_t ra_blocks, ra_used;                    /* read-ahead: blocks decoded ahead, of them used */
    uint64_t dc_hits, dc_bad, dc_read_ns, dc_writes, dc_drops, dc_evicted; /* disk cache (blocks) */
    uint64_t par_runs, par_chunks, par_helped;      /* parallel reads: runs, chunks, chunks done by the pool */
} Stats;
#define STAT_N (sizeof(Stats) / sizeof(uint64_t))
static Stats st;
#define ST_ADD(f, v) __atomic_add_fetch(&st.f, (uint64_t)(v), __ATOMIC_RELAXED)
static inline uint64_t tic(void) { return cfg.stats ? mono_ns() : 0; }
#define ST_TIME(f, t0) do { if (cfg.stats) ST_ADD(f, mono_ns() - (t0)); } while (0)

static void stats_snapshot(Stats *out) {
    const uint64_t *src = (const uint64_t *)&st;
    uint64_t *dst = (uint64_t *)out;
    for (size_t i = 0; i < STAT_N; ++i) dst[i] = __atomic_load_n(&src[i], __ATOMIC_RELAXED);
}
static void stats_delta(const Stats *now, const Stats *then, Stats *out) {
    const uint64_t *a = (const uint64_t *)now, *b = (const uint64_t *)then;
    uint64_t *d = (uint64_t *)out;
    for (size_t i = 0; i < STAT_N; ++i) d[i] = a[i] - b[i];
}

/* ------------------------------------------------------------------------------------------------ AES */

static uint8_t sbox[256], inv_sbox[256];

static uint8_t rotl8(uint8_t x, int s) { return (uint8_t)(x << s | x >> (8 - s)); }
static uint8_t xtime(uint8_t x) { return (uint8_t)(x << 1 ^ (x & 0x80 ? 0x1b : 0)); }
static uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return r;
}

/* The S-box from the multiplicative inverse and the affine map (FIPS-197 5.1.1), as tables. */
static void aes_tables(void) {
    uint8_t p = 1, q = 1;
    do {
        p = (uint8_t)(p ^ (p << 1) ^ (p & 0x80 ? 0x1b : 0)); /* p * 3 */
        q ^= (uint8_t)(q << 1);                               /* q / 3 */
        q ^= (uint8_t)(q << 2);
        q ^= (uint8_t)(q << 4);
        if (q & 0x80) q ^= 0x09;
        sbox[p] = (uint8_t)(q ^ rotl8(q, 1) ^ rotl8(q, 2) ^ rotl8(q, 3) ^ rotl8(q, 4) ^ 0x63);
    } while (p != 1);
    sbox[0] = 0x63;
    for (int i = 0; i < 256; ++i) inv_sbox[sbox[i]] = (uint8_t)i;
}

/* AES-128 key expansion, byte order as FIPS-197 (round key i at ek[16 i]). */
static void aes_expand(const uint8_t key[16], uint8_t ek[176]) {
    memcpy(ek, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4] = {ek[i - 4], ek[i - 3], ek[i - 2], ek[i - 1]};
        if (i % 16 == 0) {
            const uint8_t u = t[0];
            t[0] = (uint8_t)(sbox[t[1]] ^ rcon);
            t[1] = sbox[t[2]];
            t[2] = sbox[t[3]];
            t[3] = sbox[u];
            rcon = xtime(rcon);
        }
        for (int k = 0; k < 4; ++k) ek[i + k] = (uint8_t)(ek[i - 16 + k] ^ t[k]);
    }
}

static void inv_mix(uint8_t *c) {
    for (int k = 0; k < 16; k += 4) {
        const uint8_t a = c[k], b = c[k + 1], d = c[k + 2], e = c[k + 3];
        c[k] = (uint8_t)(gmul(a, 14) ^ gmul(b, 11) ^ gmul(d, 13) ^ gmul(e, 9));
        c[k + 1] = (uint8_t)(gmul(a, 9) ^ gmul(b, 14) ^ gmul(d, 11) ^ gmul(e, 13));
        c[k + 2] = (uint8_t)(gmul(a, 13) ^ gmul(b, 9) ^ gmul(d, 14) ^ gmul(e, 11));
        c[k + 3] = (uint8_t)(gmul(a, 11) ^ gmul(b, 13) ^ gmul(d, 9) ^ gmul(e, 14));
    }
}

/* The equivalent inverse cipher's schedule for AESD: ek[10], InvMixColumns(ek[9..1]), ek[0]. */
static void aes_dec_schedule(const uint8_t ek[176], uint8_t dk[176]) {
    memcpy(dk, ek + 160, 16);
    for (int r = 1; r < 10; ++r) {
        memcpy(dk + 16 * r, ek + 16 * (10 - r), 16);
        inv_mix(dk + 16 * r);
    }
    memcpy(dk + 160, ek, 16);
}

static void sw_encrypt(const uint8_t ek[176], uint8_t s[16]) {
    for (int k = 0; k < 16; ++k) s[k] ^= ek[k];
    for (int r = 1; r <= 10; ++r) {
        uint8_t t[16];
        for (int k = 0; k < 16; ++k) t[k] = sbox[s[(k + 4 * (k & 3)) & 15]]; /* SubBytes + ShiftRows */
        if (r < 10) {
            for (int c = 0; c < 16; c += 4) {
                const uint8_t a = t[c], b = t[c + 1], d = t[c + 2], e = t[c + 3], x = (uint8_t)(a ^ b ^ d ^ e);
                t[c] ^= (uint8_t)(x ^ xtime((uint8_t)(a ^ b)));
                t[c + 1] ^= (uint8_t)(x ^ xtime((uint8_t)(b ^ d)));
                t[c + 2] ^= (uint8_t)(x ^ xtime((uint8_t)(d ^ e)));
                t[c + 3] ^= (uint8_t)(x ^ xtime((uint8_t)(e ^ a)));
            }
        }
        for (int k = 0; k < 16; ++k) s[k] = (uint8_t)(t[k] ^ ek[16 * r + k]);
    }
}

static void sw_decrypt(const uint8_t ek[176], uint8_t s[16]) {
    for (int k = 0; k < 16; ++k) s[k] ^= ek[160 + k];
    for (int r = 9; r >= 0; --r) {
        uint8_t t[16];
        for (int k = 0; k < 16; ++k) t[(k + 4 * (k & 3)) & 15] = inv_sbox[s[k]]; /* InvShiftRows + InvSubBytes */
        for (int k = 0; k < 16; ++k) s[k] = (uint8_t)(t[k] ^ ek[16 * r + k]);
        if (r > 0) inv_mix(s);
    }
}

static void tweak_next(uint64_t *lo, uint64_t *hi) {
    const uint64_t carry = *hi >> 63;
    *hi = *hi << 1 | *lo >> 63;
    *lo = *lo << 1 ^ (carry ? 0x87 : 0);
}

/* XTS decryption of whole sectors, numbered from `sector`, in place (portable). */
static void sw_xts(const Layer *l, uint8_t *p, size_t len, uint64_t sector) {
    for (size_t off = 0; off < len; off += SECTOR, ++sector) {
        uint8_t t[16] = {0};
        memcpy(t, &sector, 8);
        sw_encrypt(l->tweak_ek, t);
        uint64_t lo = le64(t), hi = le64(t + 8);
        for (size_t u = 0; u < SECTOR; u += 16) {
            uint8_t *b = p + off + u;
            uint8_t tw[16];
            memcpy(tw, &lo, 8);
            memcpy(tw + 8, &hi, 8);
            for (int k = 0; k < 16; ++k) b[k] ^= tw[k];
            sw_decrypt(l->data_ek, b);
            for (int k = 0; k < 16; ++k) b[k] ^= tw[k];
            tweak_next(&lo, &hi);
        }
    }
}

#if defined(__aarch64__)
#define CE __attribute__((target("aes")))
CE static inline uint8x16_t ce_enc(uint8x16_t s, const uint8x16_t *ek) {
    for (int i = 0; i < 9; ++i) s = vaesmcq_u8(vaeseq_u8(s, ek[i]));
    return veorq_u8(vaeseq_u8(s, ek[9]), ek[10]);
}
static inline uint8x16_t tweak_vec(uint64_t lo, uint64_t hi) {
    return vreinterpretq_u8_u64(vcombine_u64(vcreate_u64(lo), vcreate_u64(hi)));
}
/* The same with the crypto instructions, four units at a time (the AESD latency overlaps). */
CE static void ce_xts(const Layer *l, uint8_t *p, size_t len, uint64_t sector) {
    uint8x16_t dk[11], tk[11];
    for (int i = 0; i < 11; ++i) {
        dk[i] = vld1q_u8(l->data_dk + 16 * i);
        tk[i] = vld1q_u8(l->tweak_ek + 16 * i);
    }
    for (size_t off = 0; off < len; off += SECTOR, ++sector) {
        const uint8x16_t t0 = ce_enc(tweak_vec(sector, 0), tk);
        uint64_t lo = vgetq_lane_u64(vreinterpretq_u64_u8(t0), 0), hi = vgetq_lane_u64(vreinterpretq_u64_u8(t0), 1);
        for (size_t u = 0; u < SECTOR; u += 64) {
            uint8_t *b = p + off + u;
            uint8x16_t t[4];
            for (int k = 0; k < 4; ++k) {
                t[k] = tweak_vec(lo, hi);
                tweak_next(&lo, &hi);
            }
            uint8x16_t x0 = veorq_u8(vld1q_u8(b), t[0]), x1 = veorq_u8(vld1q_u8(b + 16), t[1]);
            uint8x16_t x2 = veorq_u8(vld1q_u8(b + 32), t[2]), x3 = veorq_u8(vld1q_u8(b + 48), t[3]);
            for (int i = 0; i < 9; ++i) {
                x0 = vaesimcq_u8(vaesdq_u8(x0, dk[i]));
                x1 = vaesimcq_u8(vaesdq_u8(x1, dk[i]));
                x2 = vaesimcq_u8(vaesdq_u8(x2, dk[i]));
                x3 = vaesimcq_u8(vaesdq_u8(x3, dk[i]));
            }
            x0 = veorq_u8(vaesdq_u8(x0, dk[9]), dk[10]);
            x1 = veorq_u8(vaesdq_u8(x1, dk[9]), dk[10]);
            x2 = veorq_u8(vaesdq_u8(x2, dk[9]), dk[10]);
            x3 = veorq_u8(vaesdq_u8(x3, dk[9]), dk[10]);
            vst1q_u8(b, veorq_u8(x0, t[0]));
            vst1q_u8(b + 16, veorq_u8(x1, t[1]));
            vst1q_u8(b + 32, veorq_u8(x2, t[2]));
            vst1q_u8(b + 48, veorq_u8(x3, t[3]));
        }
    }
}
#endif

#if defined(__x86_64__)
/* The same with AES-NI (AESDEC adds the round key after the round, AESD before it: the same schedule). */
__attribute__((target("aes,sse2"))) static void ce_xts(const Layer *l, uint8_t *p, size_t len, uint64_t sector) {
    __m128i dk[11], tk[11];
    for (int i = 0; i < 11; ++i) {
        dk[i] = _mm_loadu_si128((const __m128i *)(l->data_dk + 16 * i));
        tk[i] = _mm_loadu_si128((const __m128i *)(l->tweak_ek + 16 * i));
    }
    for (size_t off = 0; off < len; off += SECTOR, ++sector) {
        __m128i t = _mm_xor_si128(_mm_set_epi64x(0, (long long)sector), tk[0]);
        for (int i = 1; i < 10; ++i) t = _mm_aesenc_si128(t, tk[i]);
        t = _mm_aesenclast_si128(t, tk[10]);
        uint64_t lo = (uint64_t)_mm_cvtsi128_si64(t), hi = (uint64_t)_mm_cvtsi128_si64(_mm_unpackhi_epi64(t, t));
        for (size_t u = 0; u < SECTOR; u += 16) {
            uint8_t *b = p + off + u;
            const __m128i tw = _mm_set_epi64x((long long)hi, (long long)lo);
            __m128i x = _mm_xor_si128(_mm_xor_si128(_mm_loadu_si128((const __m128i *)b), tw), dk[0]);
            for (int i = 1; i < 10; ++i) x = _mm_aesdec_si128(x, dk[i]);
            x = _mm_aesdeclast_si128(x, dk[10]);
            _mm_storeu_si128((__m128i *)b, _mm_xor_si128(x, tw));
            tweak_next(&lo, &hi);
        }
    }
}
#endif

static void xts_decrypt(const Layer *l, uint8_t *p, size_t len, uint64_t sector) {
#if defined(__aarch64__) || defined(__x86_64__)
    if (use_ce) {
        ce_xts(l, p, len, sector);
        return;
    }
#endif
    sw_xts(l, p, len, sector);
}

/* The crypto instructions give the portable code's result on a test sector, or are not used. */
static void choose_aes(void) {
    use_ce = 0;
#if defined(__aarch64__) || defined(__x86_64__)
#if defined(__aarch64__)
    if (!(getauxval(AT_HWCAP) & HWCAP_AES)) {
#else
    if (!__builtin_cpu_supports("aes")) {
#endif
        printf("pkgfs: this CPU has no AES instructions: portable AES (slower loading)\n");
        return;
    }
    Layer t;
    memset(&t, 0, sizeof t);
    uint8_t key[16], sector[2 * SECTOR], copy[2 * SECTOR];
    for (int i = 0; i < 16; ++i) key[i] = (uint8_t)(i * 37 + 11);
    aes_expand(key, t.data_ek);
    aes_dec_schedule(t.data_ek, t.data_dk);
    for (int i = 0; i < 16; ++i) key[i] = (uint8_t)(i * 91 + 5);
    aes_expand(key, t.tweak_ek);
    for (size_t i = 0; i < sizeof sector; ++i) sector[i] = (uint8_t)(i * 2654435761u >> 13);
    memcpy(copy, sector, sizeof copy);
    sw_xts(&t, sector, sizeof sector, 0x123456789ull);
    ce_xts(&t, copy, sizeof copy, 0x123456789ull);
    if (memcmp(sector, copy, sizeof copy)) {
        printf("pkgfs: AES instructions disagree with the portable AES: portable AES used\n");
        return;
    }
    use_ce = 1;
#endif
}

/* ------------------------------------------------------------------------------------------------ blocks */

typedef struct {
    uint8_t *enc;    /* MAX_BATCH blocks + two sectors of slack */
    uint8_t *block;  /* one decoded block */
    uint8_t *ra;     /* RA_RUN decoded blocks (pool threads: read-ahead) */
    z_stream z;
    int z_ready;
#ifdef B4S_HAVE_LIBDEFLATE
    struct libdeflate_decompressor *ld; /* NULL: zlib only */
#endif
} Scratch;

static void free_scratch(void *p) {
    Scratch *s = p;
    if (!s) return;
    if (s->z_ready) inflateEnd(&s->z);
#ifdef B4S_HAVE_LIBDEFLATE
    if (s->ld) libdeflate_free_decompressor(s->ld);
#endif
    free(s->enc);
    free(s->block);
    free(s->ra);
    free(s);
}

static Scratch *scratch(void) {
    Scratch *s = pthread_getspecific(scratch_key);
    if (s) return s;
    s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->enc = malloc(MAX_BATCH * MAX_BLOCK + 2 * SECTOR);
    s->block = malloc(MAX_BLOCK);
    if (!s->enc || !s->block || inflateInit(&s->z) != Z_OK) {
        free(s->enc);
        free(s->block);
        free(s);
        return NULL;
    }
    s->z_ready = 1;
#ifdef B4S_HAVE_LIBDEFLATE
    if (cfg.fast_inflate) s->ld = libdeflate_alloc_decompressor();
#endif
    pthread_setspecific(scratch_key, s);
    return s;
}

static int pread_loop(int fd, void *buffer, size_t size, uint64_t offset, int package) {
    uint8_t *p = buffer;
    while (size) {
        const ssize_t n = package ? PKGFS_PREAD(fd, p, size, (off_t)offset) : pread(fd, p, size, (off_t)offset);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -errno;
        if (n == 0) return -EIO; /* the package is shorter than the index says */
        p += n;
        size -= (size_t)n;
        offset += (uint64_t)n;
    }
    return 0;
}
static int pread_full(int fd, void *buffer, size_t size, uint64_t offset) { return pread_loop(fd, buffer, size, offset, 0); }
static int pread_pkg(int fd, void *buffer, size_t size, uint64_t offset) { return pread_loop(fd, buffer, size, offset, 1); }

/* One zlib stream into at most one block: the bytes out, or -1 for bad data; *ended: the stream finished. */
static long inflate_zlib(Scratch *s, const uint8_t *src, size_t len, uint8_t *dst, uint32_t bs, int *ended) {
    inflateReset(&s->z);
    s->z.next_in = (Bytef *)src;
    s->z.avail_in = (uInt)len;
    s->z.next_out = dst;
    s->z.avail_out = bs;
    const int r = inflate(&s->z, Z_FINISH);
    *ended = r == Z_STREAM_END;
    if (r != Z_STREAM_END && r != Z_OK && r != Z_BUF_ERROR) return -1;
    return (long)(bs - s->z.avail_out);
}

/* The same, libdeflate first: a whole zlib stream that fits gives the same bytes zlib would (both decode it
 * exactly); whatever libdeflate refuses (raw data, a stream longer than the block, a cut stream, a preset
 * dictionary) goes through zlib, so the results never differ. */
static long inflate_block(Scratch *s, const uint8_t *src, size_t len, uint8_t *dst, uint32_t bs, int *ended) {
#ifdef B4S_HAVE_LIBDEFLATE
    if (s->ld) {
        size_t in = 0, out = 0;
        if (libdeflate_zlib_decompress_ex(s->ld, src, len, dst, bs, &in, &out) == LIBDEFLATE_SUCCESS) {
            *ended = 1;
            return (long)out;
        }
    }
#endif
    return inflate_zlib(s, src, len, dst, bs, ended);
}

/* Stored bytes [rel, rel + len) of the PFS image (decrypted) into s->enc; the index of byte rel there. */
static int read_outer(const Layer *l, uint64_t rel, size_t len, Scratch *s, size_t *at) {
    uint64_t t = tic();
    if (!l->encrypted) {
        *at = 0;
        const int r = pread_pkg(l->fd, s->enc, len, l->pfs_off + rel);
        ST_TIME(io_ns, t);
        ST_ADD(io_calls, 1);
        ST_ADD(io_bytes, len);
        return r;
    }
    const uint64_t a = rel & ~(uint64_t)(SECTOR - 1), e = (rel + len + SECTOR - 1) & ~(uint64_t)(SECTOR - 1);
    const int r = pread_pkg(l->fd, s->enc, (size_t)(e - a), l->pfs_off + a);
    if (cfg.stats) {
        const uint64_t t1 = mono_ns();
        ST_ADD(io_ns, t1 - t);
        ST_ADD(io_calls, 1);
        ST_ADD(io_bytes, e - a);
        t = t1;
    }
    if (r) return r;
    xts_decrypt(l, s->enc, (size_t)(e - a), a / SECTOR);
    if (cfg.stats) {
        ST_ADD(xts_ns, mono_ns() - t);
        ST_ADD(xts_bytes, e - a);
    }
    *at = (size_t)(rel - a);
    return 0;
}

static int decode_one(const Layer *l, uint32_t b, const uint8_t *src, uint64_t stored, uint8_t *dst, Scratch *s) {
    const uint32_t bs = l->bs;
    int ended;
    if (stored == bs) {
        memcpy(dst, src, bs);
        ST_ADD(raw_blocks, 1);
        return 0;
    }
    const uint64_t t = tic();
    if (stored > bs) {
        /* Followed by an alignment gap: zlib when it inflates to exactly one block, else raw. */
        if (inflate_block(s, src, bs, dst, bs, &ended) == (long)bs && ended) {
            ST_TIME(infl_ns, t);
            ST_ADD(infl_blocks, 1);
        } else {
            memcpy(dst, src, bs);
            ST_ADD(raw_blocks, 1);
        }
        return 0;
    }
    const long got = inflate_block(s, src, (size_t)stored, dst, bs, &ended);
    ST_TIME(infl_ns, t);
    ST_ADD(infl_blocks, 1);
    if (got == (long)bs) return 0;
    /* the image's last block may be short */
    if (b == l->blocks - 1 && got >= 0 && (uint64_t)got == l->image_size - (uint64_t)(l->blocks - 1) * bs) {
        memset(dst + got, 0, bs - (size_t)got);
        return 0;
    }
    printf("pkgfs: block %u of package %d inflates to %ld bytes\n", b, (int)(l - layers), got);
    return -EIO;
}

/* Inner blocks [first, first + n) into dst; adjacent stored blocks in one read of at most MAX_BATCH blocks. */
static int decode(const Layer *l, uint32_t first, uint32_t n, uint8_t *dst, Scratch *s) {
    const size_t cap = MAX_BATCH * MAX_BLOCK;
    const uint32_t bs = l->bs;
    uint32_t i = 0;
    while (i < n) {
        const uint64_t start = map_at(l, first + i);
        uint64_t end = start;
        uint32_t j = i;
        while (j < n) {
            const uint64_t at = map_at(l, first + j), stored = map_at(l, first + j + 1) - at;
            const uint64_t eff = stored < bs ? stored : bs;
            if (j > i && at + eff - start > cap) break;
            end = at + eff;
            ++j;
            if (stored > bs) break; /* gap after this block */
        }
        size_t base;
        const int r = read_outer(l, l->pfsc_off + start, (size_t)(end - start), s, &base);
        if (r) return r;
        for (uint32_t k = i; k < j; ++k) {
            const uint64_t at = map_at(l, first + k), stored = map_at(l, first + k + 1) - at;
            const int e = decode_one(l, first + k, s->enc + base + (at - start), stored, dst + (size_t)(k - i) * bs, s);
            if (e) return e;
        }
        dst += (size_t)(j - i) * bs;
        i = j;
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------- RAM cache */

/* Decoded blocks in sets of WAYS entries, the least recently used one replaced. An entry being decoded by the
 * pool (read-ahead) belongs to that thread until it is ready; readers wait for it once a thread works on it. */
enum { W_EMPTY, W_LOADING, W_READY };
enum { AHEAD_NO, AHEAD_DONE, AHEAD_QUEUED }; /* read-ahead: not, decoded and not used yet, waiting for the pool */
typedef struct {
    uint8_t *data;
    int64_t block;
    uint64_t used;
    int32_t layer;
    uint8_t state, ahead;
} Way;
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t ready;
    Way way[WAYS];
} Set;
static Set *sets;
static uint32_t set_bits;
static uint64_t ram_clock;

static Set *set_of(uint32_t layer, uint64_t block) {
    const uint64_t h = (block + 1) * 0x9E3779B97F4A7C15ull ^ ((uint64_t)layer + 1) * 0xC2B2AE3D27D4EB4Full;
    return &sets[set_bits ? h >> (64 - set_bits) : 0];
}
static Way *find_way(Set *s, uint32_t layer, uint64_t block) {
    for (unsigned i = 0; i < WAYS; ++i) {
        Way *w = &s->way[i];
        if (w->state != W_EMPTY && w->layer == (int32_t)layer && w->block == (int64_t)block) return w;
    }
    return NULL;
}
/* An empty entry or the least recently used ready one (never one being decoded); NULL when none. */
static Way *victim(Set *s) {
    Way *best = NULL;
    for (unsigned i = 0; i < WAYS; ++i) {
        Way *w = &s->way[i];
        if (w->state == W_EMPTY) {
            best = w;
            break;
        }
        if (w->state == W_READY && (!best || w->used < best->used)) best = w;
    }
    if (best && !best->data && !(best->data = malloc(MAX_BLOCK))) return NULL;
    return best;
}

static int ram_init(void) {
    uint32_t want_sets = cfg.ram_mb * (1024 * 1024 / MAX_BLOCK) / WAYS, n = 1;
    set_bits = 0;
    while (n < want_sets) n <<= 1, ++set_bits;
    sets = calloc(n, sizeof *sets);
    if (!sets) return -1;
    for (uint32_t i = 0; i < n; ++i) {
        pthread_mutex_init(&sets[i].lock, NULL);
        pthread_cond_init(&sets[i].ready, NULL);
        for (unsigned k = 0; k < WAYS; ++k) sets[i].way[k].layer = -1, sets[i].way[k].block = -1;
    }
    return 0;
}

/* Bytes [in_block, in_block + n) of a cached block into dst: 1, or 0 when it is not cached (or only queued for
 * read-ahead: the caller decodes it and cache_put fills the queued entry). Waits while a pool thread decodes it. */
static int cache_get(uint32_t layer, uint64_t block, uint32_t in_block, uint8_t *dst, size_t n) {
    Set *s = set_of(layer, block);
    int waited = 0;
    pthread_mutex_lock(&s->lock);
    for (;;) {
        Way *w = find_way(s, layer, block);
        if (!w || (w->state == W_LOADING && w->ahead == AHEAD_QUEUED)) break;
        if (w->state == W_READY) {
            memcpy(dst, w->data + in_block, n);
            w->used = __atomic_add_fetch(&ram_clock, 1, __ATOMIC_RELAXED);
            if (w->ahead == AHEAD_DONE) {
                w->ahead = AHEAD_NO;
                ST_ADD(ra_used, 1);
            }
            pthread_mutex_unlock(&s->lock);
            ST_ADD(ram_hits, 1);
            if (waited) ST_ADD(ram_waits, 1);
            return 1;
        }
        waited = 1;
        pthread_cond_wait(&s->ready, &s->lock);
    }
    pthread_mutex_unlock(&s->lock);
    return 0;
}

static int cache_has(uint32_t layer, uint64_t block) {
    Set *s = set_of(layer, block);
    pthread_mutex_lock(&s->lock);
    const int r = find_way(s, layer, block) != NULL;
    pthread_mutex_unlock(&s->lock);
    return r;
}

static void cache_put(uint32_t layer, uint64_t block, const uint8_t *data, uint32_t bs) {
    Set *s = set_of(layer, block);
    pthread_mutex_lock(&s->lock);
    Way *w = find_way(s, layer, block);
    if (w && w->state == W_LOADING && w->ahead == AHEAD_QUEUED) {
        /* queued for read-ahead and decoded here first: the pool thread skips it */
        memcpy(w->data, data, bs);
        w->state = W_READY;
        w->ahead = AHEAD_NO;
        pthread_cond_broadcast(&s->ready);
    } else if (!w && (w = victim(s))) {
        memcpy(w->data, data, bs);
        w->layer = (int32_t)layer;
        w->block = (int64_t)block;
        w->state = W_READY;
        w->ahead = AHEAD_NO;
        w->used = __atomic_add_fetch(&ram_clock, 1, __ATOMIC_RELAXED);
    }
    pthread_mutex_unlock(&s->lock);
}

/* Read-ahead: an entry reserved for the block (queued), or NULL when it is cached or reserved already. */
static Way *cache_reserve(uint32_t layer, uint64_t block, Set **set) {
    Set *s = set_of(layer, block);
    Way *w = NULL;
    pthread_mutex_lock(&s->lock);
    if (!find_way(s, layer, block) && (w = victim(s))) {
        w->layer = (int32_t)layer;
        w->block = (int64_t)block;
        w->state = W_LOADING;
        w->ahead = AHEAD_QUEUED;
        w->used = __atomic_add_fetch(&ram_clock, 1, __ATOMIC_RELAXED);
    }
    pthread_mutex_unlock(&s->lock);
    *set = s;
    return w;
}
/* A pool thread takes a queued entry: 1 when it is still waiting for this block. */
static int cache_claim(Set *s, Way *w, uint32_t layer, uint64_t block) {
    pthread_mutex_lock(&s->lock);
    const int ok = w->state == W_LOADING && w->ahead == AHEAD_QUEUED && w->layer == (int32_t)layer && w->block == (int64_t)block;
    if (ok) w->ahead = AHEAD_DONE;
    pthread_mutex_unlock(&s->lock);
    return ok;
}
static void cache_done(Set *s, Way *w, int ok) {
    pthread_mutex_lock(&s->lock);
    w->state = ok ? W_READY : W_EMPTY;
    pthread_cond_broadcast(&s->ready);
    pthread_mutex_unlock(&s->lock);
}

/* ------------------------------------------------------------------------------------------ disk cache */

/* Per package: <dir>/L<n>.dat (block b at b * block size, sparse) and <dir>/L<n>.meta (header, a bit per block,
 * the blocks' CRC-32s and last-use epochs). The meta file is rewritten whole (temporary file + rename) after
 * loads; a block whose data does not match its CRC-32 (a power cut before the data reached the disk) is dropped
 * and decoded again. */
#ifdef __linux__
#include <linux/falloc.h>
#endif

typedef struct {
    int fd;
    uint8_t *present;
    uint32_t *crc;
    uint16_t *stamp;
    uint64_t pkg_size, pkg_mtime;
    uint32_t sig_head, sig_map;
} DiskLayer;
static DiskLayer *dc;
static int dc_on, dc_writes_on, dc_punch = 1, dc_dirty;
static uint64_t dc_bytes, dc_limit, dc_since_check; /* bytes cached, the limit, written since the last space check */
#define A_LD(x) __atomic_load_n(&(x), __ATOMIC_RELAXED) /* flags and totals other threads read */
#define A_ST(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)
static uint16_t dc_epoch = 1;
static pthread_mutex_t dc_lock = PTHREAD_MUTEX_INITIALIZER;
#define DQ_N 64u
static uint8_t *dq_buf;
static uint32_t dq_li[DQ_N], dq_block[DQ_N];
static uint32_t dq_head, dq_tail;
static pthread_mutex_t house_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t house_cond = PTHREAD_COND_INITIALIZER;

static uint32_t block_crc(const void *p, size_t n) {
#ifdef B4S_HAVE_LIBDEFLATE
    return libdeflate_crc32(0, p, n);
#else
    return (uint32_t)crc32(0, p, (uInt)n);
#endif
}

static int dc_present(uint32_t li, uint32_t b) {
    return A_LD(dc_on) && (__atomic_load_n(&dc[li].present[b >> 3], __ATOMIC_RELAXED) >> (b & 7) & 1);
}

/* Blocks [first, first + n) (all present when looked at) into dst: how many leading ones match their CRC-32.
 * The first bad one is dropped from the cache; a failed read turns the cache off. */
static uint32_t dc_read(const Layer *l, uint32_t li, uint32_t first, uint32_t n, uint8_t *dst) {
    const uint64_t t = tic();
    DiskLayer *d = &dc[li];
    const uint32_t bs = l->bs;
    if (pread_full(d->fd, dst, (size_t)n * bs, (uint64_t)first * bs)) {
        printf("pkgfs: the disk cache cannot be read (%s): it is not used any more in this run\n", strerror(errno));
        A_ST(dc_on, 0);
        return 0;
    }
    uint32_t good = 0;
    while (good < n) {
        const uint32_t b = first + good;
        pthread_mutex_lock(&dc_lock);
        const int present = d->present[b >> 3] >> (b & 7) & 1;
        const uint32_t want = d->crc[b];
        pthread_mutex_unlock(&dc_lock);
        if (!present) break;
        if (block_crc(dst + (size_t)good * bs, bs) != want) {
            pthread_mutex_lock(&dc_lock);
            if (d->present[b >> 3] >> (b & 7) & 1) {
                __atomic_and_fetch(&d->present[b >> 3], (uint8_t)~(1u << (b & 7)), __ATOMIC_RELAXED);
                __atomic_sub_fetch(&dc_bytes, bs, __ATOMIC_RELAXED);
                A_ST(dc_dirty, 1);
            }
            pthread_mutex_unlock(&dc_lock);
            ST_ADD(dc_bad, 1);
            break;
        }
        ++good;
    }
    if (good) {
        pthread_mutex_lock(&dc_lock);
        for (uint32_t k = 0; k < good; ++k) d->stamp[first + k] = dc_epoch;
        A_ST(dc_dirty, 1);
        pthread_mutex_unlock(&dc_lock);
        ST_ADD(dc_hits, good);
    }
    ST_TIME(dc_read_ns, t);
    return good;
}

static __thread int dc_no_store; /* b4s_pkgfs_thread_no_store */
void b4s_pkgfs_thread_no_store(int on) { dc_no_store = on; }

/* A decoded block for the disk cache: copied into the writer's queue (dropped when the queue is full). */
static void dc_store(uint32_t li, uint32_t b, const uint8_t *data, uint32_t bs) {
    if (!A_LD(dc_writes_on) || dc_no_store || dc_present(li, b)) return;
    pthread_mutex_lock(&house_lock);
    if (dq_head - dq_tail >= DQ_N) {
        pthread_mutex_unlock(&house_lock);
        ST_ADD(dc_drops, 1);
        return;
    }
    const uint32_t i = dq_head % DQ_N;
    memcpy(dq_buf + (size_t)i * MAX_BLOCK, data, bs);
    dq_li[i] = li;
    dq_block[i] = b;
    ++dq_head;
    pthread_cond_signal(&house_cond);
    pthread_mutex_unlock(&house_lock);
}

static uint64_t dir_free_bytes(void) {
    struct statvfs v;
    if (statvfs(cfg.dc_dir, &v)) return 0;
    return (uint64_t)v.f_bavail * v.f_frsize;
}

static void dc_write_block(uint32_t li, uint32_t b, const uint8_t *p) {
    const uint32_t bs = layers[li].bs;
    DiskLayer *d = &dc[li];
    if (!A_LD(dc_writes_on) || dc_present(li, b)) return;
    const uint8_t *q = p;
    size_t left = bs;
    uint64_t at = (uint64_t)b * bs;
    while (left) {
        const ssize_t n = pwrite(d->fd, q, left, (off_t)at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            printf("pkgfs: writing the disk cache failed (%s): no more blocks are added in this run\n", strerror(errno));
            A_ST(dc_writes_on, 0);
            return;
        }
        q += n;
        left -= (size_t)n;
        at += (uint64_t)n;
    }
    const uint32_t c = block_crc(p, bs);
    pthread_mutex_lock(&dc_lock);
    if (!(d->present[b >> 3] >> (b & 7) & 1)) {
        d->crc[b] = c;
        d->stamp[b] = dc_epoch;
        __atomic_or_fetch(&d->present[b >> 3], (uint8_t)(1u << (b & 7)), __ATOMIC_RELAXED);
        __atomic_add_fetch(&dc_bytes, bs, __ATOMIC_RELAXED);
        A_ST(dc_dirty, 1);
    }
    pthread_mutex_unlock(&dc_lock);
    ST_ADD(dc_writes, 1);
    if ((dc_since_check += bs) >= (256ull << 20)) {
        dc_since_check = 0;
        if (dir_free_bytes() < (512ull << 20)) {
            printf("pkgfs: under 512 MB free on the phone: the disk cache takes no more blocks in this run\n");
            A_ST(dc_writes_on, 0);
        }
    }
}

/* Drains the writer's queue; called and returns with house_lock held. */
static void dc_drain(void) {
    while (dq_tail != dq_head) {
        const uint32_t i = dq_tail % DQ_N;
        pthread_mutex_unlock(&house_lock);
        dc_write_block(dq_li[i], dq_block[i], dq_buf + (size_t)i * MAX_BLOCK);
        pthread_mutex_lock(&house_lock);
        ++dq_tail;
    }
}

static void dc_path(char *out, size_t size, uint32_t li, const char *ext) {
    snprintf(out, size, "%s/L%u.%s", cfg.dc_dir, li, ext);
}

#define DC_HEAD 64u
static size_t dc_body_size(const Layer *l) { return ((size_t)l->blocks + 7) / 8 + (size_t)l->blocks * 6; }

static void dc_flush(void) {
    pthread_mutex_lock(&dc_lock);
    A_ST(dc_dirty, 0);
    pthread_mutex_unlock(&dc_lock);
    for (uint32_t li = 0; li < layer_count; ++li) {
        const Layer *l = &layers[li];
        DiskLayer *d = &dc[li];
        if (l->folder) continue; /* B4S, 2026-12-11: a folder layer is read as it is, never cached */
        const size_t bits = ((size_t)l->blocks + 7) / 8, body = dc_body_size(l);
        uint8_t *buf = calloc(1, DC_HEAD + body);
        if (!buf) return;
        pthread_mutex_lock(&dc_lock);
        memcpy(buf + DC_HEAD, d->present, bits);
        memcpy(buf + DC_HEAD + bits, d->crc, (size_t)l->blocks * 4);
        memcpy(buf + DC_HEAD + bits + (size_t)l->blocks * 4, d->stamp, (size_t)l->blocks * 2);
        const uint32_t epoch = dc_epoch;
        pthread_mutex_unlock(&dc_lock);
        memcpy(buf, "B4SPKC01", 8);
        memcpy(buf + 8, &l->bs, 4);
        memcpy(buf + 12, &l->blocks, 4);
        memcpy(buf + 16, &d->pkg_size, 8);
        memcpy(buf + 24, &d->pkg_mtime, 8);
        memcpy(buf + 32, &d->sig_head, 4);
        memcpy(buf + 36, &d->sig_map, 4);
        memcpy(buf + 40, &epoch, 4);
        const uint32_t body_crc = block_crc(buf + DC_HEAD, body);
        memcpy(buf + 44, &body_crc, 4);
        char tmp[600], path[600];
        dc_path(tmp, sizeof tmp, li, "meta.tmp");
        dc_path(path, sizeof path, li, "meta");
        const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        int ok = fd >= 0;
        for (size_t at = 0, n = DC_HEAD + body; ok && at < n;) {
            const ssize_t k = write(fd, buf + at, n - at);
            if (k < 0 && errno == EINTR) continue;
            if (k <= 0) ok = 0;
            else at += (size_t)k;
        }
        if (fd >= 0) close(fd);
        if (!ok || rename(tmp, path)) {
            unlink(tmp);
            pthread_mutex_lock(&dc_lock);
            A_ST(dc_dirty, 1);
            pthread_mutex_unlock(&dc_lock);
        }
        free(buf);
    }
}

/* The least recently used blocks out until the cache is at 90 % of its limit (holes punched into the data files;
 * where the file system cannot, the whole cache is emptied). */
static void dc_evict(void) {
    static uint64_t *hist;
    if (!hist && !(hist = malloc(65536 * sizeof *hist))) return;
    const uint64_t target = dc_limit / 10 * 9;
    typedef struct { uint32_t li, first, n; } Range;
    Range *ranges = NULL;
    size_t nr = 0, cap = 0;
    uint64_t evicted = 0;
    pthread_mutex_lock(&dc_lock);
    if (dc_bytes <= dc_limit) {
        pthread_mutex_unlock(&dc_lock);
        return;
    }
    memset(hist, 0, 65536 * sizeof *hist);
    for (uint32_t li = 0; li < layer_count; ++li)
        for (uint32_t b = 0; b < layers[li].blocks; ++b)
            if (dc[li].present[b >> 3] >> (b & 7) & 1) hist[dc[li].stamp[b]] += layers[li].bs;
    uint64_t drop = dc_bytes - target, acc = 0;
    uint32_t below = 0; /* epochs below this go; at it, until enough */
    while (below < 65535 && acc + hist[below] <= drop) acc += hist[below++];
    uint64_t extra = drop - acc; /* bytes still to drop from epoch `below` */
    for (uint32_t li = 0; li < layer_count; ++li) {
        DiskLayer *d = &dc[li];
        const uint32_t bs = layers[li].bs;
        for (uint32_t b = 0; b < layers[li].blocks; ++b) {
            if (!(d->present[b >> 3] >> (b & 7) & 1)) continue;
            int out = d->stamp[b] < below;
            if (!out && d->stamp[b] == below && extra) {
                out = 1;
                extra = extra > bs ? extra - bs : 0;
            }
            if (!out) continue;
            __atomic_and_fetch(&d->present[b >> 3], (uint8_t)~(1u << (b & 7)), __ATOMIC_RELAXED);
            __atomic_sub_fetch(&dc_bytes, bs, __ATOMIC_RELAXED);
            evicted += 1;
            if (nr && ranges[nr - 1].li == li && ranges[nr - 1].first + ranges[nr - 1].n == b) {
                ++ranges[nr - 1].n;
                continue;
            }
            if (nr == cap) {
                Range *g = realloc(ranges, (cap = cap ? cap * 2 : 256) * sizeof *ranges);
                if (!g) break;
                ranges = g;
            }
            ranges[nr++] = (Range){li, b, 1};
        }
    }
    A_ST(dc_dirty, 1);
    pthread_mutex_unlock(&dc_lock);
    for (size_t i = 0; i < nr && dc_punch; ++i) {
        const uint32_t bs = layers[ranges[i].li].bs;
#if defined(__linux__) && defined(FALLOC_FL_PUNCH_HOLE)
        if (fallocate(dc[ranges[i].li].fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)ranges[i].first * bs,
                      (off_t)ranges[i].n * bs))
#endif
            dc_punch = 0;
    }
    free(ranges);
    ST_ADD(dc_evicted, evicted);
    if (!dc_punch) {
        /* No holes on this file system: start the cache again (the blocks are already marked absent). */
        pthread_mutex_lock(&dc_lock);
        for (uint32_t li = 0; li < layer_count; ++li) {
            for (size_t i = 0; i < ((size_t)layers[li].blocks + 7) / 8; ++i) A_ST(dc[li].present[i], 0);
            if (ftruncate(dc[li].fd, 0)) {
            }
        }
        A_ST(dc_bytes, 0);
        A_ST(dc_dirty, 1);
        dc_punch = 1;
        pthread_mutex_unlock(&dc_lock);
        printf("pkgfs: disk cache full and the file system cannot punch holes: emptied\n");
    }
}

/* Opens or starts package li's cache: the meta file is kept only when it was written for this very package. */
static int dc_open_layer(uint32_t li) {
    const Layer *l = &layers[li];
    DiskLayer *d = &dc[li];
    struct stat stt;
    if (fstat(l->fd, &stt)) return -1;
    d->pkg_size = (uint64_t)stt.st_size;
    d->pkg_mtime = (uint64_t)stt.st_mtime;
    uint8_t *head = malloc(MAX_BLOCK);
    if (!head) return -1;
    const size_t hn = l->pkg_size < MAX_BLOCK ? (size_t)l->pkg_size : MAX_BLOCK;
    const int hr = pread_pkg(l->fd, head, hn, 0);
    d->sig_head = hr ? 0 : block_crc(head, hn);
    free(head);
    if (hr) return -1;
    d->sig_map = block_crc(l->map, ((size_t)l->blocks + 1) * 8);
    const size_t bits = ((size_t)l->blocks + 7) / 8, body = dc_body_size(l);
    d->present = calloc(1, bits);
    d->crc = calloc(l->blocks, 4);
    d->stamp = calloc(l->blocks, 2);
    if (!d->present || !d->crc || !d->stamp) return -1;
    char path[600];
    dc_path(path, sizeof path, li, "dat");
    d->fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (d->fd < 0) return -1;
    dc_path(path, sizeof path, li, "meta");
    const char *why = "new";
    const int mfd = open(path, O_RDONLY | O_CLOEXEC);
    uint8_t *buf = mfd >= 0 ? malloc(DC_HEAD + body) : NULL;
    if (mfd >= 0 && buf && !pread_full(mfd, buf, DC_HEAD + body, 0)) {
        uint32_t bs, blocks, sig_head, sig_map, epoch, body_crc;
        uint64_t size, mtime;
        memcpy(&bs, buf + 8, 4);
        memcpy(&blocks, buf + 12, 4);
        memcpy(&size, buf + 16, 8);
        memcpy(&mtime, buf + 24, 8);
        memcpy(&sig_head, buf + 32, 4);
        memcpy(&sig_map, buf + 36, 4);
        memcpy(&epoch, buf + 40, 4);
        memcpy(&body_crc, buf + 44, 4);
        if (memcmp(buf, "B4SPKC01", 8) || bs != l->bs || blocks != l->blocks) why = "another format";
        else if (size != d->pkg_size || mtime != d->pkg_mtime || sig_head != d->sig_head || sig_map != d->sig_map)
            why = "the package changed";
        else if (block_crc(buf + DC_HEAD, body) != body_crc) why = "damaged";
        else {
            why = NULL;
            memcpy(d->present, buf + DC_HEAD, bits);
            memcpy(d->crc, buf + DC_HEAD + bits, (size_t)l->blocks * 4);
            memcpy(d->stamp, buf + DC_HEAD + bits + (size_t)l->blocks * 4, (size_t)l->blocks * 2);
            if (epoch >= dc_epoch && epoch < 65000) dc_epoch = (uint16_t)(epoch + 1);
        }
    } else if (mfd >= 0) {
        why = "unreadable";
    }
    free(buf);
    if (mfd >= 0) close(mfd);
    uint64_t count = 0;
    if (why) {
        if (ftruncate(d->fd, 0)) return -1;
        unlink(path);
    } else {
        for (size_t i = 0; i < bits; ++i) count += (uint64_t)__builtin_popcount(d->present[i]);
    }
    dc_bytes += count * l->bs;
    printf("pkgfs: disk cache of package %u: %s, %.1f MB in it\n", li, why ? why : "kept", count * (double)l->bs / 1e6);
    return 0;
}

static void dc_init(void) {
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s", cfg.dc_dir);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(tmp, 0700);
        *p = '/';
    }
    mkdir(tmp, 0700);
    dc = calloc(layer_count, sizeof *dc);
    dq_buf = malloc((size_t)DQ_N * MAX_BLOCK);
    if (!dc || !dq_buf) return;
    for (uint32_t li = 0; li < layer_count; ++li) dc[li].fd = -1;
    dc_on = 1; /* dc_present is read by dc_open_layer's callers only after this */
    for (uint32_t li = 0; li < layer_count; ++li) {
        if (layers[li].folder) continue; /* B4S, 2026-12-11 (mixed source): only packages are cached */
        if (dc_open_layer(li)) {
            printf("pkgfs: the disk cache in %s cannot be used (%s)\n", cfg.dc_dir, strerror(errno));
            A_ST(dc_on, 0);
            return;
        }
    }
    dc_limit = cfg.dc_mb << 20;
    const uint64_t free_b = dir_free_bytes(), reserve = 1ull << 30;
    const uint64_t room = dc_bytes + (free_b > reserve ? free_b - reserve : 0);
    if (room < dc_limit) {
        printf("pkgfs: the disk cache gets %.0f MB, not %llu MB: %.0f MB free on the phone (1 GB stays free)\n", room / 1e6,
               (unsigned long long)cfg.dc_mb, free_b / 1e6);
        dc_limit = room;
    }
    dc_writes_on = dc_limit >= (1ull << 20);
}

/* ------------------------------------------------------------------------------------------ fetching */

static int pool_threads;
static int fetch_parallel(const Layer *l, uint32_t li, uint32_t first, uint32_t n, uint8_t *dst, Scratch *s);

/* Blocks [first, first + n) of package li into dst: from the disk cache where it has them, the rest decoded.
 * Decoded blocks go to the disk cache; with cfg.ram_all every block also goes to the RAM cache. */
static int fetch_serial(const Layer *l, uint32_t li, uint32_t first, uint32_t n, uint8_t *dst, Scratch *s) {
    const uint32_t bs = l->bs;
    uint32_t i = 0;
    while (i < n) {
        uint32_t j = i;
        while (j < n && dc_present(li, first + j)) ++j;
        if (j > i) {
            const uint32_t good = dc_read(l, li, first + i, j - i, dst + (size_t)i * bs);
            if (cfg.ram_all)
                for (uint32_t k = i; k < i + good; ++k) cache_put(li, first + k, dst + (size_t)k * bs, bs);
            i += good;
            continue; /* a bad block is no longer present (or the cache is off): decoded next */
        }
        j = i + 1;
        while (j < n && !dc_present(li, first + j)) ++j;
        const int r = decode(l, first + i, j - i, dst + (size_t)i * bs, s);
        if (r) return r;
        for (uint32_t k = i; k < j; ++k) {
            const uint8_t *p = dst + (size_t)k * bs;
            if (cfg.ram_all) cache_put(li, first + k, p, bs);
            if (A_LD(dc_on)) dc_store(li, first + k, p, bs);
        }
        i = j;
    }
    return 0;
}

static int fetch(const Layer *l, uint32_t li, uint32_t first, uint32_t n, uint8_t *dst, Scratch *s) {
    if (pool_threads && (uint64_t)n * l->bs >= (uint64_t)cfg.par_min_kb * 1024 && n > 1)
        return fetch_parallel(l, li, first, n, dst, s);
    return fetch_serial(l, li, first, n, dst, s);
}

/* ------------------------------------------------------------------------------------------ the pool */

/* A big read cut into pieces: the caller and the pool threads take the next piece until none is left; each
 * piece lands at its own place in the caller's buffer, so the order is kept. */
typedef struct {
    const Layer *l;
    uint32_t li, first, n, chunk;
    uint8_t *dst;
    uint32_t next, pieces, done;
    int err;
} Job;
#define MAX_JOBS 8
static Job *jobs[MAX_JOBS];
typedef struct {
    Set *set;
    Way *way;
    uint32_t li, block;
} Ahead;
#define AQ_N 1024u
static Ahead aq[AQ_N];
static uint32_t aq_head, aq_tail;
static pthread_mutex_t pool_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pool_work = PTHREAD_COND_INITIALIZER, pool_done = PTHREAD_COND_INITIALIZER;

static int run_piece(Job *j, uint32_t c, Scratch *s) {
    const uint32_t at = c * j->chunk, k = j->n - at < j->chunk ? j->n - at : j->chunk;
    return fetch_serial(j->l, j->li, j->first + at, k, j->dst + (size_t)at * j->l->bs, s);
}

static int fetch_parallel(const Layer *l, uint32_t li, uint32_t first, uint32_t n, uint8_t *dst, Scratch *s) {
    Job j = {.l = l, .li = li, .first = first, .n = n, .dst = dst};
    j.chunk = (uint32_t)((uint64_t)cfg.par_chunk_kb * 1024 / l->bs);
    if (!j.chunk) j.chunk = 1;
    j.pieces = (n + j.chunk - 1) / j.chunk;
    pthread_mutex_lock(&pool_lock);
    int slot = -1;
    for (int i = 0; i < MAX_JOBS; ++i)
        if (!jobs[i]) {
            slot = i;
            break;
        }
    if (slot < 0) {
        pthread_mutex_unlock(&pool_lock);
        return fetch_serial(l, li, first, n, dst, s);
    }
    jobs[slot] = &j;
    pthread_cond_broadcast(&pool_work);
    for (;;) {
        if (j.next < j.pieces) {
            const uint32_t c = j.next++;
            pthread_mutex_unlock(&pool_lock);
            const int r = run_piece(&j, c, s);
            pthread_mutex_lock(&pool_lock);
            if (r && !j.err) j.err = r;
            ++j.done;
            continue;
        }
        if (j.done == j.pieces) break;
        pthread_cond_wait(&pool_done, &pool_lock);
    }
    jobs[slot] = NULL;
    pthread_mutex_unlock(&pool_lock);
    ST_ADD(par_runs, 1);
    ST_ADD(par_chunks, j.pieces);
    return j.err;
}

/* Queued read-ahead blocks (consecutive ones of one package, claimed) decoded into their RAM cache entries. */
static void ahead_run(const Ahead *a, uint32_t k, Scratch *s) {
    uint32_t i = 0;
    while (i < k) {
        if (!cache_claim(a[i].set, a[i].way, a[i].li, a[i].block)) {
            ++i;
            continue;
        }
        uint32_t j = i + 1;
        while (j < k && cache_claim(a[j].set, a[j].way, a[j].li, a[j].block)) ++j;
        const Layer *l = &layers[a[i].li];
        const int r = fetch_serial(l, a[i].li, a[i].block, j - i, s->ra, s);
        for (uint32_t m = i; m < j; ++m) {
            if (!r) memcpy(a[m].way->data, s->ra + (size_t)(m - i) * l->bs, l->bs);
            cache_done(a[m].set, a[m].way, !r);
        }
        if (!r) ST_ADD(ra_blocks, j - i);
        i = j;
    }
}

/* CPUs with the lowest (little) or not the lowest (big) top frequency; 0 when the cores do not differ. */
static int core_set(int little, cpu_set_t *set) {
    unsigned long f[64] = {0}, lo = ~0ul, hi = 0;
    int n = 0;
    for (int c = 0; c < 64; ++c) {
        char p[96];
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
        FILE *fp = fopen(p, "r");
        if (!fp) continue;
        if (fscanf(fp, "%lu", &f[c]) != 1) f[c] = 0;
        fclose(fp);
        if (!f[c]) continue;
        n = c + 1;
        if (f[c] < lo) lo = f[c];
        if (f[c] > hi) hi = f[c];
    }
    if (!n || lo == hi) return 0;
    CPU_ZERO(set);
    int k = 0;
    for (int c = 0; c < n; ++c)
        if (f[c] && (little ? f[c] == lo : f[c] != lo)) {
            CPU_SET(c, set);
            ++k;
        }
    return k;
}

static void *pool_main(void *arg) {
    char name[16];
    snprintf(name, sizeof name, "b4s:pkgdec%d", (int)(intptr_t)arg);
    pthread_setname_np(pthread_self(), name);
    if (cfg.cores) {
        cpu_set_t set;
        if (core_set(cfg.cores == 1, &set) > 0) sched_setaffinity(0, sizeof set, &set);
    }
    Scratch *s = scratch();
    if (!s || !(s->ra = malloc((size_t)RA_RUN * MAX_BLOCK))) return NULL;
    pthread_mutex_lock(&pool_lock);
    for (;;) {
        Job *j = NULL;
        for (int i = 0; i < MAX_JOBS; ++i)
            if (jobs[i] && jobs[i]->next < jobs[i]->pieces) {
                j = jobs[i];
                break;
            }
        if (j) {
            const uint32_t c = j->next++;
            pthread_mutex_unlock(&pool_lock);
            const int r = run_piece(j, c, s);
            pthread_mutex_lock(&pool_lock);
            if (r && !j->err) j->err = r;
            if (++j->done == j->pieces) pthread_cond_broadcast(&pool_done);
            ST_ADD(par_helped, 1);
            continue;
        }
        if (aq_head != aq_tail) {
            Ahead run[RA_RUN];
            uint32_t k = 0;
            run[k++] = aq[aq_tail++ % AQ_N];
            while (k < RA_RUN && aq_head != aq_tail) {
                const Ahead *a = &aq[aq_tail % AQ_N];
                if (a->li != run[0].li || a->block != run[k - 1].block + 1) break;
                run[k++] = *a;
                ++aq_tail;
            }
            pthread_mutex_unlock(&pool_lock);
            ahead_run(run, k, s);
            pthread_mutex_lock(&pool_lock);
            continue;
        }
        pthread_cond_wait(&pool_work, &pool_lock);
    }
    return NULL;
}

static void pool_start(void) {
    for (int i = 0; i < cfg.threads; ++i) {
        pthread_t t;
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        if (!pthread_create(&t, &a, pool_main, (void *)(intptr_t)i)) ++pool_threads;
        pthread_attr_destroy(&a);
    }
}

/* Per file: where the last read ended, and how far read-ahead has gone (blocks from the file's start). */
static uint64_t *node_end, *node_ra, *node_bytes;

/* After a read that went on where the last one of this file ended: the next cfg.ra_kb of the file queued
 * for the pool, once less than half of that is left ahead. */
static void read_ahead(const B4sPkgNode *n, const Layer *l, uint64_t offset, uint64_t size) {
    const uint32_t i = (uint32_t)(n - nodes), bs = l->bs, li = n->layer;
    const uint64_t end = offset + size;
    const uint64_t last = __atomic_exchange_n(&node_end[i], end, __ATOMIC_RELAXED);
    if (last != offset || !offset) return;
    const uint64_t ra = (uint64_t)cfg.ra_kb * 1024 / bs;
    const uint64_t blocks = (n->size + bs - 1) / bs, next = end / bs;
    if (!ra || next >= blocks) return;
    uint64_t from = __atomic_load_n(&node_ra[i], __ATOMIC_RELAXED);
    if (from > next + ra) from = next; /* the reads went back */
    if (from > next + ra / 2) return;
    if (from < next) from = next;
    uint64_t to = next + ra;
    if (to > blocks) to = blocks;
    if (from >= to) return;
    __atomic_store_n(&node_ra[i], to, __ATOMIC_RELAXED);
    uint32_t queued = 0;
    pthread_mutex_lock(&pool_lock);
    for (uint64_t r = from; r < to && aq_head - aq_tail < AQ_N; ++r) {
        const uint64_t b = (uint64_t)n->first_block + r;
        Set *set;
        Way *w = cache_reserve(li, b, &set);
        if (!w) continue;
        aq[aq_head++ % AQ_N] = (Ahead){set, w, li, (uint32_t)b};
        ++queued;
    }
    if (queued) pthread_cond_broadcast(&pool_work);
    pthread_mutex_unlock(&pool_lock);
}

/* ------------------------------------------------------------------------------------------ reads */

/* B4S, 2026-12-11 (mixed source): a file of a folder layer, opened by its path below the folder for this read alone (the
 * game's own opens are host files, runtime_file.c; this serves the index checks, shader_prepare.c and the tests). A file
 * shorter now than when the game was prepared fails with EIO, as a package that shrank. */
static int64_t read_folder_file(const B4sPkgNode *n, const Layer *l, uint8_t *out, uint64_t size, uint64_t offset) {
    char rel[1024];
    if (n->path_len >= sizeof rel) return -ENAMETOOLONG;
    memcpy(rel, n->path, n->path_len);
    rel[n->path_len] = 0;
    const uint64_t t = tic();
    const int fd = openat(l->fd, rel, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    const int r = pread_full(fd, out, (size_t)size, offset);
    close(fd);
    ST_TIME(io_ns, t);
    ST_ADD(io_calls, 1);
    ST_ADD(io_bytes, size);
    return r ? r : (int64_t)size;
}

static int64_t read_node(const B4sPkgNode *n, void *buffer, uint64_t size, uint64_t offset) {
    if (!active || !n) return -EBADF;
    if (n->type != 1) return -EISDIR;
    if (offset >= n->size || !size) return 0;
    if (size > n->size - offset) size = n->size - offset;
    const Layer *l = &layers[n->layer];
    const uint32_t li = n->layer;
    uint8_t *out = buffer;
    if (l->folder) return read_folder_file(n, l, out, size, offset);
    if (n->entry_offset >= 0) {
        const uint64_t t = tic();
        const int r = pread_pkg(l->fd, out, (size_t)size, (uint64_t)n->entry_offset + offset);
        ST_TIME(io_ns, t);
        ST_ADD(io_calls, 1);
        ST_ADD(io_bytes, size);
        return r ? r : (int64_t)size;
    }
    if (n->first_block < 0) return -EIO;
    Scratch *s = scratch();
    if (!s) return -ENOMEM;
    const uint32_t bs = l->bs;
    uint64_t done = 0;
    while (done < size) {
        const uint64_t p = offset + done, want = size - done;
        const uint32_t in_block = (uint32_t)(p % bs);
        const uint64_t block = (uint64_t)n->first_block + p / bs;
        if (block >= l->blocks) return -EIO;
        if (in_block == 0 && want >= bs) {
            /* whole blocks: the cached ones copied, the others fetched in runs straight into the buffer */
            uint64_t run = want / bs;
            if (run > MAX_RUN) run = MAX_RUN;
            if (block + run > l->blocks) return -EIO;
            if (cache_get(li, block, 0, out + done, bs)) {
                done += bs;
                continue;
            }
            uint32_t k = 1;
            while (k < run && !cache_has(li, block + k)) ++k;
            ST_ADD(ram_misses, k);
            const int r = fetch(l, li, (uint32_t)block, k, out + done, s);
            if (r) return r;
            done += (uint64_t)k * bs;
        } else {
            size_t k = bs - in_block;
            if (k > want) k = (size_t)want;
            if (!cache_get(li, block, in_block, out + done, k)) {
                ST_ADD(ram_misses, 1);
                const int r = fetch(l, li, (uint32_t)block, 1, s->block, s);
                if (r) return r;
                memcpy(out + done, s->block + in_block, k);
                if (!cfg.ram_all) cache_put(li, block, s->block, bs);
            }
            done += k;
        }
    }
    if (pool_threads && cfg.ra_kb && node_end) read_ahead(n, l, offset, size);
    return (int64_t)size;
}

/* B4S, 2026-12-02 (0.1.2): what the reads do, for testers' logs (a Free Battle load that never ended on a
 * tester's phone, read from the .pkg files): a failed read is logged once per file with its offset, length and
 * reason; every 10 s while the game reads, one line with the reads, the bytes, the errors and the slowest
 * (replaced by the 5-s "pkgfs stats" lines when B4S_PKG_STATS is on). */
static uint64_t win_reads, win_bytes, win_errors, win_slowest_ns, win_start_ns, total_errors; /* __atomic builtins */
static uint8_t *error_logged; /* per node */
static int house_running;
static uint64_t last_read_ns, win_first_ns; /* for the housekeeping thread's loading bursts */

int64_t b4s_pkgfs_read(const B4sPkgNode *n, void *buffer, uint64_t size, uint64_t offset) {
    const uint64_t t0 = mono_ns();
    if (house_running) {
        uint64_t zero = 0;
        __atomic_compare_exchange_n(&win_first_ns, &zero, t0, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
    const int64_t r = read_node(n, buffer, size, offset);
    const uint64_t t1 = mono_ns(), took = t1 - t0;
    ST_ADD(reads, 1);
    ST_ADD(read_ns, took);
    if (r > 0) {
        ST_ADD(read_bytes, r);
        if (node_bytes && n && active) __atomic_add_fetch(&node_bytes[n - nodes], (uint64_t)r, __ATOMIC_RELAXED);
    }
    if (house_running) __atomic_store_n(&last_read_ns, t1, __ATOMIC_RELAXED);
    if (cfg.trace && n && active)
        printf("pkgfs trace: %ld %.*s %llu %llu %lld %.0f\n", (long)syscall(SYS_gettid), (int)n->path_len, n->path,
               (unsigned long long)offset, (unsigned long long)size, (long long)r, took / 1e3);
    __atomic_add_fetch(&win_reads, 1, __ATOMIC_RELAXED);
    if (r > 0) __atomic_add_fetch(&win_bytes, (uint64_t)r, __ATOMIC_RELAXED);
    uint64_t slow = __atomic_load_n(&win_slowest_ns, __ATOMIC_RELAXED);
    while (took > slow && !__atomic_compare_exchange_n(&win_slowest_ns, &slow, took, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
    if (r < 0 && n && active) {
        __atomic_add_fetch(&win_errors, 1, __ATOMIC_RELAXED);
        const uint64_t all = __atomic_add_fetch(&total_errors, 1, __ATOMIC_RELAXED);
        const uint32_t i = (uint32_t)(n - nodes);
        if (all <= 64 && error_logged && i < node_count && !__atomic_exchange_n(&error_logged[i], 1, __ATOMIC_RELAXED)) {
            printf("pkgfs: reading %.*s failed at %llu, %llu bytes: %s (%lld)\n", (int)n->path_len, n->path,
                   (unsigned long long)offset, (unsigned long long)size, strerror((int)-r), (long long)r);
        }
    }
    uint64_t start = __atomic_load_n(&win_start_ns, __ATOMIC_RELAXED);
    if (!start) {
        __atomic_compare_exchange_n(&win_start_ns, &start, t1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    } else if (t1 - start >= 10000000000ull &&
               __atomic_compare_exchange_n(&win_start_ns, &start, t1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        const uint64_t reads = __atomic_exchange_n(&win_reads, 0, __ATOMIC_RELAXED);
        const uint64_t bytes = __atomic_exchange_n(&win_bytes, 0, __ATOMIC_RELAXED);
        const uint64_t errors = __atomic_exchange_n(&win_errors, 0, __ATOMIC_RELAXED);
        const uint64_t slowest = __atomic_exchange_n(&win_slowest_ns, 0, __ATOMIC_RELAXED);
        if (!cfg.stats)
            printf("pkgfs: %llu reads in %.0f s, %.1f MB, errors %llu, slowest %.1f ms\n", (unsigned long long)reads,
                   (t1 - start) / 1e9, bytes / 1e6, (unsigned long long)errors, slowest / 1e6);
    }
    return r;
}

/* ------------------------------------------------------------------------------------------ the log */

static const char *inflate_name(void) { return cfg.fast_inflate ? "libdeflate" : "zlib"; }

static void print_stats(double seconds, const Stats *d) {
    const double mb = d->read_bytes / 1e6;
    printf("pkgfs stats %.0f s: %llu reads, %.1f MB (%.0f KB/read) in %.0f ms of read calls (%.0f MB/s); "
           "I/O %.0f ms (%.1f MB in %llu preads), AES %.0f ms (%.1f MB), inflate %.0f ms (%llu blocks, %s), "
           "disk cache read %.0f ms; blocks %llu stored + %llu compressed decoded; RAM cache %llu hits, %llu misses, "
           "%llu waits; read-ahead %llu blocks, %llu used; disk cache %llu hits, %llu bad, %llu written, %llu dropped, "
           "%llu evicted (%.0f MB in it); parallel %llu reads, %llu pieces (%llu by the pool)\n",
           seconds, (unsigned long long)d->reads, mb, d->reads ? d->read_bytes / 1024.0 / d->reads : 0.0,
           d->read_ns / 1e6, d->read_ns ? mb / (d->read_ns / 1e9) : 0.0, d->io_ns / 1e6, d->io_bytes / 1e6,
           (unsigned long long)d->io_calls, d->xts_ns / 1e6, d->xts_bytes / 1e6, d->infl_ns / 1e6,
           (unsigned long long)d->infl_blocks, inflate_name(), d->dc_read_ns / 1e6, (unsigned long long)d->raw_blocks,
           (unsigned long long)d->infl_blocks, (unsigned long long)d->ram_hits, (unsigned long long)d->ram_misses,
           (unsigned long long)d->ram_waits, (unsigned long long)d->ra_blocks, (unsigned long long)d->ra_used,
           (unsigned long long)d->dc_hits, (unsigned long long)d->dc_bad, (unsigned long long)d->dc_writes,
           (unsigned long long)d->dc_drops, (unsigned long long)d->dc_evicted, A_LD(dc_bytes) / 1e6,
           (unsigned long long)d->par_runs, (unsigned long long)d->par_chunks, (unsigned long long)d->par_helped);
}

static void print_load(unsigned number, double wall_s, const Stats *d) {
    uint32_t top[3] = {NONE, NONE, NONE};
    if (node_bytes) {
        for (uint32_t i = 0; i < node_count; ++i) {
            const uint64_t b = __atomic_load_n(&node_bytes[i], __ATOMIC_RELAXED);
            if (!b) continue;
            for (int k = 0; k < 3; ++k) {
                if (top[k] == NONE || b > node_bytes[top[k]]) {
                    for (int m = 2; m > k; --m) top[m] = top[m - 1];
                    top[k] = i;
                    break;
                }
            }
        }
    }
    char files[640] = "";
    size_t at = 0;
    for (int k = 0; k < 3 && top[k] != NONE; ++k) {
        const B4sPkgNode *x = &nodes[top[k]];
        const char *p = x->path;
        uint32_t len = x->path_len;
        if (len > 10 && !memcmp(p, "nativePS4/", 10)) p += 10, len -= 10;
        const int w = snprintf(files + at, sizeof files - at, "%s%.*s %.1f MB", k ? ", " : "", (int)len, p,
                               node_bytes[top[k]] / 1e6);
        if (w < 0 || (size_t)w >= sizeof files - at) break;
        at += (size_t)w;
    }
    const double mb = d->read_bytes / 1e6;
    printf("pkgfs load #%u: %.1f MB in %.2f s (first to last read, %.1f MB/s), %llu reads; read calls %.2f s; I/O %.2f s "
           "(%.1f MB in %llu preads), AES %.2f s, inflate %.2f s (%llu blocks, %s), disk cache %.2f s; RAM cache %llu hits, "
           "%llu misses, %llu waits; read-ahead %llu blocks, %llu used; disk cache %llu hits, %llu written; parallel %llu "
           "reads; biggest: %s\n",
           number, mb, wall_s, wall_s > 0 ? mb / wall_s : 0.0, (unsigned long long)d->reads, d->read_ns / 1e9,
           d->io_ns / 1e9, d->io_bytes / 1e6, (unsigned long long)d->io_calls, d->xts_ns / 1e9, d->infl_ns / 1e9,
           (unsigned long long)d->infl_blocks, inflate_name(), d->dc_read_ns / 1e9, (unsigned long long)d->ram_hits,
           (unsigned long long)d->ram_misses, (unsigned long long)d->ram_waits, (unsigned long long)d->ra_blocks,
           (unsigned long long)d->ra_used, (unsigned long long)d->dc_hits, (unsigned long long)d->dc_writes,
           (unsigned long long)d->par_runs, at ? files : "-");
}

/* The housekeeping thread: the disk cache's writer, its meta file and evictions; the loading bursts (1-s
 * windows with at least cfg.burst_mbs MB/s of reads) and, with the stats, the 5-s and per-load lines. */
static void *house_main(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "b4s:pkgfs");
    Stats prev_win, prev_line, burst_snap, now_st, d;
    stats_snapshot(&prev_win);
    prev_line = prev_win;
    burst_snap = prev_win;
    uint64_t now = mono_ns(), next_win = now + 1000000000ull, line_start = now, last_flush = now, burst_t0 = 0;
    unsigned bursts = 0;
    int burst = 0;
    pthread_mutex_lock(&house_lock);
    for (;;) {
        dc_drain();
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += 250000000;
        if (until.tv_nsec >= 1000000000) until.tv_sec += 1, until.tv_nsec -= 1000000000;
        if (dq_head == dq_tail) pthread_cond_timedwait(&house_cond, &house_lock, &until);
        dc_drain();
        pthread_mutex_unlock(&house_lock);
        now = mono_ns();
        if (now >= next_win) {
            stats_snapshot(&now_st);
            const uint64_t bytes = now_st.read_bytes - prev_win.read_bytes;
            const uint64_t first = __atomic_exchange_n(&win_first_ns, 0, __ATOMIC_RELAXED);
            const int loading = bytes >= (uint64_t)(cfg.burst_mbs * 1e6);
            if (loading && !burst) {
                burst = 1;
                burst_snap = prev_win;
                burst_t0 = first ? first : next_win - 1000000000ull;
            } else if (!loading && burst) {
                burst = 0;
                const uint64_t last = __atomic_load_n(&last_read_ns, __ATOMIC_RELAXED);
                stats_delta(&now_st, &burst_snap, &d);
                if (cfg.stats) print_load(++bursts, last > burst_t0 ? (last - burst_t0) / 1e9 : 0.0, &d);
                pthread_mutex_lock(&dc_lock);
                if (++dc_epoch >= 65000) { /* keep the order, make room */
                    for (uint32_t li = 0; dc && li < layer_count; ++li)
                        for (uint32_t b = 0; b < layers[li].blocks; ++b) dc[li].stamp[b] /= 2;
                    dc_epoch /= 2;
                }
                pthread_mutex_unlock(&dc_lock);
            }
            if (!burst && node_bytes) memset(node_bytes, 0, (size_t)node_count * sizeof *node_bytes);
            prev_win = now_st;
            next_win += 1000000000ull;
            if (next_win <= now) next_win = now + 1000000000ull;
        }
        if (cfg.stats && now - line_start >= 5000000000ull) {
            stats_snapshot(&now_st);
            stats_delta(&now_st, &prev_line, &d);
            if (d.reads) print_stats((now - line_start) / 1e9, &d);
            prev_line = now_st;
            line_start = now;
        }
        if (A_LD(dc_on)) {
            const uint64_t idle = now - __atomic_load_n(&last_read_ns, __ATOMIC_RELAXED);
            if (A_LD(dc_dirty) && (idle > 2000000000ull || now - last_flush > 30000000000ull)) {
                dc_flush();
                last_flush = now;
            }
            if (A_LD(dc_bytes) > dc_limit) dc_evict();
        }
        pthread_mutex_lock(&house_lock);
    }
    return NULL;
}

static void house_start(void) {
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    last_read_ns = mono_ns();
    if (!pthread_create(&t, &a, house_main, NULL)) house_running = 1;
    pthread_attr_destroy(&a);
}

/* ------------------------------------------------------------------------------------------------ tree */

static uint32_t path_hash(const char *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)p[i];
        if (c >= 'A' && c <= 'Z') c += 32;
        h = (h ^ c) * 16777619u;
    }
    return h;
}

static int same_ignoring_case(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
    }
    return 1;
}

const B4sPkgNode *b4s_pkgfs_lookup(const char *path) {
    if (!active || !path) return NULL;
    /* "a//b", "./a", "a/", "/a": the index's form "a/b" ("" the root). */
    char clean[1024];
    size_t n = 0;
    for (const char *p = path; *p;) {
        while (*p == '/') ++p;
        if (!*p) break;
        const char *end = strchr(p, '/');
        const size_t len = end ? (size_t)(end - p) : strlen(p);
        if (!(len == 1 && p[0] == '.')) {
            if (n + len + 1 >= sizeof clean) return NULL;
            if (n) clean[n++] = '/';
            memcpy(clean + n, p, len);
            n += len;
        }
        p += len;
    }
    clean[n] = 0;
    const B4sPkgNode *fallback = NULL;
    for (uint32_t i = buckets[path_hash(clean, n) & bucket_mask]; i != NONE; i = nodes[i].hash_next) {
        const B4sPkgNode *x = &nodes[i];
        if (x->path_len != n) continue;
        if (!memcmp(x->path, clean, n)) return x;
        if (!fallback && same_ignoring_case(x->path, clean, n)) fallback = x;
    }
    return fallback;
}

const B4sPkgNode *b4s_pkgfs_lookup_guest(const char *guest) {
    if (!active || !guest) return NULL;
    if (guest[0] != '/') return b4s_pkgfs_lookup(guest);
    if (!strncmp(guest, "/app0", 5) && (!guest[5] || guest[5] == '/')) return b4s_pkgfs_lookup(guest + 5);
    if (!strncmp(guest, "/hostapp", 8) && (!guest[8] || guest[8] == '/')) return b4s_pkgfs_lookup(guest + 8);
    return NULL;
}

int b4s_pkgfs_active(void) { return active; }
int b4s_pkgfs_is_dir(const B4sPkgNode *n) { return n && n->type == 2; }
uint64_t b4s_pkgfs_size(const B4sPkgNode *n) { return n && n->type == 1 ? n->size : 0; }
uint64_t b4s_pkgfs_mtime(const B4sPkgNode *n) { return n ? n->mtime : 0; }
uint32_t b4s_pkgfs_inode(const B4sPkgNode *n) { return n ? (uint32_t)(n - nodes) + 2 : 0; }
const B4sPkgNode *b4s_pkgfs_first_child(const B4sPkgNode *d) {
    return d && d->type == 2 && d->first_child != NONE ? &nodes[d->first_child] : NULL;
}
const B4sPkgNode *b4s_pkgfs_next_sibling(const B4sPkgNode *n) {
    return n && n->next_sibling != NONE ? &nodes[n->next_sibling] : NULL;
}
const char *b4s_pkgfs_name(const B4sPkgNode *n, size_t *length) {
    if (!n) {
        if (length) *length = 0;
        return "";
    }
    if (length) *length = n->path_len - n->name_off;
    return n->path + n->name_off;
}
int b4s_pkgfs_in_folder(const B4sPkgNode *n) { return active && n && n->type == 1 && layers[n->layer].folder; }
int b4s_pkgfs_host_path(const B4sPkgNode *n, char *out, size_t size) {
    if (!b4s_pkgfs_in_folder(n) || !out) return 0;
    const Layer *l = &layers[n->layer];
    const int k = snprintf(out, size, "%s/%.*s", l->root, (int)n->path_len, n->path);
    return k > 0 && (size_t)k < size;
}

/* ------------------------------------------------------------------------------------------------ setup */

static int fail(const char *what) {
    printf("pkgfs: %s\n", what);
    return -1;
}

/* B4S, 2026-12-11 (mixed source): a folder layer's file path: relative, no empty, "." or ".." part, no NUL. */
static int folder_path_ok(const char *p, uint32_t n) {
    if (!n || p[0] == '/' || p[n - 1] == '/') return 0;
    for (uint32_t i = 0, start = 0; i <= n; ++i) {
        if (i < n && p[i] == 0) return 0;
        if (i < n && p[i] != '/') continue;
        const uint32_t k = i - start;
        if (!k || (k == 1 && p[start] == '.') || (k == 2 && p[start] == '.' && p[start + 1] == '.')) return 0;
        start = i + 1;
    }
    return 1;
}

static int load_index(const char *path) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail("cannot open the index (prepare the game again in the launcher)");
    struct stat st;
    if (fstat(fd, &st) || st.st_size < 32 || st.st_size > (512 << 20)) {
        close(fd);
        return fail("index has a bad size");
    }
    index_data = malloc((size_t)st.st_size);
    const int r = index_data ? pread_full(fd, index_data, (size_t)st.st_size, 0) : -ENOMEM;
    close(fd);
    if (r) return fail("cannot read the index");
    const uint8_t *d = index_data, *end = index_data + st.st_size;
    /* B4S, 2026-12-11 (mixed source): version 2 may have folder layers (version 1: packages only, as before). */
    const uint32_t version = le32(d + 8);
    if (memcmp(d, "B4SPKIX1", 8) || (version != 1 && version != 2))
        return fail("index is from another app version (prepare the game again)");
    layer_count = le32(d + 12);
    node_count = le32(d + 16);
    const uint32_t checks = le32(d + 20);
    const uint64_t names = le64(d + 24);
    if (!layer_count || layer_count > 16 || !node_count || node_count > 4000000 || checks > 256) return fail("index header out of range");
    const uint8_t *p = d + 32;
    layers = calloc(layer_count, sizeof *layers);
    nodes = calloc(node_count, sizeof *nodes);
    if (!layers || !nodes) return fail("out of memory");
    for (uint32_t i = 0; i < layer_count; ++i) {
        Layer *l = &layers[i];
        if (end - p < 80) return fail("index truncated (packages)");
        l->fd = -1;
        l->pkg_size = le64(p);
        l->pfs_off = le64(p + 8);
        l->pfsc_off = le64(p + 16);
        l->image_size = le64(p + 24);
        l->bs = le32(p + 32);
        l->blocks = le32(p + 36);
        l->encrypted = le32(p + 40) != 0;
        const uint32_t kind = le32(p + 44); /* B4S, 2026-12-11: 0 a package, 1 a folder (version 2 only) */
        if (kind > 1 || (kind && version < 2)) return fail("index: unknown kind of layer (prepare the game again)");
        if (kind == 1) {
            /* a folder: no keys and no blocks, a one-entry block table (the layout stays that of a package) */
            l->folder = 1;
            if (l->blocks || l->pkg_size) return fail("index: a folder layer with blocks");
            p += 80;
            if (end - p < 8) return fail("index truncated (block table)");
            l->map = p;
            p += 8;
            continue;
        }
        if (l->bs < 0x1000 || l->bs > MAX_BLOCK || (l->bs & (l->bs - 1)) || !l->blocks) return fail("index: unsupported block layout");
        aes_expand(p + 48, l->data_ek);
        aes_dec_schedule(l->data_ek, l->data_dk);
        aes_expand(p + 64, l->tweak_ek);
        p += 80;
        if ((uint64_t)(end - p) < ((uint64_t)l->blocks + 1) * 8) return fail("index truncated (block table)");
        l->map = p;
        p += ((uint64_t)l->blocks + 1) * 8;
        for (uint32_t b = 0; b < l->blocks; ++b) {
            if (map_at(l, b + 1) < map_at(l, b)) return fail("index: block table out of order");
        }
    }
    const uint8_t *node_table = p;
    if ((uint64_t)(end - p) < (uint64_t)node_count * 48 + (uint64_t)checks * 8 + names) return fail("index truncated (files)");
    const uint8_t *check_table = p + (uint64_t)node_count * 48;
    const char *strings = (const char *)(check_table + (uint64_t)checks * 8);
    for (uint32_t i = 0; i < node_count; ++i) {
        const uint8_t *q = node_table + (uint64_t)i * 48;
        B4sPkgNode *x = &nodes[i];
        const uint32_t off = le32(q), len = le32(q + 4);
        if ((uint64_t)off + len > names) return fail("index: name out of range");
        x->path = strings + off;
        x->path_len = len;
        x->parent = le32(q + 8);
        x->type = q[12];
        x->layer = q[13];
        x->size = le64(q + 16);
        x->first_block = (int64_t)le64(q + 24);
        x->entry_offset = (int64_t)le64(q + 32);
        x->mtime = le64(q + 40);
        x->first_child = x->next_sibling = x->hash_next = NONE;
        const char *slash = NULL;
        for (uint32_t k = 0; k < len; ++k) if (x->path[k] == '/') slash = x->path + k;
        x->name_off = slash ? (uint32_t)(slash - x->path) + 1 : 0;
        if ((i == 0) != (x->parent == NONE) || (i && x->parent >= i) || (x->type != 1 && x->type != 2))
            return fail("index: bad tree");
        if (x->type == 1) {
            if (x->layer >= layer_count) return fail("index: file of an unknown package");
            const Layer *l = &layers[x->layer];
            if (l->folder) {
                /* B4S, 2026-12-11: a folder's file is "<folder>/<path>": a plain relative path that stays inside it */
                if (x->first_block >= 0 || x->entry_offset >= 0 || !folder_path_ok(x->path, len))
                    return fail("index: bad file of a folder layer");
            } else if (x->entry_offset >= 0) {
                if ((uint64_t)x->entry_offset + x->size > l->pkg_size) return fail("index: entry file outside its package");
            } else if (x->size && (x->first_block < 0 || (uint64_t)x->first_block + (x->size + l->bs - 1) / l->bs > l->blocks)) {
                return fail("index: file outside its image");
            }
        }
    }
    /* Children in index order (the writer sorts each folder by name): linked from the back. */
    for (uint32_t i = node_count; i-- > 1;) {
        B4sPkgNode *parent = &nodes[nodes[i].parent];
        if (parent->type != 2) return fail("index: a file has children");
        nodes[i].next_sibling = parent->first_child;
        parent->first_child = i;
    }
    error_logged = calloc(node_count, 1);
    uint32_t size = 1;
    while (size < node_count * 2) size <<= 1;
    buckets = malloc(size * sizeof *buckets);
    if (!buckets) return fail("out of memory");
    memset(buckets, 0xff, size * sizeof *buckets);
    bucket_mask = size - 1;
    for (uint32_t i = node_count; i-- > 0;) {
        const uint32_t h = path_hash(nodes[i].path, nodes[i].path_len) & bucket_mask;
        nodes[i].hash_next = buckets[h];
        buckets[h] = i;
    }
    return (int)checks;
}

/* B4S, 2026-12-11 (mixed source): %XX in a folder's path, in place; -1 for a bad escape or a NUL. */
static int unescape_path(char *s) {
    char *o = s;
    for (const char *i = s; *i; ++i) {
        if (*i != '%') {
            *o++ = *i;
            continue;
        }
        unsigned v;
        if (!i[1] || !i[2] || sscanf(i + 1, "%2x", &v) != 1 || !v) return -1;
        *o++ = (char)v;
        i += 2;
    }
    *o = 0;
    return 0;
}

static int open_sources(const char *sources) {
    const char *p = sources ? sources : "";
    for (uint32_t i = 0; i < layer_count; ++i) {
        while (*p == ',' || *p == ' ') ++p;
        if (!*p) return fail("fewer packages than the index has (B4S_PKG_FDS)");
        const char *end = strchr(p, ',');
        const size_t len = end ? (size_t)(end - p) : strlen(p);
        char item[1024];
        if (len >= sizeof item) return fail("package path too long");
        memcpy(item, p, len);
        item[len] = 0;
        p += len;
        int fd;
        if (layers[i].folder) {
            /* B4S, 2026-12-11 (mixed source): the folder's path, ',' and '%' written %2C and %25 */
            if (item[0] != '/' || unescape_path(item)) return fail("a folder layer needs its absolute path in B4S_PKG_FDS");
            size_t n = strlen(item);
            while (n > 1 && item[n - 1] == '/') item[--n] = 0;
            fd = open(item, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (fd < 0) {
                printf("pkgfs: cannot open the folder %s: %s (choose it again in the launcher)\n", item, strerror(errno));
                return -1;
            }
            layers[i].fd = fd;
            layers[i].root = strdup(item);
            if (!layers[i].root) return fail("out of memory");
            continue;
        }
        if (item[0] == '/') {
            fd = open(item, O_RDONLY | O_CLOEXEC);
            if (fd < 0) {
                printf("pkgfs: cannot open %s: %s\n", item, strerror(errno));
                return -1;
            }
        } else {
            char *stop;
            const long v = strtol(item, &stop, 10);
            if (*stop || v < 0 || v > 1 << 20) return fail("bad package descriptor in B4S_PKG_FDS");
            fd = (int)v;
        }
        struct stat st;
        if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
            printf("pkgfs: package %u is not a regular file (it must be on the phone's storage)\n", i);
            return -1;
        }
        if ((uint64_t)st.st_size != layers[i].pkg_size) {
            printf("pkgfs: package %u is %lld bytes, the index expects %llu: the file changed (prepare the game again)\n",
                   i, (long long)st.st_size, (unsigned long long)layers[i].pkg_size);
            return -1;
        }
        layers[i].fd = fd;
        /* PKGFAST: B4S_PKG_FADVISE=sequential (a larger kernel read-ahead on the package) or random (none). */
        if (cfg.fadvise && posix_fadvise(fd, 0, 0, cfg.fadvise)) printf("pkgfs: package %u: posix_fadvise refused\n", i);
    }
    return 0;
}

/* The index's sample files, read whole and compared by CRC-32 (zlib, raw and PKG-entry files). */
static int verify(int checks) {
    const uint8_t *table = NULL;
    {
        const uint8_t *p = index_data + 32;
        for (uint32_t i = 0; i < layer_count; ++i) p += 80 + ((uint64_t)layers[i].blocks + 1) * 8;
        table = p + (uint64_t)node_count * 48;
    }
    uint8_t *buf = malloc(1 << 20);
    if (!buf) return fail("out of memory");
    int bad = 0;
    for (int c = 0; c < checks; ++c) {
        const uint32_t i = le32(table + 8 * c), want = le32(table + 8 * c + 4);
        if (i >= node_count || nodes[i].type != 1) {
            bad = 1;
            break;
        }
        uLong crc = crc32(0, Z_NULL, 0);
        for (uint64_t at = 0; at < nodes[i].size;) {
            const int64_t n = b4s_pkgfs_read(&nodes[i], buf, 1 << 20, at);
            if (n <= 0) {
                printf("pkgfs: reading %.*s failed (%lld)\n", (int)nodes[i].path_len, nodes[i].path, (long long)n);
                bad = 1;
                break;
            }
            crc = crc32(crc, buf, (uInt)n);
            at += (uint64_t)n;
        }
        if (!bad && (uint32_t)crc != want) {
            printf("pkgfs: %.*s does not match the index (CRC-32 %08x, expected %08x)\n", (int)nodes[i].path_len,
                   nodes[i].path, (unsigned)crc, want);
            bad = 1;
        }
        if (bad) break;
    }
    free(buf);
    return bad ? -1 : 0;
}

/* libdeflate against zlib on a made-up compressed block: libdeflate only when it gives zlib's bytes and refuses a
 * cut stream (which then goes through zlib, as every stream it refuses). */
static void check_inflate(void) {
#ifdef B4S_HAVE_LIBDEFLATE
    if (!cfg.fast_inflate) return;
    uint8_t *plain = malloc(MAX_BLOCK), *packed = malloc(MAX_BLOCK + 1024), *out = malloc(MAX_BLOCK);
    struct libdeflate_decompressor *d = libdeflate_alloc_decompressor();
    int ok = 0;
    if (plain && packed && out && d) {
        for (uint32_t i = 0; i < MAX_BLOCK; ++i) plain[i] = (uint8_t)((i * 2654435761u >> 22) % 11 + (i / 1500) % 5);
        uLongf packed_len = MAX_BLOCK + 1024;
        if (compress2(packed, &packed_len, plain, MAX_BLOCK, 6) == Z_OK) {
            size_t in = 0, got = 0;
            ok = libdeflate_zlib_decompress_ex(d, packed, packed_len, out, MAX_BLOCK, &in, &got) == LIBDEFLATE_SUCCESS &&
                 got == MAX_BLOCK && !memcmp(out, plain, MAX_BLOCK);
            ok = ok && libdeflate_zlib_decompress_ex(d, packed, packed_len / 2, out, MAX_BLOCK, &in, &got) != LIBDEFLATE_SUCCESS;
        }
    }
    if (d) libdeflate_free_decompressor(d);
    free(plain);
    free(packed);
    free(out);
    if (!ok) {
        printf("pkgfs: libdeflate disagrees with zlib on a test block: zlib used\n");
        cfg.fast_inflate = 0;
    }
#endif
}

int b4s_pkgfs_init(const char *index_path, const char *sources) {
    if (active) return 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    read_config();
    aes_tables();
    choose_aes();
    check_inflate();
    if (ram_init()) return fail("out of memory");
    if (pthread_key_create(&scratch_key, free_scratch)) return fail("no thread key");
    const int checks = load_index(index_path);
    if (checks < 0 || open_sources(sources)) return -1;
    active = 1;
    if (verify(checks)) {
        active = 0;
        return fail("the packages do not read back as the launcher saw them");
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    uint64_t files = 0, bytes = 0;
    for (uint32_t i = 0; i < node_count; ++i) if (nodes[i].type == 1) ++files, bytes += nodes[i].size;
    uint32_t folders = 0;
    for (uint32_t i = 0; i < layer_count; ++i) folders += layers[i].folder != 0;
    if (folders) {
        /* B4S, 2026-12-11 (mixed source): which layer is a folder, bottom (the base game) first */
        char kinds[64] = "";
        for (uint32_t i = 0, at = 0; i < layer_count && at < sizeof kinds - 10; ++i)
            at += (uint32_t)snprintf(kinds + at, sizeof kinds - at, "%s%s", i ? " + " : "", layers[i].folder ? "folder" : "package");
        printf("pkgfs: the game is read from %u package(s) and %u folder(s), layered (%s): %llu files, %.2f GB; %d files "
               "checked; AES %s; %.0f ms\n", layer_count - folders, folders, kinds, (unsigned long long)files, bytes / 1e9, checks,
               use_ce ? "CPU instructions" : "portable", (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6);
        for (uint32_t i = 0; i < layer_count; ++i)
            if (layers[i].folder) printf("pkgfs: layer %u: folder %s (read in place, nothing written there)\n", i, layers[i].root);
    } else {
        printf("pkgfs: the game is read from %u package(s): %llu files, %.2f GB; %d files checked; AES %s; %.0f ms\n",
               layer_count, (unsigned long long)files, bytes / 1e9, checks, use_ce ? "CPU instructions" : "portable",
               (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6);
    }
    /* PKGFAST (docs/research/pkg-fast-read.md): the loading-speed parts, as the environment asks. */
    if (cfg.dc_dir[0]) dc_init();
    if (cfg.stats) node_bytes = calloc(node_count, sizeof *node_bytes);
    if (cfg.ra_kb) {
        node_end = calloc(node_count, sizeof *node_end);
        node_ra = calloc(node_count, sizeof *node_ra);
        if (!node_end || !node_ra) cfg.ra_kb = 0;
    }
    if (cfg.threads) pool_start();
    if (cfg.stats || dc_on) house_start();
    char cores[80] = "";
    cpu_set_t set;
    if (pool_threads && cfg.cores) {
        const int k = core_set(cfg.cores == 1, &set);
        if (k > 0) {
            size_t at = (size_t)snprintf(cores, sizeof cores, " on CPUs");
            for (int c = 0; c < CPU_SETSIZE && at < sizeof cores - 8; ++c)
                if (CPU_ISSET(c, &set)) at += (size_t)snprintf(cores + at, sizeof cores - at, " %d", c);
        } else {
            snprintf(cores, sizeof cores, " on any CPU (the cores do not differ)");
        }
    }
    char disk[700];
    if (dc_on)
        snprintf(disk, sizeof disk, "%s, %.0f MB at most, %.0f MB in it%s", cfg.dc_dir, dc_limit / 1e6, dc_bytes / 1e6,
                 dc_writes_on ? "" : ", read only (not enough free space)");
    else
        snprintf(disk, sizeof disk, "%s", cfg.dc_dir[0] ? "not usable" : "off");
    printf("pkgfs: loading: inflate %s; RAM cache %u MB (%s); read-ahead %u KB; %d decode threads%s; disk cache %s; "
           "kernel advice %s; stats %s\n",
           inflate_name(), cfg.ram_mb, cfg.ram_all ? "every block" : "partly read blocks", cfg.ra_kb, pool_threads, cores,
           disk, cfg.fadvise == POSIX_FADV_SEQUENTIAL ? "sequential" : cfg.fadvise == POSIX_FADV_RANDOM ? "random" : "none",
           cfg.stats ? "every 5 s and per load (B4S_PKG_STATS)" : "off (B4S_PKG_STATS=1)");
    return 0;
}

int b4s_pkgfs_init_from_env(void) {
    /* B4S, 2026-12-11 (mixed source): the launcher's one line naming where the game comes from (GameSource.layoutForLog) */
    const char *source = getenv("B4S_GAME_SOURCE");
    if (source && *source && !active) printf("B4S: game source: %s\n", source);
    const char *index_path = getenv("B4S_PKG_INDEX");
    if (!index_path || !*index_path) return 0;
    return b4s_pkgfs_init(index_path, getenv("B4S_PKG_FDS"));
}

void b4s_pkgfs_report(void) {
    if (!active) return;
    Stats t;
    stats_snapshot(&t);
    printf("pkgfs: %.1f MB read, %llu blocks decoded (%llu inflated, %s), %llu cached block hits; read calls %.0f ms, "
           "I/O %.0f ms, AES %.0f ms, inflate %.0f ms; read-ahead %llu blocks (%llu used); disk cache %llu hits, %llu "
           "written, %.0f MB in it\n",
           t.read_bytes / 1e6, (unsigned long long)(t.raw_blocks + t.infl_blocks), (unsigned long long)t.infl_blocks,
           inflate_name(), (unsigned long long)t.ram_hits, t.read_ns / 1e6, t.io_ns / 1e6, t.xts_ns / 1e6, t.infl_ns / 1e6,
           (unsigned long long)t.ra_blocks, (unsigned long long)t.ra_used, (unsigned long long)t.dc_hits,
           (unsigned long long)t.dc_writes, A_LD(dc_bytes) / 1e6);
    if (A_LD(dc_on) && A_LD(dc_dirty)) dc_flush();
}
