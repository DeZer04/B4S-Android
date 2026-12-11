/* B4S-Android (GPL-2.0-or-later): tests of deduplicated .pkg files (runtime/b4s/pkgfs.c + runtime/b4s/dedupfs.c)
 * read through runtime/pcport/runtime_file.c on a Linux PC, linked as separate translation units just like libmain.so.
 *
 *   pkg_dedup_test selftest <empty work dir>
 *       Builds a synthetic 2-layer .pkg set (base.pkg with b4s-dedup/index.b4sd + 2 packs + plain files, and update.pkg
 *       overriding one virtual dedup file and one plain file) with a real B4SPKIX1 index, initializes runtime_file +
 *       pkgfs + b4s_dedup_init_pkgfs in loader.c's exact order, and checks reads, multi-thread preads across segments,
 *       stat/fstat/access/lseek, directory listings (no duplicate for the update-overridden virtual file), BB_MODS_DIR,
 *       missing cutscene movies (B4S_MOVIE_MISSING=skip), B4S_DEDUP=off, B4S_DEDUP_LOG=1, and B4S_DEDUP_VERIFY=1; and
 *       reads into buffers that end where a file's bytes end or earlier (check_buffer_end).
 *   pkg_dedup_test selftest-damage <empty work dir> <crc|trunc-index|short-pack|wrong-setid|missing-pack>
 *       Verifies that damaged or incomplete dedup metadata/packs inside a .pkg are rejected (b4s_dedup_init_pkgfs == -1).
 *   pkg_dedup_test verify-pkg <game.idx> <pkg1[,pkg2]> <original folder> [reads per file] [threads] [step]
 *       Verifies every file (or every step-th file when step > 1) and every folder listing of a real deduplicated .pkg
 *       against the original dump folder; each file is also read into buffers that end where its bytes end or earlier
 *       (check_buffer_end). */
#define _GNU_SOURCE
#include "dedupfs.h"
#include "pkgfs.h"
#include "runtime.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

/* FreeBSD GuestStat layout matching runtime/pcport/runtime_file.c. */
typedef struct { int64_t sec, nsec; } GuestTimespec;
typedef struct {
    uint32_t dev, ino;
    uint16_t mode, nlink;
    uint32_t uid, gid, rdev;
    GuestTimespec atime, mtime, ctime;
    int64_t size, blocks;
    uint32_t blksize, flags, gen;
    int32_t lspare;
    GuestTimespec birthtime;
} GuestStat;
_Static_assert(sizeof(GuestStat) == 120, "FreeBSD stat layout");

/* Runtime symbols from runtime_file.c (linked separately). */
int runtime_file_is_movie(const char *guest);
int64_t runtime_file_open(const char *p, int f, int m);
int64_t runtime_file_close(int fd);
int64_t runtime_file_read(int fd, void *b, uint64_t n);
int64_t runtime_file_pread(int fd, void *b, uint64_t n, int64_t o);
int64_t runtime_file_write(int fd, const void *b, uint64_t n);
int64_t runtime_file_lseek(int fd, int64_t o, int w);
int64_t runtime_file_stat(const char *p, void *s);
int64_t runtime_file_fstat(int fd, void *s);
int64_t runtime_file_getdents(int fd, char *b, uint64_t n, int64_t *base);
uintptr_t runtime_file_resolve(const char *name);

/* Stubs required by runtime_file.c. */
void runtime_memory_note_write(uintptr_t address, uint64_t size) {
    (void)address;
    (void)size;
}
/* runtime/pcport/runtime_memory.c's recovery point: a fault in runtime_file.c's touch of a guest buffer returns to it
 * (b4s/loader.c's fault handler; the tests that need it install test_fault_handler). */
__thread sigjmp_buf *runtime_fault_recover;
static __thread int32_t test_errno;
int32_t *runtime_errno(void) { return &test_errno; }
int32_t runtime_guest_errno(int host_errno) { return host_errno; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(table[i].name, nid)) return (uintptr_t)table[i].function;
    return 0;
}

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fflush(stdout); ++failures; } } while (0)

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static void sha256_bytes(const void *data, size_t n, uint8_t out[32]) {
    unsigned len = 32;
    EVP_Digest(data, n, out, &len, EVP_sha256(), NULL);
}
static uint64_t rnd(uint64_t *s) {
    uint64_t x = *s;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    *s = x;
    return x * 0x2545F4914F6CDD1Dull;
}
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static size_t align8(size_t n) { return (n + 7) & ~(size_t)7; }

static uint8_t *slurp(const char *path, size_t *size) {
    const int h = open(path, O_RDONLY | O_CLOEXEC);
    if (h < 0) return NULL;
    struct stat st;
    if (fstat(h, &st)) { close(h); return NULL; }
    uint8_t *p = malloc(st.st_size ? (size_t)st.st_size : 1);
    size_t got = 0;
    while (p && got < (size_t)st.st_size) {
        const ssize_t n = pread(h, p + got, (size_t)st.st_size - got, (off_t)got);
        if (n <= 0) { free(p); p = NULL; break; }
        got += (size_t)n;
    }
    close(h);
    if (p) *size = got;
    return p;
}
static int spit(const char *path, const void *data, size_t n) {
    const int h = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (h < 0) return -1;
    const uint8_t *p = data;
    size_t done = 0;
    while (done < n) {
        const ssize_t w = write(h, p + done, n - done);
        if (w <= 0) { close(h); return -1; }
        done += (size_t)w;
    }
    close(h);
    return 0;
}
static void mkdirs(const char *path) {
    char p[2048];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; ++s)
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}

/* ---- guest layer helpers ---- */
typedef int64_t (*AccessFn)(const char *, int);
static int64_t guest_access(const char *path, int mode) {
    AccessFn fn = (AccessFn)runtime_file_resolve("access");
    if (!fn) return -1;
    const int64_t r = fn(path, mode);
    return r < 0 ? -(int64_t)(*runtime_errno()) : 0;
}

static uint8_t *layer_slurp(const char *guest, size_t *size, uint64_t *seed) {
    const int64_t fd = runtime_file_open(guest, 0, 0);
    if (fd < 3) return NULL;
    GuestStat st;
    if (runtime_file_fstat((int)fd, &st)) { runtime_file_close((int)fd); return NULL; }
    uint8_t *p = malloc(st.size ? (size_t)st.size + 1 : 1);
    size_t got = 0;
    for (;;) {
        const uint64_t step = seed ? 1 + rnd(seed) % (3u << 20) : 1u << 20;
        const uint64_t ask = (uint64_t)st.size - got + 1 > step ? step : (uint64_t)st.size - got + 1;
        const int64_t n = runtime_file_read((int)fd, p + got, ask);
        if (n < 0) { free(p); p = NULL; break; }
        if (n == 0) break;
        got += (size_t)n;
        if (got > (size_t)st.size) { free(p); p = NULL; break; }
    }
    runtime_file_close((int)fd);
    if (p) *size = got;
    return p;
}

