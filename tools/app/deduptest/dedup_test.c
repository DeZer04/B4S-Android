/* B4S-Android (GPL-2.0-or-later): tests of the deduplicated game folder (runtime/b4s/dedupfs.c, B4S_DEDUP) read
 * through runtime/pcport/runtime_file.c on a Linux PC, with the runtime helpers that file calls as stubs.
 * docs/research/lite-edition-2026-12-09.md C8.
 *
 *   dedup_test selftest <empty work dir>
 *       A made-up game folder (random bytes in ARC-shaped files, no game data) deduplicated by this file's own
 *       writer (a second implementation of the format in dedupfs.h), then read back every way the game reads
 *       files: open, fstat, stat, access, read, pread, lseek, folder listings, paths in other case, '//' and './',
 *       relative and /hostapp paths, several threads on one descriptor; and refused: writes, O_DIRECTORY, a damaged
 *       index, a short pack, a pack of another index. The environment picks the case (tools/app/deduptest/run.sh):
 *       B4S_DEDUP unset/auto, =shared, =off; BB_MODS_DIR (a mod file replaces a file of the index).
 *   dedup_test verify <deduplicated folder> <original folder> [random reads per file] [threads]
 *       Every file of the original folder read through the layer from the deduplicated one: same size, same
 *       SHA-256, random pread ranges (also across segment ends, from several threads on one descriptor) equal to
 *       the original's bytes, read()+lseek equal; every folder's listing equal (movies the reduce tool left out
 *       and the tool's own files excepted); every file of the index is a file of the original.
 *   dedup_test bench <deduplicated folder> <original folder> <files> [seconds per case]
 *       Whole-file reads in 1 MiB steps, first with the files' page cache dropped (posix_fadvise, no root needed),
 *       then warm; open+fstat+close, open+pread+close; random preads (4 KiB, 64 KiB, 1 MiB; 1 and 4 threads on
 *       shared descriptors), all through the layer: the files of the index from the deduplicated folder, then the
 *       same files from the original folder (plain files, the same layer). Warm numbers are the layer's own cost.
 *   dedup_test list <deduplicated folder> <files>
 *       The paths bench reads (to copy those originals next to a copy of b4s-dedup/ on a faster disk). */
#include "runtime_file.c"
#include "dedupfs.c" /* its index tables, for reads across segment ends */

#include <openssl/evp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/time.h>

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

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static void sha256(const void *data, size_t n, uint8_t out[32]) {
    unsigned len = 32;
    EVP_Digest(data, n, out, &len, EVP_sha256(), NULL);
}
static uint64_t rnd(uint64_t *s) {
    uint64_t x = *s;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    *s = x;
    return x * 0x2545F4914F6CDD1Dull;
}

/* ---- plain files ---- */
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
    const int ok = write(h, data, n) == (ssize_t)n;
    close(h);
    return ok ? 0 : -1;
}
static void mkdirs(const char *path) {
    char p[2048];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; ++s)
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}

/* ---- the whole of one file through the layer (read() in varying steps) ---- */
static uint8_t *layer_slurp(const char *guest, size_t *size, uint64_t *seed) {
    const int64_t fd = runtime_file_open(guest, 0, 0);
    if (fd < 3) return NULL;
    GuestStat st;
    if (runtime_file_fstat((int)fd, &st)) { runtime_file_close((int)fd); return NULL; }
    uint8_t *p = malloc(st.size ? (size_t)st.size + 1 : 1);
    size_t got = 0;
    for (;;) {
        uint64_t step = seed ? 1 + rnd(seed) % (3u << 20) : 1u << 20;
        const int64_t n = runtime_file_read((int)fd, p + got, st.size - got + 1 > step ? step : st.size - got + 1);
        if (n < 0) { free(p); p = NULL; break; }
        if (n == 0) break;
        got += (size_t)n;
        if (got > (size_t)st.size) { free(p); p = NULL; break; }
    }
    runtime_file_close((int)fd);
    if (p) *size = got;
    return p;
}

/* Random pread ranges of one open descriptor against the original bytes, from one thread. */
typedef struct {
    int fd;
    const uint8_t *want;
    size_t size;
    const B4sDedupFile *node;
    unsigned reads;
    uint64_t seed;
    unsigned bad;
    char what[160];
} PreadJob;
static void *pread_job(void *arg) {
    PreadJob *j = arg;
    uint8_t *buf = malloc((4u << 20) + 64);
    for (unsigned i = 0; i < j->reads && buf; ++i) {
        uint64_t off, len;
        const uint64_t r = rnd(&j->seed);
        if (j->node && j->node->segment_count > 1 && (r & 3) == 0) {
            /* across a segment end */
            const Segment *s = g.segments + j->node->first_segment + 1 + rnd(&j->seed) % (j->node->segment_count - 1);
            const uint64_t back = rnd(&j->seed) % 4096;
            off = s->offset > back ? s->offset - back : 0;
            len = 1 + rnd(&j->seed) % 8192;
        } else {
            off = j->size ? rnd(&j->seed) % (j->size + 16) : rnd(&j->seed) % 16; /* sometimes past the end */
            const unsigned kind = (unsigned)(rnd(&j->seed) % 8);
            len = kind < 3 ? 1 + rnd(&j->seed) % 4096 : kind < 6 ? 1 + rnd(&j->seed) % (256u << 10) : 1 + rnd(&j->seed) % (4u << 20);
        }
        memset(buf, 0xA5, (size_t)len);
        const int64_t n = runtime_file_pread(j->fd, buf, len, (int64_t)off);
        const uint64_t expect = off >= j->size ? 0 : (j->size - off < len ? j->size - off : len);
        if (n != (int64_t)expect || (expect && memcmp(buf, j->want + off, (size_t)expect))) {
            if (!j->bad++)
                snprintf(j->what, sizeof j->what, "pread(%llu @%llu) -> %lld, expected %llu%s",
                         (unsigned long long)len, (unsigned long long)off, (long long)n, (unsigned long long)expect,
                         n == (int64_t)expect ? " (bytes differ)" : "");
        }
    }
    free(buf);
    return NULL;
}
/* `reads` random preads split over `threads` threads on one descriptor of `guest`; then read()+lseek pieces. */
static unsigned check_ranges(const char *guest, const uint8_t *want, size_t size, unsigned reads, unsigned threads,
                             uint64_t seed, char *what, size_t what_size) {
    const int64_t fd = runtime_file_open(guest, 0, 0);
    if (fd < 3) { snprintf(what, what_size, "open -> %lld", (long long)fd); return 1; }
    const char *rel = game_relative(guest);
    const B4sDedupFile *node = rel ? b4s_dedup_lookup(rel) : NULL;
    PreadJob jobs[16];
    pthread_t tids[16];
    if (threads > 16) threads = 16;
    if (!threads) threads = 1;
    for (unsigned t = 0; t < threads; ++t) {
        jobs[t] = (PreadJob){.fd = (int)fd, .want = want, .size = size, .node = node, .reads = reads / threads + 1,
                             .seed = seed * 31 + t + 1};
        if (threads > 1) pthread_create(&tids[t], NULL, pread_job, &jobs[t]);
        else pread_job(&jobs[t]);
    }
    unsigned bad = 0;
    for (unsigned t = 0; t < threads; ++t) {
        if (threads > 1) pthread_join(tids[t], NULL);
        if (jobs[t].bad && !bad) snprintf(what, what_size, "%s", jobs[t].what);
        bad += jobs[t].bad;
    }
    /* lseek + read */
    uint64_t s = seed ^ 0x5555;
    uint8_t buf[70000];
    for (unsigned i = 0; i < 16 && !bad; ++i) {
        const int64_t off = size ? (int64_t)(rnd(&s) % (size + 8)) : 0;
        const int whence = (int)(rnd(&s) % 3);
        const int64_t arg = whence == 0 ? off : whence == 1 ? off - runtime_file_lseek((int)fd, 0, 1) : off - (int64_t)size;
        const int64_t at = runtime_file_lseek((int)fd, arg, whence);
        const uint64_t len = 1 + rnd(&s) % sizeof buf;
        const int64_t n = at == off ? runtime_file_read((int)fd, buf, len) : -1;
        const uint64_t expect = (uint64_t)off >= size ? 0 : (size - (uint64_t)off < len ? size - (uint64_t)off : len);
        if (n != (int64_t)expect || (expect && memcmp(buf, want + off, (size_t)expect)) ||
            runtime_file_lseek((int)fd, 0, 1) != off + n) {
            snprintf(what, what_size, "lseek(%lld, %d) -> %lld, read(%llu) -> %lld, expected %llu", (long long)arg, whence,
                     (long long)at, (unsigned long long)len, (long long)n, (unsigned long long)expect);
            ++bad;
        }
    }
    runtime_file_close((int)fd);
    return bad;
}

