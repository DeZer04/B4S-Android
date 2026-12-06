/* B4S, 2026-12-07 (docs/research/thread-budget.md §9): the phone's core classes, read once for every part
 * of the runtime that picks the big cluster, so their logs agree: b4s/thread_placement.c (the threads kept
 * on the fast cores, B4S_THREAD_BUDGET, the few-fast-cores placement), b4s/perf_android.c (the cluster whose
 * clock the monitor logs), b4s/mem_pressure.c (the big/little split of "CPUs busy", the headroom helper's
 * little cores).
 *
 * Fast cores: within 85 % of the largest. The measure is the kernel's cpu_capacity
 * (/sys/devices/system/cpu/cpuN/cpu_capacity: the scheduler's performance of the core, its work per clock
 * times its top clock, 1024 for the largest) when it is readable for every CPU and not all equal; else
 * cpuinfo_max_freq, as before. The clock alone misjudges an in-order little core clocked close to the big
 * ones: on the Helio G99/G100 (MT6789: 2x Cortex-A76 at 2.2 GHz, 6x A55 at 2.0 GHz, 91 %) all 8 cores
 * counted as fast, so the threads kept on them could run anywhere. Slow cores: the slowest cluster
 * (smallest capacity, else lowest clock). One class (all alike, or nothing readable): nothing to choose.
 *
 * B4S_CORE_CLASS=capacity (default) | freq (the clock only, as before). One "cores:" line gives the source,
 * the capacities and clocks per run of CPUs, and the sets. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cpu_cores.h"
#include "log.h"

#ifndef B4S_CPU_SYSFS /* the host test (tools/bench/core_class_test.sh) points it at fake trees */
#define B4S_CPU_SYSFS "/sys/devices/system/cpu"
#endif

static pthread_once_t cores_once = PTHREAD_ONCE_INIT;
static B4sCores cores;

static long cores_value(const char *root, int cpu, const char *file) {
    char path[256];
    snprintf(path, sizeof path, "%s/cpu%d/%s", root, cpu, file);
    FILE *f = fopen(path, "r");
    long value = 0;
    if (f) {
        if (fscanf(f, "%ld", &value) != 1 || value < 0) value = 0;
        fclose(f);
    }
    return value;
}

/* The configured CPUs: the last one in <root>/possible ("0-7") plus one, as bionic's sysconf counts them. */
static int cores_count(const char *root) {
    char path[256], text[128];
    snprintf(path, sizeof path, "%s/possible", root);
    int count = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        if (fgets(text, sizeof text, f))
            for (char *p = text; *p;) {
                if (!isdigit((unsigned char)*p)) { /* "-" and "," are separators here, not signs */
                    ++p;
                    continue;
                }
                char *end;
                count = (int)strtol(p, &end, 10) + 1;
                p = end;
            }
        fclose(f);
    }
    if (count <= 0) count = (int)sysconf(_SC_NPROCESSORS_CONF);
    return count < 1 ? 1 : count > B4S_CORES_MAX ? B4S_CORES_MAX : count;
}

void b4s_cores_text(uint64_t mask, char *out, unsigned size) {
    size_t used = 0;
    out[0] = 0;
    for (int c = 0; c < B4S_CORES_MAX && used < size; ++c) {
        if (!(mask >> c & 1)) continue;
        int last = c;
        while (last + 1 < B4S_CORES_MAX && (mask >> (last + 1) & 1)) ++last;
        const int n = last > c ? snprintf(out + used, size - used, "%s%d-%d", used ? "," : "", c, last)
                               : snprintf(out + used, size - used, "%s%d", used ? "," : "", c);
        if (n < 0) break;
        used += (size_t)n;
        c = last;
    }
    if (!out[0]) snprintf(out, size, "none");
}

