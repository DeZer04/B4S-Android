// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <limits>
#ifdef B4S_ANDROID
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include "../../../../b4s/gpu_stall.h" // B4S: runtime/b4s (not on bbgpu's include path)
#endif
#include "video_core/renderer_vulkan/vk_breadcrumbs.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

#include "common/assert.h"

namespace Vulkan {

constexpr u64 WAIT_TIMEOUT = std::numeric_limits<u64>::max();

Semaphore::Semaphore(const Instance& instance_) : instance{instance_} {
    const vk::StructureChain semaphore_chain = {
        vk::SemaphoreCreateInfo{},
        vk::SemaphoreTypeCreateInfo{
            .semaphoreType = vk::SemaphoreType::eTimeline,
            .initialValue = 0,
        },
    };
    auto [semaphore_result, sem] =
        instance.GetDevice().createSemaphoreUnique(semaphore_chain.get());
    ASSERT_MSG(semaphore_result == vk::Result::eSuccess, "Failed to create master semaphore: {}",
               vk::to_string(semaphore_result));
    semaphore = std::move(sem);
#ifdef B4S_ANDROID
    Watch(this, true);
#endif
}

#ifdef B4S_ANDROID
Semaphore::~Semaphore() {
    Watch(this, false);
}
#else
Semaphore::~Semaphore() = default;
#endif

#ifdef B4S_ANDROID
namespace {
// B4S, 2026-12-08 (docs/research/a6xx-13min-2026-12-08.md): for the a6xx watch (b4s/perf_android.c, every 60 s and
// at a device loss): each timeline's ticks, when the GPU last finished a submission, the progress reads. Nothing here
// runs per frame beyond a clock read when the GPU has moved on.
std::atomic<u64> g_reads{0}, g_slow_reads{0}, g_last_progress_ns{0};
std::mutex g_watch_mutex;
std::array<const Semaphore*, 4> g_watched{};

u64 SteadyNs() {
    return u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
                   .count());
}

/// B4S: the counter read is a zero-timeout poll of the submissions in flight (Mesa's emulated
/// timeline on KGSL). Turnip builds before Mesa's kgsl_poll_timestamp (2026; e.g. K11MCH1 v26,
/// Mesa 26.0-devel) pass the 0 ms to KGSL's wait ioctl, which waits until the GPU is done:
/// every "is it free yet?" becomes a wait for the GPU (ARMSX3 #281: +26 % once fixed). The
/// bundled Vauzi v4.6 (Mesa 27.0-devel, 2026-11-08) polls. Slow reads are reported.
void NoteCounterRead(std::chrono::steady_clock::duration took) {
    static std::atomic<u64> window_start{0};
    const u64 n = g_reads.fetch_add(1, std::memory_order_relaxed) + 1;
    if (took < std::chrono::milliseconds(2)) {
        return;
    }
    const u64 s = g_slow_reads.fetch_add(1, std::memory_order_relaxed) + 1;
    const u64 now_s = u64(std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count());
    u64 start = window_start.load(std::memory_order_relaxed);
    if (s <= 3 || (now_s >= start + 10 &&
                   window_start.compare_exchange_strong(start, now_s, std::memory_order_relaxed))) {
        std::printf("B4S: GPU progress read took %.1f ms (%llu of %llu reads over 2 ms): the GPU "
                    "driver waits on zero-timeout polls; use the bundled Turnip\n",
                    std::chrono::duration<double, std::milli>(took).count(),
                    static_cast<unsigned long long>(s), static_cast<unsigned long long>(n));
    }
}
} // namespace

void Semaphore::Watch(const Semaphore* semaphore, bool add) {
    std::scoped_lock lock{g_watch_mutex};
    for (auto& slot : g_watched) {
        if (add ? slot == nullptr : slot == semaphore) {
            slot = add ? semaphore : nullptr;
            return;
        }
    }
}