typedef struct { char **v; size_t n, cap; } Names;
static int cmp_name(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }
static void names_add(Names *l, const char *s, size_t n) {
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 32; l->v = realloc(l->v, l->cap * sizeof(char *)); }
    char *c = malloc(n + 1);
    memcpy(c, s, n);
    c[n] = 0;
    l->v[l->n++] = c;
}
static void names_free(Names *l) {
    for (size_t i = 0; i < l->n; ++i) free(l->v[i]);
    free(l->v);
    *l = (Names){0};
}
static int layer_list(const char *guest, Names *out) {
    const int64_t fd = runtime_file_open(guest, 0x20000, 0);
    if (fd < 3) return -1;
    char buf[4096];
    int64_t base = 0;
    for (;;) {
        const int64_t n = runtime_file_getdents((int)fd, buf, sizeof buf, &base);
        if (n < 0) { runtime_file_close((int)fd); return -1; }
        if (n == 0) break;
        for (int64_t at = 0; at < n;) {
            uint16_t reclen;
            memcpy(&reclen, buf + at + 4, 2);
            const size_t namelen = (unsigned char)buf[at + 7];
            const char *name = buf + at + 8;
            if (strcmp(name, ".") && strcmp(name, "..")) names_add(out, name, namelen);
            at += reclen;
        }
    }
    runtime_file_close((int)fd);
    if (out->n) qsort(out->v, out->n, sizeof(char *), cmp_name);
    return 0;
}
static int host_list(const char *path, Names *out) {
    DIR *d = opendir(path);
    if (!d) return -1;
    for (struct dirent *e; (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) names_add(out, e->d_name, strlen(e->d_name));
    closedir(d);
    if (out->n) qsort(out->v, out->n, sizeof(char *), cmp_name);
    return 0;
}

/* ---- multi-threaded random preads across segments ---- */
typedef struct {
    int fd;
    const uint8_t *want;
    size_t size;
    unsigned reads;
    uint64_t seed;
    unsigned bad;
    char what[200];
} RangeJob;
static void *range_job(void *arg) {
    RangeJob *j = arg;
    const size_t cap = 512 * 1024;
    uint8_t *buf = malloc(cap);
    for (unsigned r = 0; r < j->reads && !j->bad; ++r) {
        const size_t len = 1 + (size_t)(rnd(&j->seed) % cap);
        const size_t off = j->size ? (size_t)(rnd(&j->seed) % (j->size + 64)) : 0;
        const size_t expect = off >= j->size ? 0 : (len < j->size - off ? len : j->size - off);
        const int64_t got = runtime_file_pread(j->fd, buf, len, (int64_t)off);
        if (got != (int64_t)expect || (expect && memcmp(buf, j->want + off, expect))) {
            j->bad = 1;
            snprintf(j->what, sizeof j->what, "pread(%zu @%zu) got %lld want %zu", len, off, (long long)got, expect);
        }
    }
    free(buf);
    return NULL;
}
static unsigned check_ranges(const char *guest, const uint8_t *want, size_t size, unsigned reads, unsigned threads, uint64_t seed,
                             char *what, size_t what_cap) {
    const int64_t fd = runtime_file_open(guest, 0, 0);
    if (fd < 3) { snprintf(what, what_cap, "open failed (%lld)", (long long)fd); return 1; }
    RangeJob jobs[8] = {0};
    pthread_t tids[8];
    if (threads > 8) threads = 8;
    for (unsigned t = 0; t < threads; ++t) {
        jobs[t] = (RangeJob){(int)fd, want, size, (reads + threads - 1) / threads, seed + t * 1000003ull, 0, ""};
        pthread_create(&tids[t], NULL, range_job, &jobs[t]);
    }
    unsigned bad = 0;
    for (unsigned t = 0; t < threads; ++t) {
        pthread_join(tids[t], NULL);
        if (jobs[t].bad && !bad) snprintf(what, what_cap, "%s", jobs[t].what);
        bad += jobs[t].bad;
    }
    /* Also test lseek + read */
    if (!bad && size) {
        uint8_t buf[4096];
        for (int k = 0; k < 8 && !bad; ++k) {
            const size_t off = (size_t)(rnd(&seed) % size);
            const size_t len = 1 + (size_t)(rnd(&seed) % sizeof buf);
            const size_t expect = len < size - off ? len : size - off;
            if (runtime_file_lseek((int)fd, (int64_t)off, 0) != (int64_t)off ||
                runtime_file_read((int)fd, buf, len) != (int64_t)expect ||
                memcmp(buf, want + off, expect)) {
                snprintf(what, what_cap, "lseek+read(%zu @%zu) failed", len, off);
                bad = 1;
            }
        }
    }
    runtime_file_close((int)fd);
    return bad;
}

/* B4S, 2026-12-11: as b4s/loader.c's fault handler: a fault with a recovery point set returns there; any other ends the
 * process with the signal (as on the phone). */
static void test_fault(int sig, siginfo_t *info, void *context) {
    (void)info;
    (void)context;
    if (runtime_fault_recover) {
        sigjmp_buf *recover = runtime_fault_recover;
        runtime_fault_recover = NULL;
        sigset_t unblock;
        sigemptyset(&unblock);
        sigaddset(&unblock, sig);
        pthread_sigmask(SIG_UNBLOCK, &unblock, NULL);
        siglongjmp(*recover, 1);
    }
    signal(sig, SIG_DFL);
}
static void test_fault_handler(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = test_fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
}

/* B4S, 2026-12-11 (Lite 1.2.0 on an OPPO CPH2603: FATAL signal 11 in thread sSound::LoadThread, in pkg_read's touch
 * of the guest buffer): reads of `guest` (`size` bytes, `want`) into a buffer right before a page that cannot be
 * written. (1) read() of the whole file asking 64 KiB more than it has, the buffer ending where the file's bytes end
 * (the PS4's kernel writes nothing past the file's end; the old touch of the whole asked size faulted on the page after
 * the buffer); then read() at the end: 0. (2) pread of the last 1000 bytes asking for 50000. (3) A buffer that ends
 * before the file's bytes: the read gives what fits (a host file's kernel copy does the same). (4) No writable byte:
 * EFAULT. Before the fix (1) ends the test with SIGSEGV, exit 139 as on the phone. */
static void check_buffer_end(const char *guest, const uint8_t *want, size_t size) {
    if (size < 3000) return;
    const size_t page = (size_t)sysconf(_SC_PAGESIZE), span = (size + page - 1) / page * page + page;
    uint8_t *map = mmap(NULL, span + page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(map != MAP_FAILED, "%s: mmap", guest);
    if (map == MAP_FAILED) return;
    uint8_t *const guard = map + span;
    CHECK(!mprotect(guard, page, PROT_NONE), "%s: mprotect", guest);
    const int64_t fd = runtime_file_open(guest, 0, 0);
    CHECK(fd >= 3, "%s: open (%lld)", guest, (long long)fd);
    if (fd >= 3) {
        const int h = (int)fd;
        int64_t n = runtime_file_read(h, guard - size, size + 65536);
        CHECK(n == (int64_t)size && !memcmp(guard - size, want, size), "%s: read() of %zu + 65536 bytes into a buffer of "
              "%zu: got %lld", guest, size, size, (long long)n);
        n = runtime_file_read(h, guard - 16, 65536);
        CHECK(n == 0, "%s: read() at the end into a buffer of 16 bytes: got %lld", guest, (long long)n);
        const size_t tail = 1000;
        n = runtime_file_pread(h, guard - tail, 50000, (int64_t)(size - tail));
        CHECK(n == (int64_t)tail && !memcmp(guard - tail, want + size - tail, tail), "%s: pread of 50000 at %zu into a "
              "buffer of %zu: got %lld", guest, size - tail, tail, (long long)n);
        const size_t room = 2500;
        memset(map, 0, span);
        n = runtime_file_pread(h, guard - room, size, 0);
        CHECK(n == (int64_t)room && !memcmp(guard - room, want, room), "%s: pread of %zu into a buffer of %zu: got %lld",
              guest, size, room, (long long)n);
        CHECK(runtime_file_lseek(h, 0, 0) == 0, "%s: lseek", guest);
        n = runtime_file_read(h, guard - room, size);
        CHECK(n == (int64_t)room && !memcmp(guard - room, want, room), "%s: read() of %zu into a buffer of %zu: got %lld",
              guest, size, room, (long long)n);
        n = runtime_file_read(h, map, 100);
        CHECK(n == 100 && !memcmp(map, want + room, 100), "%s: read() after the short one: got %lld", guest,
              (long long)n);
        n = runtime_file_pread(h, guard, 100, 0);
        CHECK(n == -EFAULT, "%s: pread into no writable byte: got %lld", guest, (long long)n);
        runtime_file_close(h);
    }
    munmap(map, span + page);
}

/* ================= synthetic B4SDEDUP + B4SPKIX1 builder ================= */
#define BS 65536u
typedef struct {
    char path[256];
    uint8_t *data;
    size_t size;
    int layer; /* 0 = base, 1 = update */
    int is_dir;
    int parent;
    int64_t first_block;
} SynNode;

typedef struct {
    uint8_t *buf;
    size_t len, cap;
} Blob;
static void blob_put(Blob *b, const void *src, size_t n) {
    if (!n) return;
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->len + n) cap *= 2;
        b->buf = realloc(b->buf, cap);
        b->cap = cap;
    }
    if (src) memcpy(b->buf + b->len, src, n);
    else memset(b->buf + b->len, 0, n);
    b->len += n;
}
static void blob_u32(Blob *b, uint32_t v) { blob_put(b, &v, 4); }
static void blob_u64(Blob *b, uint64_t v) { blob_put(b, &v, 8); }

