/* B4S-Android (GPL-2.0-or-later): a Linux PC test of the mixed game source (B4S, 2026-12-11; docs/research/
 * mixed-source-2026-12-11.md): runtime/b4s/pkgfs.c with folder layers and runtime/pcport/runtime_file.c serving /app0
 * from them, with made-up data only (no game data) from `PkgTest mixed-selftest <dir>`. Built and run by mixed_run.sh:
 *
 *   mixed_test <mode> <dir>      mode fp (base folder + update .pkg), pf (base .pkg + update folder), ff (two folders),
 *                                pkg (the two packages: the version 1 index, as before), folder (a game folder, no index)
 *
 * For an index mode: the index opens with its sources (B4S_PKG_FDS's escapes for a folder: ',' %2C, '%' %25); every file
 * reads back through b4s_pkgfs_read with its CRC-32 (expected-<mode>.txt) in several read sizes; a folder layer's file
 * has its host path and a package's has none; every folder lists the index's entries, once each (dirs-<mode>.txt). Then
 * the same through runtime_file.c as the game sees /app0: a folder layer's file opens as a host file (stat, fstat, read,
 * lseek, access), a package's as a package file, the folders list merged with no name twice (getdents), the movie path
 * (runtime_file_translate) gives the folder's file, a path in another case still finds it, nothing opens for writing,
 * and with BB_MODS_DIR (mods.txt) a mod file still wins over a folder layer's. "folder" checks the plain game folder
 * mode (no index) the same way. Exit 0 = pass. */
#define B4S_ANDROID 1
#include "runtime_file.c"
#include "dedupfs.c" /* B4S_DEDUP, which runtime_file.c calls (no dedup index in these folders) */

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

#include <zlib.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); ++failures; } } while (0)

typedef struct { char path[512]; uint32_t crc; uint64_t size; char kind; } Want;
static Want wants[512];
static int want_count;
typedef struct { char path[512]; char names[64][128]; int count; } Dir;
static Dir dirs[128];
static int dir_count;
static char root_dir[4096];

static int read_wants(const char *file) {
    FILE *f = fopen(file, "r");
    if (!f) return -1;
    char line[1200];
    while (want_count < 512 && fgets(line, sizeof line, f)) {
        Want *w = &wants[want_count];
        unsigned long long size;
        char kind[4];
        int at = 0;
        if (sscanf(line, "%8x %llu %3s %n", &w->crc, &size, kind, &at) < 3 || !at) continue;
        line[strcspn(line, "\r\n")] = 0;
        snprintf(w->path, sizeof w->path, "%s", line + at);
        w->size = size;
        w->kind = kind[0];
        ++want_count;
    }
    fclose(f);
    return 0;
}

static int read_dirs(const char *file) {
    FILE *f = fopen(file, "r");
    if (!f) return -1;
    char line[16384];
    while (dir_count < 128 && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *colon = strchr(line, ':');
        if (!colon) continue;
        Dir *d = &dirs[dir_count++];
        *colon = 0;
        snprintf(d->path, sizeof d->path, "%.511s", strcmp(line, ".") ? line : "");
        for (char *p = strtok(colon + 1, " "); p && d->count < 64; p = strtok(NULL, " ")) snprintf(d->names[d->count++], 128, "%s", p);
    }
    fclose(f);
    return 0;
}

static uint32_t crc_buf(const void *p, size_t n) { return (uint32_t)crc32(crc32(0, Z_NULL, 0), p, (uInt)n); }

/* ---------------------------------------------------------------------------------------------- pkgfs.c */

static uint32_t pkgfs_crc(const B4sPkgNode *n, size_t chunk) {
    uint8_t *buf = malloc(chunk);
    uLong crc = crc32(0, Z_NULL, 0);
    for (uint64_t at = 0; at < b4s_pkgfs_size(n);) {
        const int64_t k = b4s_pkgfs_read(n, buf, chunk, at);
        if (k <= 0) {
            CHECK(0, "pkgfs read %lld at %llu", (long long)k, (unsigned long long)at);
            break;
        }
        crc = crc32(crc, buf, (uInt)k);
        at += (uint64_t)k;
    }
    free(buf);
    return (uint32_t)crc;
}

