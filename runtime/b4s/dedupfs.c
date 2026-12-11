/* B4S-Android (GPL-2.0-or-later): a deduplicated game folder; see dedupfs.h for the format and the switches. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "dedupfs.h"
#ifndef B4S_NO_PKGFS
#include "pkgfs.h"
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

#define HEADER_SIZE 96u
#define PACK_HEADER_SIZE 64u
#define MAX_PACKS 4096u
#define MAX_INDEX_BYTES (256u << 20)
#define PACK_OFFSET_MASK ((UINT64_C(1) << 48) - 1)

struct B4sDedupFile {
    uint32_t name_offset, name_length;
    uint64_t size;
    uint32_t first_segment, segment_count;
};
typedef struct {
    uint32_t offset, length; /* in the file */
    uint64_t where;          /* offset in the pack | pack << 48 */
} Segment;
_Static_assert(sizeof(struct B4sDedupFile) == 24, "index file record");
_Static_assert(sizeof(Segment) == 16, "index segment record");

struct B4sDedupFds {
    uint32_t count;
    int fd[]; /* one per pack, -1 until a read needs it */
};

static struct {
    int active, shared, from_pkgfs;
    uint8_t *index;
    const B4sDedupFile *files;
    const Segment *segments;
    const uint8_t *sha;
    const char *names;
    uint32_t file_count, pack_count, segment_count;
    uint64_t virtual_bytes, stored_bytes;
    int64_t mtime;
    uint32_t mode, blksize; /* the index file's: a file of the folder as stat shows it */
    int *pack_fd;
#ifndef B4S_NO_PKGFS
    const B4sPkgNode **pack_node;
#endif
    char dir[1024];
} g;

static uint64_t n_opens, n_reads, n_bytes, n_segments, n_pack_opens, n_pack_open_failures, n_errors;
#define ADD(v, n) __atomic_add_fetch(&(v), (uint64_t)(n), __ATOMIC_RELAXED)
#define LOAD(v) __atomic_load_n(&(v), __ATOMIC_RELAXED)

/* B4S, 2026-12-09 (docs/research/lite-white-screen-2026-12-09.md): B4S_DEDUP_LOG and B4S_DEDUP_VERIFY, see dedupfs.h.
 * Opens, closes and pack descriptors are counted always; reads are timed and listed only with B4S_DEDUP_LOG. */