typedef struct {
    char rel[256];
    uint8_t *data;
    size_t size;
    int virtual_file;
    int update_override;
    uint32_t first_seg, seg_count;
} MadeFile;

typedef struct { uint32_t offset, length; uint64_t where; } SynSeg;

static int find_or_add_dir(SynNode *nodes, int *count, const char *path) {
    for (int i = 0; i < *count; ++i)
        if (nodes[i].is_dir && !strcmp(nodes[i].path, path)) return i;
    int parent = 0;
    const char *slash = strrchr(path, '/');
    if (slash) {
        char pdir[256];
        snprintf(pdir, sizeof pdir, "%.*s", (int)(slash - path), path);
        parent = find_or_add_dir(nodes, count, pdir);
    }
    const int idx = (*count)++;
    memset(&nodes[idx], 0, sizeof nodes[idx]);
    snprintf(nodes[idx].path, sizeof nodes[idx].path, "%s", path);
    nodes[idx].is_dir = 1;
    nodes[idx].parent = parent;
    nodes[idx].layer = 0xFF;
    nodes[idx].first_block = -1;
    return idx;
}

static int add_syn_file(SynNode *nodes, int *count, const char *path, const uint8_t *data, size_t size, int layer) {
    int parent = 0;
    const char *slash = strrchr(path, '/');
    if (slash) {
        char pdir[256];
        snprintf(pdir, sizeof pdir, "%.*s", (int)(slash - path), path);
        parent = find_or_add_dir(nodes, count, pdir);
    }
    /* Update layer replaces existing file at same path */
    for (int i = 1; i < *count; ++i) {
        if (!nodes[i].is_dir && !strcasecmp(nodes[i].path, path)) {
            free(nodes[i].data);
            nodes[i].data = malloc(size ? size : 1);
            if (size) memcpy(nodes[i].data, data, size);
            nodes[i].size = size;
            nodes[i].layer = layer;
            return i;
        }
    }
    const int idx = (*count)++;
    memset(&nodes[idx], 0, sizeof nodes[idx]);
    snprintf(nodes[idx].path, sizeof nodes[idx].path, "%s", path);
    nodes[idx].data = malloc(size ? size : 1);
    if (size) memcpy(nodes[idx].data, data, size);
    nodes[idx].size = size;
    nodes[idx].layer = layer;
    nodes[idx].parent = parent;
    nodes[idx].first_block = -1;
    return idx;
}