static void pkgfs_checks(const char *folder_names[2]) {
    for (int i = 0; i < want_count; ++i) {
        const Want *w = &wants[i];
        const B4sPkgNode *n = b4s_pkgfs_lookup(w->path);
        CHECK(n && !b4s_pkgfs_is_dir(n), "pkgfs: %s not found", w->path);
        if (!n) continue;
        CHECK(b4s_pkgfs_size(n) == w->size, "pkgfs: %s size", w->path);
        const size_t chunks[] = {1 << 20, 65536, 4096, 777};
        for (size_t k = 0; k < sizeof chunks / sizeof *chunks; ++k)
            CHECK(pkgfs_crc(n, chunks[k]) == w->crc, "pkgfs: %s crc with %zu-byte reads", w->path, chunks[k]);
        uint8_t tail[8];
        CHECK(b4s_pkgfs_read(n, tail, sizeof tail, w->size) == 0, "pkgfs: %s read at the end", w->path);
        char host[4200];
        const int in = b4s_pkgfs_host_path(n, host, sizeof host);
        CHECK(in == (w->kind == 'F') && b4s_pkgfs_in_folder(n) == in, "pkgfs: %s in a %s layer", w->path, in ? "folder" : "package");
        if (in) {
            int under = 0;
            for (int f = 0; f < 2; ++f) {
                char want[4200];
                if (!folder_names[f]) continue;
                snprintf(want, sizeof want, "%s/%s/%s", root_dir, folder_names[f], w->path);
                under |= !strcmp(host, want);
            }
            struct stat st;
            CHECK(under && !stat(host, &st) && (uint64_t)st.st_size == w->size, "pkgfs: %s host path %s", w->path, host);
            char small[8];
            CHECK(!b4s_pkgfs_host_path(n, small, sizeof small), "pkgfs: a host path that does not fit is refused");
        }
    }
    int files = 0;
    for (int i = 0; i < dir_count; ++i) {
        const Dir *d = &dirs[i];
        const B4sPkgNode *n = b4s_pkgfs_lookup(d->path);
        CHECK(n && b4s_pkgfs_is_dir(n), "pkgfs: folder %s", d->path);
        int k = 0;
        for (const B4sPkgNode *c = b4s_pkgfs_first_child(n); c; c = b4s_pkgfs_next_sibling(c), ++k) {
            size_t len;
            const char *name = b4s_pkgfs_name(c, &len);
            CHECK(k < d->count && strlen(d->names[k]) == len && !memcmp(d->names[k], name, len), "pkgfs: %s entry %d %.*s", d->path, k,
                  (int)len, name);
            files += !b4s_pkgfs_is_dir(c);
        }
        CHECK(k == d->count, "pkgfs: %s has %d entries, %d expected", d->path, k, d->count);
    }
    CHECK(files == want_count, "pkgfs: %d files listed, %d expected", files, want_count);
}

/* ------------------------------------------------------------------------------------------ runtime_file.c */

static uint32_t file_crc(int fd, uint64_t size) {
    uint8_t *buf = malloc(size ? size : 1);
    uint64_t at = 0;
    while (at < size) {
        const int64_t k = do_read(fd, buf + at, size - at > 70001 ? 70001 : size - at);
        if (k <= 0) break;
        at += (uint64_t)k;
    }
    const uint32_t c = at == size ? crc_buf(buf, size) : 0xFFFFFFFFu;
    free(buf);
    return c;
}

static int listing(const char *guest, char names[][128], int max) {
    const int64_t fd = do_open(guest, 0x20000, 0);
    if (fd < 3) return -1;
    char buf[8192];
    int count = 0;
    for (;;) {
        const int64_t n = do_getdents((int)fd, buf, sizeof buf, NULL);
        if (n <= 0) break;
        for (int64_t at = 0; at < n;) {
            uint16_t reclen;
            memcpy(&reclen, buf + at + 4, 2);
            const int len = (unsigned char)buf[at + 7];
            if (!(len == 1 && buf[at + 8] == '.') && !(len == 2 && buf[at + 8] == '.' && buf[at + 9] == '.') && count < max) {
                memcpy(names[count], buf + at + 8, (size_t)len);
                names[count++][len] = 0;
            }
            at += reclen;
        }
    }
    do_close((int)fd);
    return count;
}