/* ---- folder listings through the layer ---- */
typedef struct { char **v; size_t n, cap; } Names;
static void names_add(Names *s, const char *name, size_t n) {
    if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 64; s->v = realloc(s->v, s->cap * sizeof(char *)); }
    s->v[s->n++] = strndup(name, n);
}
static int cmp_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void names_free(Names *s) { for (size_t i = 0; i < s->n; ++i) free(s->v[i]); free(s->v); memset(s, 0, sizeof *s); }
static int layer_list(const char *guest, Names *out) {
    const int64_t fd = runtime_file_open(guest, 0x20000, 0);
    if (fd < 3) return -1;
    char buf[8192];
    for (;;) {
        int64_t base = 0;
        const int64_t n = runtime_file_getdents((int)fd, buf, sizeof buf, &base);
        if (n <= 0) break;
        for (int64_t at = 0; at < n;) {
            uint16_t reclen;
            memcpy(&reclen, buf + at + 4, 2);
            const char *name = buf + at + 8;
            const size_t len = (unsigned char)buf[at + 7];
            if (!(len == 1 && name[0] == '.') && !(len == 2 && name[0] == '.' && name[1] == '.')) names_add(out, name, len);
            at += reclen;
        }
    }
    runtime_file_close((int)fd);
    if (out->n) qsort(out->v, out->n, sizeof(char *), cmp_name);
    return 0;
}
static void host_list(const char *path, Names *out) {
    DIR *d = opendir(path);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) names_add(out, e->d_name, strlen(e->d_name));
    closedir(d);
    if (out->n) qsort(out->v, out->n, sizeof(char *), cmp_name);
}

/* ================= selftest: a made-up folder and this file's own writer ================= */
typedef struct { char rel[128]; uint8_t *data; size_t size; size_t pieces[64][2]; unsigned npieces; int virt; } Made;
static Made made[16];
static unsigned made_n;

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

/* An ARC v7 file of `n` entries, entry i taken from pool[ids[i]] (so archives share entries). */
static void make_arc(const char *rel, const unsigned *ids, unsigned n, uint8_t *pool[], const size_t pool_size[]) {
    Made *m = &made[made_n++];
    snprintf(m->rel, sizeof m->rel, "%s", rel);
    size_t size = 8 + 80 * n;
    for (unsigned i = 0; i < n; ++i) size += pool_size[ids[i]];
    m->data = calloc(1, size);
    m->size = size;
    memcpy(m->data, "ARC\0\x07\0", 6);
    m->data[6] = (uint8_t)n;
    size_t at = 8 + 80 * n;
    m->pieces[m->npieces][0] = 0;
    m->pieces[m->npieces++][1] = at;
    for (unsigned i = 0; i < n; ++i) {
        uint8_t *e = m->data + 8 + 80 * i;
        snprintf((char *)e, 64, "entry\\%u", ids[i]);
        put32(e + 64, 0x241F5DEBu);
        put32(e + 68, (uint32_t)pool_size[ids[i]]);
        put32(e + 72, (uint32_t)pool_size[ids[i]] * 3 | 0x40000000u);
        put32(e + 76, (uint32_t)at);
        memcpy(m->data + at, pool[ids[i]], pool_size[ids[i]]);
        m->pieces[m->npieces][0] = at;
        m->pieces[m->npieces++][1] = pool_size[ids[i]];
        at += pool_size[ids[i]];
    }
}
static void make_blob(const char *rel, const uint8_t *data, size_t size) {
    Made *m = &made[made_n++];
    snprintf(m->rel, sizeof m->rel, "%s", rel);
    m->data = malloc(size ? size : 1);
    if (size) memcpy(m->data, data, size);
    m->size = size;
    if (size) { m->pieces[0][0] = 0; m->pieces[0][1] = size; m->npieces = 1; }
}
static int cmp_folded_rel(const void *a, const void *b) {
    const Made *x = *(Made *const *)a, *y = *(Made *const *)b;
    return compare_folded(x->rel, strlen(x->rel), y->rel, strlen(y->rel));
}

