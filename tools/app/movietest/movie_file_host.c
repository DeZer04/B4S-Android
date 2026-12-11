/* B4S-Android (GPL-2.0-or-later): runtime/pcport/runtime_file.c on a Linux PC for tools/app/movietest, with the
 * runtime's helpers it calls as stubs, and the file layer's part of the missing-movie test (B4S_MOVIE_MISSING):
 * a missing nativePS4/movie/<name>.mp4 opens, stats and passes access() as a small read-only stand-in with
 * B4S_MOVIE_MISSING=skip (the default; B4S, 2026-12-09: not empty, the game's loader fails a 0-byte file, and an
 * empty movie file gets the stand-in too) and is not found with =off; nothing else changes. No game data. */
#define B4S_NO_PKGFS 1 /* this host test does not link b4s/pkgfs.c */
#include "runtime_file.c"
#include "dedupfs.c" /* B4S_DEDUP, which runtime_file.c calls (no index in this test's folder) */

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

static int file_failures;
#define FCHECK(c, ...) do { if (!(c)) { printf("FAIL (file layer): " __VA_ARGS__); printf("\n"); ++file_failures; } } while (0)

/* `app0`: a game folder with nativePS4/movie/op_01.mp4 (some bytes) and nothing else of interest; `user`: the
 * runtime's user folder. Returns the failures. */
int movie_file_test(const char *app0, const char *user) {
    runtime_file_configure(app0, user);
    const int skip = runtime_file_movie_skip();
    printf("file layer: B4S_MOVIE_MISSING=%s\n", skip ? "skip" : "off");

    static const struct { const char *path; int movie; } names[] = {
        {"/app0/nativePS4/movie/evs000_001_50.mp4", 1}, {"/app0/nativePS4/movie/OP_02.MP4", 1},
        {"nativePS4/movie/end_02.mp4", 1}, {"/hostapp/nativePS4/movie/cs-bg_00.mp4", 1},
        {"/app0//nativePS4/movie/evp000_20.mp4", 1}, {"/app0/nativePS4/movie/RenderTargetTexture_ps4.rtex", 0},
        {"/app0/nativePS4/movie/sub/x.mp4", 0}, {"/app0/nativePS4/movie/.mp4", 0}, {"/app0/nativePS4/rom/x.mp4", 0},
        {"/temp0/nativePS4/movie/x.mp4", 0}, {"/app0/nativePS4/movie/x.mp4.bak", 0}, {NULL, 0}};
    for (int i = 0; names[i].path; ++i)
        FCHECK(runtime_file_is_movie(names[i].path) == names[i].movie, "is_movie(%s) != %d", names[i].path, names[i].movie);
    FCHECK(!runtime_file_is_movie(NULL), "is_movie(NULL)");

    /* A movie that is there: unchanged. */
    int64_t fd = do_open("/app0/nativePS4/movie/op_01.mp4", 0, 0);
    FCHECK(fd >= 3, "open(op_01.mp4) -> %lld", (long long)fd);
    char buffer[64];
    if (fd >= 3) {
        FCHECK(do_read((int)fd, buffer, sizeof buffer) > 0, "read(op_01.mp4)");
        do_close((int)fd);
    }
    GuestStat st;
    FCHECK(do_stat("/app0/nativePS4/movie/op_01.mp4", &st) == 0 && st.size > 0, "stat(op_01.mp4)");

    /* A missing movie. */
    const char *gone = "/app0/nativePS4/movie/evs000_001_50.mp4";
    fd = do_open(gone, 0, 0);
    if (skip) {
        FCHECK(fd >= 3, "skip: open(missing movie) -> %lld, not a descriptor", (long long)fd);
        if (fd >= 3) {
            memset(&st, 0xff, sizeof st);
            FCHECK(do_fstat((int)fd, &st) == 0 && st.size == (int64_t)sizeof(stand_in_text) - 1 &&
                   (st.mode & 0170000) == 0100000, "skip: fstat(missing movie): size %lld mode %o", (long long)st.size,
                   st.mode);
            FCHECK(do_read((int)fd, buffer, sizeof buffer) > 0, "skip: read(missing movie) gives nothing");
            FCHECK(do_lseek((int)fd, 0, 2) == st.size, "skip: lseek(missing movie, end)");
            FCHECK(do_close((int)fd) == 0, "skip: close(missing movie)");
        }
        memset(&st, 0xff, sizeof st);
        FCHECK(do_stat(gone, &st) == 0 && st.size > 0 && (st.mode & 0170000) == 0100000, "skip: stat(missing movie)");
        FCHECK(do_access(gone, 4) == 0, "skip: access(missing movie, R_OK)");
        FCHECK(do_access(gone, 2) == -ENOENT, "skip: access(missing movie, W_OK) is not ENOENT");
        FCHECK(movies_missing >= 1, "skip: not counted");
    } else {
        FCHECK(fd == -ENOENT, "off: open(missing movie) -> %lld, not ENOENT", (long long)fd);
        FCHECK(do_stat(gone, &st) == -ENOENT, "off: stat(missing movie)");
        FCHECK(do_access(gone, 4) == -ENOENT, "off: access(missing movie)");
    }
    /* B4S, 2026-12-09: an empty movie file in the game folder: the stand-in with skip, its own 0 bytes with off. */
    const char *empty = "/app0/nativePS4/movie/empty.mp4";
    fd = do_open(empty, 0, 0);
    FCHECK(fd >= 3, "open(empty movie) -> %lld", (long long)fd);
    if (fd >= 3) {
        memset(&st, 0xff, sizeof st);
        FCHECK(do_fstat((int)fd, &st) == 0 && (skip ? st.size > 0 : st.size == 0), "fstat(empty movie): size %lld",
               (long long)st.size);
        do_close((int)fd);
    }
    memset(&st, 0xff, sizeof st);
    FCHECK(do_stat(empty, &st) == 0 && (skip ? st.size > 0 : st.size == 0), "stat(empty movie): size %lld",
           (long long)st.size);
    /* Writes to the game stay refused; other missing files stay missing. */
    FCHECK(do_open(gone, 2, 0) == -EROFS, "open(missing movie, O_RDWR) is not EROFS");
    FCHECK(do_open("/app0/nativePS4/rom/st/missing.arc", 0, 0) == -ENOENT, "missing .arc is not ENOENT");
    FCHECK(do_open("/app0/nativePS4/movie/missing.rtex", 0, 0) == -ENOENT, "missing .rtex is not ENOENT");
    FCHECK(do_open("/app0/nativePS4/movie/sub/missing.mp4", 0, 0) == -ENOENT, "missing movie in a sub-folder");
    FCHECK(do_stat("/app0/sound/missing.sspr", &st) == -ENOENT, "stat(missing sound)");
    return file_failures;
}
