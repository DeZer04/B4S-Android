/* B4S, 2026-12-06 (docs/research/battle-stutter.md): memory pressure on the phone, measured, and a way
 * to meet it at a loading screen instead of in the middle of a battle.
 *
 * The ~1 minute phases of Osaka battle where 27-28 fps fell to 10-14 (runs 20261206-d18-default2,
 * -d18-mesh, -d18-default, -d15-default3, -d15-default) all came while the kernel took 100-400 MB of the
 * process's resident memory, with the game and the renderer allocating nothing (Vulkan memory flat):
 * reclaim. In them the process ran ~40 % less CPU, its threads were preempted twice as often and ran on
 * the little cores more, the big cores sat at their top clock, and nothing the renderer measures changed
 * (uploads, image creation, compiles, GPU label waits; the GPU finished its frames early). So other work
 * had the big cores: what reclaim sets off (kswapd, zram, lmkd, ...). Runs whose resident memory stayed
 * flat in battle had no such phase.
 *
 *  - B4S_MEM_STATS=1 (default: on when BB_FRAME_STATS=1; =0 off): every 5 s three lines from the perf
 *    monitor thread (b4s/perf_android.c), off the frame's threads:
 *      "Memory pressure:" system free/available/file cache/swap (/proc/meminfo); the process's resident
 *        anon/file/shmem and swapped memory (/proc/self/status), page faults (getrusage); guest file
 *        reads (pcport/runtime_file.c);
 *      "CPU contention:" how many of the process's threads waited runnable for a CPU on average and the
 *        three that waited most (/proc/self/task/<tid>/schedstat: run-queue time), context switches, and
 *        when the system lets an app read /proc/stat, the busy big and little cores against the
 *        process's own CPU time: the rest is other work;
 *      "Reclaim:" the kernel's reclaim counters per second (/proc/vmstat: scanned and stolen pages by
 *        kswapd and by allocating threads, swap out/in, refaults, allocation stalls) and pressure stall
 *        information (/proc/pressure), when readable ("n/a" otherwise; the bench's SYSSTAT=1 reads them
 *        over adb).
 *  - B4S_MEM_HEADROOM_MB=<MB> (default 0: off): after a loading burst of guest file reads (at least
 *    B4S_MEM_HEADROOM_READ_MBS, default 4, MB/s; the burst B4S_MEM_HEADROOM_BURST_MB, default 24, MB in
 *    all), a helper thread at nice 19 on the little cores writes one byte into each page of that many MB
 *    of fresh memory and frees it: the kernel reclaims (and lmkd may close cached apps) while the load is
 *    on screen, and the game goes on with that much memory free. B4S_MEM_HEADROOM_AT=during (default)
 *    starts it once the burst reaches its size, =after once the reads have stopped for 2 s. It stops early
 *    when available memory falls to B4S_MEM_HEADROOM_FLOOR_MB (default 300) or after B4S_MEM_HEADROOM_MS
 *    (default 4000) ms; at most once per B4S_MEM_HEADROOM_GAP_S (default 45) s, and only while free memory
 *    is below the headroom. Each run logs one "Memory headroom:" line (what it touched, how long, free,
 *    available and swap before and after, the process's resident memory before and after).
 *    B4S_MEM_HEADROOM_TEST_S=<s> also runs it once that many seconds after start (an offline check).
 *  - With the stats, every B4S_MEM_SPLIT_S (default 30; 0: off) s three "Memory split" lines (2026-12-06,
 *    docs/research/memory-footprint.md): the guest memory the game holds against what it touched (per
 *    allocation, in RAM, swapped; with B4S_MEM_ZERO_EVERY=N the zero-filled pages estimated from every Nth
 *    page in RAM, default 0: not read; pcport/runtime_memory.c), the GPU library's device memory by use
 *    (buffer_cache.cpp), and /proc/self/smaps by group (the guest's view and the backing view, the GPU driver's mappings, malloc
 *    heaps, named anonymous memory, libraries) with the kgsl driver's own count when readable.
 *  - B4S_MEM_ADAPT=1 (default 0: off; 2026-12-07, docs/research/memory-adaptive.md): the memory governor. Every
 *    B4S_MEM_ADAPT_PERIOD_S (2) s it reads available memory and swap (/proc/meminfo), the process's major faults
 *    (/proc/self/stat), PSI memory when the app may read it, and the GPU library's own totals, and picks a level:
 *    normal, tight, short, critical (at once upwards; one level down after B4S_MEM_ADAPT_RELAX_S, 10, calm s). From
 *    tight on it asks the texture collector to free textures unused for 15/5/3 s (never GPU-written ones, never
 *    above the pressure mark: nothing drawn in the last seconds), the staging rings to keep 64/32/16 MiB and let
 *    idle blocks go sooner, and from short on no residency chunk ahead. One "Memory governor:" line per level change,
 *    a summary every B4S_MEM_ADAPT_REPORT_S (30) s. Thresholds: B4S_MEM_ADAPT_AVAIL_MB, _FAULTS, _SWAP_MBS, _PSI,
 *    _IDLE_S, _KEEP_MB ("tight,short,critical"), _VK_SHARE, _FLOOR_MB.
 *  - B4S_MEM_PROFILE=low|auto (default off): smaller fixed sizes for phones with 8 GB or less (auto: MemTotal at most
 *    8.5 GB), set as libmain loads where the environment does not name them: B4S_STREAM_MB=64,
 *    B4S_STAGING_PREWARM_MB=32, BB_STAGING_KEEP_MB=64, BB_VMA_BLOCK_MB=32, B4S_RESIDENCY_MB=32. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "cpu_cores.h"
#include "log.h"

/* Guest file reads so far (pcport/runtime_file.c); absent in builds without the PC runtime. */
extern void runtime_file_totals(uint64_t *reads, uint64_t *bytes, uint64_t *ns) __attribute__((weak));

static uint64_t mono_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static int env_int(const char *name, int fallback) {
    const char *v = getenv(name);
    return v && *v ? atoi(v) : fallback;
}

