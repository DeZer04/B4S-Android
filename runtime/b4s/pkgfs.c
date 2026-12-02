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
 * Reads decode whole runs of blocks straight into the caller's buffer and partial blocks through a small
 * cache; each thread has its own buffers and zlib stream. AES uses the ARMv8 crypto instructions when the
 * CPU has them (checked against the portable code at start), else the portable code (slow but correct). */
#define _GNU_SOURCE
#include "pkgfs.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#include <sys/auxv.h>
#ifndef HWCAP_AES
#define HWCAP_AES (1 << 3)
#endif
#elif defined(__x86_64__)
#include <immintrin.h> /* AES-NI: only for the PC tests (tools/app/pkgtest), which read 30 GB */
#endif

#define SECTOR 0x1000u
#define MAX_BATCH 32u        /* whole blocks per read and decode pass, as PkgFileSystem.MAX_BATCH */
#define MAX_BLOCK 0x10000u
#define CACHE_SLOTS 64u      /* decoded blocks kept for partial reads (4 MiB) */

typedef struct {
    int fd;
    uint64_t pkg_size, pfs_off, pfsc_off, image_size;
    uint32_t bs, blocks;
    int encrypted;
    uint8_t data_ek[176];  /* data key: encryption schedule (the portable decryption runs it backwards) */
    uint8_t data_dk[176];  /* data key: equivalent inverse cipher schedule (ARMv8 AESD) */
    uint8_t tweak_ek[176];
    const uint8_t *map;    /* (blocks + 1) little-endian u64, inside the index */
} Layer;

struct B4sPkgNode {
    const char *path;
    uint32_t path_len, name_off; /* name = path + name_off */
    uint32_t parent, first_child, next_sibling, hash_next;
    uint8_t type, layer;         /* type 1 file, 2 folder */
    uint64_t size, mtime;
    int64_t first_block, entry_offset;
};

typedef struct {
    pthread_mutex_t lock;
    int32_t layer;
    int64_t block;
    uint8_t *data;
} Slot;

static uint8_t *index_data;
static Layer *layers;
static uint32_t layer_count;
static B4sPkgNode *nodes;
static uint32_t node_count;
static uint32_t *buckets, bucket_mask;
static Slot cache[CACHE_SLOTS];
static int active, use_ce;
static pthread_key_t scratch_key;
static uint64_t stat_bytes, stat_blocks, stat_inflated, stat_hits;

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
    z_stream z;
    int z_ready;
} Scratch;

static void free_scratch(void *p) {
    Scratch *s = p;
    if (!s) return;
    if (s->z_ready) inflateEnd(&s->z);
    free(s->enc);
    free(s->block);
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
    pthread_setspecific(scratch_key, s);
    return s;
}

static int pread_full(int fd, void *buffer, size_t size, uint64_t offset) {
    uint8_t *p = buffer;
    while (size) {
        const ssize_t n = pread(fd, p, size, (off_t)offset);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -errno;
        if (n == 0) return -EIO; /* the package is shorter than the index says */
        p += n;
        size -= (size_t)n;
        offset += (uint64_t)n;
    }
    return 0;
}