/* "0-5 448, 6-7 1024": runs of CPUs with the same value ("?": unreadable). */
static void cores_runs(const long *value, long divisor, int count, char *out, size_t size) {
    size_t used = 0;
    out[0] = 0;
    for (int c = 0; c < count && used < size;) {
        int last = c;
        while (last + 1 < count && value[last + 1] == value[c]) ++last;
        char cpus[32], number[24];
        if (last > c) snprintf(cpus, sizeof cpus, "%d-%d", c, last);
        else snprintf(cpus, sizeof cpus, "%d", c);
        if (value[c]) snprintf(number, sizeof number, "%ld", value[c] / divisor);
        else snprintf(number, sizeof number, "?");
        const int n = snprintf(out + used, size - used, "%s%s %s", used ? ", " : "", cpus, number);
        if (n < 0) break;
        used += (size_t)n;
        c = last + 1;
    }
}

static void cores_init(void) {
    const char *root = B4S_CPU_SYSFS;
    const char *mode = getenv("B4S_CORE_CLASS");
    B4sCores *c = &cores;
    c->count = cores_count(root);
    c->top_cpu = -1;
    int readable = 0, differ = 0;
    for (int i = 0; i < c->count; ++i) {
        c->khz[i] = cores_value(root, i, "cpufreq/cpuinfo_max_freq");
        c->capacity[i] = cores_value(root, i, "cpu_capacity");
        readable += c->capacity[i] > 0;
        differ |= c->capacity[i] != c->capacity[0];
    }
    if (mode && !strcmp(mode, "freq")) c->why = "B4S_CORE_CLASS=freq";
    else if (readable < c->count) c->why = readable ? "cpu_capacity unreadable for some cores" : "cpu_capacity unreadable";
    else if (!differ) c->why = "cpu_capacity all equal";
    else {
        c->by_capacity = 1;
        c->why = "";
    }
    const long *measure = c->by_capacity ? c->capacity : c->khz;
    long top = 0, low = 0;
    for (int i = 0; i < c->count; ++i) {
        const long m = measure[i];
        if (!m) continue;
        if (c->top_cpu < 0 || m > top || (m == top && c->khz[i] > c->khz[c->top_cpu])) {
            top = m;
            c->top_cpu = i;
        }
        if (!low || m < low) low = m;
    }
    c->uniform = !top || top == low;
    for (int i = 0; i < c->count; ++i) {
        const long m = measure[i];
        if (!m) continue;
        if (m * 100 >= top * 85) { /* every readable core when uniform */
            c->fast |= 1ull << i;
            ++c->fast_count;
            if (c->khz[i] > c->fast_khz) c->fast_khz = c->khz[i];
            continue;
        }
        c->others |= 1ull << i;
        if (m == low) {
            c->slow |= 1ull << i;
            ++c->slow_count;
            if (c->khz[i] > c->slow_khz) c->slow_khz = c->khz[i];
        }
    }
    char capacities[192], clocks[192], fast[64], slow[64];
    cores_runs(c->capacity, 1, c->count, capacities, sizeof capacities);
    cores_runs(c->khz, 1000, c->count, clocks, sizeof clocks);
    b4s_cores_text(c->fast, fast, sizeof fast);
    b4s_cores_text(c->slow, slow, sizeof slow);
    LOG_INFO("threads", "cores: %d, classified by %s%s%s%s: cpu_capacity cpus %s; top clock cpus %s MHz; fast (within 85 %% "
             "of the %s) %d: cpus %s; slow (the slowest cluster) %d: cpus %s%s",
             c->count, c->by_capacity ? "cpu_capacity" : "cpuinfo_max_freq", c->by_capacity ? "" : " (", c->why,
             c->by_capacity ? "" : ")", capacities, clocks, c->by_capacity ? "largest" : "fastest", c->fast_count, fast,
             c->slow_count, slow, c->uniform ? "; one class: nothing to choose" : "");
}

const B4sCores *b4s_cores(void) {
    pthread_once(&cores_once, cores_init);
    return &cores;
}