/* A whole small file into buf (NUL-terminated); its length, or -1. */
static long read_file(const char *path, char *buf, size_t size) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t used = 0;
    while (used + 1 < size) {
        const ssize_t n = read(fd, buf + used, size - 1 - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(fd);
    buf[used] = 0;
    return (long)used;
}

/* The number after "key" at the start of a line ("MemFree:  123 kB", "pgscan_kswapd 42"); -1 if absent. */
static long long field(const char *text, const char *key) {
    const size_t len = strlen(key);
    for (const char *p = text; p && *p;) {
        if (!strncmp(p, key, len) && (p[len] == ' ' || p[len] == ':' || p[len] == '\t')) {
            const char *q = p + len;
            while (*q == ' ' || *q == ':' || *q == '\t') ++q;
            return strtoll(q, NULL, 10);
        }
        p = strchr(p, '\n');
        if (p) ++p;
    }
    return -1;
}

typedef struct {
    long long total, free, available, cached, swap_total, swap_free; /* kB */
} MemInfo;

static int read_meminfo(MemInfo *m) {
    char buf[4096];
    if (read_file("/proc/meminfo", buf, sizeof buf) <= 0) return -1;
    m->total = field(buf, "MemTotal");
    m->free = field(buf, "MemFree");
    m->available = field(buf, "MemAvailable");
    m->cached = field(buf, "Cached");
    m->swap_total = field(buf, "SwapTotal");
    m->swap_free = field(buf, "SwapFree");
    return m->free >= 0 ? 0 : -1;
}

typedef struct {
    long long rss, anon, file, shmem, swap; /* kB */
} ProcMem;

static int read_status(ProcMem *p) {
    char buf[4096];
    if (read_file("/proc/self/status", buf, sizeof buf) <= 0) return -1;
    p->rss = field(buf, "VmRSS");
    p->anon = field(buf, "RssAnon");
    p->file = field(buf, "RssFile");
    p->shmem = field(buf, "RssShmem");
    p->swap = field(buf, "VmSwap");
    return p->rss >= 0 ? 0 : -1;
}

static double mb(long long kb) { return kb < 0 ? -1.0 : (double)kb / 1024.0; }

/* ---- the 5 s report ------------------------------------------------------------------------------ */

enum { MAX_TASKS = 384 };
typedef struct {
    int tid;
    uint64_t run_ns, wait_ns;
    char name[16];
    int seen;
} Task;
static Task tasks[MAX_TASKS];
static int task_count;

/* B4S, 2026-12-06 (docs/research/thread-budget.md): the waits and run time by thread role (b4s/thread_placement.c:
 * GPU path, game main, sound, helpers, background, other named, unnamed), budget or not. */
int b4s_thread_role(int tid, const char *comm);
const char *b4s_thread_role_name(int role);
int b4s_thread_role_count(void);
enum { MAX_ROLES = 8 };
static double role_wait[MAX_ROLES], role_run[MAX_ROLES];

/* Per thread: run-queue wait over the window. Fills the top three waiters; the number of threads whose
 * schedstat could be read (0: the kernel has no CONFIG_SCHED_INFO, or it was refused). */
static int scan_tasks(double *wait_sum, double *run_sum, Task top[3], uint64_t top_wait[3]) {
    *wait_sum = *run_sum = 0;
    memset(top, 0, 3 * sizeof *top);
    memset(top_wait, 0, 3 * sizeof *top_wait);
    memset(role_wait, 0, sizeof role_wait);
    memset(role_run, 0, sizeof role_run);
    for (int i = 0; i < task_count; ++i) tasks[i].seen = 0;
    DIR *dir = opendir("/proc/self/task");
    if (!dir) return 0;
    int counted = 0;
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        const int tid = atoi(e->d_name);
        char path[64], buf[128];
        snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", tid);
        if (read_file(path, buf, sizeof buf) <= 0) continue;
        unsigned long long run = 0, wait = 0;
        if (sscanf(buf, "%llu %llu", &run, &wait) != 2) continue;
        ++counted;
        int index = -1;
        for (int i = 0; i < task_count; ++i)
            if (tasks[i].tid == tid) index = i;
        if (index < 0) {
            if (task_count >= MAX_TASKS) continue;
            index = task_count++;
            tasks[index].tid = tid;
            tasks[index].run_ns = run;
            tasks[index].wait_ns = wait;
            tasks[index].name[0] = 0;
        }
        Task *t = &tasks[index];
        t->seen = 1;
        /* B4S, 2026-12-06: read again each window: a new thread first shows the name it inherited (SDLThread,
         * Thread-6, ...) until it names itself. */
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
        if (read_file(path, buf, sizeof buf) > 0) {
            buf[strcspn(buf, "\n")] = 0;
            snprintf(t->name, sizeof t->name, "%s", buf);
        }
        const uint64_t d_wait = wait >= t->wait_ns ? wait - t->wait_ns : 0;
        const uint64_t d_run = run >= t->run_ns ? run - t->run_ns : 0;
        t->wait_ns = wait;
        t->run_ns = run;
        *wait_sum += (double)d_wait;
        *run_sum += (double)d_run;
        const int role = b4s_thread_role(tid, t->name);
        if (role >= 0 && role < MAX_ROLES) {
            role_wait[role] += (double)d_wait;
            role_run[role] += (double)d_run;
        }
        for (int k = 0; k < 3; ++k) {
            if (d_wait > top_wait[k]) {
                for (int m = 2; m > k; --m) {
                    top_wait[m] = top_wait[m - 1];
                    top[m] = top[m - 1];
                }
                top_wait[k] = d_wait;
                top[k] = *t;
                break;
            }
        }
    }
    closedir(dir);
    for (int i = 0; i < task_count;) { /* threads that ended */
        if (!tasks[i].seen) tasks[i] = tasks[--task_count];
        else ++i;
    }
    return counted;
}

/* /proc/stat: busy and total ticks of the big and the little cores (big: the fast cores of b4s/cpu_cores.c, as the
 * thread placement has them: cpu_capacity, else cpuinfo_max_freq, within 85 % of the largest; the X6: cpu4-7 at
 * 2.4 GHz, not cpu0-3 at 1.96; the Helio G99: the two A76s, cpu6-7). */
static int big_mask_ready;
static unsigned long long big_mask;
static int cpu_count;
static void init_big_mask(void) {
    if (big_mask_ready) return;
    big_mask_ready = 1;
    const B4sCores *cores = b4s_cores();
    cpu_count = cores->count;
    big_mask = cores->uniform ? 0 : cores->fast;
    if (big_mask == (cpu_count >= 64 ? ~0ull : (1ull << cpu_count) - 1)) big_mask = 0; /* one cluster */
}

typedef struct {
    unsigned long long big_busy, big_all, little_busy, little_all;
    int big_cores, little_cores;
} CpuTicks;

/* Files an app may be refused (SELinux): after one refusal they are not asked again, so the
 * denial is logged once. */
static int no_stat, no_vmstat, no_psi[3];

static int read_proc_stat(CpuTicks *t) {
    char buf[8192];
    if (no_stat) return -1;
    if (read_file("/proc/stat", buf, sizeof buf) <= 0) {
        no_stat = 1;
        return -1;
    }
    init_big_mask();
    memset(t, 0, sizeof *t);
    int lines = 0;
    for (const char *p = buf; p && *p;) {
        int cpu;
        unsigned long long v[10] = {0};
        if (!strncmp(p, "cpu", 3) && isdigit((unsigned char)p[3]) &&
            sscanf(p, "cpu%d %llu %llu %llu %llu %llu %llu %llu %llu", &cpu, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5],
                   &v[6], &v[7]) >= 5 &&
            cpu >= 0 && cpu < 64) {
            const unsigned long long all = v[0] + v[1] + v[2] + v[3] + v[4] + v[5] + v[6] + v[7];
            const unsigned long long busy = all - v[3] - v[4]; /* not idle, not iowait */
            if (big_mask >> cpu & 1) {
                t->big_busy += busy;
                t->big_all += all;
                ++t->big_cores;
            } else {
                t->little_busy += busy;
                t->little_all += all;
                ++t->little_cores;
            }
            ++lines;
        }
        p = strchr(p, '\n');
        if (p) ++p;
    }
    /* Offline cores have no line: count the configured ones. */
    return lines ? 0 : -1;
}

static const char *const vm_keys[] = {"pgscan_kswapd", "pgscan_direct",  "pgsteal_kswapd", "pgsteal_direct",
                                      "pswpout",       "pswpin",         "workingset_refault_anon",
                                      "workingset_refault_file", "workingset_refault", "allocstall_normal",
                                      "allocstall_movable", "allocstall", "compact_stall", "pgmajfault"};
enum { VM_KEYS = sizeof vm_keys / sizeof vm_keys[0] };

static int read_vmstat(long long out[VM_KEYS]) {
    static char buf[16384];
    if (no_vmstat) return -1;
    if (read_file("/proc/vmstat", buf, sizeof buf) <= 0) {
        no_vmstat = 1;
        return -1;
    }
    for (int i = 0; i < VM_KEYS; ++i) out[i] = field(buf, vm_keys[i]);
    return 0;
}

/* /proc/pressure/<what>: the "total=" of the some and full lines, in us; -1 if unreadable. */
static int read_psi(int index, const char *what, long long *some, long long *full) {
    char path[48], buf[256];
    snprintf(path, sizeof path, "/proc/pressure/%s", what);
    *some = *full = -1;
    if (no_psi[index]) return -1;
    if (read_file(path, buf, sizeof buf) <= 0) {
        no_psi[index] = 1;
        return -1;
    }
    const char *s = strstr(buf, "some");
    const char *f = strstr(buf, "full");
    const char *t;
    if (s && (t = strstr(s, "total="))) *some = strtoll(t + 6, NULL, 10);
    if (f && (t = strstr(f, "total="))) *full = strtoll(t + 6, NULL, 10);
    return *some >= 0 ? 0 : -1;
}

