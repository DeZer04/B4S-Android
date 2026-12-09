/* B4S-Android (GPL-2.0-or-later): shader preparation from the player's own files (shader_prepare.h,
 * docs/research/shader-offline.md "Prepare helper").
 *
 * The game keeps its GCN shaders in the .arc files of nativePS4/sa/PS4: ARC v7 archives holding one zlib-compressed
 * rShaderPackage ("SPK\0", type hash 0x02358e1a). A program's code starts with `s_mov_b32 vcc_hi, <n>`
 * (0xBEEB03FF) and its "OrbShdr" footer (AmdGpu::BinaryInfo) sits at code + (n + 1) * 8; the renderer keys
 * programs by the footer's 64-bit shader_hash and translates `length` bytes. The pack written here is the
 * renderer's BBGCN002 format (PipelineCache::PrebuildFromRecipe), byte for byte what tools/shader/spk_pack.py
 * writes for the same programs. The recipe is the player's own pipeline cache (*.meta, *.key) in a stored
 * zip. Nothing of this is shipped. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "shader_prepare.h"

#include <dirent.h>
#include <pthread.h>
#include <unistd.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <zlib.h>

#ifndef B4S_NO_PKGFS
#include "pkgfs.h"
#endif

#define SPK_TYPE 0x02358e1au
#define VCC_HI 0xBEEB03FFu
#define COPY_SHADER_TYPE 6u

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

static void say(char *out, size_t size, const char *fmt, ...) {
    if (!out || !size) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out, size, fmt, ap);
    va_end(ap);
}

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* ---- growable byte buffer and sorted u64 sets ---- */
typedef struct { uint8_t *p; size_t n, cap; } Buf;
static int buf_put(Buf *b, const void *data, size_t n) {
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 1 << 16;
        while (cap < b->n + n) cap *= 2;
        uint8_t *p = realloc(b->p, cap);
        if (!p) return -1;
        b->p = p;
        b->cap = cap;
    }
    if (data) memcpy(b->p + b->n, data, n);
    else memset(b->p + b->n, 0, n);
    b->n += n;
    return 0;
}

typedef struct { uint64_t *v; size_t n, cap; } Set;
static int set_add(Set *s, uint64_t v) {
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 1024;
        uint64_t *p = realloc(s->v, cap * sizeof(*p));
        if (!p) return -1;
        s->v = p;
        s->cap = cap;
    }
    s->v[s->n++] = v;
    return 0;
}
static int cmp_u64(const void *a, const void *b) {
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
static void set_finish(Set *s) {
    if (!s->n) return;
    qsort(s->v, s->n, sizeof(*s->v), cmp_u64);
    size_t k = 1;
    for (size_t i = 1; i < s->n; ++i)
        if (s->v[i] != s->v[k - 1]) s->v[k++] = s->v[i];
    s->n = k;
}
static int set_has(const Set *s, uint64_t v) {
    return s->n && bsearch(&v, s->v, s->n, sizeof(*s->v), cmp_u64) != NULL;
}

/* ---- files ---- */
static int write_file(const char *path, const void *data, size_t n) {
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    const int ok = fwrite(data, 1, n, f) == n;
    if (fclose(f) != 0 || !ok || rename(tmp, path) != 0) {
        remove(tmp);
        return -1;
    }
    return 0;
}
static int read_file(const char *path, Buf *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t chunk[1 << 16];
    size_t n;
    int rc = 0;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
        if (buf_put(out, chunk, n)) { rc = -1; break; }
    fclose(f);
    return rc;
}
static int ends_with(const char *s, const char *suffix) {
    const size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcasecmp(s + a - b, suffix) == 0;
}
static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* ---- the recipe: the player's cache as a stored zip ---- */
typedef struct { char **v; size_t n, cap; } Names;
static int names_add(Names *s, const char *name) {
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 256;
        char **p = realloc(s->v, cap * sizeof(*p));
        if (!p) return -1;
        s->v = p;
        s->cap = cap;
    }
    s->v[s->n] = strdup(name);
    return s->v[s->n++] ? 0 : -1;
}
static void names_free(Names *s) {
    for (size_t i = 0; i < s->n; ++i) free(s->v[i]);
    free(s->v);
    memset(s, 0, sizeof *s);
}

static void put16(Buf *b, uint16_t v) { buf_put(b, &v, 2); }
static void put32(Buf *b, uint32_t v) { buf_put(b, &v, 4); }

