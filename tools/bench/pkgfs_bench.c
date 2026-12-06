/* B4S-Android (GPL-2.0-or-later): how fast runtime/b4s/pkgfs.c serves scene loads from the player's .pkg files,
 * phase by phase, on a PC (Linux or WSL). The packages and the game folder are read in place; nothing of the
 * game is copied anywhere (docs/research/pkg-fast-read.md).
 *
 *   tools/bench/pkgfs_bench.sh            builds this (with and without libdeflate) and runs the comparison
 *   pkgfs_bench <game.idx> <base.pkg> <update.pkg> <scenes.txt> [options]
 *     --scene NAME     only this scene (default: all, in file order)
 *     --mem            serve the package reads from memory (the ranges a scene needs are read before it starts):
 *                      the CPU cost alone, as on a phone whose page cache holds the package
 *     --folder DIR     replay the same reads on the extracted game folder instead (pread): the speed to reach
 *     --repeat N       run the scene list N times (a disk cache fills in the first round)
 *     --trace LOG      replay the "pkgfs trace:" lines of a game.log (B4S_PKG_TRACE=1) instead of the scenes,
 *                      one thread per game thread, each in its own order
 *     --think MS       the loader works MS ms of CPU per MB it read before its next read (the game parses and
 *                      unpacks what it loaded; on the phone ~95 % of a load's time is outside the read calls),
 *                      which read-ahead can overlap
 *
 * The pkgfs settings come from the environment (B4S_PKG_INFLATE, _THREADS, _RAM_CACHE_MB, _READAHEAD_KB,
 * _DISK_CACHE, ...); B4S_PKG_STATS is forced on so that each scene gets its phase split.
 *
 * Scenes file: "scene <name>", then "file <path in the game> [MB at most]" lines (read in order by one loader
 * thread the way MT Framework's archive loader does: a 16-byte header, an 8 KB table, then pieces of 32-256 KB
 * in order) and "stream <path> <KB per read> <reads per second>" lines (another thread reading that file in
 * order at that pace while the loader works: a movie or music). */
#define _GNU_SOURCE
#define PKGFS_PREAD bench_pread
#include <sys/types.h>
#include <unistd.h>
static ssize_t bench_pread(int fd, void *buf, size_t n, off_t off);
#include "pkgfs.c"

#include <sys/resource.h>

/* ---- packages from memory (--mem) ---- */
#define CHUNK_BITS 20
static int mem_mode;
static uint8_t **chunks[16];
static uint64_t chunk_count[16], mem_misses;

static ssize_t bench_pread(int fd, void *buf, size_t n, off_t off) {
    if (mem_mode) {
        for (uint32_t li = 0; li < layer_count; ++li) {
            if (layers[li].fd != fd) continue;
            uint8_t *out = buf;
            size_t done = 0;
            while (done < n) {
                const uint64_t at = (uint64_t)off + done, c = at >> CHUNK_BITS;
                if (c >= chunk_count[li] || !chunks[li][c]) break;
                const size_t in = (size_t)(at & ((1u << CHUNK_BITS) - 1));
                size_t k = (1u << CHUNK_BITS) - in;
                if (k > n - done) k = n - done;
                memcpy(out + done, chunks[li][c] + in, k);
                done += k;
            }
            if (done == n) return (ssize_t)n;
            __atomic_add_fetch(&mem_misses, 1, __ATOMIC_RELAXED);
            break;
        }
    }
    return pread(fd, buf, n, off);
}