static int stats_enabled = -1;
static struct {
    int valid;
    uint64_t ns;
    MemInfo mem;
    ProcMem proc;
    struct rusage usage;
    uint64_t reads, read_bytes, read_ns;
    int have_stat, have_vm;
    CpuTicks cpu;
    long long vm[VM_KEYS];
    long long psi[3][2];
} last;

static double per_s(long long now, long long before, double seconds) {
    return now >= 0 && before >= 0 && now >= before ? (double)(now - before) / seconds : -1.0;
}

static void report(void) {
    const uint64_t now = mono_ns();
    MemInfo mem = {0};
    ProcMem proc = {0};
    struct rusage usage = {0};
    const int have_mem = read_meminfo(&mem) == 0, have_proc = read_status(&proc) == 0;
    getrusage(RUSAGE_SELF, &usage);
    uint64_t reads = 0, read_bytes = 0, read_ns = 0;
    if (runtime_file_totals) runtime_file_totals(&reads, &read_bytes, &read_ns);
    double wait_sum, run_sum;
    Task top[3];
    uint64_t top_wait[3];
    const int threads = scan_tasks(&wait_sum, &run_sum, top, top_wait);
    CpuTicks cpu;
    const int have_stat = read_proc_stat(&cpu) == 0;
    long long vm[VM_KEYS];
    const int have_vm = read_vmstat(vm) == 0;
    long long psi[3][2];
    static const char *const psi_names[3] = {"memory", "cpu", "io"};
    for (int i = 0; i < 3; ++i) read_psi(i, psi_names[i], &psi[i][0], &psi[i][1]);

    if (last.valid) {
        const double s = (double)(now - last.ns) / 1e9;
        const double swap_used = have_mem && mem.swap_total > 0 ? mb(mem.swap_total - mem.swap_free) : -1.0;
        const double swap_rate = have_mem && last.mem.swap_total > 0
                                     ? (mb(mem.swap_total - mem.swap_free) - mb(last.mem.swap_total - last.mem.swap_free)) / s
                                     : 0.0;
        const double proc_swap_rate = have_proc && proc.swap >= 0 && last.proc.swap >= 0 ? (mb(proc.swap) - mb(last.proc.swap)) / s : 0.0;
        const double rss_rate = have_proc && last.proc.rss >= 0 ? (mb(proc.rss) - mb(last.proc.rss)) / s : 0.0;
        printf("Memory pressure (%.1f s): system free %.0f MB, available %.0f MB, file cache %.0f MB, swap used %.0f of %.0f MB "
               "(%+.1f MB/s); process RSS %.0f MB (%+.1f MB/s; anon %.0f, file %.0f, shmem %.0f), swapped %.0f MB (%+.1f MB/s); "
               "page faults %.1f major/s, %.0f minor/s; guest file reads %.2f MB/s (%.1f/s, %.0f ms/s)\n",
               s, mb(mem.free), mb(mem.available), mb(mem.cached), swap_used, mb(mem.swap_total), swap_rate, mb(proc.rss),
               rss_rate, mb(proc.anon), mb(proc.file), mb(proc.shmem), mb(proc.swap), proc_swap_rate,
               (double)(usage.ru_majflt - last.usage.ru_majflt) / s, (double)(usage.ru_minflt - last.usage.ru_minflt) / s,
               (double)(read_bytes - last.read_bytes) / 1e6 / s, (double)(reads - last.reads) / s,
               (double)(read_ns - last.read_ns) / 1e6 / s);
        const double cpu_s = ((double)(usage.ru_utime.tv_sec - last.usage.ru_utime.tv_sec) +
                              (double)(usage.ru_utime.tv_usec - last.usage.ru_utime.tv_usec) / 1e6 +
                              (double)(usage.ru_stime.tv_sec - last.usage.ru_stime.tv_sec) +
                              (double)(usage.ru_stime.tv_usec - last.usage.ru_stime.tv_usec) / 1e6) /
                             s;
        char cores[192] = "CPUs busy n/a (/proc/stat unreadable)";
        if (have_stat && last.have_stat) {
            const double big_all = (double)(cpu.big_all - last.cpu.big_all), little_all = (double)(cpu.little_all - last.cpu.little_all);
            const double big = big_all > 0 ? cpu.big_cores * (double)(cpu.big_busy - last.cpu.big_busy) / big_all : 0.0;
            const double little =
                little_all > 0 ? cpu.little_cores * (double)(cpu.little_busy - last.cpu.little_busy) / little_all : 0.0;
            snprintf(cores, sizeof cores, "CPUs busy: big %.2f of %d cores, little %.2f of %d; other work than this process %.2f cores",
                     big, cpu.big_cores, little, cpu.little_cores, big + little - cpu_s);
        }
        char waiters[256] = "";
        size_t used = 0;
        if (threads) {
            used += (size_t)snprintf(waiters, sizeof waiters,
                                     "threads waiting runnable for a CPU %.2f on average (running %.2f; process CPU %.2f cores)",
                                     wait_sum / 1e9 / s, run_sum / 1e9 / s, cpu_s);
            for (int k = 0; k < 3 && top_wait[k]; ++k)
                used += (size_t)snprintf(waiters + used, sizeof waiters - used, "%s%s %.0f%%", k ? ", " : ": ",
                                         top[k].name[0] ? top[k].name : "?", 100.0 * (double)top_wait[k] / 1e9 / s);
        } else {
            snprintf(waiters, sizeof waiters, "run-queue waits n/a (no schedstat); process CPU %.2f cores", cpu_s);
        }
        /* B4S, 2026-12-06 (docs/research/thread-budget.md): by role, cores waiting runnable / running, and the wait as
         * a share of the role's busy time (running + waiting). */
        char roles[512] = "";
        if (threads) {
            static const int order[] = {1, 2, 6, 3, 4, 5, 0}; /* GPU path, game main, other named, sound, helpers,
                                                                 background, unnamed */
            size_t r_used = (size_t)snprintf(roles, sizeof roles, "; by role, cores waiting/running (wait share of busy):");
            const int count = b4s_thread_role_count() < MAX_ROLES ? b4s_thread_role_count() : MAX_ROLES;
            int listed = 0;
            for (size_t k = 0; k < sizeof order / sizeof *order && r_used < sizeof roles; ++k) {
                const int role = order[k];
                if (role >= count || (role_wait[role] <= 0.0 && role_run[role] <= 0.0)) continue;
                const double busy = role_wait[role] + role_run[role];
                r_used += (size_t)snprintf(roles + r_used, sizeof roles - r_used, "%s %s %.2f/%.2f (%.0f%%)",
                                           listed++ ? "," : "", b4s_thread_role_name(role), role_wait[role] / 1e9 / s,
                                           role_run[role] / 1e9 / s, busy > 0.0 ? 100.0 * role_wait[role] / busy : 0.0);
            }
        }
        printf("CPU contention (%.1f s): %s; context switches %.0f/s involuntary, %.0f/s voluntary; %s%s\n", s, waiters,
               (double)(usage.ru_nivcsw - last.usage.ru_nivcsw) / s, (double)(usage.ru_nvcsw - last.usage.ru_nvcsw) / s, cores,
               roles);
        char vm_text[512] = "vmstat n/a";
        if (have_vm && last.have_vm) {
            double r[VM_KEYS];
            for (int i = 0; i < VM_KEYS; ++i) r[i] = per_s(vm[i], last.vm[i], s);
            const double refault_anon = r[6] >= 0 ? r[6] : -1.0, refault_file = r[7] >= 0 ? r[7] : r[8];
            const double stall = (r[9] >= 0 ? r[9] : 0) + (r[10] >= 0 ? r[10] : 0) + (r[11] >= 0 ? r[11] : 0);
            snprintf(vm_text, sizeof vm_text,
                     "pages/s scanned by kswapd %.0f, by allocating threads %.0f; stolen by kswapd %.0f, by allocating threads %.0f; "
                     "swapped out %.0f, in %.0f; refaults anon %.0f, file %.0f; allocation stalls %.1f/s, compaction stalls %.1f/s, "
                     "major faults (all) %.0f/s",
                     r[0], r[1], r[2], r[3], r[4], r[5], refault_anon, refault_file, stall, r[12], r[13]);
        }
        char psi_text[192] = "";
        used = 0;
        for (int i = 0; i < 3; ++i) {
            if (psi[i][0] < 0 || last.psi[i][0] < 0) {
                used += (size_t)snprintf(psi_text + used, sizeof psi_text - used, "%s%s n/a", i ? ", " : "", psi_names[i]);
                continue;
            }
            const double some = (double)(psi[i][0] - last.psi[i][0]) / 1e4 / s; /* us -> % */
            used += (size_t)snprintf(psi_text + used, sizeof psi_text - used, "%s%s some %.1f%%", i ? ", " : "", psi_names[i], some);
            if (psi[i][1] >= 0 && last.psi[i][1] >= 0)
                used += (size_t)snprintf(psi_text + used, sizeof psi_text - used, " full %.1f%%",
                                         (double)(psi[i][1] - last.psi[i][1]) / 1e4 / s);
        }
        printf("Reclaim (%.1f s): %s; pressure stalls: %s\n", s, vm_text, psi_text);
    }
    last.valid = have_mem || have_proc;
    last.ns = now;
    last.mem = mem;
    last.proc = proc;
    last.usage = usage;
    last.reads = reads;
    last.read_bytes = read_bytes;
    last.read_ns = read_ns;
    last.have_stat = have_stat;
    if (have_stat) last.cpu = cpu;
    last.have_vm = have_vm;
    if (have_vm) memcpy(last.vm, vm, sizeof vm);
    memcpy(last.psi, psi, sizeof psi);
}

