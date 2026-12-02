// B4S: force-included into every translation unit of the renderer on Android arm64.
//
// __rdtsc(): the PC code treats it as a GHz-class cycle counter (spin limits such as
// "800000 cycles"), so it returns nanoseconds from the generic timer rather than raw
// 19.2 MHz ticks, which would make those limits ~50x longer. Code that needs the guest's
// TSC uses Common::FencedRDTSC() / runtime_tsc_frequency() instead (common/rdtsc.h).
// __builtin_ia32_pause(): the x86 spin-wait hint becomes arm64 `yield`.
#pragma once
#if defined(__aarch64__)
#include <stdint.h>

static inline uint64_t b4s_counter_frequency(void) {
    uint64_t f;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return f;
}

static inline uint64_t __rdtsc(void) {
    static uint64_t frequency;
    if (!frequency) {
        frequency = b4s_counter_frequency();
    }
    uint64_t ticks;
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(ticks));
    return (uint64_t)((unsigned __int128)ticks * 1000000000u / frequency);
}

#define __builtin_ia32_pause() __asm__ volatile("yield" ::: "memory")
#endif