/* Writes synthetic unencrypted .pkg files (raw 64 KiB blocks) and a real B4SPKIX1 index readable by pkgfs.c. */
static void write_synthetic_pkg_and_index(const char *dir, SynNode *nodes, int node_count, int layer_count,
                                          char *idx_path, size_t idx_cap, char *sources, size_t src_cap) {
    Blob pkg[2] = {0};
    uint32_t blocks[2] = {0};
    uint64_t *map[2] = {0};
    for (int l = 0; l < layer_count; ++l) {
        /* 1 block header padding so block 0 starts at offset BS */
        for (int i = 0; i < node_count; ++i) {
            if (nodes[i].is_dir || nodes[i].layer != l) continue;
            if (nodes[i].size == 0) {
                nodes[i].first_block = -1;
                continue;
            }
            nodes[i].first_block = blocks[l];
            const uint32_t nb = (uint32_t)((nodes[i].size + BS - 1) / BS);
            blob_put(&pkg[l], nodes[i].data, nodes[i].size);
            const size_t pad = (size_t)nb * BS - nodes[i].size;
            if (pad) blob_put(&pkg[l], NULL, pad);
            blocks[l] += nb;
        }
        if (blocks[l] == 0) {
            blob_put(&pkg[l], NULL, BS);
            blocks[l] = 1;
        }
        map[l] = malloc((blocks[l] + 1) * sizeof(uint64_t));
        for (uint32_t b = 0; b <= blocks[l]; ++b) map[l][b] = (uint64_t)b * BS;
    }

    char pkg_paths[2][1024];
    sources[0] = 0;
    for (int l = 0; l < layer_count; ++l) {
        snprintf(pkg_paths[l], sizeof pkg_paths[l], "%s/layer-%d.pkg", dir, l);
        CHECK(!spit(pkg_paths[l], pkg[l].buf, pkg[l].len), "write %s", pkg_paths[l]);
        snprintf(sources + strlen(sources), src_cap - strlen(sources), "%s%s", l ? "," : "", pkg_paths[l]);
    }

    /* Pick 1 check file per layer */
    uint32_t check_node[2] = {0}, check_crc[2] = {0};
    int checks = 0;
    for (int l = 0; l < layer_count; ++l) {
        for (int i = 1; i < node_count; ++i) {
            if (!nodes[i].is_dir && nodes[i].layer == l && nodes[i].size > 0) {
                check_node[checks] = (uint32_t)i;
                check_crc[checks] = (uint32_t)crc32(crc32(0, Z_NULL, 0), nodes[i].data, (uInt)nodes[i].size);
                ++checks;
                break;
            }
        }
    }

    /* Build string table */
    Blob names = {0};
    uint32_t path_off[128], path_len[128];
    for (int i = 0; i < node_count; ++i) {
        path_off[i] = (uint32_t)names.len;
        path_len[i] = (uint32_t)strlen(nodes[i].path);
        blob_put(&names, nodes[i].path, path_len[i]);
    }

    /* Write B4SPKIX1 */
    Blob idx = {0};
    blob_put(&idx, "B4SPKIX1", 8);
    blob_u32(&idx, 1);
    blob_u32(&idx, (uint32_t)layer_count);
    blob_u32(&idx, (uint32_t)node_count);
    blob_u32(&idx, (uint32_t)checks);
    blob_u64(&idx, names.len);
    for (int l = 0; l < layer_count; ++l) {
        blob_u64(&idx, pkg[l].len);            /* pkg_size */
        blob_u64(&idx, 0);                     /* pfs_off */
        blob_u64(&idx, 0);                     /* pfsc_off */
        blob_u64(&idx, (uint64_t)blocks[l] * BS); /* image_size */
        blob_u32(&idx, BS);                    /* block_size */
        blob_u32(&idx, blocks[l]);             /* blocks */
        blob_u32(&idx, 0);                     /* encrypted = 0 */
        blob_u32(&idx, 0);                     /* reserved */
        blob_put(&idx, NULL, 32);              /* data_key + tweak_key */
        for (uint32_t b = 0; b <= blocks[l]; ++b) blob_u64(&idx, map[l][b]);
    }
    for (int i = 0; i < node_count; ++i) {
        blob_u32(&idx, path_off[i]);
        blob_u32(&idx, path_len[i]);
        blob_u32(&idx, i == 0 ? 0xFFFFFFFFu : (uint32_t)nodes[i].parent);
        uint8_t meta[4] = {(uint8_t)(nodes[i].is_dir ? 2 : 1), (uint8_t)nodes[i].layer, 0, 0};
        blob_put(&idx, meta, 4);
        blob_u64(&idx, nodes[i].is_dir ? 0 : nodes[i].size);
        blob_u64(&idx, (uint64_t)(nodes[i].is_dir ? -1LL : nodes[i].first_block));
        blob_u64(&idx, (uint64_t)-1LL); /* entry_offset */
        blob_u64(&idx, 1733900000ULL);  /* mtime */
    }
    for (int c = 0; c < checks; ++c) {
        blob_u32(&idx, check_node[c]);
        blob_u32(&idx, check_crc[c]);
    }
    blob_put(&idx, names.buf, names.len);

    snprintf(idx_path, idx_cap, "%s/game.idx", dir);
    CHECK(!spit(idx_path, idx.buf, idx.len), "write %s", idx_path);

    free(idx.buf);
    free(names.buf);
    for (int l = 0; l < layer_count; ++l) { free(pkg[l].buf); free(map[l]); }
}