/* ---- the split: where the memory is (docs/research/memory-footprint.md) -------------------------- */

/* pcport/runtime_memory.c and the GPU library (buffer_cache.cpp); absent in builds without them. */
extern size_t runtime_memory_usage(char *out, size_t size, unsigned zero_every) __attribute__((weak));
extern void runtime_memory_views(uintptr_t *guest_lo, uintptr_t *guest_hi, uintptr_t *backing_lo,
                                 uintptr_t *backing_hi) __attribute__((weak));
extern size_t b4s_gpu_memory_split(char *out, size_t size) __attribute__((weak));

enum { MAX_GROUPS = 96 };
typedef struct {
    char name[48];
    long long rss, pss, swap; /* kB */
} Group;

static Group *group_for(Group *groups, int *count, const char *name) {
    for (int i = 0; i < *count; ++i)
        if (!strcmp(groups[i].name, name)) return &groups[i];
    if (*count >= MAX_GROUPS) return &groups[MAX_GROUPS - 1]; /* the last one takes the rest */
    Group *g = &groups[(*count)++];
    memset(g, 0, sizeof *g);
    snprintf(g->name, sizeof g->name, "%s", *count == MAX_GROUPS ? "(the rest)" : name);
    return g;
}

/* The group of one mapping: the guest's window and the backing view by address, the GPU driver's memory
 * (/dev/kgsl-3d0, dma-bufs), the allocators' heaps, other named anonymous memory by name, files by name. */
static void group_name(uintptr_t start, const char *path, const uintptr_t views[4], char *out, size_t size) {
    if (views[3] && start >= views[2] && start < views[3]) {
        snprintf(out, size, "backing view");
    } else if (views[1] && start >= views[0] && start < views[1]) {
        snprintf(out, size, "%s", strstr(path, "bb-guest-memory") ? "guest view" : "guest window, other");
    } else if (strstr(path, "kgsl")) {
        snprintf(out, size, "GPU driver (kgsl)");
    } else if (strstr(path, "dmabuf") || strstr(path, "dma_buf") || strstr(path, "/dev/dma_heap")) {
        snprintf(out, size, "dma-buf");
    } else if (!strncmp(path, "[anon:scudo", 11) || !strncmp(path, "[anon:libc_malloc", 17) ||
               !strncmp(path, "[anon:GWP-ASan", 14)) {
        snprintf(out, size, "malloc heap");
    } else if (!strncmp(path, "[anon:", 6)) {
        const char *end = strchr(path, ']');
        snprintf(out, size, "%.*s", end ? (int)(end - path + 1) : (int)strlen(path), path);
    } else if (!path[0]) {
        snprintf(out, size, "[anon]");
    } else if (path[0] == '[') {
        snprintf(out, size, "%s", path);
    } else if (strstr(path, "/memfd:")) {
        const char *name = strstr(path, "/memfd:") + 7;
        snprintf(out, size, "memfd %.*s", (int)strcspn(name, " "), name);
    } else {
        const char *base = strrchr(path, '/');
        base = base ? base + 1 : path;
        if (strstr(base, ".so") || strstr(base, ".apk") || strstr(base, ".odex") || strstr(base, ".vdex") ||
            strstr(base, ".art") || strstr(base, ".oat"))
            snprintf(out, size, "%s", base);
        else
            snprintf(out, size, "other files");
    }
}

static int by_rss(const void *a, const void *b) {
    const long long x = ((const Group *)a)->rss, y = ((const Group *)b)->rss;
    return x < y ? 1 : x > y ? -1 : 0;
}

/* /proc/self/smaps by group: Rss, Pss and Swap. The kernel walks the page tables for it (a few ms for the
 * guest's views); its time is in the line. */
static void split_mappings(char *out, size_t size) {
    static Group groups[MAX_GROUPS];
    int count = 0;
    uintptr_t views[4] = {0, 0, 0, 0};
    if (runtime_memory_views) runtime_memory_views(&views[0], &views[1], &views[2], &views[3]);
    const uint64_t start_ns = mono_ns();
    FILE *f = fopen("/proc/self/smaps", "re");
    if (!f) {
        snprintf(out, size, "mappings n/a (/proc/self/smaps: %s)", strerror(errno));
        return;
    }
    char line[512];
    Group *current = NULL;
    long long total_rss = 0, total_pss = 0, total_swap = 0;
    int mappings = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long long lo = 0, hi = 0;
        int path_at = 0;
        /* A mapping's header: "lo-hi perms offset dev inode   path". */
        if (sscanf(line, "%llx-%llx %*s %*s %*s %*s %n", &lo, &hi, &path_at) >= 2 && path_at > 0 && strchr(line, '-') &&
            isxdigit((unsigned char)line[0]) && strchr(line, ' ') < line + 40) {
            char *path = line + path_at;
            path[strcspn(path, "\n")] = 0;
            char name[48];
            group_name((uintptr_t)lo, path, views, name, sizeof name);
            current = group_for(groups, &count, name);
            ++mappings;
            continue;
        }
        if (!current) continue;
        long long kb;
        if (sscanf(line, "Rss: %lld kB", &kb) == 1) {
            current->rss += kb;
            total_rss += kb;
        } else if (sscanf(line, "Pss: %lld kB", &kb) == 1) {
            current->pss += kb;
            total_pss += kb;
        } else if (sscanf(line, "Swap: %lld kB", &kb) == 1) {
            current->swap += kb;
            total_swap += kb;
        }
    }
    fclose(f);
    const double ms = (double)(mono_ns() - start_ns) / 1e6;
    qsort(groups, (size_t)count, sizeof *groups, by_rss);
    size_t used = (size_t)snprintf(out, size, "%d mappings read in %.0f ms; Rss %.0f MB, Pss %.0f MB, swapped %.0f MB; by group "
                                   "(Rss/Pss/swapped MB):", mappings, ms, mb(total_rss), mb(total_pss), mb(total_swap));
    for (int i = 0; i < count && used < size; ++i) {
        if (i >= 14 && groups[i].rss < 1024 && groups[i].swap < 1024) break;
        used += (size_t)snprintf(out + used, size - used, "%s %s %.0f/%.0f/%.0f", i ? "," : "", groups[i].name, mb(groups[i].rss),
                                 mb(groups[i].pss), mb(groups[i].swap));
    }
}

/* The kernel GPU driver's own count for this process (the files in /sys/class/kgsl/kgsl/proc/<pid>: Adreno),
 * when the app may read it; "n/a" once otherwise. */