/* Writes <out>/b4s-dedup for the files in `which` (sorted here), packs of at most `pack_limit` bytes. */
static void write_dedup(const char *out, Made **which, unsigned n, size_t pack_limit, uint8_t set_id[16]) {
    qsort(which, n, sizeof(Made *), cmp_folded_rel);
    char dir[1100], path[1200];
    snprintf(dir, sizeof dir, "%s/b4s-dedup", out);
    mkdirs(dir);
    /* distinct pieces by SHA-256, laid out in index order */
    uint8_t (*keys)[32] = calloc(4096, 32);
    uint32_t *kpack = calloc(4096, 4);
    uint64_t *kat = calloc(4096, 8);
    unsigned nkeys = 0;
    uint8_t *packs[64];
    size_t psize[64];
    unsigned npacks = 0;
    uint8_t files[16][24], segs[1024][16];
    unsigned nsegs = 0;
    char names[4096];
    size_t names_n = 0;
    uint8_t shas[16][32];
    uint64_t total = 0, stored = 0;
    for (unsigned f = 0; f < n; ++f) {
        Made *m = which[f];
        const unsigned first = nsegs;
        int last_pack = -1;
        uint64_t last_end = 0;
        for (unsigned p = 0; p < m->npieces; ++p) {
            uint8_t k[32];
            sha256(m->data + m->pieces[p][0], m->pieces[p][1], k);
            unsigned i = 0;
            while (i < nkeys && memcmp(keys[i], k, 32)) ++i;
            if (i == nkeys) {
                if (!npacks || psize[npacks - 1] + m->pieces[p][1] > pack_limit) {
                    packs[npacks] = malloc(1 << 20);
                    psize[npacks++] = 64;
                }
                memcpy(keys[i], k, 32);
                kpack[i] = npacks - 1;
                kat[i] = psize[npacks - 1];
                memcpy(packs[npacks - 1] + psize[npacks - 1], m->data + m->pieces[p][0], m->pieces[p][1]);
                psize[npacks - 1] += m->pieces[p][1];
                ++nkeys;
            }
            if (last_pack == (int)kpack[i] && last_end == kat[i]) {
                uint32_t len;
                memcpy(&len, segs[nsegs - 1] + 4, 4);
                put32(segs[nsegs - 1] + 4, len + (uint32_t)m->pieces[p][1]);
            } else {
                put32(segs[nsegs], (uint32_t)m->pieces[p][0]);
                put32(segs[nsegs] + 4, (uint32_t)m->pieces[p][1]);
                put64(segs[nsegs] + 8, kat[i] | (uint64_t)kpack[i] << 48);
                ++nsegs;
            }
            last_pack = (int)kpack[i];
            last_end = kat[i] + m->pieces[p][1];
        }
        put32(files[f], (uint32_t)names_n);
        put32(files[f] + 4, (uint32_t)strlen(m->rel));
        put64(files[f] + 8, m->size);
        put32(files[f] + 16, first);
        put32(files[f] + 20, nsegs - first);
        memcpy(names + names_n, m->rel, strlen(m->rel));
        names_n += strlen(m->rel);
        sha256(m->data, m->size, shas[f]);
        total += m->size;
    }
    for (unsigned i = 0; i < 16; ++i) set_id[i] = (uint8_t)(0x40 + i * 7 + npacks);
    for (unsigned p = 0; p < npacks; ++p) {
        uint8_t *h = packs[p];
        memset(h, 0, 64);
        memcpy(h, "B4SDPACK", 8);
        put32(h + 8, 1);
        put32(h + 12, p);
        memcpy(h + 16, set_id, 16);
        put64(h + 32, psize[p] - 64);
        snprintf(path, sizeof path, "%s/pack-%03u.b4sp", dir, p);
        spit(path, h, psize[p]);
        stored += psize[p] - 64;
    }
    uint8_t *ix = calloc(1, 1 << 20);
    memcpy(ix, "B4SDEDUP", 8);
    put32(ix + 8, 1);
    put32(ix + 12, 96);
    put32(ix + 16, n);
    put32(ix + 20, npacks);
    put32(ix + 24, nsegs);
    put32(ix + 28, (uint32_t)names_n);
    memcpy(ix + 32, set_id, 16);
    put64(ix + 48, total);
    put64(ix + 56, stored);
    size_t at = 96;
    for (unsigned p = 0; p < npacks; ++p, at += 8) put64(ix + at, psize[p]);
    at = (at + 7) & ~(size_t)7;
    for (unsigned f = 0; f < n; ++f, at += 24) memcpy(ix + at, files[f], 24);
    at = (at + 7) & ~(size_t)7;
    for (unsigned s = 0; s < nsegs; ++s, at += 16) memcpy(ix + at, segs[s], 16);
    at = (at + 7) & ~(size_t)7;
    for (unsigned f = 0; f < n; ++f, at += 32) memcpy(ix + at, shas[f], 32);
    memcpy(ix + at, names, names_n);
    at += names_n;
    put32(ix + 64, (uint32_t)crc32(crc32(0L, Z_NULL, 0), ix, (uInt)at));
    snprintf(path, sizeof path, "%s/index.b4sd", dir);
    spit(path, ix, at);
    printf("selftest writer: %u files, %u pieces stored once, %u segments, %u packs\n", n, nkeys, nsegs, npacks);
    free(ix);
    for (unsigned p = 0; p < npacks; ++p) free(packs[p]);
    free(keys); free(kpack); free(kat);
}

/* ---- B4S, 2026-12-09: the diagnostics (B4S_DEDUP_LOG, B4S_DEDUP_VERIFY; docs/research/lite-white-screen-2026-12-09.md) ---- */
/* dedupfs.c's own SHA-256 (B4S_DEDUP_VERIFY) against OpenSSL's, whole and in uneven pieces. */
static void check_sha256(void) {
    static const size_t lengths[] = {0, 1, 3, 55, 56, 57, 63, 64, 65, 119, 120, 127, 128, 1000, 4096, 100003};
    uint8_t *data = malloc(100003);
    uint64_t s = 99;
    for (size_t i = 0; i < 100003; ++i) data[i] = (uint8_t)rnd(&s);
    for (size_t i = 0; i < sizeof lengths / sizeof lengths[0]; ++i) {
        uint8_t want[32], got[32];
        sha256(data, lengths[i], want);
        Sha256 h;
        sha256_init(&h);
        for (size_t at = 0; at < lengths[i];) {
            const size_t piece = 1 + (size_t)(rnd(&s) % 200), n = piece < lengths[i] - at ? piece : lengths[i] - at;
            sha256_update(&h, data + at, n);
            at += n;
        }
        sha256_final(&h, got);
        CHECK(!memcmp(want, got, 32), "dedupfs SHA-256 of %zu bytes differs from OpenSSL's", lengths[i]);
    }
    free(data);
}

/* The game's way of reading an archive (docs/research/pkg-fast-read.md: a 16-byte header, the 8 KB table, then pieces of
 * 32-256 KB in order), by pread from one thread per file with several files at once, and by read(); the bytes against
 * the original. With B4S_DEDUP_VERIFY every one of these reads is also read again by dedupfs.c. */
typedef struct { const char *guest; const uint8_t *want; size_t size; uint64_t seed; unsigned bad; } GameRead;
static void *game_read_job(void *arg) {
    GameRead *j = arg;
    uint8_t *buf = malloc((256u << 10) + 1);
    for (int way = 0; way < 2 && buf; ++way) {
        const int64_t fd = runtime_file_open(j->guest, 0, 0);
        if (fd < 3) { ++j->bad; break; }
        uint64_t at = 0;
        for (int step = 0;; ++step) {
            const uint64_t len = step == 0 ? 16 : step == 1 ? 8192 : (32u << 10) + rnd(&j->seed) % (224u << 10);
            if (step == 1) at = 0; /* the table is read again from the start */
            const int64_t n = way ? runtime_file_read((int)fd, buf + 1, len) : runtime_file_pread((int)fd, buf + 1, len, (int64_t)at);
            const uint64_t expect = at >= j->size ? 0 : j->size - at < len ? j->size - at : len;
            if (n != (int64_t)expect || (expect && memcmp(buf + 1, j->want + at, (size_t)expect))) { ++j->bad; break; }
            if (way && step == 0) runtime_file_lseek((int)fd, 0, 0);
            at += (uint64_t)n;
            if (!n) break;
        }
        runtime_file_close((int)fd);
    }
    free(buf);
    return NULL;
}
static void check_game_reads(const char *mods) {
    GameRead jobs[16];
    pthread_t tids[16];
    unsigned n = 0;
    for (unsigned i = 0; i < made_n && n < 16; ++i) {
        if (mods && strstr(made[i].rel, "st/a.arc")) continue; /* the mod's bytes, checked above */
        char *guest = malloc(300);
        snprintf(guest, 300, "/app0/%.127s", made[i].rel);
        jobs[n] = (GameRead){guest, made[i].data, made[i].size, 1000 + i, 0};
        pthread_create(&tids[n], NULL, game_read_job, &jobs[n]);
        ++n;
    }
    for (unsigned i = 0; i < n; ++i) {
        pthread_join(tids[i], NULL);
        CHECK(!jobs[i].bad, "%s: read as the game reads differs", jobs[i].guest);
        free((char *)jobs[i].guest);
    }
}