/* The package bytes a file needs, into memory. */
static void preload(const B4sPkgNode *n, uint64_t limit) {
    const Layer *l = &layers[n->layer];
    const uint32_t li = n->layer;
    if (!chunks[li]) {
        chunk_count[li] = (l->pkg_size >> CHUNK_BITS) + 1;
        chunks[li] = calloc(chunk_count[li], sizeof *chunks[li]);
    }
    uint64_t size = n->size < limit ? n->size : limit, a, e;
    if (n->entry_offset >= 0) {
        a = (uint64_t)n->entry_offset;
        e = a + size;
    } else {
        const uint32_t first = (uint32_t)n->first_block, last = (uint32_t)((n->first_block * (uint64_t)l->bs + size + l->bs - 1) / l->bs);
        a = l->pfs_off + ((l->pfsc_off + map_at(l, first)) & ~(uint64_t)(SECTOR - 1));
        e = l->pfs_off + ((l->pfsc_off + map_at(l, last < l->blocks ? last : l->blocks) + 2 * SECTOR) & ~(uint64_t)(SECTOR - 1));
        e += l->bs; /* a block before an alignment gap is read whole */
    }
    if (e > l->pkg_size) e = l->pkg_size;
    for (uint64_t c = a >> CHUNK_BITS; c <= (e - 1) >> CHUNK_BITS && c < chunk_count[li]; ++c) {
        if (chunks[li][c]) continue;
        uint8_t *p = malloc(1u << CHUNK_BITS);
        const uint64_t at = c << CHUNK_BITS;
        const size_t want = at + (1u << CHUNK_BITS) <= l->pkg_size ? (1u << CHUNK_BITS) : (size_t)(l->pkg_size - at);
        if (!p || pread_full(l->fd, p, want, at)) {
            free(p);
            continue;
        }
        chunks[li][c] = p;
    }
}

/* ---- scenes ---- */
typedef struct {
    char path[256];
    uint64_t limit;
    int stream_kb, stream_rate; /* stream line: KB per read, reads per second */
} Item;
typedef struct {
    char name[64];
    Item items[64];
    int count;
} Scene;
static Scene scenes[16];
static int scene_count;
static const char *folder;

static int load_scenes(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char a[32], b[256];
        double mb = 0;
        int kb = 0, rate = 0;
        const int k = sscanf(line, "%31s %255s %lf %d", a, b, &mb, &rate);
        if (k < 2 || a[0] == '#') continue;
        if (!strcmp(a, "scene") && scene_count < 16) {
            snprintf(scenes[scene_count++].name, sizeof scenes[0].name, "%.63s", b);
            continue;
        }
        if (!scene_count) continue;
        Scene *s = &scenes[scene_count - 1];
        if (s->count >= 64) continue;
        Item *it = &s->items[s->count++];
        memset(it, 0, sizeof *it);
        snprintf(it->path, sizeof it->path, "%s", b);
        it->limit = UINT64_MAX;
        if (!strcmp(a, "file") && k >= 3 && mb > 0) it->limit = (uint64_t)(mb * 1048576);
        if (!strcmp(a, "stream")) {
            kb = (int)mb;
            it->stream_kb = kb > 0 ? kb : 64;
            it->stream_rate = k >= 4 && rate > 0 ? rate : 16;
        }
    }
    fclose(f);
    return 0;
}

/* One read, through pkgfs or the folder. */
typedef struct {
    const B4sPkgNode *node;
    int fd;
} Src;
static int open_src(const char *path, Src *s) {
    s->node = NULL;
    s->fd = -1;
    if (folder) {
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", folder, path);
        s->fd = open(p, O_RDONLY | O_CLOEXEC);
        return s->fd < 0 ? -1 : 0;
    }
    s->node = b4s_pkgfs_lookup(path);
    return s->node && !b4s_pkgfs_is_dir(s->node) ? 0 : -1;
}
static uint64_t src_size(const Src *s) {
    if (s->node) return b4s_pkgfs_size(s->node);
    struct stat stt;
    return fstat(s->fd, &stt) ? 0 : (uint64_t)stt.st_size;
}
static int64_t src_read(const Src *s, void *buf, uint64_t n, uint64_t off) {
    if (s->node) return b4s_pkgfs_read(s->node, buf, n, off);
    const ssize_t r = pread(s->fd, buf, n, (off_t)off);
    return r < 0 ? -errno : r;
}
static void close_src(Src *s) {
    if (s->fd >= 0) close(s->fd);
}

static uint64_t scene_reads, scene_bytes;
static double think_ms_per_mb;

