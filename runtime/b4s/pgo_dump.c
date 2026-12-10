/* B4S-Android (GPL-2.0-or-later): the counters of an instrumented libmain.so (B4S, 2026-12-10). Built only with
 * B4S_PGO=generate (runtime/CMakeLists.txt); docs/research/pgo-thinlto-2026-12-10.md has the whole flow.
 *
 * Where: <B4S_PRIVATE_DIR>/pgo, the app's own files folder (GameActivity sets it to getFilesDir()), one file per session,
 * libmain-<date>-<time>-<pid>.profraw. "Kirim Log" puts the newest sessions into the zip testers send
 * (LogShare.makeZip, BuildConfig.PGO). Only the newest PGO_KEEP sessions stay. The file holds the profile runtime's
 * counters of libmain's own functions and their names: no personal data, no game data.
 *
 * When: the app is killed rather than exited (Android, a swipe from recents, the bench's force-stop), and its clean ends
 * are _Exit(0) (the SDL quit, gpu/shim/bbgpu.cpp) and _exit(0) (runtime_restart, b4s/loader.c), which skip the profile
 * runtime's own write at exit. So:
 *  - a thread ("bb:pgo": a background role in b4s/thread_placement.c) writes the counters every 30 s;
 *  - exit(0), _exit(0) and _Exit(0) write them a last time: the linker sends those calls here (--wrap, set with this
 *    file in runtime/CMakeLists.txt), so loader.c and bbgpu.cpp stay as in the other builds. Other exit codes (a
 *    fatal signal, the watchdog) do not write: the last periodic file stands;
 *  - adb (tools/phone/pgo_collect.sh, the owner's phone): the file <B4S_WORKDIR>/pgo/dump-now (/sdcard/B4S/pgo) asks for
 *    a write at once and a copy in that folder, which adb can read for a release-signed, non-debuggable app (the
 *    private folder would need run-as); the thread deletes dump-now when done.
 * The counters are cumulative, so each write holds the whole session so far. Each write goes to a fresh .tmp that is
 * then renamed over the file, never in place: written in place, the profile runtime merged every write into the file
 * (Utage 9c08a59: in a 23-minute run the boot counted 47 times), and a log zip made during a write would take half a
 * file. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* compiler-rt's profile runtime (libclang_rt.profile, linked by -fprofile-generate). */
int __llvm_profile_write_file(void);
int __llvm_profile_dump(void); /* writes, then marks the profile written: the runtime's write at exit is skipped */
void __llvm_profile_set_filename(const char *name);

void b4s_pgo_start(void);

#define PGO_KEEP 6 /* sessions kept in the private folder, this one included */

static char pgo_file[1024], pgo_tmp[1040], pgo_trigger[1040], pgo_copy[1040];
static pthread_mutex_t pgo_lock = PTHREAD_MUTEX_INITIALIZER;
static pid_t pgo_pid; /* 0 until b4s_pgo_start; a forked child never writes */
static int pgo_done;  /* the last write (at a clean exit) happened */

static double pgo_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

/* A copy through a .tmp and a rename, as the file itself. */
static int pgo_copy_file(const char *from, const char *to) {
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", to);
    const int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0) return -1;
    const int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0) {
        close(in);
        return -1;
    }
    static char buf[1 << 16];
    ssize_t n;
    int ok = 1;
    while ((n = read(in, buf, sizeof buf)) > 0) {
        if (write(out, buf, (size_t)n) != n) {
            ok = 0;
            break;
        }
    }
    close(in);
    if (close(out) != 0 || n < 0 || !ok) {
        unlink(tmp);
        return -1;
    }
    return rename(tmp, to);
}

/* With pgo_lock held. */
static void pgo_write(const char *why, int last, int copy) {
    const double t0 = pgo_now();
    unlink(pgo_tmp);
    const int rc = last ? __llvm_profile_dump() : __llvm_profile_write_file();
    struct stat st;
    if (rc == 0 && stat(pgo_tmp, &st) == 0 && rename(pgo_tmp, pgo_file) == 0) {
        printf("PGO: counters written (%s): %s, %lld bytes, %.0f ms\n", why, pgo_file, (long long)st.st_size,
               (pgo_now() - t0) * 1e3);
        if (copy && pgo_copy[0]) {
            if (pgo_copy_file(pgo_file, pgo_copy) == 0) printf("PGO: copied to %s\n", pgo_copy);
            else printf("PGO: copying to %s failed: %s\n", pgo_copy, strerror(errno));
        }
    } else {
        printf("PGO: writing the counters failed (%s; runtime %d): %s\n", why, rc, strerror(errno));
    }
}

