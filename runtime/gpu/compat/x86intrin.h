// B4S: arm64 stand-in for <x86intrin.h> in the PC port's renderer, which only uses __rdtsc()
// (cycle-based throttles and timing) and the pause hint. Found first via -I on Android builds.
#pragma once
#if defined(__aarch64__)
#include "b4s_gpu_compat.h"
#else
#include_next <x86intrin.h>
#endif