static void split_kgsl(char *out, size_t size) {
    static int refused;
    char dir_path[64];
    snprintf(dir_path, sizeof dir_path, "/sys/class/kgsl/kgsl/proc/%d", (int)getpid());
    DIR *dir = refused ? NULL : opendir(dir_path);
    if (!dir) {
        if (!refused) snprintf(out, size, "kgsl n/a (%s: %s)", dir_path, strerror(errno));
        else snprintf(out, size, "kgsl n/a");
        refused = 1;
        return;
    }
    size_t used = (size_t)snprintf(out, size, "kgsl (MB):");
    struct dirent *e;
    int any = 0;
    while ((e = readdir(dir)) && used < size) {
        if (e->d_name[0] == '.') continue;
        char path[160], buf[64];
        snprintf(path, sizeof path, "%s/%s", dir_path, e->d_name);
        if (read_file(path, buf, sizeof buf) <= 0 || !isdigit((unsigned char)buf[0])) continue;
        used += (size_t)snprintf(out + used, size - used, " %s %.0f", e->d_name, (double)strtoull(buf, NULL, 10) / 1048576.0);
        any = 1;
    }
    closedir(dir);
    if (!any) snprintf(out, size, "kgsl: nothing readable in %s", dir_path);
}

static void split_report(void) {
    static char text[4096];
    const char *z = getenv("B4S_MEM_ZERO_EVERY");
    /* Off by default: the reads mark the sampled pages as used, which changes what reclaim takes. */
    const unsigned zero_every = z && *z ? (unsigned)atoi(z) : 0;
    if (runtime_memory_usage) {
        const uint64_t start = mono_ns();
        runtime_memory_usage(text, sizeof text, zero_every);
        printf("Memory split (%.0f ms): %s\n", (double)(mono_ns() - start) / 1e6, text);
    }
    if (b4s_gpu_memory_split) {
        b4s_gpu_memory_split(text, sizeof text);
        printf("Memory split: %s\n", text);
    }
    split_mappings(text, sizeof text);
    char kgsl[512];
    split_kgsl(kgsl, sizeof kgsl);
    printf("Memory split: %s; %s\n", text, kgsl);
}

/* ---- the headroom: reclaim at a loading screen ------------------------------------------------- */

static int headroom_mb, headroom_floor_mb, headroom_ms, headroom_gap_s, headroom_after, headroom_test_s;
static double headroom_read_mbs, headroom_burst_mb;
static _Atomic int headroom_running;
static _Atomic uint64_t headroom_last_ns; /* the helper's end, or a skipped start (monitor thread) */

/* The little cores (the ones not in the big mask), for the helper. */
static void to_little_cores(void) {
    init_big_mask();
    if (!big_mask) return;
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int c = 0; c < cpu_count; ++c)
        if (!(big_mask >> c & 1)) CPU_SET(c, &set);
    if (CPU_COUNT(&set)) sched_setaffinity(0, sizeof set, &set); /* a refusal leaves it anywhere */
}

static void *headroom_main(void *arg) {
    const char *why = (const char *)arg;
    pthread_setname_np(pthread_self(), "b4s:headroom");
    setpriority(PRIO_PROCESS, (id_t)gettid(), 19);
    to_little_cores();
    MemInfo before = {0}, after = {0};
    ProcMem pbefore = {0}, pafter = {0};
    read_meminfo(&before);
    read_status(&pbefore);
    const size_t want = (size_t)headroom_mb << 20;
    const uint64_t start = mono_ns(), deadline = start + (uint64_t)headroom_ms * 1000000ull;
    size_t touched = 0;
    const char *stop = "done";
    unsigned char *p = mmap(NULL, want, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        stop = "mmap failed";
        p = NULL;
    } else {
        const size_t step = (size_t)16 << 20;
        for (size_t at = 0; at < want; at += step) {
            const size_t end = at + step < want ? at + step : want;
            for (size_t q = at; q < end; q += 4096) p[q] = 1;
            touched = end;
            MemInfo now;
            if (read_meminfo(&now) == 0 && now.available >= 0 && now.available / 1024 <= headroom_floor_mb) {
                stop = "available memory at the floor";
                break;
            }
            if (mono_ns() >= deadline) {
                stop = "time limit";
                break;
            }
        }
        munmap(p, want);
    }
    const uint64_t took = mono_ns() - start;
    read_meminfo(&after);
    read_status(&pafter);
    LOG_INFO("memory",
             "Memory headroom (%s): touched %zu of %d MB in %.0f ms (%s); system free %.0f -> %.0f MB, available %.0f -> %.0f MB, "
             "swap used %.0f -> %.0f MB; process RSS %.0f -> %.0f MB (anon %.0f -> %.0f, file %.0f -> %.0f), swapped %.0f -> %.0f MB",
             why, touched >> 20, headroom_mb, (double)took / 1e6, stop, mb(before.free), mb(after.free), mb(before.available),
             mb(after.available), mb(before.swap_total - before.swap_free), mb(after.swap_total - after.swap_free), mb(pbefore.rss),
             mb(pafter.rss), mb(pbefore.anon), mb(pafter.anon), mb(pbefore.file), mb(pafter.file), mb(pbefore.swap), mb(pafter.swap));
    headroom_last_ns = mono_ns();
    atomic_store(&headroom_running, 0);
    return NULL;
}

static void headroom_start(const char *why) {
    const uint64_t now = mono_ns();
    if (atomic_load(&headroom_running)) return;
    if (headroom_last_ns && now - headroom_last_ns < (uint64_t)headroom_gap_s * 1000000000ull) return;
    MemInfo mem;
    if (read_meminfo(&mem) == 0 && mem.free / 1024 >= headroom_mb) {
        LOG_INFO("memory", "Memory headroom (%s): not needed, %.0f MB free", why, mb(mem.free));
        headroom_last_ns = now;
        return;
    }
    atomic_store(&headroom_running, 1);
    pthread_t thread;
    if (pthread_create(&thread, NULL, headroom_main, (void *)why) == 0) {
        pthread_detach(thread);
    } else {
        atomic_store(&headroom_running, 0);
    }
}

static void headroom_tick(unsigned tick, uint64_t read_bytes_last_second) {
    static int in_burst, calm, fired;
    static double burst;
    if (headroom_test_s > 0 && tick == (unsigned)headroom_test_s) headroom_start("test");
    const double got = (double)read_bytes_last_second / 1e6;
    if (got >= headroom_read_mbs) {
        if (!in_burst) {
            in_burst = 1;
            burst = 0;
            fired = 0;
        }
        calm = 0;
    }
    if (!in_burst) return;
    burst += got;
    if (!headroom_after && !fired && burst >= headroom_burst_mb) {
        fired = 1;
        headroom_start("during a load");
    }
    if (got < 1.0 && ++calm >= 2) {
        in_burst = 0;
        if (headroom_after && burst >= headroom_burst_mb) headroom_start("after a load");
    }
}

/* ---- the governor: B4S_MEM_ADAPT=1 (docs/research/memory-adaptive.md) --------------------------- */

/* The GPU library's side (video_core/buffer_cache/buffer_cache.cpp): its totals, and the governor's requests to the
 * texture collector, the staging rings and the residency (MemGovern in buffer.h). The layout is buffer_cache.cpp's
 * B4sGpuMem: change both together (b4s_gpu_mem_read fills nothing when the sizes differ). */
typedef struct {
    uint64_t vk_bytes, image_bytes, idle_image_bytes, gc_usage_bytes, gc_trigger_bytes, driver_budget_bytes,
        staging_bytes, stream_bytes, dense_arena_bytes, residency_bytes, images_evicted, images_registered,
        staging_trimmed_bytes, spare_dropped_bytes;
} B4sGpuMem;
extern void b4s_gpu_mem_read(B4sGpuMem *out, size_t size) __attribute__((weak));
extern void b4s_gpu_mem_govern(unsigned level, uint64_t texture_budget, unsigned idle_seconds, unsigned staging_keep_mb,
                               unsigned staging_idle_frames) __attribute__((weak));

enum { GOV_LEVELS = 4 };
static const char *const gov_level_names[GOV_LEVELS] = {"normal", "tight", "short", "critical"};