static void *pgo_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "bb:pgo");
    for (unsigned s = 1;; ++s) {
        sleep(1);
        const int asked = pgo_trigger[0] && access(pgo_trigger, F_OK) == 0;
        if (!asked && s % 30) continue;
        pthread_mutex_lock(&pgo_lock);
        if (!pgo_done) pgo_write(asked ? "dump-now" : "every 30 s", 0, asked);
        pthread_mutex_unlock(&pgo_lock);
        if (asked) unlink(pgo_trigger);
    }
    return NULL;
}

static int pgo_newer_first(const void *a, const void *b) {
    return strcmp(*(char *const *)b, *(char *const *)a); /* libmain-<date>-<time>-...: names sort by time */
}

/* Keeps the newest PGO_KEEP - 1 sessions (this one is the next) and removes stray .tmp files. */
static void pgo_prune(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    char *names[256];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const size_t len = strlen(e->d_name);
        if (strncmp(e->d_name, "libmain-", 8) != 0) continue;
        char path[1200];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (len > 4 && !strcmp(e->d_name + len - 4, ".tmp")) unlink(path);
        else if (len > 8 && !strcmp(e->d_name + len - 8, ".profraw") && n < 256) names[n++] = strdup(e->d_name);
    }
    closedir(d);
    qsort(names, (size_t)n, sizeof names[0], pgo_newer_first);
    for (int i = 0; i < n; ++i) {
        if (i >= PGO_KEEP - 1) {
            char path[1200];
            snprintf(path, sizeof path, "%s/%s", dir, names[i]);
            unlink(path);
        }
        free(names[i]);
    }
}

static void pgo_dir(char *out, size_t size, const char *base) {
    snprintf(out, size, "%s/pgo", base);
    if (mkdir(out, 0775) != 0 && errno != EEXIST) printf("PGO: cannot create %s: %s\n", out, strerror(errno));
}

void b4s_pgo_start(void) {
    const char *priv = getenv("B4S_PRIVATE_DIR"), *work = getenv("B4S_WORKDIR");
    const char *base = priv && *priv ? priv : work && *work ? work : "/data/local/tmp";
    char dir[900], shared[900] = "";
    pgo_dir(dir, sizeof dir, base);
    if (work && *work) pgo_dir(shared, sizeof shared, work);
    pgo_prune(dir);
    const time_t now = time(NULL);
    struct tm tm;
    char stamp[32];
    localtime_r(&now, &tm);
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    snprintf(pgo_file, sizeof pgo_file, "%s/libmain-%s-%d.profraw", dir, stamp, (int)getpid());
    snprintf(pgo_tmp, sizeof pgo_tmp, "%s.tmp", pgo_file);
    if (shared[0]) {
        snprintf(pgo_trigger, sizeof pgo_trigger, "%s/dump-now", shared);
        if (strcmp(shared, dir)) snprintf(pgo_copy, sizeof pgo_copy, "%s/libmain-%s-%d.profraw", shared, stamp, (int)getpid());
        unlink(pgo_trigger); /* left over from an earlier session */
    }
    __llvm_profile_set_filename(pgo_tmp);
    pgo_pid = getpid();
    pthread_t thread;
    if (pthread_create(&thread, NULL, pgo_thread, NULL) == 0) pthread_detach(thread);
    else printf("PGO: no writer thread: only a clean exit writes the counters\n");
    printf("PGO: instrumented libmain (B4S_PGO=generate): counters to %s every 30 s and at a clean exit (adb: %s)\n",
           pgo_file, pgo_trigger[0] ? pgo_trigger : "-");
}

static void pgo_last(const char *why) {
    if (!pgo_pid || getpid() != pgo_pid) return;
    pthread_mutex_lock(&pgo_lock);
    if (!pgo_done) {
        pgo_done = 1;
        pgo_write(why, 1, 0);
    }
    pthread_mutex_unlock(&pgo_lock);
}

/* The linker's --wrap: every exit, _exit and _Exit in libmain.so comes here first. */
__attribute__((noreturn)) void __real_exit(int status);
__attribute__((noreturn)) void __real__exit(int status);
__attribute__((noreturn)) void __real__Exit(int status);
__attribute__((noreturn)) void __wrap_exit(int status);
__attribute__((noreturn)) void __wrap__exit(int status);
__attribute__((noreturn)) void __wrap__Exit(int status);

void __wrap_exit(int status) {
    if (status == 0) pgo_last("exit(0)");
    __real_exit(status);
}

void __wrap__exit(int status) {
    if (status == 0) pgo_last("_exit(0)");
    __real__exit(status);
}

void __wrap__Exit(int status) {
    if (status == 0) pgo_last("_Exit(0)");
    __real__Exit(status);
}