/* The entries of a zip written below (its end record, no comment); 0 without one. */
static size_t zip_entries(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t end[22];
    size_t n = 0;
    if (fseek(f, -22, SEEK_END) == 0 && fread(end, 1, sizeof end, f) == sizeof end && rd32(end) == 0x06054b50u)
        n = rd16(end + 10);
    fclose(f);
    return n;
}

/* recipe.zip from cache_dir's *.meta / *.key; recipe.programs from its "<pgm>_<perm>_v<n>.spv". `kept`: the zip
 * held more files than the cache does now, so both stay as they were. */
static int export_recipe(const char *cache_dir, const char *out_dir, size_t *files, size_t *programs, int *kept,
                         char *err, size_t err_size) {
    *files = *programs = 0;
    *kept = 0;
    DIR *d = opendir(cache_dir);
    if (!d) return 0; /* no cache yet */
    Names names = {0};
    Set pgms = {0};
    time_t newest = 0;
    char path[4096];
    for (struct dirent *e; (e = readdir(d));) {
        const char *n = e->d_name;
        if (ends_with(n, ".meta") || ends_with(n, ".key")) {
            snprintf(path, sizeof path, "%s/%s", cache_dir, n);
            struct stat st;
            if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
                if (st.st_mtime > newest) newest = st.st_mtime;
                names_add(&names, n);
            }
        } else if (ends_with(n, ".spv") && n[0] == '0' && (n[1] == 'x' || n[1] == 'X')) {
            char *end = NULL;
            const uint64_t pgm = strtoull(n, &end, 16);
            if (end && *end == '_' && pgm) set_add(&pgms, pgm);
        }
    }
    closedir(d);
    int rc = 0;
    if (names.n) {
        qsort(names.v, names.n, sizeof(*names.v), cmp_str);
        snprintf(path, sizeof path, "%s/recipe.zip", out_dir);
        struct stat zst;
        const int current = stat(path, &zst) == 0 && zst.st_mtime >= newest;
        /* B4S, 2026-12-10: a cache wiped since (a driver or profile change, a start that died loading it) and
         * partly rebuilt holds fewer files than the recipe made before: that recipe stays, with its programs. */
        const size_t before = current ? 0 : zip_entries(path);
        if (before > names.n) {
            *files = before;
            *kept = 1;
        } else if (!current) {
            Buf zip = {0}, cd = {0};
            Buf data = {0};
            for (size_t i = 0; i < names.n && rc == 0; ++i) {
                char src[4096];
                snprintf(src, sizeof src, "%s/%s", cache_dir, names.v[i]);
                data.n = 0;
                if (read_file(src, &data)) continue;
                const uint32_t crc = (uint32_t)crc32(0L, data.p, (uInt)data.n);
                const uint16_t name_len = (uint16_t)strlen(names.v[i]);
                const uint32_t offset = (uint32_t)zip.n;
                put32(&zip, 0x04034b50u); put16(&zip, 20); put16(&zip, 0); put16(&zip, 0);
                put16(&zip, 0); put16(&zip, 0x21); put32(&zip, crc);
                put32(&zip, (uint32_t)data.n); put32(&zip, (uint32_t)data.n);
                put16(&zip, name_len); put16(&zip, 0);
                buf_put(&zip, names.v[i], name_len);
                if (buf_put(&zip, data.p, data.n)) rc = -1;
                put32(&cd, 0x02014b50u); put16(&cd, 20); put16(&cd, 20); put16(&cd, 0); put16(&cd, 0);
                put16(&cd, 0); put16(&cd, 0x21); put32(&cd, crc);
                put32(&cd, (uint32_t)data.n); put32(&cd, (uint32_t)data.n);
                put16(&cd, name_len); put16(&cd, 0); put16(&cd, 0); put16(&cd, 0); put16(&cd, 0);
                put32(&cd, 0); put32(&cd, offset);
                buf_put(&cd, names.v[i], name_len);
                ++*files;
            }
            const uint32_t cd_offset = (uint32_t)zip.n;
            buf_put(&zip, cd.p, cd.n);
            put32(&zip, 0x06054b50u); put16(&zip, 0); put16(&zip, 0);
            put16(&zip, (uint16_t)*files); put16(&zip, (uint16_t)*files);
            put32(&zip, (uint32_t)cd.n); put32(&zip, cd_offset); put16(&zip, 0);
            if (rc == 0 && (zip.n > 0xffffffffu || *files > 0xffff || write_file(path, zip.p, zip.n))) {
                say(err, err_size, "cannot write %s", path);
                rc = -1;
            }
            free(zip.p);
            free(cd.p);
            free(data.p);
        } else {
            *files = names.n;
        }
    }
    set_finish(&pgms);
    if (rc == 0 && pgms.n && !*kept) { /* a wiped cache has metas left from nothing: keep the previous list */
        Buf text = {0};
        char line[32];
        for (size_t i = 0; i < pgms.n; ++i) {
            const int n = snprintf(line, sizeof line, "%#018llx\n", (unsigned long long)pgms.v[i]);
            buf_put(&text, line, (size_t)n);
        }
        snprintf(path, sizeof path, "%s/recipe.programs", out_dir);
        if (write_file(path, text.p, text.n)) {
            say(err, err_size, "cannot write %s", path);
            rc = -1;
        }
        free(text.p);
    }
    *programs = pgms.n;
    names_free(&names);
    free(pgms.v);
    return rc;
}