static void diag_checks(const char *ded, const char *user, const char *mods) {
    const int log = env_on("B4S_DEDUP_LOG"), verify = env_on("B4S_DEDUP_VERIFY");
    printf("selftest: diagnostics%s%s\n", log ? " B4S_DEDUP_LOG" : "", verify ? " B4S_DEDUP_VERIFY" : "");
    CHECK(b4s_dedup_log_on() == log && b4s_dedup_verify_on() == verify, "switches %d %d", b4s_dedup_log_on(),
          b4s_dedup_verify_on());
    check_game_reads(mods);
    /* everything opened above was closed; nothing is under way */
    CHECK(LOAD(n_opened) == LOAD(n_closed), "opened %llu, closed %llu", (unsigned long long)LOAD(n_opened),
          (unsigned long long)LOAD(n_closed));
    for (int i = 0; i < FLIGHT; ++i) CHECK(!flight[i].state, "read slot %d still under way", i);
    CHECK(!LOAD(n_failed), "%llu failed reads", (unsigned long long)LOAD(n_failed));
    if (log) {
        CHECK(LOAD(n_short) > 0, "no short read counted (reads past the end were made)");
        CHECK(n_folders == 5 && n_folders_missing == 0, "folders %llu, missing %llu", (unsigned long long)n_folders,
              (unsigned long long)n_folders_missing);
    }
    if (verify) {
        CHECK(LOAD(n_files_ok) >= 5 - (mods != NULL) && !LOAD(n_files_bad), "files verified %llu, bad %llu",
              (unsigned long long)LOAD(n_files_ok), (unsigned long long)LOAD(n_files_bad));
        CHECK(LOAD(n_checked_reads) > 1000 && !LOAD(n_differ), "reads checked %llu, differing %llu",
              (unsigned long long)LOAD(n_checked_reads), (unsigned long long)LOAD(n_differ));
        /* a served buffer that is not what the file holds is caught, at its first differing byte */
        const B4sDedupFile *f = b4s_dedup_lookup("nativePS4/rom/st/B_Mixed.arc");
        uint8_t *buf = malloc(f->size);
        CHECK(b4s_dedup_read(f, NULL, buf, f->size, 0) == (int64_t)f->size, "B_Mixed.arc whole");
        CHECK(!b4s_dedup_check_read(f, buf + 100, 5000, 100), "an equal buffer differs");
        buf[100 + 4321] ^= 0x40;
        const uint64_t before = LOAD(n_differ);
        CHECK(b4s_dedup_check_read(f, buf + 100, 5000, 100) == 1 && LOAD(n_differ) == before + 1, "a changed byte passes");
        free(buf);
    }
    if (log) {
        /* a protected page in the game's buffer: -EFAULT, counted, nothing left under way */
        const B4sDedupFile *f = b4s_dedup_lookup("nativePS4/rom/only/c.arc");
        uint8_t *pages = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        mprotect(pages + 4096, 4096, PROT_READ);
        const uint64_t before = LOAD(n_efault);
        CHECK(b4s_dedup_read(f, NULL, pages + 100, 3 * 4096 - 200, 0) == -EFAULT && LOAD(n_efault) == before + 1,
              "a read into a protected page");
        for (int i = 0; i < FLIGHT; ++i) CHECK(!flight[i].state, "read slot %d still under way after EFAULT", i);
        munmap(pages, 3 * 4096);
        /* a read() while another read() of the same descriptor is under way (here: marked so) is named */
        const int64_t rfd = runtime_file_open("/app0/nativePS4/rom/only/c.arc", 0, 0);
        uint8_t small[64];
        const uint64_t races = LOAD(n_position_races);
        if (rfd >= 3) files[rfd].dd_busy = 1;
        CHECK(rfd >= 3 && runtime_file_read((int)rfd, small, sizeof small) == (int64_t)sizeof small &&
              LOAD(n_position_races) == races + 1 && files[rfd].dd_busy == 1, "overlapping read() calls");
        if (rfd >= 3) { files[rfd].dd_busy = 0; runtime_file_close((int)rfd); }
        /* a folder of the index that the unpacker left out: its files are still served, a stat of it is named */
        char path[2048];
        snprintf(path, sizeof path, "%s/nativePS4/rom/only", ded);
        CHECK(!rmdir(path), "rmdir %s", path);
        CHECK(b4s_dedup_init(ded) == 1 && n_folders_missing == 1, "missing folders %llu", (unsigned long long)n_folders_missing);
        CHECK(b4s_dedup_is_folder("nativePS4/rom/only") && b4s_dedup_is_folder("/NATIVEPS4//rom/./only/") &&
              !b4s_dedup_is_folder("nativePS4/rom/onl") && !b4s_dedup_is_folder("nativePS4/rom/only/c.arc") &&
              b4s_dedup_is_folder("nativePS4") && !b4s_dedup_is_folder("sce_sys"), "folder lookups");
        GuestStat st;
        const uint64_t misses = LOAD(n_folder_misses);
        CHECK(runtime_file_stat("/app0/nativePS4/rom/only", &st) == -ENOENT && LOAD(n_folder_misses) == misses + 1,
              "stat of a missing folder of the index");
        CHECK(do_access("/app0/nativePS4/rom/only", 4) == -ENOENT && LOAD(n_folder_misses) == misses + 2, "access");
        CHECK(runtime_file_stat("/app0/nativePS4/rom/nothing", &st) == -ENOENT && LOAD(n_folder_misses) == misses + 2,
              "a missing path that is no folder of the index is named");
        size_t got = 0;
        uint8_t *data = layer_slurp("/app0/nativePS4/rom/only/c.arc", &got, NULL);
        CHECK(data && got == made[2].size && !memcmp(data, made[2].data, got), "c.arc without its folder");
        free(data);
        mkdir(path, 0755);
        CHECK(b4s_dedup_init(ded) == 1 && n_folders_missing == 0, "folder back");
    }
    /* a host-path reader asking for a file of the index is named; for a plain file it is not */
    char host[2048];
    const uint64_t host_paths = LOAD(n_host_paths);
    CHECK(!runtime_file_translate("/app0/nativePS4/rom/only/c.arc", host, sizeof host) && LOAD(n_host_paths) == host_paths + 1,
          "host path of a file of the index");
    CHECK(!runtime_file_translate("/app0/nativePS4/rom/solo.arc", host, sizeof host) && LOAD(n_host_paths) == host_paths + 1,
          "host path of a plain file");
    if (verify) {
        /* a damaged pack byte (the data, not the header): the whole-file check at the first open reports the file */
        char pack[1100];
        snprintf(pack, sizeof pack, "%s/b4s-dedup/pack-000.b4sp", ded);
        size_t pn = 0;
        uint8_t *pk = slurp(pack, &pn);
        pk[70] ^= 1; /* the first stored piece: the header of the first file of the index */
        spit(pack, pk, pn);
        CHECK(b4s_dedup_init(ded) == 1, "init with a damaged pack byte");
        const uint64_t bad = LOAD(n_files_bad);
        const int64_t fd = runtime_file_open("/app0/nativePS4/rom/only/c.arc", 0, 0);
        CHECK(fd >= 3 && LOAD(n_files_bad) == bad + 1, "a damaged pack byte passes the whole-file check");
        if (fd >= 3) runtime_file_close((int)fd);
        pk[70] ^= 1;
        spit(pack, pk, pn);
        free(pk);
        CHECK(b4s_dedup_init(ded) == 1, "init after the repair");
    }
    b4s_dedup_summary("selftest");
    (void)user;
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

static int selftest(const char *work) {
    char orig[1024], ded[1024], user[1024], path[2048];
    check_sha256();
    snprintf(orig, sizeof orig, "%s/orig", work);
    snprintf(ded, sizeof ded, "%s/dedup", work);
    snprintf(user, sizeof user, "%s/user", work);
    mkdirs(user);
    /* A pool of entries, some shared between archives. */
    uint8_t *pool[12];
    size_t pool_size[12];
    uint64_t s = 12345;
    for (unsigned i = 0; i < 12; ++i) {
        pool_size[i] = i == 0 ? 1 : i == 1 ? 4096 : 1000 + (size_t)(rnd(&s) % 70000);
        pool[i] = malloc(pool_size[i]);
        for (size_t k = 0; k < pool_size[i]; ++k) pool[i][k] = (uint8_t)rnd(&s);
    }
    const unsigned a[] = {2, 3, 4, 5, 0}, b[] = {3, 6, 4, 1, 7}, c[] = {8, 8, 2, 9}, solo[] = {10, 11};
    make_arc("nativePS4/rom/st/a.arc", a, 5, pool, pool_size);
    make_arc("nativePS4/rom/st/B_Mixed.arc", b, 5, pool, pool_size);
    make_arc("nativePS4/rom/only/c.arc", c, 4, pool, pool_size);
    for (unsigned i = 0; i < made_n; ++i) made[i].virt = 1;
    make_arc("nativePS4/rom/solo.arc", solo, 2, pool, pool_size);
    make_blob("nativePS4/sound/x.sspr", pool[5], pool_size[5]);
    make_blob("nativePS4/sound/y.sspr", pool[5], pool_size[5]);
    made[made_n - 1].virt = made[made_n - 2].virt = 1;
    make_blob("nativePS4/sound/empty.sspr", NULL, 0);
    make_blob("eboot.bin", pool[1], 100);
    make_blob("sce_sys/param.sfo", pool[2], 64);
    /* The original folder, and the deduplicated one: solo.arc, empty.sspr, eboot and param.sfo stay files there. */
    Made *virt[16];
    unsigned nv = 0;
    for (unsigned i = 0; i < made_n; ++i) {
        Made *m = &made[i];
        if (m->virt) virt[nv++] = m;
        for (int pass = 0; pass < 1 + !m->virt; ++pass) {
            snprintf(path, sizeof path, "%s/%.127s", pass ? ded : orig, m->rel);
            char *slash = strrchr(path, '/');
            *slash = 0;
            mkdirs(path);
            *slash = '/';
            spit(path, m->data, m->size);
        }
    }
    snprintf(path, sizeof path, "%s/nativePS4/rom/only", ded);
    mkdirs(path); /* folders stay, also when all their files went into the packs */
    snprintf(path, sizeof path, "%s/nativePS4/rom/st", ded);
    mkdirs(path);
    uint8_t set_id[16];
    write_dedup(ded, virt, nv, 100000, set_id);

    const char *env = getenv("B4S_DEDUP");
    const int off = env && !strcmp(env, "off");
    const char *mods = getenv("BB_MODS_DIR");
    printf("selftest: B4S_DEDUP=%s%s\n", env ? env : "(unset)", mods ? ", BB_MODS_DIR set" : "");
    if (mods) {
        /* a mod file replaces one file of the index */
        snprintf(path, sizeof path, "%s/nativePS4/rom/st", mods);
        mkdirs(path);
        snprintf(path, sizeof path, "%s/nativePS4/rom/st/a.arc", mods);
        spit(path, "MODDED", 6);
    }
    runtime_file_configure(ded, user);
    CHECK(b4s_dedup_active() == !off, "active %d", b4s_dedup_active());

    /* Every file, every way. */
    for (unsigned i = 0; i < made_n; ++i) {
        Made *m = &made[i];
        char guest[300];
        snprintf(guest, sizeof guest, "/app0/%.127s", m->rel);
        const int is_mod = mods && strstr(m->rel, "st/a.arc");
        const int is_virtual = b4s_dedup_lookup(m->rel) != NULL;
        const uint8_t *want = is_mod ? (const uint8_t *)"MODDED" : m->data;
        const size_t want_size = is_mod ? 6 : m->size;
        if (off && m->virt && !is_mod) {
            CHECK(runtime_file_open(guest, 0, 0) == -ENOENT, "off: %s opens", m->rel);
            GuestStat st;
            CHECK(runtime_file_stat(guest, &st) == -ENOENT, "off: %s stats", m->rel);
            continue;
        }
        size_t got = 0;
        uint64_t seed = 77 + i;
        uint8_t *data = layer_slurp(guest, &got, &seed);
        CHECK(data && got == want_size && !memcmp(data, want, want_size), "%s: read through the layer differs", m->rel);
        free(data);
        char what[200] = "";
        CHECK(!check_ranges(guest, want, want_size, 4000, 1, 5 + i, what, sizeof what), "%s: %s", m->rel, what);
        CHECK(!check_ranges(guest, want, want_size, 8000, 8, 9 + i, what, sizeof what), "%s (8 threads): %s", m->rel, what);
        check_buffer_end(guest, want, want_size);
        GuestStat st;
        memset(&st, 0xff, sizeof st);
        CHECK(runtime_file_stat(guest, &st) == 0 && st.size == (int64_t)want_size && (st.mode & 0170000) == 0100000,
              "%s: stat size %lld mode %o", m->rel, (long long)st.size, st.mode);
        if (is_virtual && !is_mod) {
            CHECK(!(st.mode & 0222), "%s: virtual file writable (mode %o)", m->rel, st.mode);
            CHECK(runtime_file_open(guest, 1, 0) == -EROFS && runtime_file_open(guest, 2, 0) == -EROFS, "%s: write open", m->rel);
            CHECK(runtime_file_open(guest, 0x20000, 0) == -ENOTDIR, "%s: O_DIRECTORY", m->rel);
            CHECK(do_access(guest, 4) == 0 && do_access(guest, 2) == -EROFS, "%s: access", m->rel);
            const int64_t fd = runtime_file_open(guest, 0, 0);
            CHECK(fd >= 3 && runtime_file_write((int)fd, "x", 1) == -EBADF, "%s: write", m->rel);
            CHECK(fd >= 3 && runtime_file_pread((int)fd, what, 1, -1) == -EINVAL, "%s: pread at -1", m->rel);
            CHECK(fd >= 3 && runtime_file_lseek((int)fd, -1, 0) == -EINVAL && runtime_file_lseek((int)fd, 0, 3) == -EINVAL,
                  "%s: bad lseek", m->rel);
            CHECK(fd >= 3 && runtime_file_lseek((int)fd, 0, 2) == (int64_t)m->size, "%s: lseek end", m->rel);
            if (fd >= 3) runtime_file_close((int)fd);
            uint8_t sha[32];
            sha256(m->data, m->size, sha);
            CHECK(!memcmp(sha, b4s_dedup_sha256(b4s_dedup_lookup(m->rel)), 32), "%s: recorded SHA-256", m->rel);
        }
    }
    /* Other spellings of a path of the index. */
    const char *spellings[] = {"/app0/NATIVEPS4/ROM/ST/A.ARC", "/app0//nativePS4/./rom/st//b_mixed.arc",
                               "nativePS4/rom/only/c.arc", "/hostapp/nativePS4/sound/X.SSPR", NULL};
    for (int i = 0; spellings[i]; ++i) {
        const int64_t fd = runtime_file_open(spellings[i], 0, 0);
        const int want = !off && !(mods && i == 0);
        CHECK(want ? fd >= 3 : 1, "%s does not open (%lld)", spellings[i], (long long)fd);
        if (fd >= 3) runtime_file_close((int)fd);
    }
    CHECK(runtime_file_open("/app0/nativePS4/rom/st/missing.arc", 0, 0) == -ENOENT, "a missing file opens");
    CHECK(runtime_file_open("/temp0/nativePS4/rom/st/a.arc", 0, 0) < 0, "another mount opens a file of the index");
    /* Listings: the index's files appear in their folders. */
    struct { const char *guest, *expect; } lists[] = {
        {"/app0/nativePS4/rom/st", "B_Mixed.arc a.arc"},
        {"/app0/nativePS4/rom/only", "c.arc"},
        {"/app0/nativePS4/sound", "empty.sspr x.sspr y.sspr"},
        {"/app0/nativePS4/rom", "only solo.arc st"},
        {NULL, NULL}};
    for (int i = 0; lists[i].guest; ++i) {
        Names got = {0};
        CHECK(!layer_list(lists[i].guest, &got), "list %s", lists[i].guest);
        char joined[512] = "";
        for (size_t k = 0; k < got.n; ++k) snprintf(joined + strlen(joined), sizeof joined - strlen(joined), "%s%s", k ? " " : "", got.v[k]);
        const char *expect = lists[i].expect;
        if (off && i == 0) expect = "";
        if (off && i == 1) expect = "";
        if (off && i == 2) expect = "empty.sspr";
        CHECK(!strcmp(joined, expect), "list %s: \"%s\", expected \"%s\"", lists[i].guest, joined, expect);
        names_free(&got);
    }
    if (!off) diag_checks(ded, user, mods);
    runtime_file_report();
    if (off) {
        for (unsigned i = 0; i < 12; ++i) free(pool[i]);
        for (unsigned i = 0; i < made_n; ++i) free(made[i].data);
        return failures;
    }

    /* Damaged folders are refused as a whole. */
    snprintf(path, sizeof path, "%s/b4s-dedup/index.b4sd", ded);
    size_t ixn = 0;
    uint8_t *ix = slurp(path, &ixn);
    struct { const char *what; int kind; } damage[] = {{"index bit flip", 0}, {"index cut short", 1}, {"pack cut short", 2},
                                                       {"pack of another index", 3}, {"pack missing", 4}, {NULL, 0}};
    char pack0[1100];
    snprintf(pack0, sizeof pack0, "%s/b4s-dedup/pack-000.b4sp", ded);
    size_t pn = 0;
    uint8_t *pk = slurp(pack0, &pn);
    for (int i = 0; damage[i].what; ++i) {
        spit(path, ix, ixn);
        spit(pack0, pk, pn);
        if (damage[i].kind == 0) { ix[200] ^= 1; spit(path, ix, ixn); ix[200] ^= 1; }
        if (damage[i].kind == 1) spit(path, ix, ixn - 9);
        if (damage[i].kind == 2) spit(pack0, pk, pn - 1);
        if (damage[i].kind == 3) { pk[20] ^= 0x10; spit(pack0, pk, pn); pk[20] ^= 0x10; }
        if (damage[i].kind == 4) unlink(pack0);
        CHECK(b4s_dedup_init(ded) == -1 && !b4s_dedup_active(), "%s: not refused", damage[i].what);
        CHECK(runtime_file_open("/app0/nativePS4/rom/only/c.arc", 0, 0) == -ENOENT, "%s: a file of the index opens", damage[i].what);
    }
    spit(path, ix, ixn);
    spit(pack0, pk, pn);
    CHECK(b4s_dedup_init(ded) == 1, "repaired folder refused");
    free(ix);
    free(pk);
    for (unsigned i = 0; i < 12; ++i) free(pool[i]);
    for (unsigned i = 0; i < made_n; ++i) free(made[i].data);
    return failures;
}

/* ================= verify: a deduplicated folder against the original ================= */
typedef struct { char **v; size_t n, cap; } List;
static void walk(const char *root, const char *rel, List *files, List *dirs) {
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
        if (S_ISDIR(st.st_mode)) walk(root, child, files, dirs);
    }
    names_free(&names);
}

