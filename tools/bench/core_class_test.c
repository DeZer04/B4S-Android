/* B4S-Android: host test of the core classes (runtime/b4s/cpu_cores.c, B4S_CORE_CLASS) and of the thread placement
 * built on them (runtime/b4s/thread_placement.c: the threads kept on the fast cores, and with few fast cores the
 * helpers kept on the other ones, B4S_NARROW_PLACE; docs/research/thread-budget.md §9) on a Linux PC with 8 CPUs or
 * more. Each phone gets a fake /sys/devices/system/cpu tree under $TMPDIR (possible, cpuN/cpufreq/cpuinfo_max_freq,
 * cpuN/cpu_capacity when its kernel has one); cpu_cores.c is compiled with B4S_CPU_SYSFS reading the tree's path
 * from B4S_TEST_SYSFS. Every case runs in a child process (the classes and the placement are read once per process):
 * it starts as SDL_main does (b4s_thread_budget_init), then threads with the game's names name themselves through
 * b4s_thread_placed and report the CPUs they may run on afterwards.
 *
 *   core_class_test           every case; exit status 1 when a class, a set, a pool size or a thread's CPUs
 *                             differ from the expectation
 *
 * Built and run by core_class_test.sh. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cpu_cores.h"
#include "log.h"

void b4s_thread_placed(const char *name);
void b4s_thread_budget_init(void);
void b4s_perf_thread(int32_t tid) { (void)tid; }
void log_write(LogLevel level, const char *sub, const char *fmt, ...) {
    (void)level;
    va_list ap;
    va_start(ap, fmt);
    printf("  [%s] ", sub);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

/* The phones' sysfs values: kHz, and cpu_capacity (0: no file). The capacities are of the usual shape (the
 * largest core 1024, an A55 well under half of an A76/A78); any value below 85 % of the largest classes the same. */
typedef struct {
    const char *name, *what;
    long khz[8], capacity[8];
} Phone;
static const Phone phones[] = {
    {"x6", "Poco X6 (Snapdragon 7s Gen 2: 4x A55 1.96 + 4x A78 2.4 GHz), no cpu_capacity",
     {1958400, 1958400, 1958400, 1958400, 2400000, 2400000, 2400000, 2400000}, {0}},
    {"x6-cap", "Poco X6, with cpu_capacity",
     {1958400, 1958400, 1958400, 1958400, 2400000, 2400000, 2400000, 2400000},
     {416, 416, 416, 416, 1024, 1024, 1024, 1024}},
    {"g99", "Infinix X6837 (Helio G99, MT6789: 6x A55 2.0 + 2x A76 2.2 GHz)",
     {2000000, 2000000, 2000000, 2000000, 2000000, 2000000, 2200000, 2200000},
     {448, 448, 448, 448, 448, 448, 1024, 1024}},
    {"g99-nocap", "Helio G99 whose kernel gives no cpu_capacity",
     {2000000, 2000000, 2000000, 2000000, 2000000, 2000000, 2200000, 2200000}, {0}},
    {"sd732g", "Snapdragon 732G (6x A55 1.8 + 2x A76 2.3 GHz)",
     {1804800, 1804800, 1804800, 1804800, 1804800, 1804800, 2304000, 2304000},
     {471, 471, 471, 471, 471, 471, 1024, 1024}},
    {"equal8", "8 equal cores (8x A53 2.0 GHz, cpu_capacity 1024 each)",
     {2000000, 2000000, 2000000, 2000000, 2000000, 2000000, 2000000, 2000000},
     {1024, 1024, 1024, 1024, 1024, 1024, 1024, 1024}},
    {"8elite", "Snapdragon 8 Elite (6x Oryon 3.53 + 2x 4.32 GHz): 2 fast cores, the others not efficiency-class",
     {3532800, 3532800, 3532800, 3532800, 3532800, 3532800, 4320000, 4320000},
     {837, 837, 837, 837, 837, 837, 1024, 1024}},
    {"8gen1", "Snapdragon 8 Gen 1 (4x A510 1.79 + 3x A710 2.5 + 1x X2 3.0 GHz): 1 fast core and a middle cluster",
     {1785600, 1785600, 1785600, 1785600, 2496000, 2496000, 2496000, 2995200},
     {300, 300, 300, 300, 850, 850, 850, 1024}},
};