/* The game's own work on what it read: a busy loop of the given length. */
static void think(uint64_t bytes) {
    if (think_ms_per_mb <= 0) return;
    const uint64_t until = mono_ns() + (uint64_t)(think_ms_per_mb * 1e6 * (bytes / 1048576.0));
    volatile uint64_t x = 0;
    while (mono_ns() < until)
        for (int i = 0; i < 256; ++i) x += (uint64_t)i * 2654435761u;
}
static volatile int stream_stop;

/* MT Framework's archive loader, roughly: header, table, then pieces of 32-256 KB in order. */
static void load_file(const Item *it, uint8_t *buf) {
    Src s;
    if (open_src(it->path, &s)) {
        printf("  (missing: %s)\n", it->path);
        return;
    }
    const uint64_t size = src_size(&s), end = size < it->limit ? size : it->limit;
    static unsigned seed = 12345;
    uint64_t at = 0;
    int step = 0;
    while (at < end) {
        uint64_t n;
        if (step == 0) n = 16;
        else if (step == 1) n = 8192;
        else {
            seed = seed * 1103515245u + 12345u;
            n = 32768 + (seed >> 8) % (229377);
        }
        ++step;
        if (n > end - at) n = end - at;
        const int64_t r = src_read(&s, buf, n, at);
        if (r <= 0) {
            printf("  read failed: %s at %llu (%lld)\n", it->path, (unsigned long long)at, (long long)r);
            break;
        }
        ++scene_reads;
        scene_bytes += (uint64_t)r;
        at += (uint64_t)r;
        think((uint64_t)r);
    }
    close_src(&s);
}

static void *stream_main(void *arg) {
    const Item *it = arg;
    Src s;
    if (open_src(it->path, &s)) {
        printf("  (missing stream: %s)\n", it->path);
        return NULL;
    }
    const uint64_t size = src_size(&s), piece = (uint64_t)it->stream_kb * 1024;
    uint8_t *buf = malloc(piece);
    uint64_t at = 0;
    const uint64_t gap = 1000000000ull / (uint64_t)it->stream_rate;
    uint64_t next = mono_ns();
    while (!stream_stop && at < size) {
        const int64_t r = src_read(&s, buf, piece, at);
        if (r <= 0) break;
        at += (uint64_t)r;
        __atomic_add_fetch(&scene_bytes, (uint64_t)r, __ATOMIC_RELAXED);
        next += gap;
        const uint64_t now = mono_ns();
        if (next > now) {
            struct timespec ts = {(time_t)((next - now) / 1000000000ull), (long)((next - now) % 1000000000ull)};
            nanosleep(&ts, NULL);
        }
    }
    free(buf);
    close_src(&s);
    return NULL;
}