static struct {
    int on, period_s, relax_s, report_s;
    /* What makes a level ([1] tight, [2] short, [3] critical): available memory below, major faults per second,
     * swap growth (MB/s, system-wide), PSI memory "full" avg10 at or above; the Vulkan memory's share of the RAM
     * (with available memory under 1.5x the tight mark) for tight. */
    double avail_mb[GOV_LEVELS], faults[GOV_LEVELS], swap_mbs[GOV_LEVELS], psi_full[GOV_LEVELS], vk_share;
    /* What each level asks: the texture collector's idle time (s), the staging rings' kept MiB and the submissions an
     * idle block waits; the texture budget's floor (MiB). */
    unsigned idle_s[GOV_LEVELS], keep_mb[GOV_LEVELS], trim_frames[GOV_LEVELS], floor_mb;
    /* State. */
    int level, have_last, churn;
    unsigned churn_quiet_s;
    uint64_t last_ns, calm_since_ns, entered_ns, budget;
    long long last_swap_used_kb, last_majflt;
    double faults_ema, swap_ema;
    uint64_t last_evicted, last_registered;
    /* For the summary. */
    double level_s[GOV_LEVELS];
    uint64_t sum_ns, sum_evicted, sum_registered, sum_trimmed, sum_dropped;
    int sum_valid;
} gov;

static int gov_psi_refused;

/* "a,b,c" into out[1..3] (tight, short, critical); missing or bad values keep the defaults. */
static void gov_triple(const char *name, double out[GOV_LEVELS]) {
    const char *v = getenv(name);
    if (!v || !*v) return;
    char *end = NULL;
    for (int l = 1; l < GOV_LEVELS && v && *v; ++l) {
        const double d = strtod(v, &end);
        if (end == v) break;
        out[l] = d;
        v = *end == ',' ? end + 1 : NULL;
    }
}

static void gov_triple_u(const char *name, unsigned out[GOV_LEVELS]) {
    double d[GOV_LEVELS];
    for (int l = 0; l < GOV_LEVELS; ++l) d[l] = out[l];
    gov_triple(name, d);
    for (int l = 1; l < GOV_LEVELS; ++l) out[l] = d[l] > 0 ? (unsigned)d[l] : 0;
}

/* Major faults of this process since it started (/proc/self/stat field 12), or -1. */
static long long read_majflt(void) {
    char buf[1024];
    if (read_file("/proc/self/stat", buf, sizeof buf) <= 0) return -1;
    const char *p = strrchr(buf, ')'); /* the name may hold spaces and parentheses */
    if (!p) return -1;
    ++p;
    /* After the name: state, ppid, pgrp, session, tty_nr, tpgid, flags, minflt, cminflt, majflt. */
    for (int field = 0; field < 9; ++field) {
        while (*p == ' ') ++p;
        while (*p && *p != ' ') ++p;
    }
    return strtoll(p, NULL, 10);
}

/* /proc/pressure/memory "full avg10" (%), or -1 (apps are usually refused it: asked once). */
static double read_psi_full_avg10(void) {
    if (gov_psi_refused) return -1.0;
    char buf[256];
    if (read_file("/proc/pressure/memory", buf, sizeof buf) <= 0) {
        gov_psi_refused = 1;
        return -1.0;
    }
    const char *f = strstr(buf, "full");
    const char *a = f ? strstr(f, "avg10=") : NULL;
    return a ? strtod(a + 6, NULL) : -1.0;
}

static void gov_init(void) {
    const char *v = getenv("B4S_MEM_ADAPT");
    gov.on = v && (v[0] == '1' || !strcmp(v, "on"));
    gov.period_s = env_int("B4S_MEM_ADAPT_PERIOD_S", 2);
    if (gov.period_s < 1) gov.period_s = 1;
    gov.relax_s = env_int("B4S_MEM_ADAPT_RELAX_S", 10);
    gov.report_s = env_int("B4S_MEM_ADAPT_REPORT_S", 30);
    const double avail[GOV_LEVELS] = {0, 1600, 900, 450}, faults[GOV_LEVELS] = {0, 30, 120, 400},
                 swap[GOV_LEVELS] = {0, 4, 12, 32}, psi[GOV_LEVELS] = {0, 2, 5, 15};
    const unsigned idle[GOV_LEVELS] = {0, 15, 5, 3}, keep[GOV_LEVELS] = {0, 64, 32, 16},
                   trim[GOV_LEVELS] = {0, 1500, 600, 300};
    memcpy(gov.avail_mb, avail, sizeof avail);
    memcpy(gov.faults, faults, sizeof faults);
    memcpy(gov.swap_mbs, swap, sizeof swap);
    memcpy(gov.psi_full, psi, sizeof psi);
    memcpy(gov.idle_s, idle, sizeof idle);
    memcpy(gov.keep_mb, keep, sizeof keep);
    memcpy(gov.trim_frames, trim, sizeof trim);
    gov_triple("B4S_MEM_ADAPT_AVAIL_MB", gov.avail_mb);
    gov_triple("B4S_MEM_ADAPT_FAULTS", gov.faults);
    gov_triple("B4S_MEM_ADAPT_SWAP_MBS", gov.swap_mbs);
    gov_triple("B4S_MEM_ADAPT_PSI", gov.psi_full);
    gov_triple_u("B4S_MEM_ADAPT_IDLE_S", gov.idle_s);
    gov_triple_u("B4S_MEM_ADAPT_KEEP_MB", gov.keep_mb);
    const char *share = getenv("B4S_MEM_ADAPT_VK_SHARE");
    gov.vk_share = share && *share ? atof(share) : 0.2;
    gov.floor_mb = (unsigned)env_int("B4S_MEM_ADAPT_FLOOR_MB", 512);
    if (!gov.on) return;
    const double psi_now = read_psi_full_avg10();
    LOG_INFO("memory",
             "Memory governor on (B4S_MEM_ADAPT=1): every %d s; tight/short/critical at available memory under "
             "%.0f/%.0f/%.0f MB, major faults %.0f/%.0f/%.0f per s, swap growth %.0f/%.0f/%.0f MB/s, PSI memory full "
             "%.0f/%.0f/%.0f %% (%s); tight also with Vulkan memory over %.0f %% of the RAM. Asks: textures unused for "
             "%u/%u/%u s freed (B4S_MEM_ADAPT_IDLE_S), staging rings kept at %u/%u/%u MiB, from short on no residency "
             "chunk ahead; back one level after %d s calm",
             gov.period_s, gov.avail_mb[1], gov.avail_mb[2], gov.avail_mb[3], gov.faults[1], gov.faults[2], gov.faults[3],
             gov.swap_mbs[1], gov.swap_mbs[2], gov.swap_mbs[3], gov.psi_full[1], gov.psi_full[2], gov.psi_full[3],
             psi_now >= 0 ? "readable" : "not readable here", gov.vk_share * 100.0, gov.idle_s[1], gov.idle_s[2],
             gov.idle_s[3], gov.keep_mb[1], gov.keep_mb[2], gov.keep_mb[3], gov.relax_s);
}

/* The level the numbers ask for, and why (the first rule that holds, from critical down). */
static int gov_wanted(double avail_mb, double total_mb, double faults, double swap_mbs, double psi_full, double vk_mb,
                      char *why, size_t size) {
    for (int l = GOV_LEVELS - 1; l >= 1; --l) {
        if (avail_mb >= 0 && avail_mb < gov.avail_mb[l]) {
            snprintf(why, size, "available memory %.0f MB under %.0f", avail_mb, gov.avail_mb[l]);
            return l;
        }
        if (faults >= gov.faults[l]) {
            snprintf(why, size, "%.0f major faults per s, %.0f or more", faults, gov.faults[l]);
            return l;
        }
        if (swap_mbs >= gov.swap_mbs[l]) {
            snprintf(why, size, "swap growing %.1f MB/s, %.0f or more", swap_mbs, gov.swap_mbs[l]);
            return l;
        }
        if (psi_full >= 0 && psi_full >= gov.psi_full[l]) {
            snprintf(why, size, "PSI memory full %.1f %%, %.0f or more", psi_full, gov.psi_full[l]);
            return l;
        }
    }
    if (gov.vk_share > 0 && total_mb > 0 && vk_mb > total_mb * gov.vk_share && avail_mb >= 0 &&
        avail_mb < gov.avail_mb[1] * 1.5) {
        snprintf(why, size, "Vulkan memory %.0f MiB over %.0f %% of the RAM, available %.0f MB", vk_mb,
                 gov.vk_share * 100.0, avail_mb);
        return 1;
    }
    snprintf(why, size, "calm");
    return 0;
}