static void build_dedup_blobs(MadeFile *files, size_t count, Blob *index_out, Blob packs_out[2], int damage_kind) {
    /* Sort virtual files case-insensitively */
    MadeFile *vlist[32];
    size_t vn = 0;
    for (size_t i = 0; i < count; ++i) if (files[i].virtual_file) vlist[vn++] = &files[i];
    /* Bubble sort small list */
    for (size_t i = 0; i < vn; ++i)
        for (size_t j = i + 1; j < vn; ++j)
            if (strcasecmp(vlist[i]->rel, vlist[j]->rel) > 0) { MadeFile *t = vlist[i]; vlist[i] = vlist[j]; vlist[j] = t; }

    const uint8_t set_id[16] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                                0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01};
    for (int p = 0; p < 2; ++p) blob_put(&packs_out[p], NULL, 64);

    SynSeg segs[256];
    uint32_t seg_n = 0;
    uint64_t virtual_bytes = 0;
    for (size_t i = 0; i < vn; ++i) {
        MadeFile *f = vlist[i];
        f->first_seg = seg_n;
        f->seg_count = 0;
        /* Cut each file into 3-5 segments alternating across pack 0 and pack 1 */
        size_t pos = 0;
        uint32_t k = 0;
        while (pos < f->size) {
            size_t piece = (k == 0) ? 70000 : (k == 1) ? 131072 : (k == 2) ? 33333 : (f->size - pos);
            if (piece > f->size - pos) piece = f->size - pos;
            const uint32_t pack = (uint32_t)((i + k) % 2);
            const uint64_t poff = packs_out[pack].len;
            blob_put(&packs_out[pack], f->data + pos, piece);
            segs[seg_n++] = (SynSeg){(uint32_t)pos, (uint32_t)piece, poff | ((uint64_t)pack << 48)};
            ++f->seg_count;
            pos += piece;
            ++k;
        }
        virtual_bytes += f->size;
    }

    uint64_t stored_bytes = 0;
    for (uint32_t p = 0; p < 2; ++p) {
        const uint64_t data_len = packs_out[p].len - 64;
        stored_bytes += data_len;
        memcpy(packs_out[p].buf, "B4SDPACK", 8);
        put32(packs_out[p].buf + 8, 1);
        put32(packs_out[p].buf + 12, p);
        memcpy(packs_out[p].buf + 16, set_id, 16);
        put64(packs_out[p].buf + 32, data_len);
    }

    /* Build index.b4sd */
    Blob names = {0};
    uint32_t noff[32], nlen[32];
    for (size_t i = 0; i < vn; ++i) {
        noff[i] = (uint32_t)names.len;
        nlen[i] = (uint32_t)strlen(vlist[i]->rel);
        blob_put(&names, vlist[i]->rel, nlen[i]);
    }
    const size_t packs_at = 96;
    const size_t files_at = align8(packs_at + 16);
    const size_t segs_at = align8(files_at + 24 * vn);
    const size_t sha_at = align8(segs_at + 16 * seg_n);
    const size_t names_at = sha_at + 32 * vn;
    const size_t total = names_at + names.len;
    blob_put(index_out, NULL, total);
    uint8_t *b = index_out->buf;
    memcpy(b, "B4SDEDUP", 8);
    put32(b + 8, 1);
    put32(b + 12, 96);
    put32(b + 16, (uint32_t)vn);
    put32(b + 20, 2);
    put32(b + 24, seg_n);
    put32(b + 28, (uint32_t)names.len);
    memcpy(b + 32, set_id, 16);
    put64(b + 48, virtual_bytes);
    put64(b + 56, stored_bytes);
    put64(b + packs_at, packs_out[0].len);
    put64(b + packs_at + 8, packs_out[1].len);
    for (size_t i = 0; i < vn; ++i) {
        uint8_t *q = b + files_at + 24 * i;
        put32(q + 0, noff[i]);
        put32(q + 4, nlen[i]);
        put64(q + 8, vlist[i]->size);
        put32(q + 16, vlist[i]->first_seg);
        put32(q + 20, vlist[i]->seg_count);
        sha256_bytes(vlist[i]->data, vlist[i]->size, b + sha_at + 32 * i);
    }
    memcpy(b + segs_at, segs, 16 * seg_n);
    memcpy(b + names_at, names.buf, names.len);
    const uint32_t crc = (uint32_t)crc32(crc32(0L, Z_NULL, 0), b, (uInt)total);
    put32(b + 64, crc);
    free(names.buf);

    /* Optional corruption for selftest-damage */
    if (damage_kind == 1) index_out->buf[120] ^= 0x55;          /* crc */
    else if (damage_kind == 2) index_out->len -= 11;            /* trunc-index */
    else if (damage_kind == 3) packs_out[0].len -= 1;           /* short-pack */
    else if (damage_kind == 4) packs_out[0].buf[20] ^= 0x80;    /* wrong-setid */
}