/* ---- the game's shader packages ---- */
typedef struct {
    char *name;
    uint64_t size;
#ifndef B4S_NO_PKGFS
    const B4sPkgNode *node;
#endif
} Arc;
typedef struct { Arc *v; size_t n, cap; } Arcs;

static int arcs_add(Arcs *a, const char *name, size_t len, uint64_t size, const void *node) {
    if (a->n == a->cap) {
        size_t cap = a->cap ? a->cap * 2 : 128;
        Arc *p = realloc(a->v, cap * sizeof(*p));
        if (!p) return -1;
        a->v = p;
        a->cap = cap;
    }
    Arc *e = &a->v[a->n++];
    e->name = strndup(name, len);
    e->size = size;
#ifndef B4S_NO_PKGFS
    e->node = node;
#else
    (void)node;
#endif
    return e->name ? 0 : -1;
}
static int cmp_arc(const void *a, const void *b) { return strcmp(((const Arc *)a)->name, ((const Arc *)b)->name); }

static int list_arcs(const char *game_root, Arcs *arcs, char *dir_out, size_t dir_size) {
#ifndef B4S_NO_PKGFS
    if (b4s_pkgfs_active()) {
        const B4sPkgNode *dir = b4s_pkgfs_lookup("nativePS4/sa/PS4");
        if (!dir || !b4s_pkgfs_is_dir(dir)) return -1;
        for (const B4sPkgNode *n = b4s_pkgfs_first_child(dir); n; n = b4s_pkgfs_next_sibling(n)) {
            size_t len = 0;
            const char *name = b4s_pkgfs_name(n, &len);
            if (len > 4 && strncasecmp(name + len - 4, ".arc", 4) == 0 && !b4s_pkgfs_is_dir(n))
                if (arcs_add(arcs, name, len, b4s_pkgfs_size(n), n)) return -1;
        }
        snprintf(dir_out, dir_size, "pkg:nativePS4/sa/PS4");
        qsort(arcs->v, arcs->n, sizeof(*arcs->v), cmp_arc);
        return 0;
    }
#endif
    if (!game_root || !*game_root) return -1;
    snprintf(dir_out, dir_size, "%s/nativePS4/sa/PS4", game_root);
    DIR *d = opendir(dir_out);
    if (!d) return -1;
    char path[4096];
    for (struct dirent *e; (e = readdir(d));) {
        if (!ends_with(e->d_name, ".arc")) continue;
        snprintf(path, sizeof path, "%s/%s", dir_out, e->d_name);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode))
            if (arcs_add(arcs, e->d_name, strlen(e->d_name), (uint64_t)st.st_size, NULL)) {
                closedir(d);
                return -1;
            }
    }
    closedir(d);
    qsort(arcs->v, arcs->n, sizeof(*arcs->v), cmp_arc);
    return 0;
}

static int read_arc(const char *dir, const Arc *a, Buf *out) {
    out->n = 0;
#ifndef B4S_NO_PKGFS
    if (a->node) {
        if (buf_put(out, NULL, (size_t)a->size)) return -1;
        uint64_t done = 0;
        while (done < a->size) {
            const int64_t n = b4s_pkgfs_read(a->node, out->p + done, a->size - done, done);
            if (n <= 0) return -1;
            done += (uint64_t)n;
        }
        return 0;
    }
#endif
    char path[4096];
    snprintf(path, sizeof path, "%s/%s", dir, a->name);
    return read_file(path, out);
}