static int cmp_name(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static void file_checks(int indexed, const char *mod_crc_line) {
    char guest[700];
    for (int i = 0; i < want_count; ++i) {
        const Want *w = &wants[i];
        snprintf(guest, sizeof guest, "/app0/%s", w->path);
        uint32_t want_crc = w->crc;
        uint64_t want_size = w->size;
        int modded = 0;
        if (mod_crc_line && !strcmp(w->path, "nativePS4/rom/a.arc")) {
            unsigned c;
            unsigned long long s;
            if (sscanf(mod_crc_line, "%8x %llu", &c, &s) == 2) want_crc = c, want_size = s, modded = 1;
        }
        const int64_t fd = do_open(guest, 0, 0);
        CHECK(fd >= 3, "open(%s) -> %lld", guest, (long long)fd);
        if (fd < 3) continue;
        const File *f = &files[fd];
        if (indexed && !modded) {
            CHECK(w->kind == 'F' ? f->host >= 0 && !f->pk : f->pk && f->host < 0, "open(%s): served as a %s", guest,
                  w->kind == 'F' ? "host file (folder layer)" : "package file");
        }
        GuestStat st;
        CHECK(do_fstat((int)fd, &st) == 0 && (uint64_t)st.size == want_size, "fstat(%s) size %lld", guest, (long long)st.size);
        CHECK(file_crc((int)fd, want_size) == want_crc, "read(%s): crc", guest);
        CHECK(do_lseek((int)fd, 0, 2) == (int64_t)want_size, "lseek(%s, end)", guest);
        CHECK(do_close((int)fd) == 0, "close(%s)", guest);
        CHECK(do_stat(guest, &st) == 0 && (uint64_t)st.size == want_size && (st.mode & 0170000) == 0100000, "stat(%s)", guest);
        CHECK(do_access(guest, 4) == 0, "access(%s, R_OK)", guest);
        CHECK(do_open(guest, 1, 0) == -EROFS, "open(%s) for writing is refused", guest);
        char host[1024];
        CHECK(runtime_file_translate(guest, host, sizeof host) == 0, "translate(%s)", guest);
        if (indexed && w->kind == 'F' && !modded) {
            const B4sPkgNode *n = b4s_pkgfs_lookup(w->path);
            char want[4200];
            CHECK(n && b4s_pkgfs_host_path(n, want, sizeof want) && !strcmp(host, want), "translate(%s) = %s: the folder's file", guest,
                  host);
        } else if (indexed && !modded) {
            CHECK(strstr(host, "/app0/") != NULL, "translate(%s) = %s: under --app0", guest, host);
        }
    }
    for (int i = 0; i < dir_count; ++i) {
        const Dir *d = &dirs[i];
        snprintf(guest, sizeof guest, "/app0/%s", d->path);
        static char got[64][128];
        const int n = listing(d->path[0] ? guest : "/app0", got, 64);
        CHECK(n == d->count, "getdents(%s): %d entries, %d expected", guest, n, d->count);
        if (n != d->count) continue;
        if (!indexed) {
            /* a host folder lists in its own order: compared as sets */
            static char want[64][128];
            memcpy(want, d->names, sizeof want);
            qsort(want, (size_t)n, 128, cmp_name);
            qsort(got, (size_t)n, 128, cmp_name);
            for (int k = 0; k < n; ++k) CHECK(!strcmp(want[k], got[k]), "getdents(%s): %s / %s", guest, want[k], got[k]);
        } else {
            for (int k = 0; k < n; ++k) CHECK(!strcmp(d->names[k], got[k]), "getdents(%s) entry %d: %s, expected %s", guest, k, got[k],
                                               d->names[k]);
        }
        for (int a = 0; a < n; ++a)
            for (int b = a + 1; b < n; ++b) CHECK(strcmp(got[a], got[b]), "getdents(%s): %s twice", guest, got[a]);
    }
    /* another case, a missing file */
    int64_t fd = do_open("/app0/NATIVEPS4/ROM/A.ARC", 0, 0);
    CHECK(fd >= 3, "open of a path in another case");
    if (fd >= 3) do_close((int)fd);
    CHECK(do_open("/app0/nativePS4/rom/none.arc", 0, 0) == -ENOENT, "a missing file is not found");
    GuestStat st;
    CHECK(do_stat("/app0/nativePS4/rom/none.arc", &st) == -ENOENT, "stat of a missing file");
}

/* The plain game folder mode: the expectations from expected-folder.txt, each folder's entries from the folder itself. */
static void folder_dirs(const char *root, const char *rel) {
    char path[4200];
    snprintf(path, sizeof path, "%s%s%s", root, rel[0] ? "/" : "", rel);
    DIR *d = opendir(path);
    if (!d || dir_count >= 128) {
        if (d) closedir(d);
        return;
    }
    Dir *x = &dirs[dir_count++];
    snprintf(x->path, sizeof x->path, "%s", rel);
    char subs[64][256];
    int nsub = 0;
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || x->count >= 64) continue;
        snprintf(x->names[x->count++], 128, "%.127s", e->d_name);
        char child[4600];
        struct stat st;
        snprintf(child, sizeof child, "%.4199s/%.255s", path, e->d_name);
        if (!stat(child, &st) && S_ISDIR(st.st_mode) && nsub < 64)
            snprintf(subs[nsub++], 256, "%.120s%s%.120s", rel, rel[0] ? "/" : "", e->d_name);
    }
    closedir(d);
    for (int i = 0; i < nsub; ++i) folder_dirs(root, subs[i]);
}

