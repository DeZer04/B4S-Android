/* B4S-Android (GPL-2.0-or-later): the native .pkg reader (runtime/b4s/pkgfs.c) against an extracted game
 * folder, every file byte for byte, on Linux (WSL). Game data stays where it is (read in place).
 *
 *   cc -O2 -I runtime/b4s tools/app/pkgtest/pkgfs_verify.c -lz -lpthread -o pkgfs_verify
 *   ./pkgfs_verify <game.idx> <base.pkg> <update.pkg> <folder> [threads] [path part]
 *
 * game.idx: from `PkgTest index` (the launcher's PkgIndex). For each file of the index: the same size as in
 * the folder; every byte equal, read whole with a chunk size that changes from file to file (4 MiB, 1 MiB + 17,
 * 64 KiB, 100003, 7777, 1 byte for tiny files); then reads at the edges the game's loaders make: around each
 * 64 KiB block boundary of the first and last blocks, the last byte, zero-length, at and past the end, and
 * random pieces. Files in the folder that the index lacks are listed too. Exit 0 when everything matches. */
#include "pkgfs.c"

#include <dirent.h>
#include <stdatomic.h>

static const char *folder;
static const char *only; /* argv[6]: only the paths that contain this */
static const B4sPkgNode **files;
static size_t file_count, next_file;
static pthread_mutex_t next_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic unsigned long long bytes_checked, mismatches, edge_reads;

static void collect(const B4sPkgNode *d, size_t *cap) {
    for (const B4sPkgNode *c = b4s_pkgfs_first_child(d); c; c = b4s_pkgfs_next_sibling(c)) {
        if (b4s_pkgfs_is_dir(c)) {
            collect(c, cap);
            continue;
        }
        if (only && !memmem(c->path, c->path_len, only, strlen(only))) continue;
        if (file_count == *cap) {
            *cap = *cap ? *cap * 2 : 1024;
            files = realloc(files, *cap * sizeof *files);
        }
        files[file_count++] = c;
    }
}

static void bad(const B4sPkgNode *n, const char *what, uint64_t at, long long got, long long want) {
    if (atomic_fetch_add(&mismatches, 1) < 40)
        printf("MISMATCH %.*s: %s at %llu (got %lld, expected %lld)\n", (int)n->path_len, n->path, what,
               (unsigned long long)at, got, want);
}

/* One read through pkgfs against pread of the folder's file. */
static void compare_at(const B4sPkgNode *n, int fd, uint64_t at, size_t len, uint8_t *a, uint8_t *b) {
    const int64_t got = b4s_pkgfs_read(n, a, len, at);
    const uint64_t size = n->size;
    const uint64_t expect = at >= size ? 0 : (len < size - at ? len : size - at);
    if (got < 0 || (uint64_t)got != expect) {
        bad(n, "read length", at, got, (long long)expect);
        return;
    }
    size_t done = 0;
    while (done < expect) {
        const ssize_t k = pread(fd, b + done, expect - done, (off_t)(at + done));
        if (k <= 0) break;
        done += (size_t)k;
    }
    if (done != expect) {
        bad(n, "folder read", at, (long long)done, (long long)expect);
        return;
    }
    if (memcmp(a, b, expect)) {
        size_t i = 0;
        while (a[i] == b[i]) ++i;
        bad(n, "byte", at + i, a[i], b[i]);
    }
}