/* One zlib stream into at most one block: the bytes out, or -1 for bad data; *ended: the stream finished. */
static long inflate_block(Scratch *s, const uint8_t *src, size_t len, uint8_t *dst, uint32_t bs, int *ended) {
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

/* Stored bytes [rel, rel + len) of the PFS image (decrypted) into s->enc; the index of byte rel there. */
static int read_outer(const Layer *l, uint64_t rel, size_t len, Scratch *s, size_t *at) {
    if (!l->encrypted) {
        *at = 0;
        return pread_full(l->fd, s->enc, len, l->pfs_off + rel);
    }
    const uint64_t a = rel & ~(uint64_t)(SECTOR - 1), e = (rel + len + SECTOR - 1) & ~(uint64_t)(SECTOR - 1);
    const int r = pread_full(l->fd, s->enc, (size_t)(e - a), l->pfs_off + a);
    if (r) return r;
    xts_decrypt(l, s->enc, (size_t)(e - a), a / SECTOR);
    *at = (size_t)(rel - a);
    return 0;
}

static int decode_one(const Layer *l, uint32_t b, const uint8_t *src, uint64_t stored, uint8_t *dst, Scratch *s) {
    const uint32_t bs = l->bs;
    int ended;
    if (stored == bs) {
        memcpy(dst, src, bs);
        return 0;
    }
    if (stored > bs) {
        /* Followed by an alignment gap: zlib when it inflates to exactly one block, else raw. */
        if (inflate_block(s, src, bs, dst, bs, &ended) == (long)bs && ended) {
            __atomic_add_fetch(&stat_inflated, 1, __ATOMIC_RELAXED);
        } else {
            memcpy(dst, src, bs);
        }
        return 0;
    }
    const long got = inflate_block(s, src, (size_t)stored, dst, bs, &ended);
    __atomic_add_fetch(&stat_inflated, 1, __ATOMIC_RELAXED);
    if (got == (long)bs) return 0;
    /* the image's last block may be short */
    if (b == l->blocks - 1 && got >= 0 && (uint64_t)got == l->image_size - (uint64_t)(l->blocks - 1) * bs) {
        memset(dst + got, 0, bs - (size_t)got);
        return 0;
    }
    printf("pkgfs: block %u of package %d inflates to %ld bytes\n", b, (int)(l - layers), got);
    return -EIO;
}

/* Inner blocks [first, first + n) (n <= MAX_BATCH) into dst; adjacent stored blocks in one read. */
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
        __atomic_add_fetch(&stat_blocks, j - i, __ATOMIC_RELAXED);
        dst += (size_t)(j - i) * bs;
        i = j;
    }
    return 0;
}

static Slot *slot_of(uint32_t layer, uint64_t block) {
    return &cache[(block * 0x9E3779B97F4A7C15ull + layer) >> 58 & (CACHE_SLOTS - 1)];
}

static int cached_copy(uint32_t layer, uint64_t block, uint32_t in_block, uint8_t *dst, size_t n) {
    Slot *c = slot_of(layer, block);
    pthread_mutex_lock(&c->lock);
    const int hit = c->data && c->layer == (int32_t)layer && c->block == (int64_t)block;
    if (hit) memcpy(dst, c->data + in_block, n);
    pthread_mutex_unlock(&c->lock);
    return hit;
}

static void cache_put(uint32_t layer, uint64_t block, const uint8_t *data, uint32_t bs) {
    Slot *c = slot_of(layer, block);
    pthread_mutex_lock(&c->lock);
    if (!c->data) c->data = malloc(MAX_BLOCK);
    if (c->data) {
        memcpy(c->data, data, bs);
        c->layer = (int32_t)layer;
        c->block = (int64_t)block;
    }
    pthread_mutex_unlock(&c->lock);
}

static int64_t read_node(const B4sPkgNode *n, void *buffer, uint64_t size, uint64_t offset) {
    if (!active || !n) return -EBADF;
    if (n->type != 1) return -EISDIR;
    if (offset >= n->size || !size) return 0;
    if (size > n->size - offset) size = n->size - offset;
    const Layer *l = &layers[n->layer];
    uint8_t *out = buffer;
    if (n->entry_offset >= 0) {
        const int r = pread_full(l->fd, out, (size_t)size, (uint64_t)n->entry_offset + offset);
        if (r) return r;
        __atomic_add_fetch(&stat_bytes, size, __ATOMIC_RELAXED);
        return (int64_t)size;
    }
    Scratch *s = scratch();
    if (!s) return -ENOMEM;
    const uint32_t bs = l->bs;
    uint64_t done = 0;
    while (done < size) {
        const uint64_t p = offset + done, rel = p / bs, want = size - done;
        const uint32_t in_block = (uint32_t)(p % bs);
        const uint64_t block = (uint64_t)n->first_block + rel;
        if (n->first_block < 0 || block >= l->blocks) return -EIO;
        if (in_block == 0 && want >= bs) {
            uint64_t run = want / bs;
            if (run > MAX_BATCH) run = MAX_BATCH;
            if (block + run > l->blocks) return -EIO;
            const int r = decode(l, (uint32_t)block, (uint32_t)run, out + done, s);
            if (r) return r;
            done += run * bs;
        } else {
            size_t k = bs - in_block;
            if (k > want) k = (size_t)want;
            if (cached_copy(n->layer, block, in_block, out + done, k)) {
                __atomic_add_fetch(&stat_hits, 1, __ATOMIC_RELAXED);
            } else {
                const int r = decode(l, (uint32_t)block, 1, s->block, s);
                if (r) return r;
                memcpy(out + done, s->block + in_block, k);
                cache_put(n->layer, block, s->block, bs);
            }
            done += k;
        }
    }
    __atomic_add_fetch(&stat_bytes, size, __ATOMIC_RELAXED);
    return (int64_t)size;
}