static int read_text(const char *path, char *out, size_t size) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    const size_t n = fread(out, 1, size - 1, f);
    fclose(f);
    out[n] = 0;
    out[strcspn(out, "\r\n")] = 0;
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 3) {
        printf("usage: %s fp|pf|ff|pkg|folder <dir>\n", argv[0]);
        return 2;
    }
    const char *mode = argv[1];
    if (!realpath(argv[2], root_dir)) return 2;
    char path[4400], user[4400];
    snprintf(path, sizeof path, "%s/expected-%s.txt", root_dir, mode);
    if (read_wants(path) || !want_count) {
        printf("no %s\n", path);
        return 2;
    }
    const char *base_dir = "base, folder 100%", *upd_dir = "CUSA01159-patch";
    snprintf(user, sizeof user, "%s/user-%s", root_dir, mode);
    mkdir(user, 0755);
    const char *mods = getenv("BB_MODS_DIR");
    char mod_line[256] = "";
    if (mods && *mods) {
        snprintf(path, sizeof path, "%s/mods.txt", root_dir);
        if (read_text(path, mod_line, sizeof mod_line)) return 2;
    }
    if (!strcmp(mode, "folder")) {
        /* the game folder as /app0, no index (pkgfs inactive): as before */
        snprintf(path, sizeof path, "%s/%s", root_dir, base_dir);
        folder_dirs(path, "");
        runtime_file_configure(path, user);
        /* loader.c's call: the launcher's source line is printed, and without B4S_PKG_INDEX nothing else happens */
        setenv("B4S_GAME_SOURCE", "folder 01.02 (test)", 1);
        unsetenv("B4S_PKG_INDEX");
        CHECK(b4s_pkgfs_init_from_env() == 0 && !b4s_pkgfs_active(), "no index: pkgfs inactive");
        file_checks(0, mod_line[0] ? mod_line : NULL);
    } else {
        snprintf(path, sizeof path, "%s/dirs-%s.txt", root_dir, mode);
        if (read_dirs(path)) return 2;
        /* B4S_PKG_FDS from sources-<mode>.txt, {DIR} the test folder */
        char tmpl[2048], sources[8192] = "";
        snprintf(path, sizeof path, "%s/sources-%s.txt", root_dir, mode);
        if (read_text(path, tmpl, sizeof tmpl)) return 2;
        size_t at = 0;
        for (const char *p = tmpl; *p && at < sizeof sources - 1;) {
            if (!strncmp(p, "{DIR}", 5)) {
                at += (size_t)snprintf(sources + at, sizeof sources - at, "%s", root_dir);
                p += 5;
            } else {
                sources[at++] = *p++;
            }
        }
        sources[at] = 0;
        snprintf(path, sizeof path, "%s/%s", root_dir, !strcmp(mode, "pkg") ? "game.idx" : "");
        if (strcmp(mode, "pkg")) snprintf(path, sizeof path, "%s/mixed-%s.idx", root_dir, mode);
        CHECK(b4s_pkgfs_init(path, sources) == 0, "init %s with %s", path, sources);
        if (!b4s_pkgfs_active()) return 1;
        const char *folders[2] = {!strcmp(mode, "fp") || !strcmp(mode, "ff") ? base_dir : NULL,
                                  !strcmp(mode, "pf") || !strcmp(mode, "ff") ? upd_dir : NULL};
        pkgfs_checks(folders);
        snprintf(path, sizeof path, "%s/app0", root_dir);
        runtime_file_configure(path, user);
        file_checks(1, mod_line[0] ? mod_line : NULL);
        b4s_pkgfs_report();
    }
    printf("%s %s%s: %d files, %d folders, %d failures\n", failures ? "FAIL" : "PASS", mode, mod_line[0] ? " (BB_MODS_DIR)" : "",
           want_count, dir_count, failures);
    return failures ? 1 : 0;
}
