// SPDX-License-Identifier: GPL-2.0-or-later
// B4S-Android: stand-in for the PC port's GPU checkpoints (VK_NV_device_diagnostic_checkpoints,
// read after a device loss), whose source is not in the published repository. NVIDIA-only:
// never wanted here; the AMD-style breadcrumbs (vk_breadcrumbs.cpp) are separate.
//
// The hooks sit on every draw and dispatch (Note) and every presented frame (NextFrame), so with
// B4S_GPU_STATS=1 they count them: once a second "GPU stats: <fps> frames/s, <n> draws and <m>
// dispatches per frame" (stdout).
#pragma once

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {
class Instance;
}

namespace Vulkan::Checkpoints {

namespace Stats {
// B4S, 2026-12-07: a plain byte once read (every draw), no function-local static's guard (a load-acquire).
inline std::atomic<signed char> enabled_state{-1};
inline bool Enabled() {
    const signed char state = enabled_state.load(std::memory_order_relaxed);
    if (state >= 0) [[likely]] {
        return state != 0;
    }
    const char* env = std::getenv("B4S_GPU_STATS");
    const bool on = env && env[0] == '1';
    enabled_state.store(on ? 1 : 0, std::memory_order_relaxed);
    return on;
}
inline std::atomic<u64> draws{0};
inline std::atomic<u64> dispatches{0};
inline std::atomic<u64> frames{0};
} // namespace Stats

inline bool Wanted() {
    return false;
}
inline void Init(const Instance& /*instance*/) {}
inline u32 Note(const char* what, u64 /*a*/ = 0, u64 /*b*/ = 0, u64 /*c*/ = 0) {
    if (Stats::Enabled()) {
        (std::strncmp(what, "draw", 4) == 0 ? Stats::draws : Stats::dispatches)
            .fetch_add(1, std::memory_order_relaxed);
    }
    return 0;
}
inline void Start(vk::CommandBuffer /*cmdbuf*/, u32 /*checkpoint*/) {}
inline void Finish(vk::CommandBuffer /*cmdbuf*/, u32 /*checkpoint*/) {}
inline void NextFrame() {
    if (!Stats::Enabled()) {
        return;
    }
    using Clock = std::chrono::steady_clock;
    static Clock::time_point window = Clock::now();
    const u64 frames = Stats::frames.fetch_add(1, std::memory_order_relaxed) + 1;
    const auto now = Clock::now();
    const double seconds = std::chrono::duration<double>(now - window).count();
    if (seconds < 1.0) {
        return;
    }
    window = now;
    Stats::frames = 0;
    const u64 draws = Stats::draws.exchange(0), dispatches = Stats::dispatches.exchange(0);
    std::printf("GPU stats: %.1f frames/s, %.0f draws and %.0f dispatches per frame\n",
                frames / seconds, double(draws) / frames, double(dispatches) / frames);
}
inline void Dump() {}

} // namespace Vulkan::Checkpoints
