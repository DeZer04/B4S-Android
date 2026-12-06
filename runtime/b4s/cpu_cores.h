/* B4S, 2026-12-07: the phone's core classes, read once for every part of the runtime that picks the big
 * cluster (b4s/cpu_cores.c; docs/research/thread-budget.md §9). */
#ifndef B4S_CPU_CORES_H
#define B4S_CPU_CORES_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define B4S_CORES_MAX 64

typedef struct {
    int count;                    /* CPUs configured (/sys/devices/system/cpu/possible) */
    int by_capacity;              /* 1: classified by cpu_capacity; 0: by cpuinfo_max_freq */
    const char *why;              /* why not by cpu_capacity ("" when it was) */
    int uniform;                  /* the cores do not differ (or nothing was readable): no fast/slow split */
    long khz[B4S_CORES_MAX];      /* cpuinfo_max_freq, 0: unreadable */
    long capacity[B4S_CORES_MAX]; /* cpu_capacity, 0: unreadable */
    uint64_t fast;                /* within 85 % of the largest (every core when uniform) */
    uint64_t slow;                /* the slowest cluster (none when uniform) */
    uint64_t others;              /* the cores read that are not fast */
    int fast_count, slow_count;
    long fast_khz, slow_khz;      /* the fastest clock; the slow cluster's clock (0: no slow cores) */
    int top_cpu;                  /* the largest core (its cpufreq policy speaks for its cluster); -1: unknown */
} B4sCores;

/* The cores, read and logged once (B4S_CORE_CLASS=capacity, the default, or freq). */
const B4sCores *b4s_cores(void);

/* "0-3,6" for a mask of CPUs, "none" for 0. */
void b4s_cores_text(uint64_t mask, char *out, unsigned size);

#ifdef __cplusplus
}
#endif

#endif /* B4S_CPU_CORES_H */