static void gov_tick(unsigned tick) {
    if (!gov.on || tick % (unsigned)gov.period_s) return;
    const uint64_t now = mono_ns();
    MemInfo mem = {0};
    const int have_mem = read_meminfo(&mem) == 0;
    const long long majflt = read_majflt();
    const double psi_full = read_psi_full_avg10();
    B4sGpuMem gpu;
    memset(&gpu, 0, sizeof gpu);
    if (b4s_gpu_mem_read) b4s_gpu_mem_read(&gpu, sizeof gpu);
    const long long swap_used_kb = have_mem && mem.swap_total > 0 ? mem.swap_total - mem.swap_free : -1;
    if (!gov.have_last) {
        gov.have_last = 1;
        gov.last_ns = gov.entered_ns = gov.sum_ns = now;
        gov.last_swap_used_kb = swap_used_kb;
        gov.last_majflt = majflt;
        gov.last_evicted = gov.sum_evicted = gpu.images_evicted;
        gov.last_registered = gov.sum_registered = gpu.images_registered;
        gov.sum_trimmed = gpu.staging_trimmed_bytes;
        gov.sum_dropped = gpu.spare_dropped_bytes;
        gov.sum_valid = 1;
        return;
    }
    const double s = (double)(now - gov.last_ns) / 1e9;
    if (s <= 0.0) return;
    /* Rates over the window, smoothed (half from the window, half from before: a single spike counts, a lasting
     * stream decides). */
    const double faults = majflt >= 0 && gov.last_majflt >= 0 && majflt >= gov.last_majflt
                              ? (double)(majflt - gov.last_majflt) / s : 0.0;
    const double swap_mbs = swap_used_kb >= 0 && gov.last_swap_used_kb >= 0
                                ? (double)(swap_used_kb - gov.last_swap_used_kb) / 1024.0 / s : 0.0;
    gov.faults_ema = 0.5 * gov.faults_ema + 0.5 * faults;
    gov.swap_ema = 0.5 * gov.swap_ema + 0.5 * swap_mbs;
    gov.last_ns = now;
    gov.last_swap_used_kb = swap_used_kb;
    gov.last_majflt = majflt;
    gov.level_s[gov.level] += s;

    const double avail_mb = have_mem ? mb(mem.available) : -1.0, total_mb = have_mem ? mb(mem.total) : -1.0;
    const double vk_mb = (double)gpu.vk_bytes / 1048576.0;
    char why[160];
    const int wanted = gov_wanted(avail_mb, total_mb, gov.faults_ema, gov.swap_ema, psi_full, vk_mb, why, sizeof why);
    const int before = gov.level;
    if (wanted > gov.level) {
        gov.level = wanted; /* at once */
        gov.calm_since_ns = 0;
    } else if (wanted < gov.level) {
        if (!gov.calm_since_ns) gov.calm_since_ns = now;
        if (now - gov.calm_since_ns >= (uint64_t)gov.relax_s * 1000000000ull) {
            gov.level -= 1; /* one level a time, each after its own calm */
            gov.calm_since_ns = gov.level > wanted ? now : 0;
        }
    } else {
        gov.calm_since_ns = 0;
    }

    /* Textures that come back after the collector freed them: as many made again as half of those freed in the
     * window means the idle time is too short for this scene, so it doubles (at most twice) until 30 s pass
     * without that. */
    const uint64_t evicted = gpu.images_evicted - gov.last_evicted, registered = gpu.images_registered - gov.last_registered;
    gov.last_evicted = gpu.images_evicted;
    gov.last_registered = gpu.images_registered;
    const int churn_before = gov.churn;
    if (gov.level >= 1 && evicted >= 8 && registered * 2 >= evicted) {
        if (gov.churn < 2) ++gov.churn;
        gov.churn_quiet_s = 0;
    } else if (gov.churn && (gov.churn_quiet_s += (unsigned)gov.period_s) >= 30) {
        --gov.churn;
        gov.churn_quiet_s = 0;
    }

    /* What the level asks. The texture budget: the collector's usage / 0.8 (its idle rule then starts at 70 % of
     * that, below the usage, and its pressure mark stays above it), never under the floor. */
    const int l = gov.level;
    unsigned idle = 0, keep = 0, trim = 0;
    uint64_t budget = 0;
    if (l >= 1) {
        idle = gov.idle_s[l] << gov.churn;
        if (idle > 20) idle = 20;
        keep = gov.keep_mb[l];
        trim = gov.trim_frames[l];
        budget = gpu.gc_usage_bytes / 4 * 5;
        if (budget < (uint64_t)gov.floor_mb << 20) budget = (uint64_t)gov.floor_mb << 20;
    }
    gov.budget = budget;
    if (b4s_gpu_mem_govern) b4s_gpu_mem_govern((unsigned)l, budget, idle, keep, trim);

    if (l != before) {
        const uint64_t held = now - gov.entered_ns;
        gov.entered_ns = now;
        char swap[96] = "swap n/a";
        if (have_mem && mem.swap_total > 0)
            snprintf(swap, sizeof swap, "swap %.0f of %.0f MB (%+.1f MB/s)", mb(mem.swap_total - mem.swap_free),
                     mb(mem.swap_total), gov.swap_ema);
        char psi[48] = "PSI n/a";
        if (psi_full >= 0) snprintf(psi, sizeof psi, "PSI memory full %.1f %%", psi_full);
        char asks[256] = "asks nothing (as without the governor)";
        if (l >= 1)
            snprintf(asks, sizeof asks,
                     "asks: textures unused for %u s freed from %.0f MiB of Vulkan memory on (budget %.0f MiB), staging "
                     "rings kept at %u MiB, idle blocks gone after %u submissions%s",
                     idle, (double)(budget / 10 * 7) / 1048576.0, (double)budget / 1048576.0, keep, trim,
                     l >= 2 ? ", no residency chunk ahead" : "");
        LOG_INFO("memory",
                 "Memory governor: level %d (%s) from %d (%s) after %.0f s: %s. Available %.0f MB, %s, %.0f major "
                 "faults/s, %s; Vulkan %.0f MiB (images %.0f, idle %.0f; staging %.0f, stream ring %.0f, dense arenas "
                 "%.0f, residency %.0f; texture collector: usage %.0f MiB, idle rule from %.0f, driver budget %.0f); %s",
                 l, gov_level_names[l], before, gov_level_names[before], (double)held / 1e9,
                 wanted == l || l > before ? why : "calm long enough", avail_mb, swap, gov.faults_ema, psi, vk_mb,
                 (double)gpu.image_bytes / 1048576.0, (double)gpu.idle_image_bytes / 1048576.0,
                 (double)gpu.staging_bytes / 1048576.0, (double)gpu.stream_bytes / 1048576.0,
                 (double)gpu.dense_arena_bytes / 1048576.0, (double)gpu.residency_bytes / 1048576.0,
                 (double)gpu.gc_usage_bytes / 1048576.0, (double)gpu.gc_trigger_bytes / 1048576.0,
                 (double)gpu.driver_budget_bytes / 1048576.0, asks);
    } else if (gov.churn != churn_before && l >= 1) {
        LOG_INFO("memory", "Memory governor: %s (%llu freed, %llu made in %.0f s): textures now freed after %u s unused",
                 gov.churn > churn_before ? "textures come back after the collector freed them" : "no textures came back for 30 s",
                 (unsigned long long)evicted, (unsigned long long)registered, s, idle);
    }

    /* Every B4S_MEM_ADAPT_REPORT_S (30) s: what it did. */
    if (gov.report_s > 0 && now - gov.sum_ns >= (uint64_t)gov.report_s * 1000000000ull) {
        const double window = (double)(now - gov.sum_ns) / 1e9;
        printf("Memory governor (%.0f s): level %d (%s); s at normal/tight/short/critical %.0f/%.0f/%.0f/%.0f; textures "
               "freed by the collector %llu, images made %llu; staging trimmed %.0f MiB; residency chunks given back "
               "%.0f MiB; Vulkan %.0f MiB (images %.0f); available %.0f MB, %.0f major faults/s, swap %+.1f MB/s\n",
               window, l, gov_level_names[l], gov.level_s[0], gov.level_s[1], gov.level_s[2], gov.level_s[3],
               (unsigned long long)(gpu.images_evicted - gov.sum_evicted),
               (unsigned long long)(gpu.images_registered - gov.sum_registered),
               (double)(gpu.staging_trimmed_bytes - gov.sum_trimmed) / 1048576.0,
               (double)(gpu.spare_dropped_bytes - gov.sum_dropped) / 1048576.0, vk_mb,
               (double)gpu.image_bytes / 1048576.0, avail_mb, gov.faults_ema, gov.swap_ema);
        gov.sum_ns = now;
        gov.sum_evicted = gpu.images_evicted;
        gov.sum_registered = gpu.images_registered;
        gov.sum_trimmed = gpu.staging_trimmed_bytes;
        gov.sum_dropped = gpu.spare_dropped_bytes;
        memset(gov.level_s, 0, sizeof gov.level_s);
    }
}