static int run_selftest(const char *work, int damage_kind) {
    mkdirs(work);
    char small_dir[1024], user_dir[1024];
    snprintf(small_dir, sizeof small_dir, "%s/small", work);
    snprintf(user_dir, sizeof user_dir, "%s/user", work);
    mkdirs(small_dir);
    mkdirs(user_dir);

    const char *env_dedup = getenv("B4S_DEDUP");
    const int off = env_dedup && (!strcmp(env_dedup, "off") || !strcmp(env_dedup, "0"));
    const char *mods = getenv("BB_MODS_DIR");

    /* Generate synthetic files */
    uint64_t seed = 0x51A7F00D12345678ULL;
    MadeFile made[] = {
        {"nativePS4/rom/st/a.arc", NULL, 260000, 1, 1, 0, 0},        /* virtual in base, overridden by update.pkg! */
        {"nativePS4/rom/st/B_Mixed.arc", NULL, 310000, 1, 0, 0, 0},  /* virtual only */
        {"nativePS4/rom/only/c.arc", NULL, 195000, 1, 0, 0, 0},      /* virtual in its own folder */
        {"nativePS4/sound/x.sspr", NULL, 140000, 1, 0, 0, 0},        /* virtual */
        {"nativePS4/sound/y.sspr", NULL, 85000, 1, 0, 0, 0},         /* virtual */
        {"nativePS4/sound/empty.sspr", NULL, 0, 0, 0, 0, 0},         /* plain empty */
        {"nativePS4/rom/solo.arc", NULL, 150000, 0, 1, 0, 0},        /* plain in base, overridden by update.pkg */
        {"nativePS4/sa/PS4/shader.arc", NULL, 90000, 0, 0, 0, 0},    /* plain shader */
    };
    const size_t made_n = sizeof(made) / sizeof(made[0]);
    for (size_t i = 0; i < made_n; ++i) {
        made[i].data = malloc(made[i].size ? made[i].size : 1);
        for (size_t k = 0; k < made[i].size; ++k) made[i].data[k] = (uint8_t)(rnd(&seed) >> 56);
    }
    /* Distinct override payloads for layer 1 (update.pkg) */
    const size_t upd_a_size = 275000, upd_solo_size = 160000;
    uint8_t *upd_a = malloc(upd_a_size), *upd_solo = malloc(upd_solo_size);
    for (size_t k = 0; k < upd_a_size; ++k) upd_a[k] = (uint8_t)(rnd(&seed) >> 56);
    for (size_t k = 0; k < upd_solo_size; ++k) upd_solo[k] = (uint8_t)(rnd(&seed) >> 56);

    Blob ded_idx = {0}, packs[2] = {0};
    build_dedup_blobs(made, made_n, &ded_idx, packs, damage_kind);

    /* Build synthetic 2-layer PFS node tree */
    SynNode nodes[128];
    int node_count = 1;
    memset(&nodes[0], 0, sizeof nodes[0]);
    nodes[0].is_dir = 1;
    nodes[0].parent = -1;
    nodes[0].layer = 0xFF;
    nodes[0].first_block = -1;

    /* Layer 0 (base): plain files + empty dirs for virtual files + b4s-dedup files */
    find_or_add_dir(nodes, &node_count, "nativePS4/rom/st");
    find_or_add_dir(nodes, &node_count, "nativePS4/rom/only");
    find_or_add_dir(nodes, &node_count, "nativePS4/sound");
    find_or_add_dir(nodes, &node_count, "nativePS4/movie");
    for (size_t i = 0; i < made_n; ++i) {
        if (!made[i].virtual_file) add_syn_file(nodes, &node_count, made[i].rel, made[i].data, made[i].size, 0);
    }
    add_syn_file(nodes, &node_count, "b4s-dedup/index.b4sd", ded_idx.buf, ded_idx.len, 0);
    if (damage_kind != 5) /* 5 = missing-pack */
        add_syn_file(nodes, &node_count, "b4s-dedup/pack-000.b4sp", packs[0].buf, packs[0].len, 0);
    add_syn_file(nodes, &node_count, "b4s-dedup/pack-001.b4sp", packs[1].buf, packs[1].len, 0);

    /* Layer 1 (update): overrides nativePS4/rom/st/a.arc (which is also in dedup!) and nativePS4/rom/solo.arc */
    add_syn_file(nodes, &node_count, "nativePS4/rom/st/a.arc", upd_a, upd_a_size, 1);
    add_syn_file(nodes, &node_count, "nativePS4/rom/solo.arc", upd_solo, upd_solo_size, 1);

    /* Optional BB_MODS_DIR overriding a virtual file (B_Mixed.arc) and a plain/update file (solo.arc) */
    const uint8_t mod_b_data[] = "MOD OVERLAY OVER VIRTUAL DEDUP FILE IN PKG!";
    const uint8_t mod_solo_data[] = "MOD OVERLAY OVER UPDATE PKG FILE!";
    if (mods && *mods) {
        char mpath[1024];
        snprintf(mpath, sizeof mpath, "%s/nativePS4/rom/st", mods);
        mkdirs(mpath);
        snprintf(mpath, sizeof mpath, "%s/nativePS4/rom/st/B_Mixed.arc", mods);
        CHECK(!spit(mpath, mod_b_data, sizeof mod_b_data), "write mod B_Mixed");
        snprintf(mpath, sizeof mpath, "%s/nativePS4/rom/solo.arc", mods);
        CHECK(!spit(mpath, mod_solo_data, sizeof mod_solo_data), "write mod solo");
    }

    char idx_path[1024], sources[2200];
    write_synthetic_pkg_and_index(work, nodes, node_count, 2, idx_path, sizeof idx_path, sources, sizeof sources);

    /* Exact loader.c startup sequence */
    runtime_file_configure(small_dir, user_dir);
    CHECK(!b4s_dedup_active(), "small_dir must not activate folder dedup");
    CHECK(b4s_pkgfs_init(idx_path, sources) == 0, "b4s_pkgfs_init failed");
    CHECK(b4s_pkgfs_active(), "pkgfs not active");

    const int dd_rc = b4s_dedup_init_pkgfs();
    if (damage_kind > 0) {
        CHECK(dd_rc == -1, "damage kind %d: expected -1, got %d", damage_kind, dd_rc);
        CHECK(!b4s_dedup_active(), "damage kind %d: dedup should be inactive", damage_kind);
        CHECK(runtime_file_open("/app0/nativePS4/rom/only/c.arc", 0, 0) == -ENOENT, "damage kind %d: virtual file opened", damage_kind);
        /* Plain/update files in pkgfs still work */
        const int64_t fd = runtime_file_open("/app0/nativePS4/rom/solo.arc", 0, 0);
        CHECK(fd >= 3, "damage kind %d: plain pkgfs file failed to open", damage_kind);
        if (fd >= 3) runtime_file_close((int)fd);
        goto cleanup;
    }

    if (off) {
        CHECK(dd_rc == 0 && !b4s_dedup_active(), "B4S_DEDUP=off must keep dedup inactive");
    } else {
        CHECK(dd_rc == 1 && b4s_dedup_active(), "b4s_dedup_init_pkgfs failed (rc=%d)", dd_rc);
    }

    /* Verify every file through runtime_file */
    for (size_t i = 0; i < made_n; ++i) {
        char guest[512];
        snprintf(guest, sizeof guest, "/app0/%s", made[i].rel);
        const int is_mod_b = mods && *mods && !strcmp(made[i].rel, "nativePS4/rom/st/B_Mixed.arc");
        const int is_mod_solo = mods && *mods && !strcmp(made[i].rel, "nativePS4/rom/solo.arc");
        const uint8_t *want = made[i].data;
        size_t want_size = made[i].size;
        if (is_mod_b) { want = mod_b_data; want_size = sizeof mod_b_data; }
        else if (is_mod_solo) { want = mod_solo_data; want_size = sizeof mod_solo_data; }
        else if (!strcmp(made[i].rel, "nativePS4/rom/st/a.arc")) { want = upd_a; want_size = upd_a_size; }
        else if (!strcmp(made[i].rel, "nativePS4/rom/solo.arc")) { want = upd_solo; want_size = upd_solo_size; }

        const int served_by_dedup = made[i].virtual_file && !made[i].update_override && !is_mod_b;
        if (off && served_by_dedup) {
            CHECK(runtime_file_open(guest, 0, 0) == -ENOENT, "off: %s opened", made[i].rel);
            continue;
        }
        size_t lsize = 0;
        uint64_t rseed = 500 + i;
        uint8_t *got = layer_slurp(guest, &lsize, &rseed);
        CHECK(got != NULL && lsize == want_size && (!want_size || !memcmp(got, want, want_size)),
              "%s: full read mismatch (got %zu, want %zu)", made[i].rel, lsize, want_size);
        free(got);
        check_buffer_end(guest, want, want_size);

        GuestStat st;
        memset(&st, 0xff, sizeof st);
        CHECK(runtime_file_stat(guest, &st) == 0 && st.size == (int64_t)want_size && (st.mode & 0170000) == 0100000,
              "%s: stat mismatch (size %lld want %zu)", made[i].rel, (long long)st.size, want_size);

        if (served_by_dedup) {
            CHECK(!(st.mode & 0222), "%s: virtual file writable", made[i].rel);
            CHECK(runtime_file_open(guest, 1, 0) == -EROFS && runtime_file_open(guest, 2, 0) == -EROFS, "%s: write open", made[i].rel);
            CHECK(runtime_file_open(guest, 0x20000, 0) == -ENOTDIR, "%s: O_DIRECTORY", made[i].rel);
            CHECK(guest_access(guest, 4) == 0 && guest_access(guest, 2) == -EROFS, "%s: access", made[i].rel);
            char what[200] = "";
            CHECK(check_ranges(guest, want, want_size, 64, 4, 17 + i, what, sizeof what) == 0, "%s: ranges: %s", made[i].rel, what);
        }
    }

    /* Case-insensitive, messy, relative, and /hostapp path spellings */
    if (!off) {
        const char *spellings[] = {"/app0/NATIVEPS4/ROM/ST/B_MIXED.ARC", "/app0//nativePS4/./rom/only//c.arc",
                                   "nativePS4/sound/X.SSPR", "/hostapp/nativePS4/sound/y.sspr", NULL};
        for (int i = 0; spellings[i]; ++i) {
            const int64_t fd = runtime_file_open(spellings[i], 0, 0);
            CHECK(fd >= 3, "spelling %s failed (%lld)", spellings[i], (long long)fd);
            if (fd >= 3) runtime_file_close((int)fd);
        }
    }

    /* Missing movie stand-in works in pkg mode */
    {
        GuestStat mst;
        CHECK(runtime_file_stat("/app0/nativePS4/movie/evm001_50.mp4", &mst) == 0 && mst.size > 0,
              "missing movie stat failed in pkg mode");
        const int64_t mfd = runtime_file_open("/app0/nativePS4/movie/evm001_50.mp4", 0, 0);
        CHECK(mfd >= 3, "missing movie open failed in pkg mode");
        if (mfd >= 3) runtime_file_close((int)mfd);
    }

    /* Directory listings: union of pkgfs + dedupfs, and a.arc (in both update.pkg & dedup) appears ONCE! */
    struct { const char *guest, *expect; } lists[] = {
        {"/app0/nativePS4/rom/st", "B_Mixed.arc a.arc"},
        {"/app0/nativePS4/rom/only", "c.arc"},
        {"/app0/nativePS4/sound", "empty.sspr x.sspr y.sspr"},
        {"/app0/nativePS4/rom", "only solo.arc st"},
        {NULL, NULL}
    };
    for (int i = 0; lists[i].guest; ++i) {
        Names got = {0};
        CHECK(!layer_list(lists[i].guest, &got), "list %s", lists[i].guest);
        char joined[512] = "";
        for (size_t k = 0; k < got.n; ++k)
            snprintf(joined + strlen(joined), sizeof joined - strlen(joined), "%s%s", k ? " " : "", got.v[k]);
        const char *expect = lists[i].expect;
        if (off && i == 0) expect = "a.arc"; /* a.arc is in update.pkg layer */
        if (off && i == 1) expect = "";
        if (off && i == 2) expect = "empty.sspr";
        CHECK(!strcmp(joined, expect), "list %s: got \"%s\", want \"%s\"", lists[i].guest, joined, expect);
        names_free(&got);
    }

    runtime_file_report();

cleanup:
    b4s_dedup_shutdown();
    free(ded_idx.buf);
    free(packs[0].buf);
    free(packs[1].buf);
    free(upd_a);
    free(upd_solo);
    for (size_t i = 0; i < made_n; ++i) free(made[i].data);
    for (int i = 0; i < node_count; ++i) free(nodes[i].data);
    return failures;
}