typedef struct {
    uint64_t hash;
    uint32_t copy; /* 1: a geometry copy shader (shares its geometry shader's hash) */
    uint32_t type;
    uint32_t bytes;
    uint32_t order; /* found order: of equal programs the first is kept */
    size_t offset;  /* into the code buffer */
} Program;
typedef struct { Program *v; size_t n, cap; } Programs;

/* (hash, copy) pairs seen: the packages repeat programs (205k records, 65k distinct); only the first is kept. */
typedef struct { uint64_t *key; uint8_t *used; size_t cap, n; } Seen;
static size_t seen_slot(const Seen *s, uint64_t h, uint8_t copy) {
    size_t i = (size_t)((h ^ (h >> 29) ^ copy) * 0x9E3779B97F4A7C15ull) & (s->cap - 1);
    while (s->used[i] && !(s->key[i] == h && s->used[i] == (uint8_t)(1 + copy))) i = (i + 1) & (s->cap - 1);
    return i;
}
/* 1 if newly added, 0 if seen before, -1 out of memory */
static int seen_add(Seen *s, uint64_t h, uint8_t copy) {
    if (2 * (s->n + 1) > s->cap) {
        Seen g = {calloc(s->cap ? s->cap * 2 : 4096, 8), calloc(s->cap ? s->cap * 2 : 4096, 1),
                  s->cap ? s->cap * 2 : 4096, 0};
        if (!g.key || !g.used) { free(g.key); free(g.used); return -1; }
        for (size_t i = 0; i < s->cap; ++i)
            if (s->used[i]) {
                const size_t j = seen_slot(&g, s->key[i], (uint8_t)(s->used[i] - 1));
                g.key[j] = s->key[i];
                g.used[j] = s->used[i];
                ++g.n;
            }
        free(s->key);
        free(s->used);
        *s = g;
    }
    const size_t i = seen_slot(s, h, copy);
    if (s->used[i]) return 0;
    s->key[i] = h;
    s->used[i] = (uint8_t)(1 + copy);
    ++s->n;
    return 1;
}

static int cmp_program(const void *a, const void *b) {
    const Program *x = a, *y = b;
    if (x->hash != y->hash) return x->hash < y->hash ? -1 : 1;
    if (x->copy != y->copy) return (int)x->copy - (int)y->copy;
    return x->order < y->order ? -1 : x->order > y->order;
}

/* Every program in one decompressed rShaderPackage. */
/* The pack being built: shared by the scanning threads, under `lock`. */
typedef struct {
    pthread_mutex_t lock;
    const char *dir;
    const Arcs *arcs;
    const Set *want;
    int all;
    size_t next;      /* the next archive to take */
    Programs progs;
    Buf code;
    Seen seen;
    size_t records;
    uint64_t inflated;
    int failed;       /* 1: out of memory, 2: an archive could not be read (failed_arc), 3: past the deadline */
    size_t failed_arc;
    double deadline;  /* now_s() past which no archive is taken (B4S_SHADER_PREPARE_BUDGET); 0: none */
} Scan;

/* Every program in one decompressed rShaderPackage: new ones (by hash and copy flag) into the pack. */
static int scan_spk(Scan *sc, const uint8_t *spk, size_t len) {
    const Set *want = sc->want;
    const int all = sc->all;
    Programs *progs = &sc->progs;
    Buf *code = &sc->code;
    Seen *seen = &sc->seen;
    size_t *records = &sc->records;
    if (len < 0x20 || memcmp(spk, "SPK", 4) != 0) return 0;
    for (size_t pos = 0; pos + 8 <= len; pos += 4) {
        if (rd32(spk + pos) != VCC_HI) continue;
        const uint64_t f = pos + ((uint64_t)rd32(spk + pos + 4) + 1) * 8;
        if (f + 32 > len || memcmp(spk + f, "OrbShdr", 7) != 0) continue;
        const uint32_t bits = rd32(spk + f + 8);
        const uint32_t type = (bits >> 2) & 0xf, length = bits >> 8;
        const uint64_t hash = rd64(spk + f + 16);
        if (!length || length % 4 || pos + length > len) continue;
        pthread_mutex_lock(&sc->lock);
        ++*records;
        if (!all && !set_has(want, hash)) {
            pthread_mutex_unlock(&sc->lock);
            continue;
        }
        const int fresh = seen_add(seen, hash, type == COPY_SHADER_TYPE);
        if (fresh <= 0) {
            pthread_mutex_unlock(&sc->lock);
            if (fresh < 0) return -1;
            continue;
        }
        if (progs->n == progs->cap) {
            size_t cap = progs->cap ? progs->cap * 2 : 1024;
            Program *p = realloc(progs->v, cap * sizeof(*p));
            if (!p) {
                pthread_mutex_unlock(&sc->lock);
                return -1;
            }
            progs->v = p;
            progs->cap = cap;
        }
        Program *p = &progs->v[progs->n++];
        p->hash = hash;
        p->copy = type == COPY_SHADER_TYPE;
        p->type = type;
        p->bytes = length;
        p->order = (uint32_t)progs->n;
        p->offset = code->n;
        const int bad = buf_put(code, spk + pos, length);
        pthread_mutex_unlock(&sc->lock);
        if (bad) return -1;
    }
    return 0;
}