#define ALL UINT64_MAX /* the thread keeps the process's CPUs: not placed */
typedef struct {
    const char *phone, *core_class; /* B4S_CORE_CLASS */
    int narrow;                     /* B4S_NARROW_PLACE */
    int by_capacity;
    uint64_t fast, slow, kept, helpers;
    int pools; /* BB_COPY_THREADS=2, BB_PREP_WORKERS=4 put in the environment (few fast cores) */
} Case;
static const Case cases[] = {
    /* Poco X6: placed as before whatever the source or the switch (4 fast cores). */
    {"x6", "capacity", 1, 0, 0xf0, 0x0f, 0xf0, ALL, 0},
    {"x6", "freq", 1, 0, 0xf0, 0x0f, 0xf0, ALL, 0},
    {"x6-cap", "capacity", 1, 1, 0xf0, 0x0f, 0xf0, ALL, 0},
    {"x6-cap", "freq", 1, 0, 0xf0, 0x0f, 0xf0, ALL, 0},
    {"x6-cap", "capacity", 0, 1, 0xf0, 0x0f, 0xf0, ALL, 0},
    /* Helio G99: the A76s by capacity; the clock alone (today) calls all 8 fast. */
    {"g99", "capacity", 1, 1, 0xc0, 0x3f, 0xc0, 0x3f, 1},
    {"g99", "capacity", 0, 1, 0xc0, 0x3f, 0xc0, ALL, 1},
    {"g99", "freq", 1, 0, 0xff, 0x00, 0xff, ALL, 0},
    {"g99-nocap", "capacity", 1, 0, 0xff, 0x00, 0xff, ALL, 0},
    /* Snapdragon 732G: both sources agree (1.8/2.3 GHz = 78 %). */
    {"sd732g", "capacity", 1, 1, 0xc0, 0x3f, 0xc0, 0x3f, 1},
    {"sd732g", "freq", 1, 0, 0xc0, 0x3f, 0xc0, 0x3f, 1},
    /* One class: nothing placed. */
    {"equal8", "capacity", 1, 0, 0xff, 0x00, ALL, ALL, 0},
    /* 2 fast cores next to 3.5 GHz ones: the kept threads as before, the helpers left alone. */
    {"8elite", "capacity", 1, 1, 0xc0, 0x3f, 0xc0, ALL, 0},
    /* 1 fast core next to a middle cluster: the kept threads on cpus 4-7 (the prime and the A710s), not cpu 7
     * alone (a Poco F4 GT tester, 2026-12-07); the helpers left alone (4 kept cores). */
    {"8gen1", "capacity", 1, 1, 0x80, 0x0f, 0xf0, ALL, 0},
    {"8gen1", "freq", 1, 0, 0x80, 0x0f, 0xf0, ALL, 0},
};

static const char *const kept_names[] = {"shadPS4:GpuComm", "main", "bb:VkRecorder", "rendering"};
static const char *const helper_names[] = {"bb:Copy0", "bb:Copy1", "bb:DrawPrep0", "bb:DrawScan",
                                           "JobThread", "AudioOutThread", "renderingSub"};
static const char *const free_names[] = {"Resource Loader", "bb:Present", "DelayJobThread"};

static uint64_t to_mask(const cpu_set_t *set) {
    uint64_t mask = 0;
    for (int c = 0; c < 64; ++c)
        if (CPU_ISSET(c, set)) mask |= 1ull << c;
    return mask;
}
static void mask_text(uint64_t mask, char *out, unsigned size) { b4s_cores_text(mask, out, size); }

static void write_value(const char *dir, const char *file, long value) {
    char path[768];
    snprintf(path, sizeof path, "%s/%s", dir, file);
    FILE *f = fopen(path, "w");
    if (!f) {
        perror(path);
        exit(2);
    }
    fprintf(f, "%ld\n", value);
    fclose(f);
}
/* <tmp>/<phone>/possible, cpuN/cpu_capacity, cpuN/cpufreq/cpuinfo_max_freq */
static void make_tree(const char *tmp, const Phone *p, char *root, size_t size) {
    snprintf(root, size, "%s/%s", tmp, p->name);
    mkdir(root, 0755);
    char path[512];
    snprintf(path, sizeof path, "%s/possible", root);
    FILE *f = fopen(path, "w");
    if (!f) {
        perror(path);
        exit(2);
    }
    fputs("0-7\n", f);
    fclose(f);
    for (int c = 0; c < 8; ++c) {
        char cpu[512], freq[600];
        snprintf(cpu, sizeof cpu, "%s/cpu%d", root, c);
        mkdir(cpu, 0755);
        snprintf(freq, sizeof freq, "%s/cpufreq", cpu);
        mkdir(freq, 0755);
        write_value(freq, "cpuinfo_max_freq", p->khz[c]);
        if (p->capacity[c]) write_value(cpu, "cpu_capacity", p->capacity[c]);
    }
}

typedef struct {
    const char *name;
    uint64_t mask;
} Probe;
static void *probe_main(void *arg) {
    Probe *probe = arg;
    char linux_name[16];
    snprintf(linux_name, sizeof linux_name, "%s", probe->name);
    pthread_setname_np(pthread_self(), linux_name);
    b4s_thread_placed(probe->name);
    cpu_set_t set;
    CPU_ZERO(&set);
    probe->mask = sched_getaffinity(0, sizeof set, &set) == 0 ? to_mask(&set) : 0;
    return NULL;
}

static int failures, checks;
static void expect_mask(const char *what, uint64_t got, uint64_t want, uint64_t all) {
    char got_text[64], want_text[64];
    ++checks;
    mask_text(got, got_text, sizeof got_text);
    mask_text(want == ALL ? all : want, want_text, sizeof want_text);
    if (got != (want == ALL ? all : want)) {
        ++failures;
        printf("FAIL: %s on cpus %s, expected %s%s\n", what, got_text, want_text, want == ALL ? " (not placed)" : "");
    } else {
        printf("ok:   %s on cpus %s%s\n", what, got_text, want == ALL ? " (not placed)" : "");
    }
}

