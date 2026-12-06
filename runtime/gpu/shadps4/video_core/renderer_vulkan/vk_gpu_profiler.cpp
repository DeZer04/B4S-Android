// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

void GpuProfiler::Init(const Instance& instance, Scheduler& scheduler) {
    const char* env = std::getenv("BB_GPU_PROFILE");
    if (!env || (env[0] != '1' && env[0] != '2') || instance_ptr) {
        return;
    }
    instance_ptr = new GpuProfiler(instance, scheduler);
    instance_ptr->coarse = env[0] == '2';
    if (instance_ptr->coarse) {
        std::printf("GPU profile: BB_GPU_PROFILE=2: a pass begun again on the same attachments "
                    "keeps its timestamp (one row per pass)\n");
    }
}

GpuProfiler::GpuProfiler(const Instance& instance, Scheduler& scheduler_)
    : device{instance.GetDevice()}, scheduler{scheduler_} {
    const vk::QueryPoolCreateInfo info = {
        .queryType = vk::QueryType::eTimestamp,
        .queryCount = NumSlices * SliceQueries,
    };
    pool = Check<"create timestamp query pool">(device.createQueryPoolUnique(info));
    device.resetQueryPool(*pool, 0, NumSlices * SliceQueries);
    period_ns = instance.GetPhysicalDevice().getProperties().limits.timestampPeriod;
    for (auto& k : keys) {
        k.reserve(SliceQueries);
    }
    for (auto& d : draws) {
        d.reserve(SliceQueries);
    }
    std::printf("GPU profile: on (timestamp period %.2f ns)\n", period_ns);
}

void GpuProfiler::WriteTimestamp(u64 key) {
    if (used[slice] + 1 >= SliceQueries) {
        return; // the frame's slice is full: the rest of the frame goes to the last label
    }
    // Outside render passes: radv_CmdWriteTimestamp2 crashed inside some. Marks sit where a
    // pass, dispatch or submission ends anyway.
    scheduler.EndRendering(Tbr::PassEnd::Profiler);
    const u32 query = slice * SliceQueries + used[slice]++;
    CloseSegment();
    keys[slice].push_back(key);
    draws[slice].push_back(0);
    current = key;
    scheduler.Record([pool = *pool, query](vk::CommandBuffer cmdbuf) {
        cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, pool, query);
    });
}

void GpuProfiler::BeginFrame() {
    // Close the frame: one more timestamp without a label.
    CloseSegment();
    if (used[slice] > 0 && used[slice] < SliceQueries) {
        scheduler.EndRendering(Tbr::PassEnd::Profiler);
        const u32 query = slice * SliceQueries + used[slice]++;
        scheduler.Record([pool = *pool, query](vk::CommandBuffer cmdbuf) {
            cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, pool, query);
        });
        pending[slice] = true;
    }
    slice = (slice + 1) % NumSlices;
    // The oldest slice: its frame was submitted four frames ago.
    if (pending[slice]) {
        Collect(slice);
    }
    if (used[slice]) {
        device.resetQueryPool(*pool, slice * SliceQueries, used[slice]);
    }
    used[slice] = 0;
    keys[slice].clear();
    draws[slice].clear();
    pending[slice] = false;
    Print();
}

void GpuProfiler::Collect(u32 which) {
    const u32 count = used[which];
    std::vector<u64> stamps(count);
    // Four frames on this is complete unless the GPU lags that far: then wait for it.
    const auto result = device.getQueryPoolResults(
        *pool, which * SliceQueries, count, count * sizeof(u64), stamps.data(), sizeof(u64),
        vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWait);
    if (result != vk::Result::eSuccess) {
        return;
    }
    for (u32 i = 0; i + 1 < count; ++i) {
        const double ms = double(stamps[i + 1] - stamps[i]) * period_ns / 1e6;
        auto& total = totals[keys[which][i]];
        total.ms += ms;
        ++total.segments;
        total.draws += i < draws[which].size() ? draws[which][i] : 0;
    }
    ++frames;
}

void GpuProfiler::Print() {
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5) || frames == 0) {
        return;
    }
    window = now;
    std::vector<std::pair<u64, Total>> sorted(totals.begin(), totals.end());
    std::ranges::sort(sorted, [](const auto& a, const auto& b) { return a.second.ms > b.second.ms; });
    double sum = 0;
    for (const auto& [key, total] : sorted) {
        sum += total.ms;
    }
    std::printf("GPU profile: %.2f ms/frame over %llu frames, %zu labels (ms/frame, begins/frame, "
                "draws/frame)\n",
                sum / frames, static_cast<unsigned long long>(frames), sorted.size());
    const auto begins = [&](u64 key, const Total& total) {
        const auto found = rebegins.find(key);
        return double(total.segments + (found != rebegins.end() ? found->second : 0)) / frames;
    };
    for (size_t i = 0; i < std::min<size_t>(sorted.size(), 30); ++i) {
        const auto& [key, total] = sorted[i];
        std::printf("  %6.3f ms/frame %5.1f/frame %6.1f draws  %s\n", total.ms / frames,
                    begins(key, total), double(total.draws) / frames, described[key].c_str());
    }
    // B4S: the same by target set (a pass label up to its shaders: size, formats, depth), every
    // label counted, so the rows of one kind of pass add up.
    struct Group {
        double ms = 0, begins = 0, draws = 0;
        u32 labels = 0;
    };
    std::unordered_map<std::string, Group> groups;
    for (const auto& [key, total] : sorted) {
        const std::string& name = described[key];
        const size_t shaders = name.rfind(" vs ");
        auto& group = groups[name.rfind("pass ", 0) == 0 && shaders != std::string::npos
                                 ? name.substr(0, shaders)
                                 : name];
        group.ms += total.ms / frames;
        group.begins += begins(key, total);
        group.draws += double(total.draws) / frames;
        ++group.labels;
    }
    std::vector<std::pair<std::string, Group>> by_group(groups.begin(), groups.end());
    std::ranges::sort(by_group,
                      [](const auto& a, const auto& b) { return a.second.ms > b.second.ms; });
    std::printf("GPU profile by target set (ms/frame, begins/frame, draws/frame, labels):\n");
    for (size_t i = 0; i < std::min<size_t>(by_group.size(), 12); ++i) {
        const auto& [name, group] = by_group[i];
        std::printf("  %6.3f ms/frame %5.1f/frame %6.1f draws %3u  %s\n", group.ms, group.begins,
                    group.draws, group.labels, name.c_str());
    }
    std::fflush(stdout);
    totals.clear();
    rebegins.clear();
    frames = 0;
}

} // namespace Vulkan