/* A scanning thread: archives one after another (read, inflate each package, scan). */
static void *scan_worker(void *arg) {
    Scan *sc = arg;
    Buf arc = {0}, spk = {0};
#ifndef B4S_NO_PKGFS
    b4s_pkgfs_thread_no_store(1); /* B4S, 2026-12-10: read once, kept out of the game's disk cache */
#endif
    for (;;) {
        pthread_mutex_lock(&sc->lock);
        if (!sc->failed && sc->deadline > 0.0 && now_s() > sc->deadline) {
            sc->failed = 3;
            sc->failed_arc = sc->next;
        }
        const size_t i = sc->failed ? sc->arcs->n : sc->next++;
        pthread_mutex_unlock(&sc->lock);
        if (i >= sc->arcs->n) break;
        if (read_arc(sc->dir, &sc->arcs->v[i], &arc)) {
            pthread_mutex_lock(&sc->lock);
            if (!sc->failed) {
                sc->failed = 2;
                sc->failed_arc = i;
            }
            pthread_mutex_unlock(&sc->lock);
            break;
        }
        if (arc.n < 8 || memcmp(arc.p, "ARC", 4) != 0 || rd16(arc.p + 4) != 7) continue;
        const unsigned count = rd16(arc.p + 6);
        for (unsigned k = 0; k < count; ++k) {
            const uint8_t *e = arc.p + 8 + 0x50 * (size_t)k;
            if ((size_t)(e - arc.p) + 0x50 > arc.n) break;
            const uint32_t type = rd32(e + 64), csize = rd32(e + 68), size = rd32(e + 72) & 0x1fffffffu,
                           off = rd32(e + 76);
            if (type != SPK_TYPE || (uint64_t)off + csize > arc.n) continue;
            spk.n = 0;
            uLongf out = size;
            if (buf_put(&spk, NULL, size)) {
                pthread_mutex_lock(&sc->lock);
                sc->failed = 1;
                pthread_mutex_unlock(&sc->lock);
                break;
            }
            if (uncompress(spk.p, &out, arc.p + off, csize) != Z_OK) continue;
            if (scan_spk(sc, spk.p, out) != 0) {
                pthread_mutex_lock(&sc->lock);
                sc->failed = 1;
                pthread_mutex_unlock(&sc->lock);
                break;
            }
            pthread_mutex_lock(&sc->lock);
            sc->inflated += out;
            pthread_mutex_unlock(&sc->lock);
        }
    }
    free(arc.p);
    free(spk.p);
#ifndef B4S_NO_PKGFS
    b4s_pkgfs_thread_no_store(0);
#endif
    return NULL;
}

/* B4S, 2026-12-10: the programs of the pack at `path` (its BBGCN002 table) into `out`; -1 without one. */
static int pack_programs(const char *path, Set *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t head[16], e[24];
    int rc = -1;
    if (fread(head, 1, sizeof head, f) == sizeof head && memcmp(head, "BBGCN002", 8) == 0) {
        rc = 0;
        for (uint32_t i = 0, n = rd32(head + 8); i < n && rc == 0; ++i)
            if (fread(e, 1, sizeof e, f) != sizeof e || set_add(out, rd64(e))) rc = -1;
    }
    fclose(f);
    set_finish(out);
    return rc;
}