/* ================= verify-pkg: real .pkg + game.idx against original dump ================= */
typedef struct { char **v; size_t n, cap; } List;
static void walk_dir(const char *root, const char *rel, List *files, List *dirs) {
    char path[2048];
    snprintf(path, sizeof path, "%s%s%s", root, *rel ? "/" : "", rel);
    DIR *d = opendir(path);
    if (!d) return;
    Names names = {0};
    for (struct dirent *e; (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) names_add(&names, e->d_name, strlen(e->d_name));
    closedir(d);
    if (names.n) qsort(names.v, names.n, sizeof(char *), cmp_name);
    for (size_t i = 0; i < names.n; ++i) {
        char child[2048], full[4096];
        snprintf(child, sizeof child, "%s%s%s", rel, *rel ? "/" : "", names.v[i]);
        snprintf(full, sizeof full, "%s/%s", root, child);
        struct stat st;
        if (stat(full, &st)) continue;
        List *to = S_ISDIR(st.st_mode) ? dirs : files;
        if (to->n == to->cap) { to->cap = to->cap ? to->cap * 2 : 1024; to->v = realloc(to->v, to->cap * sizeof(char *)); }
        to->v[to->n++] = strdup(child);
        if (S_ISDIR(st.st_mode)) walk_dir(root, child, files, dirs);
    }
    names_free(&names);
}

static int verify_pkg(const char *idx_path, const char *sources, const char *orig, unsigned reads, unsigned threads,
                      unsigned step) {
    char small_dir[512], user_dir[512];
    snprintf(small_dir, sizeof small_dir, "/tmp/pkg_dedup_small.%d", (int)getpid());
    snprintf(user_dir, sizeof user_dir, "/tmp/pkg_dedup_user.%d", (int)getpid());
    mkdirs(small_dir);
    mkdirs(user_dir);

    runtime_file_configure(small_dir, user_dir);
    if (b4s_pkgfs_init(idx_path, sources) != 0) { printf("FAIL: b4s_pkgfs_init failed\n"); return 1; }
    if (b4s_dedup_init_pkgfs() != 1 || !b4s_dedup_active()) { printf("FAIL: b4s_dedup_init_pkgfs failed\n"); return 1; }

    List files = {0}, dirs = {0};
    const double t0 = now_s();
    walk_dir(orig, "", &files, &dirs);
    printf("verify-pkg: %zu files, %zu folders in %s; dedup index: %zu files; step=%u\n",
           files.n, dirs.n, orig, b4s_dedup_count(), step);
    size_t checked = 0, virtual_n = 0, pkg_plain_n = 0, left_out = 0, mismatches = 0;
    uint64_t bytes = 0, vbytes = 0, preads = 0;

    for (size_t i = 0; i < files.n; ++i) {
        if (step > 1 && (i % step) != 0) continue;
        const char *rel = files.v[i];
        char guest[2100], full[4200];
        snprintf(guest, sizeof guest, "/app0/%s", rel);
        snprintf(full, sizeof full, "%s/%s", orig, rel);

        const B4sPkgNode *pk = b4s_pkgfs_lookup(rel);
        const B4sDedupFile *dd = b4s_dedup_lookup(rel);
        if (!pk && !dd) {
            CHECK(runtime_file_is_movie(guest), "%s: missing from .pkg and dedup index, and not a movie", rel);
            ++left_out;
            continue;
        }
        size_t osize = 0;
        uint8_t *want = slurp(full, &osize);
        if (!want) { CHECK(0, "%s: original unreadable", rel); continue; }
        uint8_t a[32], b[32];
        sha256_bytes(want, osize, a);

        size_t lsize = 0;
        uint64_t rseed = 1000 + i;
        uint8_t *got = layer_slurp(guest, &lsize, dd ? &rseed : NULL);
        int bad = !got || lsize != osize;
        if (!bad) {
            sha256_bytes(got, lsize, b);
            bad = memcmp(a, b, 32) != 0;
        }
        if (dd && !pk) {
            CHECK(!memcmp(a, b4s_dedup_sha256(dd), 32), "%s: index SHA-256 differs", rel);
            GuestStat gs;
            CHECK(runtime_file_stat(guest, &gs) == 0 && gs.size == (int64_t)osize, "%s: stat size", rel);
        }
        free(got);
        if (!bad) check_buffer_end(guest, want, osize); /* B4S, 2026-12-11: reads past its end into a buffer that ends */
        if (!bad && dd && !pk && reads) {
            char what[200] = "";
            const unsigned r = check_ranges(guest, want, osize, reads, threads, 7 + i, what, sizeof what);
            preads += reads;
            if (r) { CHECK(0, "%s: range reads differ: %s", rel, what); bad = 1; }
        }
        free(want);
        if (bad) { ++mismatches; CHECK(0, "%s: differs from original", rel); }
        ++checked;
        bytes += osize;
        if (dd && !pk) { ++virtual_n; vbytes += osize; } else ++pkg_plain_n;
        if (checked % 500 == 0)
            printf("  %zu files, %.2f GB, %.0f s\n", checked, bytes / 1e9, now_s() - t0), fflush(stdout);
    }

    /* Check all directory listings and verify zero duplicate entries */
    size_t lists = 0, list_bad = 0;
    for (size_t i = 0; i <= dirs.n; ++i) {
        const char *rel = i < dirs.n ? dirs.v[i] : "";
        char guest[2100], full[4200];
        snprintf(guest, sizeof guest, "/app0%s%s", *rel ? "/" : "", rel);
        snprintf(full, sizeof full, "%s%s%s", orig, *rel ? "/" : "", rel);
        Names want = {0}, got = {0};
        host_list(full, &want);
        if (layer_list(guest, &got) != 0) {
            printf("  listing %s failed to open\n", guest);
            ++list_bad;
            names_free(&want);
            continue;
        }
        int bad = 0;
        for (size_t k = 1; k < got.n; ++k) {
            if (!strcasecmp(got.v[k - 1], got.v[k])) {
                printf("  listing %s has duplicate entry %s\n", guest, got.v[k]);
                bad = 1;
            }
        }
        size_t a = 0, b = 0;
        while (a < want.n || b < got.n) {
            const int c = a == want.n ? 1 : b == got.n ? -1 : strcmp(want.v[a], got.v[b]);
            if (c == 0) { ++a; ++b; continue; }
            if (c < 0) {
                char g2[2300];
                snprintf(g2, sizeof g2, "%s/%s", guest, want.v[a]);
                if (!runtime_file_is_movie(g2) && strcmp(want.v[a], "param.base.sfo")) {
                    bad = 1;
                    printf("  listing %s lacks %s\n", guest, want.v[a]);
                }
                ++a;
            } else {
                const int ok_extra = (!*rel && (!strcmp(got.v[b], "b4s-dedup") || !strcmp(got.v[b], "b4s-lite.json"))) ||
                                     (!strcmp(rel, "sce_sys") && (!strcmp(got.v[b], "param.base.sfo") || !strcmp(got.v[b], "changeinfo")));
                if (!ok_extra) {
                    bad = 1;
                    printf("  listing %s has extra %s\n", guest, got.v[b]);
                }
                ++b;
            }
        }
        ++lists;
        list_bad += bad;
        names_free(&want);
        names_free(&got);
    }
    CHECK(!list_bad, "%zu folder listings differ", list_bad);
    runtime_file_report();
    printf("verify-pkg: %zu files checked (%zu via dedup-in-pkg, %.2f GB; %zu plain pkgfs), %.2f GB; %zu movies skipped; "
           "%zu mismatches; %llu random preads; %zu listings (%zu bad) in %.1f s\n",
           checked, virtual_n, vbytes / 1e9, pkg_plain_n, bytes / 1e9, left_out, mismatches, (unsigned long long)preads,
           lists, list_bad, now_s() - t0);

    for (size_t i = 0; i < files.n; ++i) free(files.v[i]);
    for (size_t i = 0; i < dirs.n; ++i) free(dirs.v[i]);
    free(files.v);
    free(dirs.v);
    return failures || mismatches;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc >= 3 && !strcmp(argv[1], "selftest")) {
        test_fault_handler();
        const int r = run_selftest(argv[2], 0);
        printf("pkg-selftest: %s (%d failures)\n", r ? "FAILED" : "passed", r);
        return r ? 1 : 0;
    }
    if (argc >= 4 && !strcmp(argv[1], "selftest-damage")) {
        int kind = 0;
        if (!strcmp(argv[3], "crc")) kind = 1;
        else if (!strcmp(argv[3], "trunc-index")) kind = 2;
        else if (!strcmp(argv[3], "short-pack")) kind = 3;
        else if (!strcmp(argv[3], "wrong-setid")) kind = 4;
        else if (!strcmp(argv[3], "missing-pack")) kind = 5;
        else { fprintf(stderr, "unknown damage kind: %s\n", argv[3]); return 2; }
        const int r = run_selftest(argv[2], kind);
        printf("pkg-selftest-damage (%s): %s (%d failures)\n", argv[3], r ? "FAILED" : "passed", r);
        return r ? 1 : 0;
    }
    if (argc >= 5 && !strcmp(argv[1], "verify-pkg")) {
        test_fault_handler();
        const unsigned reads = argc > 5 ? (unsigned)atoi(argv[5]) : 16;
        const unsigned threads = argc > 6 ? (unsigned)atoi(argv[6]) : 4;
        const unsigned step = argc > 7 ? (unsigned)atoi(argv[7]) : 1;
        const int r = verify_pkg(argv[2], argv[3], argv[4], reads, threads, step ? step : 1);
        printf("verify-pkg: %s (%d failed checks)\n", r ? "FAILED" : "passed", failures);
        return r ? 1 : 0;
    }
    fprintf(stderr, "usage: %s selftest <work dir> | selftest-damage <work dir> <kind> | "
                    "verify-pkg <game.idx> <pkg1[,pkg2]> <original folder> [reads] [threads] [step]\n", argv[0]);
    return 2;
}