static double cpu_s(void) {
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    return u.ru_utime.tv_sec + u.ru_stime.tv_sec + (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
}

static void report(const char *name, int round, double wall_ms, double cpu, const Stats *d) {
    const double mb = scene_bytes / 1e6;
    printf("RESULT %s round %d: %.1f MB, %llu reads, %.0f ms (%.0f MB/s), CPU %.0f ms", name, round, mb,
           (unsigned long long)scene_reads, wall_ms, wall_ms > 0 ? mb / (wall_ms / 1e3) : 0.0, cpu * 1e3);
    if (!folder)
        printf("; read calls %.0f ms; I/O %.0f ms (%.1f MB, %llu preads), AES %.0f ms, inflate %.0f ms (%llu blocks), "
               "disk cache %.0f ms; RAM hits %llu, misses %llu, waits %llu; read-ahead %llu (%llu used); disk cache hits "
               "%llu, written %llu, dropped %llu, evicted %llu; parallel %llu (%llu pieces by the pool)",
               d->read_ns / 1e6, d->io_ns / 1e6, d->io_bytes / 1e6, (unsigned long long)d->io_calls, d->xts_ns / 1e6,
               d->infl_ns / 1e6, (unsigned long long)d->infl_blocks, d->dc_read_ns / 1e6, (unsigned long long)d->ram_hits,
               (unsigned long long)d->ram_misses, (unsigned long long)d->ram_waits, (unsigned long long)d->ra_blocks,
               (unsigned long long)d->ra_used, (unsigned long long)d->dc_hits, (unsigned long long)d->dc_writes,
               (unsigned long long)d->dc_drops, (unsigned long long)d->dc_evicted, (unsigned long long)d->par_runs,
               (unsigned long long)d->par_helped);
    printf("\n");
}

/* The RAM cache emptied between scenes (a scene load does not find the last one's blocks), the disk cache kept. */
static void forget_ram(void) {
    for (uint32_t i = 0; i < (1u << set_bits); ++i) {
        pthread_mutex_lock(&sets[i].lock);
        for (unsigned k = 0; k < WAYS; ++k)
            if (sets[i].way[k].state == W_READY) sets[i].way[k].state = W_EMPTY;
        pthread_mutex_unlock(&sets[i].lock);
    }
    if (node_end) memset(node_end, 0, node_count * sizeof *node_end);
    if (node_ra) memset(node_ra, 0, node_count * sizeof *node_ra);
}

static void wait_writer(void) {
    for (int i = 0; i < 400; ++i) {
        pthread_mutex_lock(&house_lock);
        const int empty = dq_head == dq_tail;
        pthread_mutex_unlock(&house_lock);
        if (empty) break;
        usleep(5000);
    }
}

static void run_scene(const Scene *sc, int round) {
    uint8_t *buf = malloc(256 * 1024 + 64);
    if (!folder) {
        forget_ram();
        if (mem_mode)
            for (int i = 0; i < sc->count; ++i) {
                const B4sPkgNode *n = b4s_pkgfs_lookup(sc->items[i].path);
                if (n) preload(n, sc->items[i].stream_kb ? UINT64_MAX : sc->items[i].limit);
            }
    }
    Stats a, b, d;
    stats_snapshot(&a);
    scene_reads = scene_bytes = 0;
    stream_stop = 0;
    pthread_t streams[8];
    int ns = 0;
    const double c0 = cpu_s();
    const uint64_t t0 = mono_ns();
    for (int i = 0; i < sc->count && ns < 8; ++i)
        if (sc->items[i].stream_kb && !pthread_create(&streams[ns], NULL, stream_main, (void *)&sc->items[i])) ++ns;
    for (int i = 0; i < sc->count; ++i)
        if (!sc->items[i].stream_kb) load_file(&sc->items[i], buf);
    const uint64_t t1 = mono_ns();
    stream_stop = 1;
    for (int i = 0; i < ns; ++i) pthread_join(streams[i], NULL);
    const double c1 = cpu_s();
    if (!folder) wait_writer();
    stats_snapshot(&b);
    stats_delta(&b, &a, &d);
    report(sc->name, round, (t1 - t0) / 1e6, c1 - c0, &d);
    free(buf);
}

/* ---- trace replay ---- */
typedef struct {
    long tid;
    char (*path)[256];
    uint64_t *off, *size;
    size_t n, cap;
} Lane;
static Lane lanes[64];
static int lane_count;

static void *lane_main(void *arg) {
    Lane *l = arg;
    uint8_t *buf = NULL;
    size_t cap = 0;
    for (size_t i = 0; i < l->n; ++i) {
        if (l->size[i] > cap) {
            free(buf);
            cap = l->size[i];
            buf = malloc(cap);
        }
        Src s;
        if (open_src(l->path[i], &s)) continue;
        const int64_t r = src_read(&s, buf, l->size[i], l->off[i]);
        close_src(&s);
        if (r > 0) {
            __atomic_add_fetch(&scene_bytes, (uint64_t)r, __ATOMIC_RELAXED);
            __atomic_add_fetch(&scene_reads, 1, __ATOMIC_RELAXED);
        }
    }
    free(buf);
    return NULL;
}

static int load_trace(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        const char *p = strstr(line, "pkgfs trace: ");
        if (!p) continue;
        long tid;
        char file[256];
        unsigned long long off, size;
        if (sscanf(p + 13, "%ld %255s %llu %llu", &tid, file, &off, &size) != 4) continue;
        int k = 0;
        while (k < lane_count && lanes[k].tid != tid) ++k;
        if (k == lane_count) {
            if (lane_count == 64) continue;
            lanes[lane_count++].tid = tid;
        }
        Lane *l = &lanes[k];
        if (l->n == l->cap) {
            l->cap = l->cap ? l->cap * 2 : 1024;
            l->path = realloc(l->path, l->cap * sizeof *l->path);
            l->off = realloc(l->off, l->cap * sizeof *l->off);
            l->size = realloc(l->size, l->cap * sizeof *l->size);
        }
        snprintf(l->path[l->n], 256, "%s", file);
        l->off[l->n] = off;
        l->size[l->n] = size;
        ++l->n;
    }
    fclose(f);
    return lane_count ? 0 : -1;
}