/* B4S, 2026-12-02 (0.1.2): what the reads do, for testers' logs (a Free Battle load that never ended on a
 * tester's phone, read from the .pkg files): a failed read is logged once per file with its offset, length and
 * reason; every 10 s while the game reads, one line with the reads, the bytes, the errors and the slowest. */
static uint64_t win_reads, win_bytes, win_errors, win_slowest_ns, win_start_ns, total_errors; /* __atomic builtins */
static uint8_t *error_logged; /* per node */

static uint64_t mono_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

int64_t b4s_pkgfs_read(const B4sPkgNode *n, void *buffer, uint64_t size, uint64_t offset) {
    const uint64_t t0 = mono_ns();
    const int64_t r = read_node(n, buffer, size, offset);
    const uint64_t t1 = mono_ns(), took = t1 - t0;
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
        printf("pkgfs: %llu reads in %.0f s, %.1f MB, errors %llu, slowest %.1f ms\n", (unsigned long long)reads,
               (t1 - start) / 1e9, bytes / 1e6, (unsigned long long)errors, slowest / 1e6);
    }
    return r;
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

/* ------------------------------------------------------------------------------------------------ setup */

static int fail(const char *what) {
    printf("pkgfs: %s\n", what);
    return -1;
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
    if (memcmp(d, "B4SPKIX1", 8) || le32(d + 8) != 1) return fail("index is from another app version (prepare the game again)");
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
            if (x->entry_offset >= 0) {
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

int b4s_pkgfs_init(const char *index_path, const char *sources) {
    if (active) return 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    aes_tables();
    choose_aes();
    for (unsigned i = 0; i < CACHE_SLOTS; ++i) {
        pthread_mutex_init(&cache[i].lock, NULL);
        cache[i].layer = -1;
        cache[i].block = -1;
    }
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
    printf("pkgfs: the game is read from %u package(s): %llu files, %.2f GB; %d files checked; AES %s; %.0f ms\n",
           layer_count, (unsigned long long)files, bytes / 1e9, checks, use_ce ? "CPU instructions" : "portable",
           (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6);
    return 0;
}

int b4s_pkgfs_init_from_env(void) {
    const char *index_path = getenv("B4S_PKG_INDEX");
    if (!index_path || !*index_path) return 0;
    return b4s_pkgfs_init(index_path, getenv("B4S_PKG_FDS"));
}

void b4s_pkgfs_report(void) {
    if (!active) return;
    printf("pkgfs: %.1f MB read, %llu blocks decoded (%llu inflated), %llu cached block hits\n",
           __atomic_load_n(&stat_bytes, __ATOMIC_RELAXED) / 1e6,
           (unsigned long long)__atomic_load_n(&stat_blocks, __ATOMIC_RELAXED),
           (unsigned long long)__atomic_load_n(&stat_inflated, __ATOMIC_RELAXED),
           (unsigned long long)__atomic_load_n(&stat_hits, __ATOMIC_RELAXED));
}