static int run_case(const Case *t, const Phone *p, const char *root, uint64_t all) {
    setenv("B4S_TEST_SYSFS", root, 1);
    setenv("B4S_CORE_CLASS", t->core_class, 1);
    setenv("B4S_NARROW_PLACE", t->narrow ? "1" : "0", 1);
    unsetenv("BB_COPY_THREADS");
    unsetenv("BB_PREP_WORKERS");
    unsetenv("B4S_THREAD_BUDGET");
    printf("== %s: %s; B4S_CORE_CLASS=%s B4S_NARROW_PLACE=%d\n", p->name, p->what, t->core_class, t->narrow);
    b4s_thread_budget_init(); /* as SDL_main */
    const B4sCores *cores = b4s_cores();
    char fast[64], slow[64];
    mask_text(cores->fast, fast, sizeof fast);
    mask_text(cores->slow, slow, sizeof slow);
    ++checks;
    if (cores->by_capacity != t->by_capacity || cores->fast != t->fast || cores->slow != t->slow) {
        char want_fast[64], want_slow[64];
        mask_text(t->fast, want_fast, sizeof want_fast);
        mask_text(t->slow, want_slow, sizeof want_slow);
        ++failures;
        printf("FAIL: classes by %s, fast %s, slow %s; expected by %s, fast %s, slow %s\n",
               cores->by_capacity ? "cpu_capacity" : "cpuinfo_max_freq", fast, slow,
               t->by_capacity ? "cpu_capacity" : "cpuinfo_max_freq", want_fast, want_slow);
    } else {
        printf("ok:   classes by %s, fast %s, slow %s\n", cores->by_capacity ? "cpu_capacity" : "cpuinfo_max_freq", fast,
               slow);
    }
    const char *copies = getenv("BB_COPY_THREADS"), *prep = getenv("BB_PREP_WORKERS");
    const int pools = copies && prep && !strcmp(copies, "2") && !strcmp(prep, "4");
    ++checks;
    if (pools != t->pools || (!t->pools && (copies || prep))) {
        ++failures;
        printf("FAIL: pools BB_COPY_THREADS=%s BB_PREP_WORKERS=%s, expected %s\n", copies ? copies : "(unset)",
               prep ? prep : "(unset)", t->pools ? "2 and 4" : "unset");
    } else {
        printf("ok:   pools BB_COPY_THREADS=%s BB_PREP_WORKERS=%s\n", copies ? copies : "(unset)", prep ? prep : "(unset)");
    }
    if (__builtin_popcountll(all) < 8) {
        printf("note: this PC gives the process %d CPUs, fewer than the phone's 8: the threads' CPUs are not checked\n",
               __builtin_popcountll(all));
        return failures;
    }
    /* One thread at a time, in the order the game names them (the kept ones first). */
    const size_t kept_n = sizeof kept_names / sizeof *kept_names, helper_n = sizeof helper_names / sizeof *helper_names,
                 free_n = sizeof free_names / sizeof *free_names;
    for (size_t i = 0; i < kept_n + helper_n + free_n; ++i) {
        Probe probe = {i < kept_n ? kept_names[i] : i < kept_n + helper_n ? helper_names[i - kept_n]
                                                                          : free_names[i - kept_n - helper_n], 0};
        pthread_t thread;
        if (pthread_create(&thread, NULL, probe_main, &probe) != 0) {
            printf("FAIL: pthread_create\n");
            return ++failures;
        }
        pthread_join(thread, NULL);
        char what[64];
        snprintf(what, sizeof what, "'%s'", probe.name);
        expect_mask(what, probe.mask, i < kept_n ? t->kept : i < kept_n + helper_n ? t->helpers : ALL, all);
    }
    return failures;
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *tmp = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof set, &set) != 0) {
        perror("sched_getaffinity");
        return 2;
    }
    const uint64_t all = to_mask(&set);
    int failed = 0;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        const Phone *p = NULL;
        for (size_t j = 0; j < sizeof phones / sizeof *phones; ++j)
            if (!strcmp(phones[j].name, cases[i].phone)) p = &phones[j];
        if (!p) {
            printf("FAIL: no phone %s\n", cases[i].phone);
            return 1;
        }
        char root[256];
        make_tree(tmp, p, root, sizeof root);
        fflush(stdout);
        const pid_t child = fork(); /* a fresh process: the classes and the placement are read once */
        if (child == 0) {
            const int f = run_case(&cases[i], p, root, all);
            printf("   %d checks, %d failed\n", checks, f);
            fflush(stdout);
            _exit(f ? 1 : 0);
        }
        int status = 0;
        if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status)) ++failed;
    }
    printf("%s: %d of %zu cases failed\n", failed ? "FAILED" : "PASSED", failed, sizeof cases / sizeof *cases);
    return failed ? 1 : 0;
}