static struct {
    int log, verify;
    unsigned delay_us; /* B4S_DEDUP_DELAY_US */
    uint8_t *checked;  /* B4S_DEDUP_VERIFY: per file, set once its whole-file check ran */
} diag;
static uint64_t n_opened, n_closed, n_open_max, n_short, n_efault, n_failed, n_read_ns, n_pack_fds, n_pack_fds_max;
static uint64_t n_files_ok, n_files_bad, n_checked_reads, n_checked_bytes, n_differ, n_host_paths, n_folder_misses;
static uint64_t n_folders, n_folders_missing; /* at start: folders of the index, and those the game folder lacks */
static uint64_t n_position_races; /* read() calls at once on one descriptor (pcport/runtime_file.c) */
/* Lines per kind (the summary counts the ones left out). */
static uint64_t n_log_files, n_log_short, n_log_failed, n_log_pack, n_log_folder, n_log_verify;
#define FLIGHT 64
static struct { int state; uint32_t file; uint64_t offset, size, start; const B4sDedupFds *fds; } flight[FLIGHT]; /* reads under way */
static struct { uint64_t ns, offset, size; uint32_t file; } slowest;
static pthread_mutex_t diag_lock = PTHREAD_MUTEX_INITIALIZER; /* slowest, and the summary against shutdown */

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
/* One more line of a kind, at most `cap` of them. */
static int may_log(uint64_t *lines, uint64_t cap) { return ADD(*lines, 1) <= cap; }
static uint64_t left_out(uint64_t *lines, uint64_t cap) { const uint64_t n = LOAD(*lines); return n > cap ? n - cap : 0; }
#define CAP_FILES 800
#define CAP_SHORT 200
#define CAP_FAILED 200
#define CAP_PACK 100
#define CAP_FOLDER 100
#define CAP_VERIFY 200
static void max_store(uint64_t *v, uint64_t x) {
    uint64_t old = LOAD(*v);
    while (x > old && !__atomic_compare_exchange_n(v, &old, x, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
}

/* SHA-256 (FIPS 180-4) for B4S_DEDUP_VERIFY: the index records each file's. */
typedef struct {
    uint32_t h[8];
    uint64_t bytes;
    uint8_t block[64];
} Sha256;
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
static uint32_t ror(uint32_t x, unsigned n) { return x >> n | x << (32 - n); }
static void sha256_block(uint32_t h[8], const uint8_t *p) {
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; ++i) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; ++i)
        w[i] = w[i - 16] + (ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] +
               (ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >> 10);
    memcpy(v, h, sizeof v);
    for (int i = 0; i < 64; ++i) {
        const uint32_t t1 = v[7] + (ror(v[4], 6) ^ ror(v[4], 11) ^ ror(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K256[i] + w[i];
        const uint32_t t2 = (ror(v[0], 2) ^ ror(v[0], 13) ^ ror(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof v[0]);
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; ++i) h[i] += v[i];
}
static void sha256_init(Sha256 *s) {
    static const uint32_t h0[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, h0, sizeof h0);
    s->bytes = 0;
}
static void sha256_update(Sha256 *s, const uint8_t *p, size_t n) {
    size_t used = (size_t)(s->bytes % 64);
    s->bytes += n;
    if (used) {
        const size_t take = n < 64 - used ? n : 64 - used;
        memcpy(s->block + used, p, take);
        p += take;
        n -= take;
        if (used + take < 64) return;
        sha256_block(s->h, s->block);
    }
    for (; n >= 64; p += 64, n -= 64) sha256_block(s->h, p);
    memcpy(s->block, p, n);
}
static void sha256_final(Sha256 *s, uint8_t out[32]) {
    const uint64_t bits = s->bytes * 8;
    uint8_t pad[72] = {0x80};
    const size_t used = (size_t)(s->bytes % 64), n = used < 56 ? 56 - used : 120 - used;
    for (int i = 0; i < 8; ++i) pad[n + (size_t)i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(s, pad, n + 8);
    for (int i = 0; i < 8; ++i)
        for (int k = 0; k < 4; ++k) out[4 * i + k] = (uint8_t)(s->h[i] >> (24 - 8 * k));
}

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static size_t align8(size_t n) { return (n + 7) & ~(size_t)7; }
static unsigned char fold(unsigned char c) { return c >= 'A' && c <= 'Z' ? (unsigned char)(c + 32) : c; }

/* Paths compare byte by byte with A-Z folded to a-z (the tool sorts the same way). */
static int compare_folded(const char *a, size_t an, const char *b, size_t bn) {
    const size_t n = an < bn ? an : bn;
    for (size_t i = 0; i < n; ++i) {
        const unsigned char x = fold((unsigned char)a[i]), y = fold((unsigned char)b[i]);
        if (x != y) return x < y ? -1 : 1;
    }
    return an < bn ? -1 : an > bn;
}

/* "/a//./b/" -> "a/b"; the length, or (size_t)-1 when it does not fit. */
static size_t normalize(const char *in, char *out, size_t cap) {
    size_t n = 0;
    while (*in) {
        while (*in == '/') ++in;
        if (!*in) break;
        const char *end = strchr(in, '/');
        const size_t len = end ? (size_t)(end - in) : strlen(in);
        if (!(len == 1 && in[0] == '.')) {
            if (n + (n ? 1 : 0) + len + 1 > cap) return (size_t)-1;
            if (n) out[n++] = '/';
            memcpy(out + n, in, len);
            n += len;
        }
        in += len;
    }
    out[n] = 0;
    return n;
}

static void close_packs(void) {
    if (g.pack_fd)
        for (uint32_t i = 0; i < g.pack_count; ++i)
            if (g.pack_fd[i] >= 0) close(g.pack_fd[i]);
    free(g.pack_fd);
#ifndef B4S_NO_PKGFS
    free(g.pack_node);
#endif
    free(g.index);
    free(diag.checked);
    diag.checked = NULL;
    diag.log = diag.verify = 0;
    diag.delay_us = 0;
}

void b4s_dedup_shutdown(void) {
    pthread_mutex_lock(&diag_lock);
    close_packs();
    memset(&g, 0, sizeof g);
    pthread_mutex_unlock(&diag_lock);
}

static int fail(const char *index_path, const char *why) {
    const int from_pkg = !strncmp(index_path, "pkg:", 4);
    printf("Runtime: dedup: %s cannot be used (%s): the game files it lists are missing; copy the %s again "
           "(B4S_DEDUP)\n", index_path, why, from_pkg ? ".pkg file" : "game folder");
    fflush(stdout);
    pthread_mutex_lock(&diag_lock);
    close_packs();
    memset(&g, 0, sizeof g);
    pthread_mutex_unlock(&diag_lock);
    return -1;
}

static int env_on(const char *name) {
    const char *e = getenv(name);
    return e && *e && strcmp(e, "0") && strcmp(e, "off");
}
static void start_summaries(void);
static void check_folders(const char *root);

static const char *mode_name(void) { return g.from_pkgfs ? "pkgfs" : g.shared ? "shared" : "auto"; }

static int parse_index_tables(const char *path, uint8_t *p, size_t size, uint64_t *packs_at_out) {
    g.index = p;
    if (memcmp(p, "B4SDEDUP", 8) || rd32(p + 8) != 1 || rd32(p + 12) != HEADER_SIZE) return fail(path, "not a version-1 index");
    const uint32_t crc = rd32(p + 64);
    memset(p + 64, 0, 4);
    const uint32_t actual = (uint32_t)crc32(crc32(0L, Z_NULL, 0), p, (uInt)size);
    memcpy(p + 64, &crc, 4);
    if (crc != actual) return fail(path, "CRC-32 mismatch: damaged or incomplete");
    g.file_count = rd32(p + 16);
    g.pack_count = rd32(p + 20);
    g.segment_count = rd32(p + 24);
    const uint32_t names_size = rd32(p + 28);
    g.virtual_bytes = rd64(p + 48);
    g.stored_bytes = rd64(p + 56);
    if (g.pack_count > MAX_PACKS) return fail(path, "too many packs");
    /* Section offsets; each count is at most 2^32, so the sums fit in 64 bits. */
    const uint64_t packs_at = HEADER_SIZE, files_at = align8(packs_at + 8ull * g.pack_count),
                   segs_at = align8(files_at + 24ull * g.file_count), sha_at = align8(segs_at + 16ull * g.segment_count),
                   names_at = sha_at + 32ull * g.file_count;
    if (names_at + names_size > size) return fail(path, "tables past the end");
    g.files = (const B4sDedupFile *)(p + files_at);
    g.segments = (const Segment *)(p + segs_at);
    g.sha = p + sha_at;
    g.names = (const char *)(p + names_at);
    /* Files: names inside the name table, sorted (no two equal ignoring case), segments in range and gap-free. */
    uint64_t total = 0;
    for (uint32_t i = 0; i < g.file_count; ++i) {
        const B4sDedupFile *f = &g.files[i];
        if ((uint64_t)f->name_offset + f->name_length > names_size || !f->name_length) return fail(path, "file name");
        if ((uint64_t)f->first_segment + f->segment_count > g.segment_count) return fail(path, "file segments");
        if (f->size > UINT32_MAX) return fail(path, "file size");
        if (i && compare_folded(g.names + g.files[i - 1].name_offset, g.files[i - 1].name_length, g.names + f->name_offset,
                                f->name_length) >= 0)
            return fail(path, "file order");
        uint64_t at = 0;
        for (uint32_t k = 0; k < f->segment_count; ++k) {
            const Segment *s = &g.segments[f->first_segment + k];
            const uint64_t pack = s->where >> 48, off = s->where & PACK_OFFSET_MASK;
            if (s->offset != at || !s->length || pack >= g.pack_count) return fail(path, "segment");
            const uint64_t psize = rd64(p + packs_at + 8 * pack);
            if (off < PACK_HEADER_SIZE || off + s->length > psize) return fail(path, "segment outside its pack");
            at += s->length;
        }
        if (at != f->size) return fail(path, "segments do not add up to the file");
        total += f->size;
    }
    if (total != g.virtual_bytes) return fail(path, "file sizes");
    *packs_at_out = packs_at;
    return 0;
}

static void finish_init(const char *where, const char *root, int shared, int from_pkgfs, int64_t mtime, uint32_t mode,
                        uint32_t blksize) {
    g.mtime = mtime;
    g.mode = mode;
    g.blksize = blksize;
    g.shared = shared;
    g.from_pkgfs = from_pkgfs;
    diag.log = env_on("B4S_DEDUP_LOG");
    diag.verify = env_on("B4S_DEDUP_VERIFY");
    const char *delay = getenv("B4S_DEDUP_DELAY_US");
    diag.delay_us = delay ? (unsigned)strtoul(delay, NULL, 10) : 0;
    if (diag.delay_us > 100000) diag.delay_us = 100000;
    if (diag.verify) diag.checked = calloc(g.file_count ? g.file_count : 1, 1);
    g.active = 1;
    if (from_pkgfs)
        printf("Runtime: dedup: %u files (%.2f GB) served from %u packs (%.2f GB) inside .pkg (%s, B4S_DEDUP=%s)\n",
               g.file_count, g.virtual_bytes / 1e9, g.pack_count, g.stored_bytes / 1e9, where, mode_name());
    else
        printf("Runtime: dedup: %u files (%.2f GB) served from %u packs (%.2f GB) in %s (B4S_DEDUP=%s)\n", g.file_count,
               g.virtual_bytes / 1e9, g.pack_count, g.stored_bytes / 1e9, where, mode_name());
    if (diag.log || diag.verify || diag.delay_us) {
        struct rlimit fds = {0, 0};
        getrlimit(RLIMIT_NOFILE, &fds);
        printf("Runtime: dedup: diagnostics on:%s%s%s; index mode %o, block size %u, mtime %lld; descriptor limit %llu "
               "(hard %llu)\n", diag.log ? " B4S_DEDUP_LOG (opens, closes, short and failed reads, pack opens, a summary "
               "every 10 s)" : "", diag.verify ? " B4S_DEDUP_VERIFY (each file's SHA-256 at its first open, every read "
               "read again)" : "", diag.delay_us ? " B4S_DEDUP_DELAY_US (opens, stats and access checks of files of the "
               "index wait as long as a plain file's would)" : "", (unsigned)g.mode, (unsigned)g.blksize,
               (long long)g.mtime, (unsigned long long)fds.rlim_cur, (unsigned long long)fds.rlim_max);
        if (diag.delay_us) printf("Runtime: dedup: B4S_DEDUP_DELAY_US=%u\n", diag.delay_us);
        if (diag.log) check_folders(root);
        start_summaries();
    }
    fflush(stdout);
}

int b4s_dedup_init(const char *root) {
    b4s_dedup_shutdown();
    const char *env = getenv("B4S_DEDUP");
    if (env && (!strcmp(env, "off") || !strcmp(env, "0"))) return 0;
    const int shared = env && !strcmp(env, "shared");
    if (!root || !*root) return 0;
    char dir[sizeof g.dir], path[sizeof g.dir + 32];
    if ((size_t)snprintf(dir, sizeof dir, "%s/b4s-dedup", root) >= sizeof dir) return 0;
    snprintf(path, sizeof path, "%s/index.b4sd", dir);
    const int h = open(path, O_RDONLY | O_CLOEXEC);
    if (h < 0) {
        if (errno != ENOENT && errno != ENOTDIR) {
            char why[96];
            snprintf(why, sizeof why, "open: %s", strerror(errno));
            return fail(path, why);
        }
        return 0;
    }
    struct stat st;
    if (fstat(h, &st) || st.st_size < (off_t)HEADER_SIZE || st.st_size > (off_t)MAX_INDEX_BYTES) {
        close(h);
        return fail(path, "size");
    }
    const size_t size = (size_t)st.st_size;
    uint8_t *p = malloc(size);
    if (!p) {
        close(h);
        return fail(path, "out of memory");
    }
    size_t got = 0;
    while (got < size) {
        const ssize_t n = pread(h, p + got, size - got, (off_t)got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(h);
    g.index = p;
    if (got != size) return fail(path, "short read");
    uint64_t packs_at = 0;
    if (parse_index_tables(path, p, size, &packs_at) < 0) return -1;
    /* Packs: there, of the recorded size, with this index's set id. */
    g.pack_fd = malloc(sizeof(int) * (g.pack_count ? g.pack_count : 1));
    if (!g.pack_fd) return fail(path, "out of memory");
    for (uint32_t i = 0; i < g.pack_count; ++i) g.pack_fd[i] = -1;
    snprintf(g.dir, sizeof g.dir, "%s", dir);
    uint64_t stored = 0;
    for (uint32_t i = 0; i < g.pack_count; ++i) {
        char pack[sizeof g.dir + 32], why[sizeof pack + 96];
        snprintf(pack, sizeof pack, "%s/pack-%03u.b4sp", dir, i);
        const int fd = open(pack, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            snprintf(why, sizeof why, "%s: %s", pack, strerror(errno));
            return fail(path, why);
        }
        g.pack_fd[i] = fd;
        const uint64_t want = rd64(p + packs_at + 8ull * i);
        struct stat ps;
        uint8_t head[PACK_HEADER_SIZE];
        if (fstat(fd, &ps) || (uint64_t)ps.st_size != want) {
            snprintf(why, sizeof why, "%s is %lld bytes, the index expects %llu: incomplete copy", pack,
                     (long long)ps.st_size, (unsigned long long)want);
            return fail(path, why);
        }
        if (pread(fd, head, sizeof head, 0) != (ssize_t)sizeof head || memcmp(head, "B4SDPACK", 8) || rd32(head + 8) != 1 ||
            rd32(head + 12) != i || memcmp(head + 16, p + 32, 16) || rd64(head + 32) != want - PACK_HEADER_SIZE) {
            snprintf(why, sizeof why, "%s belongs to another index", pack);
            return fail(path, why);
        }
        stored += want - PACK_HEADER_SIZE;
    }
    if (stored != g.stored_bytes) return fail(path, "pack sizes");
    finish_init(dir, root, shared, 0, (int64_t)st.st_mtime, (uint32_t)st.st_mode, (uint32_t)st.st_blksize);
    return 1;
}

#ifndef B4S_NO_PKGFS
int b4s_dedup_init_pkgfs(void) {
    b4s_dedup_shutdown();
    const char *env = getenv("B4S_DEDUP");
    if (env && (!strcmp(env, "off") || !strcmp(env, "0"))) return 0;
    if (!b4s_pkgfs_active()) return 0;
    const char *path = "pkg:b4s-dedup/index.b4sd";
    const B4sPkgNode *idx = b4s_pkgfs_lookup("b4s-dedup/index.b4sd");
    if (!idx || b4s_pkgfs_is_dir(idx)) return 0;
    const uint64_t idx_size = b4s_pkgfs_size(idx);
    if (idx_size < HEADER_SIZE || idx_size > MAX_INDEX_BYTES) return fail(path, "size");
    const size_t size = (size_t)idx_size;
    uint8_t *p = malloc(size);
    if (!p) return fail(path, "out of memory");
    b4s_pkgfs_thread_no_store(1);
    size_t got = 0;
    while (got < size) {
        const int64_t n = b4s_pkgfs_read(idx, p + got, size - got, got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    b4s_pkgfs_thread_no_store(0);
    g.index = p;
    if (got != size) return fail(path, "short read");
    uint64_t packs_at = 0;
    if (parse_index_tables(path, p, size, &packs_at) < 0) return -1;
    g.pack_node = calloc(g.pack_count ? g.pack_count : 1, sizeof *g.pack_node);
    if (!g.pack_node) return fail(path, "out of memory");
    snprintf(g.dir, sizeof g.dir, "b4s-dedup");
    uint64_t stored = 0;
    for (uint32_t i = 0; i < g.pack_count; ++i) {
        char pack[64], why[192];
        snprintf(pack, sizeof pack, "b4s-dedup/pack-%03u.b4sp", i);
        const B4sPkgNode *node = b4s_pkgfs_lookup(pack);
        if (!node || b4s_pkgfs_is_dir(node)) {
            snprintf(why, sizeof why, "%s: missing in .pkg", pack);
            return fail(path, why);
        }
        g.pack_node[i] = node;
        const uint64_t want = rd64(p + packs_at + 8ull * i);
        const uint64_t actual_size = b4s_pkgfs_size(node);
        if (actual_size != want) {
            snprintf(why, sizeof why, "%s is %llu bytes, the index expects %llu: incomplete .pkg", pack,
                     (unsigned long long)actual_size, (unsigned long long)want);
            return fail(path, why);
        }
        uint8_t head[PACK_HEADER_SIZE];
        b4s_pkgfs_thread_no_store(1);
        const int64_t hn = b4s_pkgfs_read(node, head, sizeof head, 0);
        b4s_pkgfs_thread_no_store(0);
        if (hn != (int64_t)sizeof head || memcmp(head, "B4SDPACK", 8) || rd32(head + 8) != 1 || rd32(head + 12) != i ||
            memcmp(head + 16, p + 32, 16) || rd64(head + 32) != want - PACK_HEADER_SIZE) {
            snprintf(why, sizeof why, "%s belongs to another index", pack);
            return fail(path, why);
        }
        stored += want - PACK_HEADER_SIZE;
    }
    if (stored != g.stored_bytes) return fail(path, "pack sizes");
    finish_init("b4s-dedup", NULL, 1, 1, (int64_t)b4s_pkgfs_mtime(idx), 0100444u, 0x10000u);
    return 1;
}
#endif

int b4s_dedup_active(void) { return g.active; }

const B4sDedupFile *b4s_dedup_lookup(const char *path) {
    if (!g.active || !path) return NULL;
    char key[1024];
    const size_t n = normalize(path, key, sizeof key);
    if (n == (size_t)-1 || !n) return NULL;
    size_t lo = 0, hi = g.file_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const B4sDedupFile *f = &g.files[mid];
        const int c = compare_folded(g.names + f->name_offset, f->name_length, key, n);
        if (!c) return f;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

uint64_t b4s_dedup_size(const B4sDedupFile *file) { return file->size; }
uint32_t b4s_dedup_inode(const B4sDedupFile *file) { return 0xB4000000u | (uint32_t)(file - g.files + 1); }
int64_t b4s_dedup_mtime(void) { return g.mtime; }
void b4s_dedup_stat_like(uint32_t *mode, uint32_t *blksize) {
    if (mode) *mode = g.mode;
    if (blksize) *blksize = g.blksize;
}
const char *b4s_dedup_path(const B4sDedupFile *file, size_t *length) {
    if (length) *length = file->name_length;
    return g.names + file->name_offset;
}
const uint8_t *b4s_dedup_sha256(const B4sDedupFile *file) { return g.sha + 32 * (size_t)(file - g.files); }
size_t b4s_dedup_count(void) { return g.active ? g.file_count : 0; }
const B4sDedupFile *b4s_dedup_at(size_t index) { return g.active && index < g.file_count ? &g.files[index] : NULL; }

B4sDedupFds *b4s_dedup_fds_open(void) {
    if (!g.active) return NULL;
    ADD(n_opens, 1);
    if (g.shared || !g.pack_count) return NULL;
    B4sDedupFds *fds = malloc(sizeof(*fds) + sizeof(int) * g.pack_count);
    if (!fds) return NULL;
    fds->count = g.pack_count;
    for (uint32_t i = 0; i < g.pack_count; ++i) fds->fd[i] = -1;
    return fds;
}
void b4s_dedup_fds_close(B4sDedupFds *fds) {
    if (!fds) return;
    /* B4S_DEDUP_LOG: a read of this open file still under way would go on with descriptors closed (and freed) here */
    for (int i = 0; diag.log && i < FLIGHT; ++i)
        if (__atomic_load_n(&flight[i].state, __ATOMIC_ACQUIRE) == 2 && flight[i].fds == fds && may_log(&n_log_failed, CAP_FAILED))
            printf("Runtime: dedup: a file of the index was closed while its read at %llu (%llu bytes) was under way: the read "
                   "loses its pack descriptors (B4S_DEDUP_LOG)\n", (unsigned long long)flight[i].offset,
                   (unsigned long long)flight[i].size);
    for (uint32_t i = 0; i < fds->count; ++i)
        if (fds->fd[i] >= 0) {
            close(fds->fd[i]);
            __atomic_sub_fetch(&n_pack_fds, 1, __ATOMIC_RELAXED);
        }
    free(fds);
}

/* The descriptor to read pack `pack` with: the open file's own (opened now if needed), else the shared one. */
static int pack_fd(B4sDedupFds *fds, uint32_t pack) {
    if (!fds || pack >= fds->count) return g.pack_fd[pack];
    int fd = __atomic_load_n(&fds->fd[pack], __ATOMIC_ACQUIRE);
    if (fd >= 0) return fd;
    char path[sizeof g.dir + 32];
    snprintf(path, sizeof path, "%s/pack-%03u.b4sp", g.dir, pack);
    const int mine = open(path, O_RDONLY | O_CLOEXEC);
    if (mine < 0) {
        const int e = errno;
        ADD(n_pack_open_failures, 1);
        if (diag.log && may_log(&n_log_pack, CAP_PACK))
            printf("Runtime: dedup: opening %s failed (%s): this read uses the shared descriptor %d (B4S_DEDUP_LOG)\n", path,
                   strerror(e), g.pack_fd[pack]);
        return g.pack_fd[pack];
    }
    const uint64_t opens = ADD(n_pack_opens, 1);
    max_store(&n_pack_fds_max, ADD(n_pack_fds, 1));
    if (diag.log && opens <= 8 && may_log(&n_log_pack, CAP_PACK))
        printf("Runtime: dedup: pack open %llu: %s -> descriptor %d (B4S_DEDUP_LOG; only the first 8 are listed)\n",
               (unsigned long long)opens, path, mine);
    int expected = -1;
    if (__atomic_compare_exchange_n(&fds->fd[pack], &expected, mine, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return mine;
    close(mine); /* another thread of the same open file was first */
    __atomic_sub_fetch(&n_pack_fds, 1, __ATOMIC_RELAXED);
    return expected;
}

static int64_t read_segments(const B4sDedupFile *file, B4sDedupFds *fds, void *buffer, uint64_t size, uint64_t offset);
static void read_done(const B4sDedupFile *file, int slot, uint64_t start, uint64_t asked, uint64_t offset, int64_t got);

int64_t b4s_dedup_read(const B4sDedupFile *file, B4sDedupFds *fds, void *buffer, uint64_t size, uint64_t offset) {
    if (!g.active || !file) return -EBADF;
    if (!diag.log) return read_segments(file, fds, buffer, size, offset);
    /* B4S_DEDUP_LOG: timed, and listed as under way while it is (a read that never returns shows in the summary). */
    const uint64_t start = now_ns();
    int slot = -1;
    for (int i = 0; i < FLIGHT && slot < 0; ++i) {
        int free_slot = 0;
        if (__atomic_compare_exchange_n(&flight[i].state, &free_slot, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) slot = i;
    }
    if (slot >= 0) {
        flight[slot].file = (uint32_t)(file - g.files);
        flight[slot].offset = offset;
        flight[slot].size = size;
        flight[slot].start = start;
        flight[slot].fds = fds;
        __atomic_store_n(&flight[slot].state, 2, __ATOMIC_RELEASE);
    }
    const int64_t got = read_segments(file, fds, buffer, size, offset);
    read_done(file, slot, start, size, offset, got);
    return got;
}

/* Reads `len` bytes from pack `pack` at `at` into `dst`: through pkgfs when the packs live inside a .pkg, else pread.
 * Returns `len` or -errno. */
static int64_t read_pack(B4sDedupFds *fds, uint32_t pack, uint8_t *dst, uint64_t len, uint64_t at, int force_shared) {
#ifndef B4S_NO_PKGFS
    if (g.from_pkgfs) {
        const B4sPkgNode *node = g.pack_node[pack];
        uint64_t got = 0;
        while (got < len) {
            const int64_t n = b4s_pkgfs_read(node, dst + got, len - got, at + got);
            if (n <= 0) return n < 0 ? n : -EIO;
            got += (uint64_t)n;
        }
        return (int64_t)got;
    }
#endif
    const int fd = force_shared ? g.pack_fd[pack] : pack_fd(fds, pack);
    uint64_t got = 0;
    while (got < len) {
        const ssize_t n = pread(fd, dst + got, (size_t)(len - got), (off_t)(at + got));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n < 0 ? -errno : -EIO; /* 0: the pack is shorter than at start */
        got += (uint64_t)n;
    }
    return (int64_t)got;
}

static int64_t read_segments(const B4sDedupFile *file, B4sDedupFds *fds, void *buffer, uint64_t size, uint64_t offset) {
    if (offset >= file->size || !size) return 0;
    if (size > file->size - offset) size = file->size - offset;
    const Segment *seg = g.segments + file->first_segment;
    /* The last segment starting at or before `offset`. */
    uint32_t lo = 0, hi = file->segment_count;
    while (hi - lo > 1) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (seg[mid].offset <= offset) lo = mid;
        else hi = mid;
    }
    uint8_t *out = buffer;
    uint64_t done = 0, used = 0;
    for (uint32_t i = lo; done < size && i < file->segment_count; ++i, ++used) {
        const uint64_t inside = offset + done - seg[i].offset;
        uint64_t take = seg[i].length - inside;
        if (take > size - done) take = size - done;
        const uint32_t pack = (uint32_t)(seg[i].where >> 48);
        const uint64_t at = (seg[i].where & PACK_OFFSET_MASK) + inside;
        const int64_t r = read_pack(fds, pack, out + done, take, at, 0);
        if (r < 0) {
            const int e = (int)-r;
            if (e != EFAULT && ADD(n_errors, 1) <= 4)
                printf("Runtime: dedup: reading pack %u at %llu failed (%s)\n", pack, (unsigned long long)at, strerror(e));
            return r;
        }
        done += (uint64_t)r;
    }
    ADD(n_reads, 1);
    ADD(n_bytes, done);
    ADD(n_segments, used);
    return (int64_t)done;
}

/* ---- B4S, 2026-12-09: diagnostics (B4S_DEDUP_LOG, B4S_DEDUP_VERIFY; docs/research/lite-white-screen-2026-12-09.md) ---- */
int b4s_dedup_log_on(void) { return g.active && diag.log; }
int b4s_dedup_verify_on(void) { return g.active && diag.verify; }
void b4s_dedup_delay(void) {
    if (!diag.delay_us) return;
    struct timespec t = {(time_t)(diag.delay_us / 1000000u), (long)(diag.delay_us % 1000000u) * 1000};
    while (nanosleep(&t, &t) && errno == EINTR) {
    }
}

#define NAME(f) (int)(f)->name_length, g.names + (f)->name_offset

static void read_done(const B4sDedupFile *file, int slot, uint64_t start, uint64_t asked, uint64_t offset, int64_t got) {
    const uint64_t ns = now_ns() - start;
    if (slot >= 0) __atomic_store_n(&flight[slot].state, 0, __ATOMIC_RELEASE);
    ADD(n_read_ns, ns);
    if (ns > LOAD(slowest.ns)) {
        pthread_mutex_lock(&diag_lock);
        if (ns > slowest.ns) {
            slowest.offset = offset;
            slowest.size = asked;
            slowest.file = (uint32_t)(file - g.files);
            __atomic_store_n(&slowest.ns, ns, __ATOMIC_RELAXED);
        }
        pthread_mutex_unlock(&diag_lock);
    }
    if (got == -EFAULT) { /* runtime_file.c touches the buffer and reads again */
        if (ADD(n_efault, 1) <= 8 && may_log(&n_log_failed, CAP_FAILED))
            printf("Runtime: dedup: read %.*s at %llu (%llu bytes): a page of the game's buffer was protected (EFAULT); "
                   "read again (B4S_DEDUP_LOG)\n", NAME(file), (unsigned long long)offset, (unsigned long long)asked);
    } else if (got < 0) {
        ADD(n_failed, 1);
        if (may_log(&n_log_failed, CAP_FAILED))
            printf("Runtime: dedup: read %.*s at %llu (%llu bytes) failed: %s (B4S_DEDUP_LOG)\n", NAME(file),
                   (unsigned long long)offset, (unsigned long long)asked, strerror((int)-got));
    } else if ((uint64_t)got < asked) {
        ADD(n_short, 1);
        if (may_log(&n_log_short, CAP_SHORT))
            printf("Runtime: dedup: short read %.*s at %llu: asked %llu, got %lld (the file has %llu bytes) (B4S_DEDUP_LOG)\n",
                   NAME(file), (unsigned long long)offset, (unsigned long long)asked, (long long)got,
                   (unsigned long long)file->size);
    }
}

/* The segment of `file` holding byte `offset` (its number in the file). */
static uint32_t segment_at(const B4sDedupFile *file, uint64_t offset) {
    const Segment *seg = g.segments + file->first_segment;
    uint32_t k = 0;
    while (k + 1 < file->segment_count && seg[k + 1].offset <= offset) ++k;
    return k;
}
static void print_segment(const B4sDedupFile *file, uint32_t k, int with_crc) {
    const Segment *s = g.segments + file->first_segment + k;
    uLong crc = 0;
    if (with_crc) {
        uint8_t *p = malloc(s->length);
#ifndef B4S_NO_PKGFS
        if (g.from_pkgfs) b4s_pkgfs_thread_no_store(1);
#endif
        if (p && read_pack(NULL, (uint32_t)(s->where >> 48), p, s->length, s->where & PACK_OFFSET_MASK, 1) == (int64_t)s->length)
            crc = crc32(crc32(0L, Z_NULL, 0), p, s->length);
#ifndef B4S_NO_PKGFS
        if (g.from_pkgfs) b4s_pkgfs_thread_no_store(0);
#endif
        free(p);
    }
    printf("Runtime: dedup: VERIFY:   segment %u of %u: file bytes %u..%u = pack-%03u.b4sp at %llu%s", k + 1,
           file->segment_count, s->offset, s->offset + s->length - 1, (unsigned)(s->where >> 48),
           (unsigned long long)(s->where & PACK_OFFSET_MASK), with_crc ? "" : "\n");
    if (with_crc) printf(", CRC-32 %08lx (compare with the pack on the PC)\n", (unsigned long)crc);
}

/* B4S_DEDUP_VERIFY's second reader: walks the segments from the first (no search) and reads the shared descriptors in
 * pieces of at most 64 KiB, so it shares no code with read_segments but the tables. 0, or -errno. */
static int second_read(const B4sDedupFile *file, uint8_t *out, uint64_t size, uint64_t offset) {
    const Segment *seg = g.segments + file->first_segment;
    uint64_t done = 0;
#ifndef B4S_NO_PKGFS
    if (g.from_pkgfs) b4s_pkgfs_thread_no_store(1);
#endif
    int err = 0;
    for (uint32_t i = 0; i < file->segment_count && done < size && !err; ++i) {
        const uint64_t at = offset + done, begin = seg[i].offset, end = begin + seg[i].length;
        if (at < begin || at >= end) continue;
        uint64_t take = end - at < size - done ? end - at : size - done, from = (seg[i].where & PACK_OFFSET_MASK) + (at - begin);
        const uint32_t pack = (uint32_t)(seg[i].where >> 48);
        while (take) {
            const uint64_t piece = take < 65536 ? take : 65536;
            const int64_t n = read_pack(NULL, pack, out + done, piece, from, 1);
            if (n < 0) {
                err = (int)n;
                break;
            }
            done += (uint64_t)n;
            from += (uint64_t)n;
            take -= (uint64_t)n;
        }
    }
#ifndef B4S_NO_PKGFS
    if (g.from_pkgfs) b4s_pkgfs_thread_no_store(0);
#endif
    return err ? err : done == size ? 0 : -EIO;
}

int b4s_dedup_check_read(const B4sDedupFile *file, const void *served, uint64_t size, uint64_t offset) {
    if (!b4s_dedup_verify_on() || !file || !size || offset >= file->size) return 0;
    if (size > file->size - offset) size = file->size - offset;
    ADD(n_checked_reads, 1);
    ADD(n_checked_bytes, size);
    const uint64_t chunk = size < (1u << 20) ? size : (1u << 20);
    uint8_t *again = malloc(chunk);
    if (!again) return 0;
    const uint8_t *game = served;
    int differ = 0;
    for (uint64_t done = 0; done < size && !differ; done += chunk) {
        const uint64_t n = size - done < chunk ? size - done : chunk;
        const int e = second_read(file, again, n, offset + done);
        if (e) {
            if (may_log(&n_log_verify, CAP_VERIFY))
                printf("Runtime: dedup: VERIFY: %.*s: the second reading at %llu failed (%s) (B4S_DEDUP_VERIFY)\n", NAME(file),
                       (unsigned long long)(offset + done), strerror(-e));
            break;
        }
        if (!memcmp(again, game + done, n)) continue;
        uint64_t k = 0;
        while (again[k] == game[done + k]) ++k;
        differ = 1;
        if (may_log(&n_log_verify, CAP_VERIFY)) {
            printf("Runtime: dedup: VERIFY: %.*s: the game's read at %llu (%llu bytes) differs from a second reading, first at "
                   "file offset %llu (game 0x%02x, second reading 0x%02x) (B4S_DEDUP_VERIFY)\n", NAME(file),
                   (unsigned long long)offset, (unsigned long long)size, (unsigned long long)(offset + done + k),
                   game[done + k], again[k]);
            print_segment(file, segment_at(file, offset + done + k), 0);
        }
    }
    free(again);
    if (differ) ADD(n_differ, 1);
    return differ;
}

/* B4S_DEDUP_VERIFY at a file's first open: the whole file by the second reader against the index's SHA-256; when it
 * differs, the two readers against each other. */
static void verify_file(const B4sDedupFile *file) {
    const uint32_t index = (uint32_t)(file - g.files);
    if (!diag.checked || __atomic_exchange_n(&diag.checked[index], 1, __ATOMIC_RELAXED)) return;
    const uint64_t start = now_ns();
    uint8_t *a = malloc(1u << 20), *b = malloc(1u << 20);
    if (!a || !b) {
        free(a);
        free(b);
        return;
    }
    Sha256 sha;
    sha256_init(&sha);
    int e = 0;
    uint64_t at = 0;
    for (; at < file->size && !e; at += 1u << 20) {
        const uint64_t n = file->size - at < (1u << 20) ? file->size - at : (1u << 20);
        if (!(e = second_read(file, a, n, at))) sha256_update(&sha, a, (size_t)n);
    }
    uint8_t sum[32];
    sha256_final(&sha, sum);
    const uint8_t *want = b4s_dedup_sha256(file);
    if (!e && !memcmp(sum, want, 32)) {
        ADD(n_files_ok, 1);
        if (diag.log && may_log(&n_log_verify, CAP_VERIFY))
            printf("Runtime: dedup: VERIFY ok: %.*s (%llu bytes, SHA-256 as in the index, %.1f ms) (B4S_DEDUP_VERIFY)\n",
                   NAME(file), (unsigned long long)file->size, (now_ns() - start) / 1e6);
    } else if (e) {
        ADD(n_files_bad, 1);
        if (may_log(&n_log_verify, CAP_VERIFY))
            printf("Runtime: dedup: VERIFY: %.*s: reading it whole failed at %llu (%s) (B4S_DEDUP_VERIFY)\n", NAME(file),
                   (unsigned long long)(at - (1u << 20)), strerror(-e));
    } else {
        ADD(n_files_bad, 1);
        /* where the game's reader (read_segments) and the second one part */
        uint64_t first = UINT64_MAX;
        for (at = 0; at < file->size && first == UINT64_MAX; at += 1u << 20) {
            const uint64_t n = file->size - at < (1u << 20) ? file->size - at : (1u << 20);
            if (read_segments(file, NULL, a, n, at) != (int64_t)n || second_read(file, b, n, at)) break;
            for (uint64_t k = 0; k < n && first == UINT64_MAX; ++k)
                if (a[k] != b[k]) first = at + k;
        }
        if (may_log(&n_log_verify, CAP_VERIFY)) {
            printf("Runtime: dedup: VERIFY: %.*s (%llu bytes): SHA-256 %02x%02x%02x%02x... is not the index's "
                   "%02x%02x%02x%02x...; ", NAME(file), (unsigned long long)file->size, sum[0], sum[1], sum[2], sum[3], want[0],
                   want[1], want[2], want[3]);
            if (first != UINT64_MAX) {
                printf("the game's reader and a second reading part first at file offset %llu (B4S_DEDUP_VERIFY)\n",
                       (unsigned long long)first);
                print_segment(file, segment_at(file, first), 1);
            } else {
                printf("both readers read the same bytes: the packs hold other bytes than the tool wrote (a damaged copy); "
                       "the first segments (B4S_DEDUP_VERIFY):\n");
                for (uint32_t k = 0; k < file->segment_count && k < 16; ++k) print_segment(file, k, 1);
            }
        }
    }
    free(a);
    free(b);
    fflush(stdout);
}

void b4s_dedup_opened(const B4sDedupFile *file, const char *guest, int fd) {
    if (!g.active || !file) return;
    max_store(&n_open_max, ADD(n_opened, 1) - LOAD(n_closed));
    if (diag.log && may_log(&n_log_files, CAP_FILES))
        printf("Runtime: dedup: open %s -> fd %d: %.*s, %llu bytes in %u segments (B4S_DEDUP_LOG)\n", guest, fd, NAME(file),
               (unsigned long long)file->size, file->segment_count);
    if (diag.verify) verify_file(file);
}

void b4s_dedup_closed(const B4sDedupFile *file, const char *guest, int fd, uint64_t reads, uint64_t bytes, uint64_t end) {
    if (!g.active || !file) return;
    ADD(n_closed, 1);
    if (diag.log && may_log(&n_log_files, CAP_FILES))
        printf("Runtime: dedup: close fd %d (%s): %llu reads, %llu bytes, read up to byte %llu of %llu (B4S_DEDUP_LOG)\n", fd,
               guest, (unsigned long long)reads, (unsigned long long)bytes, (unsigned long long)end,
               (unsigned long long)file->size);
}

int b4s_dedup_is_folder(const char *dir) {
    if (!g.active || !dir) return 0;
    char prefix[1024];
    size_t n = normalize(dir, prefix, sizeof prefix - 1);
    if (n == (size_t)-1 || !n) return 0;
    prefix[n++] = '/';
    size_t lo = 0, hi = g.file_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const B4sDedupFile *f = &g.files[mid];
        if (compare_folded(g.names + f->name_offset, f->name_length, prefix, n) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo < g.file_count && g.files[lo].name_length > n && !compare_folded(g.names + g.files[lo].name_offset, n, prefix, n);
}

void b4s_dedup_folder_missing(const char *guest, const char *how) {
    ADD(n_folder_misses, 1);
    if (diag.log && may_log(&n_log_folder, CAP_FOLDER))
        printf("Runtime: dedup: %s(%s): not in the game folder, but files of the index lie below it (the folder was left out "
               "when the game folder was copied or unpacked) (B4S_DEDUP_LOG)\n", how, guest);
}

void b4s_dedup_position_race(const char *guest, int fd) {
    ADD(n_position_races, 1);
    if (diag.log && may_log(&n_log_failed, CAP_FAILED))
        printf("Runtime: dedup: two read() calls at once on fd %d (%s): they share one file position (B4S_DEDUP_LOG)\n", fd,
               guest);
}

void b4s_dedup_listed(const char *guest, size_t in_folder, size_t added) {
    if (diag.log && may_log(&n_log_files, CAP_FILES))
        printf("Runtime: dedup: folder listing %s: %zu entries in the game folder + %zu files of the index (B4S_DEDUP_LOG)\n",
               guest, in_folder, added);
}

void b4s_dedup_host_path(const char *guest) {
    if (ADD(n_host_paths, 1) <= 16) {
        printf("Runtime: dedup: %s was asked for by its host path (a reader outside pcport/runtime_file.c), but it is a file "
               "of the index, not in the game folder: that reader will not find it\n", guest);
        fflush(stdout);
    }
}

/* B4S_DEDUP_LOG at start: the folders the index's files lie in, each checked in the game folder (an unpacker that leaves
 * out empty folders drops the ones whose every file went into the packs). */
typedef struct { uint32_t file, length; } Folder;
static int compare_folders(const void *x, const void *y) {
    const Folder *a = x, *b = y;
    return compare_folded(g.names + g.files[a->file].name_offset, a->length, g.names + g.files[b->file].name_offset, b->length);
}
static void check_folders(const char *root) {
    size_t count = 0, cap = 0;
    Folder *all = NULL;
    for (uint32_t i = 0; i < g.file_count; ++i) {
        const char *name = g.names + g.files[i].name_offset;
        for (uint32_t k = 1; k < g.files[i].name_length; ++k) {
            if (name[k] != '/') continue;
            if (count == cap) {
                Folder *more = realloc(all, (cap = cap ? cap * 2 : 4096) * sizeof *all);
                if (!more) { free(all); return; }
                all = more;
            }
            all[count++] = (Folder){i, k};
        }
    }
    if (count) qsort(all, count, sizeof *all, compare_folders);
    uint64_t folders = 0, missing = 0;
    char examples[600] = "";
    for (size_t i = 0; i < count; ++i) {
        if (i && !compare_folders(&all[i - 1], &all[i])) continue;
        ++folders;
#ifndef B4S_NO_PKGFS
        if (g.from_pkgfs) {
            char rel[1024];
            if (all[i].length < sizeof rel) {
                memcpy(rel, g.names + g.files[all[i].file].name_offset, all[i].length);
                rel[all[i].length] = 0;
                const B4sPkgNode *dir_node = b4s_pkgfs_lookup(rel);
                if (dir_node && b4s_pkgfs_is_dir(dir_node)) continue;
            }
        } else
#endif
        {
            char path[2048];
            struct stat st;
            snprintf(path, sizeof path, "%s/%.*s", root, (int)all[i].length, g.names + g.files[all[i].file].name_offset);
            if (!stat(path, &st) && S_ISDIR(st.st_mode)) continue;
        }
        if (++missing <= 6)
            snprintf(examples + strlen(examples), sizeof examples - strlen(examples), "%s%.*s", missing > 1 ? ", " : ": ",
                     (int)all[i].length, g.names + g.files[all[i].file].name_offset);
    }
    free(all);
    n_folders = folders;
    n_folders_missing = missing;
    printf("Runtime: dedup: %llu folders hold files of the index; %llu of them are not in the %s%s%s (B4S_DEDUP_LOG)\n",
           (unsigned long long)folders, (unsigned long long)missing, g.from_pkgfs ? ".pkg" : "game folder", examples,
           missing > 6 ? ", ..." : "");
}

/* pcport/runtime_file.c's newest guest paths passed to open (b4s_dedup_last_opens). */
static void (*last_opens)(char *out, size_t size);
void b4s_dedup_last_opens(void (*describe)(char *out, size_t size)) { last_opens = describe; }

/* Descriptors the process holds now (/proc/self/fd), or -1. */
static int process_fds(void) {
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    for (struct dirent *e; (e = readdir(d));)
        if (e->d_name[0] != '.') ++n;
    closedir(d);
    return n - 1; /* the listing's own */
}

static void summary(const char *when) {
    const int fds = process_fds();
    struct rlimit limit = {0, 0};
    getrlimit(RLIMIT_NOFILE, &limit);
    pthread_mutex_lock(&diag_lock);
    if (!g.active) {
        pthread_mutex_unlock(&diag_lock);
        return;
    }
    if (diag.log) {
        const uint64_t now = now_ns();
        unsigned under_way = 0;
        uint64_t oldest = 0, o_offset = 0, o_size = 0;
        uint32_t o_file = 0;
        for (int i = 0; i < FLIGHT; ++i) {
            if (__atomic_load_n(&flight[i].state, __ATOMIC_ACQUIRE) != 2) continue;
            ++under_way;
            const uint64_t age = now - flight[i].start;
            if (age > oldest) oldest = age, o_offset = flight[i].offset, o_size = flight[i].size, o_file = flight[i].file;
        }
        char flying[700] = "";
        if (under_way && o_file < g.file_count)
            snprintf(flying, sizeof flying, ", the oldest for %.1f ms: %.*s at %llu, %llu bytes", oldest / 1e6, NAME(&g.files[o_file]),
                     (unsigned long long)o_offset, (unsigned long long)o_size);
        char slow[700] = "";
        if (slowest.ns && slowest.file < g.file_count)
            snprintf(slow, sizeof slow, ", slowest %.1f ms (%.*s at %llu, %llu bytes)", slowest.ns / 1e6, NAME(&g.files[slowest.file]),
                     (unsigned long long)slowest.offset, (unsigned long long)slowest.size);
        const uint64_t reads = LOAD(n_reads), opened = LOAD(n_opened), closed = LOAD(n_closed);
        const uint64_t out = left_out(&n_log_files, CAP_FILES) + left_out(&n_log_short, CAP_SHORT) +
                             left_out(&n_log_failed, CAP_FAILED) + left_out(&n_log_pack, CAP_PACK) +
                             left_out(&n_log_folder, CAP_FOLDER) + left_out(&n_log_verify, CAP_VERIFY);
        char pack_desc[160];
        if (g.from_pkgfs)
            snprintf(pack_desc, sizeof pack_desc, "via pkgfs (%u packs)", g.pack_count);
        else
            snprintf(pack_desc, sizeof pack_desc, "%llu of open files (most at once %llu; %llu opened, %llu failed) + %u shared",
                     (unsigned long long)LOAD(n_pack_fds), (unsigned long long)LOAD(n_pack_fds_max),
                     (unsigned long long)LOAD(n_pack_opens), (unsigned long long)LOAD(n_pack_open_failures), g.pack_count);
        printf("Runtime: dedup: summary %s: files open %llu (most at once %llu; %llu opens, %llu closes); %llu reads, %.1f MB, "
               "%.3f ms per read%s; %llu short, %llu failed, %llu protected-buffer retries, %llu read() calls at once on one "
               "descriptor; under way %u%s; pack descriptors %s; process descriptors %d of %llu; folders missing: %llu asked "
               "for; %llu lines left out (B4S_DEDUP_LOG)\n",
               when, (unsigned long long)(opened - closed), (unsigned long long)LOAD(n_open_max), (unsigned long long)opened,
               (unsigned long long)closed, (unsigned long long)reads, LOAD(n_bytes) / 1e6,
               reads ? LOAD(n_read_ns) / 1e6 / (double)reads : 0.0, slow, (unsigned long long)LOAD(n_short),
               (unsigned long long)LOAD(n_failed), (unsigned long long)LOAD(n_efault),
               (unsigned long long)LOAD(n_position_races), under_way, flying, pack_desc, fds,
               (unsigned long long)limit.rlim_cur, (unsigned long long)LOAD(n_folder_misses), (unsigned long long)out);
    }
    if (diag.log && last_opens) {
        char last[2200];
        last_opens(last, sizeof last);
        printf("Runtime: dedup: summary %s: the game's last opens, newest first: %s (B4S_DEDUP_LOG)\n", when, last);
    }
    if (diag.verify)
        printf("Runtime: dedup: summary %s: VERIFY: %llu files as in the index, %llu not; %llu reads of the game read again "
               "(%.1f MB), %llu differed (B4S_DEDUP_VERIFY)\n", when, (unsigned long long)LOAD(n_files_ok),
               (unsigned long long)LOAD(n_files_bad), (unsigned long long)LOAD(n_checked_reads),
               LOAD(n_checked_bytes) / 1e6, (unsigned long long)LOAD(n_differ));
    if (LOAD(n_host_paths))
        printf("Runtime: dedup: summary %s: %llu host-path lookups of files of the index\n", when,
               (unsigned long long)LOAD(n_host_paths));
    fflush(stdout);
    pthread_mutex_unlock(&diag_lock);
}

void b4s_dedup_summary(const char *when) { summary(when ? when : "now"); }

/* Every 10 s while the index is in use: the app may be killed (swiped away, the system) instead of exiting. */
static void *summaries(void *arg) {
    (void)arg;
    for (;;) {
        struct timespec t = {10, 0};
        while (nanosleep(&t, &t) && errno == EINTR) {
        }
        summary("every 10 s");
    }
    return NULL;
}
static void start_summaries(void) {
    static int started;
    if (__atomic_exchange_n(&started, 1, __ATOMIC_ACQ_REL)) return;
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&thread, &attr, summaries, NULL)) printf("Runtime: dedup: no summary thread: only the summary at exit\n");
    else pthread_setname_np(thread, "b4s:dedup-log");
    pthread_attr_destroy(&attr);
}

size_t b4s_dedup_list(const char *dir, void (*add)(void *ctx, const char *name, size_t length), void *ctx) {
    if (!g.active) return 0;
    char prefix[1024];
    size_t n = normalize(dir ? dir : "", prefix, sizeof prefix - 1);
    if (n == (size_t)-1) return 0;
    if (n) prefix[n++] = '/';
    /* The first path not below the prefix ... */
    size_t lo = 0, hi = g.file_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const B4sDedupFile *f = &g.files[mid];
        if (compare_folded(g.names + f->name_offset, f->name_length, prefix, n) < 0) lo = mid + 1;
        else hi = mid;
    }
    /* ... then every path that starts with it; those without a further '/' are in the folder itself. */
    size_t count = 0;
    for (size_t i = lo; i < g.file_count; ++i) {
        const B4sDedupFile *f = &g.files[i];
        const char *name = g.names + f->name_offset;
        if (f->name_length < n || compare_folded(name, n, prefix, n)) break;
        if (f->name_length == n || memchr(name + n, '/', f->name_length - n)) continue;
        if (add) add(ctx, name + n, f->name_length - n);
        ++count;
    }
    return count;
}

void b4s_dedup_report(void) {
    if (!g.active) return;
    const uint64_t reads = LOAD(n_reads);
    printf("Runtime: dedup: %llu opens, %llu reads (%.1f MB, %.2f segments per read), %llu pack opens (%llu failed), "
           "%llu read errors (B4S_DEDUP=%s)\n",
           (unsigned long long)LOAD(n_opens), (unsigned long long)reads, LOAD(n_bytes) / 1e6,
           reads ? (double)LOAD(n_segments) / (double)reads : 0.0, (unsigned long long)LOAD(n_pack_opens),
           (unsigned long long)LOAD(n_pack_open_failures), (unsigned long long)LOAD(n_errors), mode_name());
    if (diag.log || diag.verify || LOAD(n_host_paths)) summary("at exit");
}