static int build_pack(const char *game_root, const char *out_dir, const Set *want, unsigned flags,
                      char *report, size_t report_size) {
    const int all = (flags & B4S_SHADER_PREPARE_ALL) != 0;
    Arcs arcs = {0};
    char dir[4096];
    if (list_arcs(game_root, &arcs, dir, sizeof dir) || !arcs.n) {
        say(report, report_size, "no shader packages (nativePS4/sa/PS4/*.arc) under %s",
            game_root && *game_root ? game_root : "the game");
        free(arcs.v);
        return -1;
    }
    /* stamp: the archives and the program list (or "all") */
    Buf stamp = {0};
    char line[512];
    for (size_t i = 0; i < arcs.n; ++i) {
        const int n = snprintf(line, sizeof line, "%s %llu\n", arcs.v[i].name, (unsigned long long)arcs.v[i].size);
        buf_put(&stamp, line, (size_t)n);
    }
    uLong h = crc32(0L, Z_NULL, 0);
    for (size_t i = 0; i < want->n; ++i) h = crc32(h, (const Bytef *)&want->v[i], sizeof(want->v[i]));
    int n = snprintf(line, sizeof line, all ? "programs all\n" : "programs %zu %08lx\n", want->n, (unsigned long)h);
    const size_t arcs_part = stamp.n; /* the stamp up to its programs line */
    buf_put(&stamp, line, (size_t)n);
    char stamp_path[4096], pack_path[4096];
    snprintf(stamp_path, sizeof stamp_path, "%s/gcn_shaders.stamp", out_dir);
    snprintf(pack_path, sizeof pack_path, "%s/gcn_shaders.bin", out_dir);
    Buf old = {0};
    struct stat st;
    if (!(flags & B4S_SHADER_PREPARE_FORCE) && stat(pack_path, &st) == 0 && read_file(stamp_path, &old) == 0 &&
        old.n == stamp.n && memcmp(old.p, stamp.p, stamp.n) == 0) {
        say(report, report_size, "pack current (%zu packages)", arcs.n);
        free(old.p);
        free(stamp.p);
        for (size_t i = 0; i < arcs.n; ++i) free(arcs.v[i].name);
        free(arcs.v);
        return 1;
    }
    /* B4S, 2026-12-10: the same packages and a few programs more in the list (the cache grew in play): the pack stays
     * until a sixteenth of the programs, at least 32, are not in it. A new pack reads and inflates every package. */
    if (!(flags & B4S_SHADER_PREPARE_FORCE) && !all && old.n > arcs_part + 9 && memcmp(old.p, stamp.p, arcs_part) == 0 &&
        memcmp(old.p + arcs_part, "programs ", 9) == 0) {
        Set have = {0};
        size_t missing = 0;
        const int read = pack_programs(pack_path, &have);
        for (size_t i = 0; read == 0 && i < want->n; ++i) missing += !set_has(&have, want->v[i]);
        free(have.v);
        if (read == 0 && missing < 32 + want->n / 16) {
            say(report, report_size, "pack kept (%zu packages; %zu of %zu programs not in it yet)", arcs.n, missing,
                want->n);
            free(old.p);
            free(stamp.p);
            for (size_t i = 0; i < arcs.n; ++i) free(arcs.v[i].name);
            free(arcs.v);
            return 1;
        }
    }
    free(old.p);

    const double started = now_s();
    Scan sc;
    memset(&sc, 0, sizeof sc);
    pthread_mutex_init(&sc.lock, NULL);
    sc.dir = dir;
    sc.arcs = &arcs;
    sc.want = want;
    sc.all = all;
    if (flags >> 16) sc.deadline = started + (double)(flags >> 16);
    /* up to 4 threads (the phone's big cores; each holds one archive and one package at a time) */
    const long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    unsigned threads = cpus > 4 ? 4u : cpus > 0 ? (unsigned)cpus : 1u;
    if (flags & B4S_SHADER_PREPARE_ONE_THREAD) threads = 1;
    if (threads > arcs.n) threads = (unsigned)arcs.n;
    pthread_t tid[4];
    unsigned started_threads = 0;
    for (unsigned t = 1; t < threads; ++t)
        if (pthread_create(&tid[started_threads], NULL, scan_worker, &sc) == 0) ++started_threads;
    scan_worker(&sc);
    for (unsigned t = 0; t < started_threads; ++t) pthread_join(tid[t], NULL);
    pthread_mutex_destroy(&sc.lock);
    Programs progs = sc.progs;
    Buf code = sc.code;
    const size_t records = sc.records;
    const uint64_t inflated = sc.inflated;
    free(sc.seen.key);
    free(sc.seen.used);
    int rc = 0;
    if (sc.failed == 2) {
        say(report, report_size, "cannot read %s/%s", dir, arcs.v[sc.failed_arc].name);
        rc = -1;
    } else if (sc.failed == 3) {
        say(report, report_size, "pack left as it was: past its budget of %u s after %zu of %zu packages",
            flags >> 16, sc.failed_arc, arcs.n);
        rc = -1;
    } else if (sc.failed) {
        say(report, report_size, "out of memory while packing");
        rc = -1;
    }
    if (rc == 0) {
        /* unique by (hash, copy), the first one kept (the packages share programs byte for byte) */
        qsort(progs.v, progs.n, sizeof(*progs.v), cmp_program);
        size_t u = 0;
        for (size_t i = 0; i < progs.n; ++i)
            if (!u || progs.v[i].hash != progs.v[u - 1].hash || progs.v[i].copy != progs.v[u - 1].copy)
                progs.v[u++] = progs.v[i];
        progs.n = u;
        Buf pack = {0};
        buf_put(&pack, "BBGCN002", 8);
        put32(&pack, (uint32_t)progs.n);
        put32(&pack, 0);
        size_t head = 16 + 24 * progs.n;
        head += (16 - head % 16) % 16;
        size_t data = 0;
        for (size_t i = 0; i < progs.n; ++i) {
            const Program *p = &progs.v[i];
            const uint64_t hash = p->hash;
            buf_put(&pack, &hash, 8);
            put32(&pack, (uint32_t)(head + data));
            put32(&pack, p->bytes);
            put32(&pack, p->type);
            put32(&pack, 0);
            data += p->bytes + (16 - p->bytes % 16) % 16;
        }
        buf_put(&pack, NULL, head - pack.n);
        for (size_t i = 0; i < progs.n && rc == 0; ++i) {
            const Program *p = &progs.v[i];
            if (buf_put(&pack, code.p + p->offset, p->bytes) || buf_put(&pack, NULL, (16 - p->bytes % 16) % 16)) rc = -1;
        }
        if (rc == 0 && (write_file(pack_path, pack.p, pack.n) || write_file(stamp_path, stamp.p, stamp.n))) {
            say(report, report_size, "cannot write %s", pack_path);
            rc = -1;
        }
        if (rc == 0)
            say(report, report_size,
                "pack: %zu programs (%.1f MB) from %zu packages (%.0f MB inflated, %zu records) in %.1f s on %u threads",
                progs.n, (double)pack.n / 1e6, arcs.n, (double)inflated / 1e6, records, now_s() - started,
                started_threads + 1);
        free(pack.p);
    }
    free(progs.v);
    free(code.p);
    free(stamp.p);
    for (size_t i = 0; i < arcs.n; ++i) free(arcs.v[i].name);
    free(arcs.v);
    return rc;
}