/// B4S, 2026-12-08: the timelines for the a6xx watch line (b4s/perf_android.c).
extern "C" void bbgpu_timeline_line(char* out, size_t size) {
    std::scoped_lock lock{g_watch_mutex};
    int n = std::snprintf(out, size, "timelines (tick to come, finished by the GPU as last read):");
    for (std::size_t i = 0; i < g_watched.size() && n > 0 && std::size_t(n) < size; ++i) {
        if (const Semaphore* s = g_watched[i]) {
            const u64 next = s->CurrentTick(), done = s->KnownGpuTick();
            n += std::snprintf(out + n, size - std::size_t(n), " #%zu %llu/%llu (%llu in flight);", i,
                               static_cast<unsigned long long>(next), static_cast<unsigned long long>(done),
                               static_cast<unsigned long long>(next > done + 1 ? next - done - 1 : 0));
        }
    }
    const u64 last = g_last_progress_ns.load(std::memory_order_relaxed);
    if (n > 0 && std::size_t(n) < size) {
        n += std::snprintf(out + n, size - std::size_t(n),
                           " the GPU last finished a submission %.0f ms ago; progress reads %llu (%llu over 2 ms)",
                           last ? double(SteadyNs() - last) / 1e6 : -1.0,
                           static_cast<unsigned long long>(g_reads.load(std::memory_order_relaxed)),
                           static_cast<unsigned long long>(g_slow_reads.load(std::memory_order_relaxed)));
    }
}
#endif

void Semaphore::Refresh() {
    u64 this_tick{};
    u64 counter{};
    do {
        this_tick = gpu_tick.load(std::memory_order_acquire);
#ifdef B4S_ANDROID
        const auto read_start = std::chrono::steady_clock::now();
#endif
        auto [counter_result, cntr] = instance.GetDevice().getSemaphoreCounterValue(*semaphore);
#ifdef B4S_ANDROID
        NoteCounterRead(std::chrono::steady_clock::now() - read_start);
#endif
        if (counter_result == vk::Result::eErrorDeviceLost) {
            Breadcrumbs::ReportDeviceLost("reading the GPU progress");
        }
        ASSERT_MSG(counter_result == vk::Result::eSuccess,
                   "Failed to get master semaphore value: {}", vk::to_string(counter_result));
        counter = cntr;
        if (counter < this_tick) {
            return;
        }
#ifdef B4S_ANDROID
        if (counter > this_tick) {
            b4s_gpu_progress(); // B4S: the GPU finished a submission (b4s/gpu_stall.c)
            g_last_progress_ns.store(SteadyNs(), std::memory_order_relaxed); // B4S, 2026-12-08: the a6xx watch
        }
#endif
    } while (!gpu_tick.compare_exchange_weak(this_tick, counter, std::memory_order_release,
                                             std::memory_order_relaxed));
}

void Semaphore::Wait(u64 tick) {
    // No need to wait if the GPU is ahead of the tick
    if (IsFree(tick)) {
        return;
    }
    // Update the GPU tick and try again
    Refresh();
    if (IsFree(tick)) {
        return;
    }

    // If none of the above is hit, fallback to a regular wait
    const vk::SemaphoreWaitInfo wait_info = {
        .semaphoreCount = 1,
        .pSemaphores = &semaphore.get(),
        .pValues = &tick,
    };

#ifdef B4S_ANDROID
    // B4S, 2026-12-02: waited in 1 s steps; 3 s without any GPU progress, with the app in front, is a
    // stall ("GPU macet", b4s/gpu_stall.c).
    B4sStallWatch watch;
    b4s_stall_watch_begin(&watch);
    // B4S, 2026-12-08: for the stall snapshot: the tick waited for, the tick the GPU had finished.
    B4sWaitScope wait_scope{"Vulkan timeline wait (tick, GPU finished)", tick, KnownGpuTick()};
    const u64 timeout = 1'000'000'000ull;
#else
    const u64 timeout = WAIT_TIMEOUT;
#endif
    // engine: a lost device ends the wait with a report instead of a silent endless loop.
    while (true) {
        const vk::Result result = instance.GetDevice().waitSemaphores(&wait_info, timeout);
        if (result == vk::Result::eSuccess) {
            break;
        }
#ifdef B4S_ANDROID
        if (result == vk::Result::eTimeout) {
            b4s_stall_watch_check(&watch, "a GPU submission (fence)");
            continue;
        }
#endif
        if (result == vk::Result::eErrorDeviceLost) {
            Breadcrumbs::ReportDeviceLost("waiting for a submission");
            ASSERT_MSG(false, "Device lost while waiting for a submission");
        }
    }
#ifdef B4S_ANDROID
    b4s_stall_watch_end(&watch, "a GPU submission (fence)");
#endif
    Refresh();
}

} // namespace Vulkan