/* ---- the static low-memory profile: B4S_MEM_PROFILE=low|auto (docs/research/memory-adaptive.md) ------ */

/* Sizes the GPU library reads once, as it starts: so they are set here, as libmain loads (the launcher sets the
 * environment before that), and only where the environment does not name them already (env.txt wins). */
static char profile_note[384];

__attribute__((constructor(200))) static void mem_profile(void) {
    const char *v = getenv("B4S_MEM_PROFILE");
    if (!v || !*v || !strcmp(v, "off") || !strcmp(v, "0")) return;
    int low = !strcmp(v, "low") || !strcmp(v, "1");
    MemInfo mem = {0};
    const int have_mem = read_meminfo(&mem) == 0;
    if (!strcmp(v, "auto")) low = have_mem && mem.total > 0 && mem.total <= 8704ll * 1024; /* 8 GB phones: ~7.3-7.8 GB */
    if (!low) {
        snprintf(profile_note, sizeof profile_note, "B4S_MEM_PROFILE=%s: as usual (%.0f MB in the phone)", v, mb(mem.total));
        return;
    }
    static const char *const sizes[][2] = {
        {"B4S_STREAM_MB", "64"},          /* stream ring 128 -> 64 MiB */
        {"B4S_STAGING_PREWARM_MB", "32"}, /* upload staging made at start 128 -> 32 MiB */
        {"BB_STAGING_KEEP_MB", "64"},     /* ... and trimmed back to 64 MiB after a burst */
        {"BB_VMA_BLOCK_MB", "32"},        /* VMA blocks 64 -> 32 MiB: less free space held in them */
        {"B4S_RESIDENCY_MB", "32"},       /* sparse arenas: residency chunks 64 -> 32 MiB */
    };
    size_t used = (size_t)snprintf(profile_note, sizeof profile_note, "B4S_MEM_PROFILE=%s (%.0f MB in the phone):", v,
                                   mb(mem.total));
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes && used < sizeof profile_note; ++i) {
        const char *already = getenv(sizes[i][0]);
        if (already && *already) {
            used += (size_t)snprintf(profile_note + used, sizeof profile_note - used, " %s=%s (set)", sizes[i][0], already);
            continue;
        }
        setenv(sizes[i][0], sizes[i][1], 0);
        used += (size_t)snprintf(profile_note + used, sizeof profile_note - used, " %s=%s", sizes[i][0], sizes[i][1]);
    }
}

/* ---- the monitor's hook ------------------------------------------------------------------------- */

/* Once a second from the perf monitor thread (b4s/perf_android.c). */
void b4s_mem_tick(unsigned tick) {
    static int init;
    static uint64_t last_bytes;
    if (!init) {
        init = 1;
        /* The reads before the monitor started (the boot's) are not a burst. */
        uint64_t r = 0, b = 0, n = 0;
        if (runtime_file_totals) runtime_file_totals(&r, &b, &n);
        last_bytes = b;
        const char *s = getenv("B4S_MEM_STATS");
        if (s && *s) stats_enabled = s[0] == '1';
        else {
            const char *f = getenv("BB_FRAME_STATS");
            stats_enabled = f && f[0] == '1';
        }
        headroom_mb = env_int("B4S_MEM_HEADROOM_MB", 0);
        if (headroom_mb < 0) headroom_mb = 0;
        if (headroom_mb > 4096) headroom_mb = 4096;
        headroom_floor_mb = env_int("B4S_MEM_HEADROOM_FLOOR_MB", 300);
        headroom_ms = env_int("B4S_MEM_HEADROOM_MS", 4000);
        headroom_gap_s = env_int("B4S_MEM_HEADROOM_GAP_S", 45);
        headroom_test_s = env_int("B4S_MEM_HEADROOM_TEST_S", 0);
        const char *v = getenv("B4S_MEM_HEADROOM_READ_MBS");
        headroom_read_mbs = v && *v ? atof(v) : 4.0;
        v = getenv("B4S_MEM_HEADROOM_BURST_MB");
        headroom_burst_mb = v && *v ? atof(v) : 24.0;
        v = getenv("B4S_MEM_HEADROOM_AT");
        headroom_after = v && !strcmp(v, "after");
        struct rlimit lock_limit = {0};
        getrlimit(RLIMIT_MEMLOCK, &lock_limit);
        MemInfo mem = {0};
        read_meminfo(&mem);
        LOG_INFO("memory", "memory: %.0f MB in the phone, %.0f MB available, swap %.0f MB; stats %s (B4S_MEM_STATS); "
                 "headroom %s; locked-memory limit %lld kB",
                 mb(mem.total), mb(mem.available), mb(mem.swap_total), stats_enabled ? "every 5 s" : "off",
                 headroom_mb ? (headroom_after ? "after loads" : "during loads") : "off (B4S_MEM_HEADROOM_MB)",
                 lock_limit.rlim_cur == RLIM_INFINITY ? -1LL : (long long)(lock_limit.rlim_cur / 1024));
        if (headroom_mb)
            LOG_INFO("memory", "memory headroom: %d MB after loading bursts of %.0f MB at %.1f MB/s or more; floor %d MB available, "
                     "%d ms at most, once per %d s",
                     headroom_mb, headroom_burst_mb, headroom_read_mbs, headroom_floor_mb, headroom_ms, headroom_gap_s);
        /* B4S, 2026-12-07 (docs/research/memory-adaptive.md): the governor and the static profile. */
        gov_init();
        LOG_INFO("memory", "memory: governor %s; %s", gov.on ? "on" : "off (B4S_MEM_ADAPT=1)",
                 profile_note[0] ? profile_note : "low-memory profile off (B4S_MEM_PROFILE=low|auto)");
    }
    gov_tick(tick);
    uint64_t reads = 0, bytes = 0, ns = 0;
    if (runtime_file_totals) runtime_file_totals(&reads, &bytes, &ns);
    const uint64_t delta = bytes >= last_bytes ? bytes - last_bytes : 0;
    last_bytes = bytes;
    if (headroom_mb) headroom_tick(tick, delta);
    if (stats_enabled && tick % 5 == 0) report();
    /* The split every B4S_MEM_SPLIT_S (30) s, between two reports. */
    static int split_s = -1;
    if (split_s < 0) {
        split_s = env_int("B4S_MEM_SPLIT_S", 30);
        if (split_s < 0) split_s = 0;
    }
    if (stats_enabled && split_s && tick % (unsigned)split_s == (unsigned)split_s / 2 + 2) split_report();
}