static int read_programs(const char *out_dir, Set *want) {
    char path[4096];
    snprintf(path, sizeof path, "%s/recipe.programs", out_dir);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[64];
    while (fgets(line, sizeof line, f)) {
        const uint64_t v = strtoull(line, NULL, 16);
        if (v) set_add(want, v);
    }
    fclose(f);
    set_finish(want);
    return 0;
}

int b4s_shader_prepare(const char *game_root, const char *cache_dir, const char *out_dir, unsigned flags,
                       char *summary, size_t summary_size) {
    if (!out_dir || !*out_dir) {
        say(summary, summary_size, "no output folder");
        return -1;
    }
    mkdir(out_dir, 0755);
    char recipe_report[160] = "", pack_report[256] = "";
    size_t files = 0, programs = 0;
    int kept = 0;
    if (cache_dir && *cache_dir &&
        export_recipe(cache_dir, out_dir, &files, &programs, &kept, summary, summary_size) != 0)
        return -1;
    if (kept)
        snprintf(recipe_report, sizeof recipe_report, "recipe: %zu files kept (the cache holds fewer now)", files);
    else
        snprintf(recipe_report, sizeof recipe_report, "recipe: %zu cache files, %zu programs with SPIR-V", files,
                 programs);
    Set want = {0};
    read_programs(out_dir, &want);
    if (!want.n && !(flags & B4S_SHADER_PREPARE_ALL)) {
        say(summary, summary_size, "%s; no programs to pack yet", recipe_report);
        free(want.v);
        return 0;
    }
    const int rc = build_pack(game_root, out_dir, &want, flags, pack_report, sizeof pack_report);
    free(want.v);
    if (rc < 0) {
        say(summary, summary_size, "%s; %s", recipe_report, pack_report);
        return -1;
    }
    say(summary, summary_size, "%s; %s", recipe_report, pack_report);
    return 0;
}