static void *worker(void *arg) {
    (void)arg;
    const size_t cap = (4u << 20) + 64;
    uint8_t *a = malloc(cap), *b = malloc(cap);
    unsigned seed = 12345;
    for (;;) {
        pthread_mutex_lock(&next_lock);
        const size_t i = next_file++;
        pthread_mutex_unlock(&next_lock);
        if (i >= file_count) break;
        const B4sPkgNode *n = files[i];
        char path[2048];
        snprintf(path, sizeof path, "%s/%.*s", folder, (int)n->path_len, n->path);
        const int fd = open(path, O_RDONLY);
        if (fd < 0) {
            bad(n, "missing from the folder", 0, -1, 0);
            continue;
        }
        struct stat st;
        fstat(fd, &st);
        if ((uint64_t)st.st_size != n->size) {
            bad(n, "size", 0, (long long)n->size, (long long)st.st_size);
            close(fd);
            continue;
        }
        static const size_t chunks[] = {4u << 20, (1u << 20) + 17, 65536, 100003, 7777};
        size_t chunk = chunks[i % 5];
        if (n->size < 4096) chunk = 1 + i % 3;
        for (uint64_t at = 0; at < n->size; at += chunk) compare_at(n, fd, at, chunk, a, b);
        atomic_fetch_add(&bytes_checked, n->size);
        /* the edges */
        const uint64_t bs = 0x10000, s = n->size;
        const uint64_t spots[] = {0, 1, bs - 1, bs, bs + 1, 2 * bs - 3, s ? s - 1 : 0, s, s + 1, s + bs,
                                  s > bs ? s - bs : 0, s > bs + 5 ? s - bs - 5 : 0, (s / bs) * bs, (s / bs) * bs + 1};
        for (size_t k = 0; k < sizeof spots / sizeof *spots; ++k) {
            compare_at(n, fd, spots[k], 1, a, b);
            compare_at(n, fd, spots[k], 70000, a, b);
            compare_at(n, fd, spots[k], 0, a, b);
        }
        for (int k = 0; k < 6 && s; ++k) {
            seed = seed * 1103515245u + 12345u;
            const uint64_t at = ((uint64_t)seed << 16 ^ (uint64_t)(seed >> 7)) % s;
            seed = seed * 1103515245u + 12345u;
            compare_at(n, fd, at, 1 + seed % (3u << 20), a, b);
        }
        atomic_fetch_add(&edge_reads, sizeof spots / sizeof *spots * 3 + 6);
        close(fd);
        if (i % 500 == 0) {
            printf("  %zu/%zu files, %.1f GB\n", i, file_count, atomic_load(&bytes_checked) / 1e9);
            fflush(stdout);
        }
    }
    free(a);
    free(b);
    return NULL;
}

/* Folder files that the index does not have. */
static unsigned long long extra;
static void walk_folder(const char *root, const char *rel) {
    char dirpath[2048];
    snprintf(dirpath, sizeof dirpath, "%s/%s", root, rel);
    DIR *d = opendir(dirpath);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char sub[2048];
        snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", e->d_name);
        char full[4200];
        snprintf(full, sizeof full, "%s/%s", root, sub);
        struct stat st;
        if (stat(full, &st)) continue;
        if (S_ISDIR(st.st_mode)) {
            walk_folder(root, sub);
        } else if (!b4s_pkgfs_lookup(sub)) {
            if (extra++ < 20) printf("only in the folder: %s (%lld bytes)\n", sub, (long long)st.st_size);
        }
    }
    closedir(d);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 5) {
        printf("usage: %s <game.idx> <base.pkg> <update.pkg> <folder> [threads]\n", argv[0]);
        return 2;
    }
    folder = argv[4];
    if (argc > 6) only = argv[6];
    char sources[8192];
    snprintf(sources, sizeof sources, "%s,%s", argv[2], argv[3]);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    if (b4s_pkgfs_init(argv[1], sources)) return 1;
    size_t cap = 0;
    collect(b4s_pkgfs_lookup(""), &cap);
    printf("index: %zu files\n", file_count);
    const int threads = argc > 5 ? atoi(argv[5]) : 4;
    pthread_t t[32];
    for (int i = 0; i < threads && i < 32; ++i) pthread_create(&t[i], NULL, worker, NULL);
    for (int i = 0; i < threads && i < 32; ++i) pthread_join(t[i], NULL);
    walk_folder(folder, "");
    clock_gettime(CLOCK_MONOTONIC, &t1);
    b4s_pkgfs_report();
    printf("%s: %zu files, %.2f GB compared byte for byte, %llu edge reads, %llu mismatches, %llu files only in the "
           "folder; %.0f s\n",
           atomic_load(&mismatches) ? "FAIL" : "PASS", file_count, atomic_load(&bytes_checked) / 1e9,
           (unsigned long long)atomic_load(&edge_reads), (unsigned long long)atomic_load(&mismatches), extra,
           (double)(t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9);
    return atomic_load(&mismatches) ? 1 : 0;
}