static int verify(const char *ded, const char *orig, unsigned reads, unsigned threads) {
    char user[512];
    snprintf(user, sizeof user, "/tmp/dedup_verify_user.%d", (int)getpid());
    mkdir(user, 0755);
    runtime_file_configure(ded, user);
    if (!b4s_dedup_active()) { printf("FAIL: no usable index in %s\n", ded); return 1; }
    List files = {0}, dirs = {0};
    const double t0 = now();
    walk(orig, "", &files, &dirs);
    printf("verify: %zu files, %zu folders in %s; index: %zu files\n", files.n, dirs.n, orig, b4s_dedup_count());
    size_t checked = 0, virtual_n = 0, plain_n = 0, left_out = 0, mismatches = 0;
    uint64_t bytes = 0, vbytes = 0, preads = 0;
    double t_orig = 0, t_layer = 0, t_ranges = 0;
    uint8_t *seen = calloc(b4s_dedup_count() + 1, 1);
    for (size_t i = 0; i < files.n; ++i) {
        const char *rel = files.v[i];
        char guest[2100], full[4200], dfull[4200];
        snprintf(guest, sizeof guest, "/app0/%s", rel);
        snprintf(full, sizeof full, "%s/%s", orig, rel);
        snprintf(dfull, sizeof dfull, "%s/%s", ded, rel);
        const B4sDedupFile *node = b4s_dedup_lookup(rel);
        struct stat st;
        const int present = !stat(dfull, &st);
        if (!node && !present) {
            /* left out by the tool (stage 1 movies) */
            CHECK(runtime_file_is_movie(guest), "%s: missing from the deduplicated folder and not a movie", rel);
            ++left_out;
            continue;
        }
        CHECK(!(node && present), "%s: both a file and in the index", rel);
        if (node) seen[node - g.files] = 1;
        double t = now();
        size_t osize = 0;
        uint8_t *want = slurp(full, &osize);
        t_orig += now() - t;
        if (!want) { CHECK(0, "%s: original unreadable", rel); continue; }
        uint8_t a[32], b[32];
        sha256(want, osize, a);
        t = now();
        size_t lsize = 0;
        uint64_t seed = 1000 + i;
        uint8_t *got = layer_slurp(guest, &lsize, node ? &seed : NULL);
        t_layer += now() - t;
        int bad = !got || lsize != osize;
        if (!bad) {
            sha256(got, lsize, b);
            bad = memcmp(a, b, 32) != 0;
        }
        if (node) {
            CHECK(!memcmp(a, b4s_dedup_sha256(node), 32), "%s: the index's recorded SHA-256 differs", rel);
            GuestStat gs;
            CHECK(runtime_file_stat(guest, &gs) == 0 && gs.size == (int64_t)osize, "%s: stat size", rel);
        }
        free(got);
        if (!bad && node && reads) {
            char what[200] = "";
            t = now();
            const unsigned r = check_ranges(guest, want, osize, reads, threads, 7 + i, what, sizeof what);
            t_ranges += now() - t;
            preads += reads;
            if (r) { CHECK(0, "%s: %u range reads differ: %s", rel, r, what); bad = 1; }
        }
        free(want);
        if (bad) { ++mismatches; CHECK(0, "%s: differs from the original", rel); }
        ++checked;
        bytes += osize;
        if (node) { ++virtual_n; vbytes += osize; } else ++plain_n;
        if (checked % 500 == 0)
            printf("  %zu files, %.2f GB, %.0f s\n", checked, bytes / 1e9, now() - t0), fflush(stdout);
    }
    size_t unseen = 0;
    for (size_t k = 0; k < b4s_dedup_count(); ++k) unseen += !seen[k];
    CHECK(!unseen, "%zu files of the index are not files of the original", unseen);
    /* Listings */
    size_t lists = 0, list_bad = 0;
    for (size_t i = 0; i <= dirs.n; ++i) {
        const char *rel = i < dirs.n ? dirs.v[i] : "";
        char guest[2100], full[4200];
        snprintf(guest, sizeof guest, "/app0%s%s", *rel ? "/" : "", rel);
        snprintf(full, sizeof full, "%s%s%s", orig, *rel ? "/" : "", rel);
        Names want = {0}, got = {0};
        host_list(full, &want);
        layer_list(guest, &got);
        size_t a = 0, b = 0;
        int bad = 0;
        while (a < want.n || b < got.n) {
            const int c = a == want.n ? 1 : b == got.n ? -1 : strcmp(want.v[a], got.v[b]);
            if (c == 0) { ++a; ++b; continue; }
            if (c < 0) { /* in the original only: a movie left out */
                char g2[2300];
                snprintf(g2, sizeof g2, "%s/%s", guest, want.v[a]);
                if (!runtime_file_is_movie(g2)) { bad = 1; printf("  listing %s lacks %s\n", guest, want.v[a]); }
                ++a;
            } else { /* in the layer only: the tool's own files at the top */
                if (*rel || (strcmp(got.v[b], "b4s-dedup") && strcmp(got.v[b], "b4s-lite.json"))) {
                    bad = 1;
                    printf("  listing %s has an extra %s\n", guest, got.v[b]);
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
    printf("verify: %zu files checked (%zu from the index, %.2f GB; %zu plain files), %.2f GB; %zu movies left out by "
           "the tool; %zu mismatches; %llu random reads on %u threads per file; %zu folder listings, %zu differ\n",
           checked, virtual_n, vbytes / 1e9, plain_n, bytes / 1e9, left_out, mismatches, (unsigned long long)preads,
           threads, lists, list_bad);
    printf("verify: %.0f s (original files %.0f s, whole files through the layer %.0f s, random reads %.0f s)\n",
           now() - t0, t_orig, t_layer, t_ranges);
    free(seen);
    for (size_t i = 0; i < files.n; ++i) free(files.v[i]);
    for (size_t i = 0; i < dirs.n; ++i) free(dirs.v[i]);
    free(files.v);
    free(dirs.v);
    return failures || mismatches;
}

/* ================= bench ================= */
typedef struct { double *v; size_t n; } Lat;
static int cmp_double(const void *a, const void *b) {
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}
typedef struct {
    const int64_t *fds;
    uint64_t *sizes;
    size_t n;
    uint64_t len;
    double seconds;
    uint64_t seed;
    double *lat;
    size_t lat_n, lat_cap;
    uint64_t bytes;
} BenchJob;
static void *bench_job(void *arg) {
    BenchJob *j = arg;
    uint8_t *buf = malloc(j->len);
    const int64_t *fds = j->fds;
    const double end = now() + j->seconds;
    while (now() < end) {
        for (int k = 0; k < 64; ++k) {
            const size_t f = rnd(&j->seed) % j->n;
            const uint64_t span = j->sizes[f] > j->len ? j->sizes[f] - j->len : 1;
            const uint64_t off = rnd(&j->seed) % span;
            const double t = now();
            const int64_t n = runtime_file_pread((int)fds[f], buf, j->len, (int64_t)off);
            const double dt = now() - t;
            if (n > 0) j->bytes += (uint64_t)n;
            if (j->lat_n < j->lat_cap) j->lat[j->lat_n++] = dt;
        }
    }
    free(buf);
    return NULL;
}
static void bench_case(const char *label, char **guests, uint64_t *sizes, size_t n, uint64_t len, unsigned threads,
                       double seconds) {
    BenchJob jobs[8];
    pthread_t tids[8];
    int64_t *fds = calloc(n, sizeof *fds); /* one descriptor per file, shared by the threads */
    for (size_t i = 0; i < n; ++i) fds[i] = runtime_file_open(guests[i], 0, 0);
    const double t0 = now();
    for (unsigned t = 0; t < threads; ++t) {
        jobs[t] = (BenchJob){fds, sizes, n, len, seconds, 99 + t * 7919, malloc(sizeof(double) << 22), 0, 1u << 22, 0};
        pthread_create(&tids[t], NULL, bench_job, &jobs[t]);
    }
    uint64_t bytes = 0;
    size_t total = 0;
    for (unsigned t = 0; t < threads; ++t) { pthread_join(tids[t], NULL); bytes += jobs[t].bytes; total += jobs[t].lat_n; }
    double *all = malloc(sizeof(double) * (total ? total : 1));
    size_t k = 0;
    for (unsigned t = 0; t < threads; ++t) { memcpy(all + k, jobs[t].lat, jobs[t].lat_n * sizeof(double)); k += jobs[t].lat_n; free(jobs[t].lat); }
    qsort(all, total, sizeof(double), cmp_double);
    const double el = now() - t0;
    double sum = 0;
    for (size_t i = 0; i < total; ++i) sum += all[i];
    printf("  %-10s pread %7llu B x%u: %9.0f reads/s %8.0f MB/s  mean %7.1f us  p50 %7.1f  p99 %7.1f\n", label,
           (unsigned long long)len, threads, total / el, bytes / el / 1e6, total ? sum / total * 1e6 : 0,
           total ? all[total / 2] * 1e6 : 0, total ? all[(size_t)(total * 0.99)] * 1e6 : 0);
    free(all);
    for (size_t i = 0; i < n; ++i) if (fds[i] >= 3) runtime_file_close((int)fds[i]);
    free(fds);
}
/* The page cache of the files read (the packs, or the plain files): posix_fadvise, no root needed. */
static void drop_cache(const char *ded, int side, char **guests, size_t n) {
    char path[2200];
    for (size_t i = 0; i < (side ? n : 4096); ++i) {
        if (side) {
            if (runtime_file_translate(guests[i], path, sizeof path)) continue;
        } else {
            snprintf(path, sizeof path, "%s/b4s-dedup/pack-%03u.b4sp", ded, (unsigned)i);
        }
        const int h = open(path, O_RDONLY | O_CLOEXEC);
        if (h < 0) {
            if (!side) break;
            continue;
        }
        posix_fadvise(h, 0, 0, POSIX_FADV_DONTNEED);
        close(h);
    }
}
static void bench_whole(const char *label, char **guests, size_t n) {
    uint8_t *buf = malloc(1 << 20);
    uint64_t bytes = 0;
    const double t0 = now();
    for (size_t i = 0; i < n; ++i) {
        const int64_t fd = runtime_file_open(guests[i], 0, 0);
        for (int64_t r; fd >= 3 && (r = runtime_file_read((int)fd, buf, 1 << 20)) > 0;) bytes += (uint64_t)r;
        if (fd >= 3) runtime_file_close((int)fd);
    }
    const double el = now() - t0;
    if (strstr(label, "cold")) {
        printf("  %-10s whole files, 1 MiB reads: %.2f GB in %.2f s = %.0f MB/s\n", label, bytes / 1e9, el, bytes / el / 1e6);
        free(buf);
        return;
    }
    const double t1 = now();
    for (int rep = 0; rep < 10; ++rep)
        for (size_t i = 0; i < n; ++i) {
            const int64_t fd = runtime_file_open(guests[i], 0, 0);
            GuestStat st;
            if (fd >= 3) { runtime_file_fstat((int)fd, &st); runtime_file_close((int)fd); }
        }
    const double el2 = now() - t1;
    const double t2 = now();
    for (int rep = 0; rep < 10; ++rep)
        for (size_t i = 0; i < n; ++i) {
            const int64_t fd = runtime_file_open(guests[i], 0, 0);
            if (fd >= 3) { runtime_file_pread((int)fd, buf, 4096, 0); runtime_file_close((int)fd); }
        }
    const double el3 = now() - t2;
    printf("  %-10s whole files, 1 MiB reads: %.2f GB in %.2f s = %.0f MB/s; open+fstat+close %.1f us; "
           "open+pread 4 KiB+close %.1f us\n",
           label, bytes / 1e9, el, bytes / el / 1e6, el2 / (10.0 * n) * 1e6, el3 / (10.0 * n) * 1e6);
    free(buf);
}
static int bench(const char *ded, const char *orig, size_t want_files, double seconds) {
    char user[512];
    snprintf(user, sizeof user, "/tmp/dedup_bench_user.%d", (int)getpid());
    mkdir(user, 0755);
    runtime_file_configure(ded, user);
    if (!b4s_dedup_active()) { printf("FAIL: no usable index in %s\n", ded); return 1; }
    /* every k-th file of the index (index order) */
    const size_t count = b4s_dedup_count();
    const size_t n = want_files < count ? want_files : count;
    char **guests = calloc(n, sizeof(char *));
    uint64_t *sizes = calloc(n, 8), total = 0, segs = 0;
    for (size_t i = 0; i < n; ++i) {
        const B4sDedupFile *f = b4s_dedup_at(i * count / n);
        size_t len;
        const char *p = b4s_dedup_path(f, &len);
        guests[i] = malloc(len + 7);
        snprintf(guests[i], len + 7, "/app0/%.*s", (int)len, p);
        sizes[i] = b4s_dedup_size(f);
        total += sizes[i];
        segs += f->segment_count;
    }
    printf("bench: %zu files of the index, %.2f GB, %.1f segments per file (mean %.0f KB per segment)\n", n, total / 1e9,
           (double)segs / n, total / 1e3 / (double)(segs ? segs : 1));
    for (int side = 0; side < 2; ++side) {
        if (side) {
            b4s_dedup_shutdown();
            runtime_file_configure(orig, user); /* the same paths, plain files */
            CHECK(!b4s_dedup_active(), "the original folder has an index");
        }
        const char *label = side ? "plain" : "dedup";
        drop_cache(ded, side, guests, n);
        bench_whole(side ? "plain cold" : "dedup cold", guests, n); /* also warms the page cache */
        bench_whole(label, guests, n);
        const uint64_t lens[] = {4096, 65536, 1 << 20};
        for (int l = 0; l < 3; ++l)
            for (unsigned th = 1; th <= 4; th *= 4) bench_case(label, guests, sizes, n, lens[l], th, seconds);
        runtime_file_report();
    }
    return failures;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc >= 3 && !strcmp(argv[1], "selftest")) {
        test_fault_handler();
        const int r = selftest(argv[2]);
        printf("selftest: %s (%d failures)\n", r ? "FAILED" : "passed", r);
        return r ? 1 : 0;
    }
    if (argc >= 4 && !strcmp(argv[1], "verify")) {
        const int r = verify(argv[2], argv[3], argc > 4 ? (unsigned)atoi(argv[4]) : 64, argc > 5 ? (unsigned)atoi(argv[5]) : 4);
        printf("verify: %s (%d failed checks)\n", r ? "FAILED" : "passed", failures);
        return r ? 1 : 0;
    }
    if (argc >= 4 && !strcmp(argv[1], "list")) {
        runtime_file_configure(argv[2], "/tmp");
        const size_t count = b4s_dedup_count(), n = (size_t)atoi(argv[3]) < count ? (size_t)atoi(argv[3]) : count;
        for (size_t i = 0; i < n; ++i) {
            size_t len;
            const char *p = b4s_dedup_path(b4s_dedup_at(i * count / n), &len);
            printf("%.*s\n", (int)len, p);
        }
        return count ? 0 : 1;
    }
    if (argc >= 5 && !strcmp(argv[1], "bench")) {
        const int r = bench(argv[2], argv[3], (size_t)atoi(argv[4]), argc > 5 ? atof(argv[5]) : 2.0);
        return r ? 1 : 0;
    }
    fprintf(stderr, "usage: %s selftest <work dir> | verify <dedup folder> <original folder> [reads per file] [threads] | "
                    "bench <dedup folder> <original folder> <files> [seconds]\n", argv[0]);
    return 2;
}