#if defined(__ANDROID__) && !defined(B4S_SHADER_PREPARE_MAIN)
#include <jni.h>

/* io.github.dezer04.b4s.ShaderPrepare.nativePrepare(String gameRoot, String pkgIndex, String pkgSources,
 * String cacheDir, String outDir, int flags): the summary line, "error: ..." on failure. pkgIndex/pkgSources
 * (B4S_PKG_INDEX / B4S_PKG_FDS's values) open the game's .pkg when pkgfs is not active yet in this process;
 * empty strings read gameRoot's folder. Slow (seconds): call it off the UI thread. */
static const char *utf(JNIEnv *env, jstring s) { return s ? (*env)->GetStringUTFChars(env, s, NULL) : NULL; }
static void unutf(JNIEnv *env, jstring s, const char *c) {
    if (s && c) (*env)->ReleaseStringUTFChars(env, s, c);
}

JNIEXPORT jstring JNICALL Java_io_github_dezer04_b4s_ShaderPrepare_nativePrepare(
    JNIEnv *env, jclass cls, jstring game_root, jstring pkg_index, jstring pkg_sources, jstring cache_dir,
    jstring out_dir, jint flags) {
    (void)cls;
    const char *root = utf(env, game_root), *index = utf(env, pkg_index), *sources = utf(env, pkg_sources),
               *cache = utf(env, cache_dir), *out = utf(env, out_dir);
    char summary[512] = "";
    int rc = 0;
#ifndef B4S_NO_PKGFS
    if (index && *index && !b4s_pkgfs_active() && b4s_pkgfs_init(index, sources ? sources : "") != 0) {
        snprintf(summary, sizeof summary, "cannot open the game's packages (%s)", index);
        rc = -1;
    }
#endif
    if (rc == 0) rc = b4s_shader_prepare(root, cache, out, (unsigned)flags, summary, sizeof summary);
    char text[560];
    snprintf(text, sizeof text, "%s%s", rc ? "error: " : "", summary);
    unutf(env, game_root, root);
    unutf(env, pkg_index, index);
    unutf(env, pkg_sources, sources);
    unutf(env, cache_dir, cache);
    unutf(env, out_dir, out);
    return (*env)->NewStringUTF(env, text);
}

/* B4S, 2026-12-10: ShaderPrepare.nativeCacheReady(): the renderer has loaded its shader cache at this start (warm-up,
 * recipe prebuild and driver cache: gpu/.../vk_pipeline_cache.cpp). Before that the cache folder may be wiped or
 * set aside under a prepare reading it, and the recipe files read. */
int bbgpu_shader_cache_ready(void) __attribute__((weak));

JNIEXPORT jboolean JNICALL Java_io_github_dezer04_b4s_ShaderPrepare_nativeCacheReady(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    return bbgpu_shader_cache_ready && bbgpu_shader_cache_ready() ? JNI_TRUE : JNI_FALSE;
}
#endif

#ifdef B4S_SHADER_PREPARE_MAIN
/* Host test: shader_prepare <game root> <cache dir or -> <out dir> [all] [force] [one] [budget=<seconds>] */
int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s <game root> <cache dir or -> <out dir> [all] [force] [one] [budget=<s>]\n", argv[0]);
        return 2;
    }
    unsigned flags = 0;
    for (int i = 4; i < argc; ++i) {
        if (!strcmp(argv[i], "all")) flags |= B4S_SHADER_PREPARE_ALL;
        if (!strcmp(argv[i], "force")) flags |= B4S_SHADER_PREPARE_FORCE;
        if (!strcmp(argv[i], "one")) flags |= B4S_SHADER_PREPARE_ONE_THREAD;
        if (!strncmp(argv[i], "budget=", 7)) flags |= B4S_SHADER_PREPARE_BUDGET(atoi(argv[i] + 7));
    }
    char summary[512];
    const int rc = b4s_shader_prepare(argv[1], strcmp(argv[2], "-") ? argv[2] : NULL, argv[3], flags, summary,
                                      sizeof summary);
    printf("%s%s\n", rc ? "error: " : "", summary);
    return rc ? 1 : 0;
}
#endif