static void run_trace(int round) {
    if (!folder) {
        forget_ram();
        if (mem_mode)
            for (int k = 0; k < lane_count; ++k)
                for (size_t i = 0; i < lanes[k].n; ++i) {
                    const B4sPkgNode *n = b4s_pkgfs_lookup(lanes[k].path[i]);
                    if (n) preload(n, UINT64_MAX);
                }
    }
    Stats a, b, d;
    stats_snapshot(&a);
    scene_reads = scene_bytes = 0;
    const double c0 = cpu_s();
    const uint64_t t0 = mono_ns();
    pthread_t t[64];
    for (int k = 0; k < lane_count; ++k) pthread_create(&t[k], NULL, lane_main, &lanes[k]);
    for (int k = 0; k < lane_count; ++k) pthread_join(t[k], NULL);
    const uint64_t t1 = mono_ns();
    const double c1 = cpu_s();
    if (!folder) wait_writer();
    stats_snapshot(&b);
    stats_delta(&b, &a, &d);
    report("trace", round, (t1 - t0) / 1e6, c1 - c0, &d);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 5) {
        printf("usage: %s <game.idx> <base.pkg> <update.pkg> <scenes.txt> [--scene N] [--mem] [--folder DIR] "
               "[--repeat N] [--trace game.log]\n", argv[0]);
        return 2;
    }
    const char *only = NULL, *trace = NULL;
    int repeat = 1;
    for (int i = 5; i < argc; ++i) {
        if (!strcmp(argv[i], "--mem")) mem_mode = 1;
        else if (!strcmp(argv[i], "--scene") && i + 1 < argc) only = argv[++i];
        else if (!strcmp(argv[i], "--folder") && i + 1 < argc) folder = argv[++i];
        else if (!strcmp(argv[i], "--repeat") && i + 1 < argc) repeat = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--trace") && i + 1 < argc) trace = argv[++i];
        else if (!strcmp(argv[i], "--think") && i + 1 < argc) think_ms_per_mb = atof(argv[++i]);
    }
    setenv("B4S_PKG_STATS", "1", 1);
    char sources[8400];
    snprintf(sources, sizeof sources, "%s,%s", argv[2], argv[3]);
    const int mem = mem_mode;
    mem_mode = 0; /* the start's checks read the packages */
    if (b4s_pkgfs_init(argv[1], sources)) return 1;
    mem_mode = mem;
    if (trace ? load_trace(trace) : load_scenes(argv[4])) {
        printf("cannot read %s\n", trace ? trace : argv[4]);
        return 2;
    }
    printf("CONFIG %s%s inflate=%s threads=%d ram=%uMB(%s) readahead=%uKB disk=%s think=%.0fms/MB\n", folder ? "folder " : "pkg ",
           mem_mode ? "mem" : "file", inflate_name(), pool_threads, cfg.ram_mb, cfg.ram_all ? "all" : "partial", cfg.ra_kb,
           dc_on ? cfg.dc_dir : "off", think_ms_per_mb);
    for (int r = 1; r <= repeat; ++r) {
        if (trace) {
            run_trace(r);
            continue;
        }
        for (int i = 0; i < scene_count; ++i)
            if (!only || !strcmp(only, scenes[i].name)) run_scene(&scenes[i], r);
    }
    if (mem_misses) printf("(memory mode: %llu package reads not preloaded)\n", (unsigned long long)mem_misses);
    if (A_LD(dc_on)) dc_flush();
    return 0;
}
