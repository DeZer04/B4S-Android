// SPDX-License-Identifier: GPL-2.0-or-later
// engine: BB_GPU_PROFILE=1 — GPU time per render pass, dispatch and upscaler run. A timestamp is
// written where each of them starts (and at the frame end); the time to the next timestamp is
// charged to its label, barriers and copies recorded in between included. Results are read four
// frames later and printed every 5 s: GPU ms per frame by label.
// B4S 2026-12-06: draws per label, a summary by target set (size, formats, depth), and
// BB_GPU_PROFILE=2: a pass begun again on the same attachments (after a buffer copy, a barrier, an
// upload) gets no timestamp of its own; its time stays with the pass's label and the begin is counted
// ("begins"), so the table is one row per pass and the profile serializes the GPU less often.

#pragma once

#include <array>
#include <chrono>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Scheduler;

class GpuProfiler {
public:
    /// The profiler when BB_GPU_PROFILE=1, else null.
    static GpuProfiler* Get() noexcept {
        return instance_ptr;
    }
    static void Init(const Instance& instance, Scheduler& scheduler);

    /// B4S: BB_GPU_PROFILE=2 (passes begun again on the same attachments get no timestamp).
    [[nodiscard]] bool Coarse() const noexcept {
        return coarse;
    }
    /// B4S: a draw recorded in the open segment.
    void NoteDraw() noexcept {
        ++segment_draws;
    }
    /// B4S (BB_GPU_PROFILE=2): the open segment's pass was begun again without a timestamp.
    void Continue() {
        ++rebegins[current];
    }

    /// Starts a segment labelled `key`; `describe` names it the first time the key is seen.
    template <typename Describe>
    void Mark(u64 key, Describe&& describe) {
        if (!described.contains(key)) {
            described.emplace(key, describe());
        }
        WriteTimestamp(key);
    }

    /// The label of the open segment, for Resume after a nested segment (transfers).
    [[nodiscard]] u64 Current() const noexcept {
        return current;
    }
    /// Continues the segment of `key` (a label seen before) where a nested one ends.
    void Resume(u64 key) {
        WriteTimestamp(key);
    }
    /// B4S: starts a segment whose timestamp the caller writes itself (Write) inside commands it
    /// records in one piece (the presenter's passes). Reserve in command order; ~0u: none left.
    template <typename Describe>
    u32 Reserve(u64 key, Describe&& describe) {
        if (!described.contains(key)) {
            described.emplace(key, describe());
        }
        if (used[slice] + 1 >= SliceQueries) {
            return ~0u;
        }
        CloseSegment();
        keys[slice].push_back(key);
        draws[slice].push_back(0);
        current = key;
        return slice * SliceQueries + used[slice]++;
    }
    /// B4S: writes a timestamp Reserve returned (outside render passes).
    void Write(vk::CommandBuffer cmdbuf, u32 query) const {
        if (query != ~0u) {
            cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, *pool, query);
        }
    }

    /// Whether `other` is the scheduler it records into (the presenter has its own).
    [[nodiscard]] bool Records(const Scheduler* other) const noexcept {
        return other == &scheduler;
    }

    /// At the display pass: closes the frame's last segment, reads an old frame's results.
    void BeginFrame();

private:
    GpuProfiler(const Instance& instance, Scheduler& scheduler);
    void WriteTimestamp(u64 key);
    /// B4S: the draws counted since the last timestamp go to the segment it opened.
    void CloseSegment() {
        if (!draws[slice].empty()) {
            draws[slice].back() += segment_draws;
        }
        segment_draws = 0;
    }
    void Collect(u32 slice);
    void Print();

    static constexpr u32 NumSlices = 4;
    static constexpr u32 SliceQueries = 4096;
    static inline GpuProfiler* instance_ptr = nullptr;

    vk::Device device;
    Scheduler& scheduler;
    vk::UniqueQueryPool pool;
    double period_ns = 1.0;
    u32 slice = 0;
    std::array<std::vector<u64>, NumSlices> keys; ///< label of each timestamp but the last
    std::array<std::vector<u32>, NumSlices> draws; ///< B4S: draws in each segment
    u32 segment_draws = 0;
    bool coarse = false;
    std::unordered_map<u64, u64> rebegins; ///< B4S: BB_GPU_PROFILE=2 begins without a timestamp
    std::array<u32, NumSlices> used{};
    std::array<bool, NumSlices> pending{};
    std::unordered_map<u64, std::string> described;
    struct Total {
        double ms = 0;
        u64 segments = 0;
        u64 draws = 0;
    };
    std::unordered_map<u64, Total> totals;
    u64 frames = 0;
    u64 current = 0;
    std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
};

} // namespace Vulkan
