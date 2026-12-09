/* B4S-Android (GPL-2.0-or-later): a deduplicated game folder; see dedupfs.h for the format and the switches. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "dedupfs.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
    int active, shared;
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
    char dir[1024];
} g;

static uint64_t n_opens, n_reads, n_bytes, n_segments, n_pack_opens, n_pack_open_failures, n_errors;
#define ADD(v, n) __atomic_add_fetch(&(v), (uint64_t)(n), __ATOMIC_RELAXED)
#define LOAD(v) __atomic_load_n(&(v), __ATOMIC_RELAXED)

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
    free(g.index);
}

void b4s_dedup_shutdown(void) {
    close_packs();
    memset(&g, 0, sizeof g);
}

static int fail(const char *index_path, const char *why) {
    printf("Runtime: dedup: %s cannot be used (%s): the game files it lists are missing; copy the game folder again "
           "(B4S_DEDUP)\n", index_path, why);
    fflush(stdout);
    close_packs();
    memset(&g, 0, sizeof g);
    return -1;
}

static const char *mode_name(void) { return g.shared ? "shared" : "auto"; }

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
    g.mtime = (int64_t)st.st_mtime;
    g.mode = (uint32_t)st.st_mode;
    g.blksize = (uint32_t)st.st_blksize;
    g.shared = shared;
    g.active = 1;
    printf("Runtime: dedup: %u files (%.2f GB) served from %u packs (%.2f GB) in %s (B4S_DEDUP=%s)\n", g.file_count,
           g.virtual_bytes / 1e9, g.pack_count, g.stored_bytes / 1e9, dir, mode_name());
    fflush(stdout);
    return 1;
}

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
    for (uint32_t i = 0; i < fds->count; ++i)
        if (fds->fd[i] >= 0) close(fds->fd[i]);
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
        ADD(n_pack_open_failures, 1);
        return g.pack_fd[pack];
    }
    ADD(n_pack_opens, 1);
    int expected = -1;
    if (__atomic_compare_exchange_n(&fds->fd[pack], &expected, mine, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return mine;
    close(mine); /* another thread of the same open file was first */
    return expected;
}

int64_t b4s_dedup_read(const B4sDedupFile *file, B4sDedupFds *fds, void *buffer, uint64_t size, uint64_t offset) {
    if (!g.active || !file) return -EBADF;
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
        uint64_t at = (seg[i].where & PACK_OFFSET_MASK) + inside;
        const int fd = pack_fd(fds, pack);
        while (take) {
            const ssize_t n = pread(fd, out + done, (size_t)take, (off_t)at);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                const int e = n < 0 ? errno : EIO; /* 0: the pack is shorter than at start */
                if (e != EFAULT && ADD(n_errors, 1) <= 4)
                    printf("Runtime: dedup: reading pack %u at %llu failed (%s)\n", pack, (unsigned long long)at, strerror(e));
                return -e;
            }
            done += (uint64_t)n;
            at += (uint64_t)n;
            take -= (uint64_t)n;
        }
    }
    ADD(n_reads, 1);
    ADD(n_bytes, done);
    ADD(n_segments, used);
    return (int64_t)done;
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
}
