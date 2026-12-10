// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cmath>
#include <vector>
#include <chrono>
#include <cstdio>
#include <time.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif
#include <cstring>
#include <dirent.h>
#include <unistd.h>
#include "common/assert.h"
#include "bbport_frame_gap.h"
#include "bbport_toggles.h"
#include "bbport_frame_memory.h"
#include "bbport_ndraw.h"
#include "bbport_settings.h"
#include "bbport_heap_sites.h"
#include "bbport_wait_trace.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"
#include "video_core/renderer_vulkan/b4s_a2m.h"
#include "common/debug.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/videoout/driver.h"
#include "core/libraries/kernel/equeue.h"

extern "C" void runtime_sleep_stats(uint64_t* calls, uint64_t* ns);
extern "C" void runtime_wait_report(double frames);
#include "video_core/page_manager.h"
#include "core/libraries/videoout/videoout_error.h"
#include "imgui/renderer/imgui_core.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/renderer_vulkan/vk_breadcrumbs.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

extern std::unique_ptr<Vulkan::Presenter> presenter;
extern std::unique_ptr<AmdGpu::Liverpool> liverpool;

namespace Vulkan {
extern std::atomic<u64> g_bb_compile_ns;
extern std::atomic<u32> g_bb_compiles;
// B4S, 2026-12-08: the GPU thread's compile time by kind, never reset (vk_pipeline_cache.cpp)
extern std::atomic<u64> g_b4s_translate_ns, g_b4s_pipeline_ns, g_b4s_wait_ns;
} // namespace Vulkan

#ifdef B4S_ANDROID
#include "b4s_pacing.h" // B4S_PACE_VSYNC: the cap on whole display refresh periods
// B4S: a frame cap on top of the limit below, changed at run time: B4S_FRAME_CAP at start (the
// app's "30 fps" option), then the thermal governor (b4s/perf_android.c). The swapchain paces its
// presents to it (vk_swapchain.cpp, VK_GOOGLE_display_timing).
namespace {
std::atomic<u32> g_b4s_frame_cap{[] {
    const char* env = std::getenv("B4S_FRAME_CAP");
    return env ? u32(std::clamp(std::atoi(env), 0, 120)) : 0u;
}()};
} // namespace
extern "C" unsigned bbgpu_frame_cap(void) {
    return g_b4s_frame_cap.load(std::memory_order_relaxed);
}
extern "C" void bbgpu_set_frame_cap(unsigned fps) {
    g_b4s_frame_cap.store(std::min(fps, 120u), std::memory_order_relaxed);
}
// B4S, 2026-12-10 (B4S_FPS_AUTO, b4s/perf_android.c): every draw so far, counted with or without the stats lines; a
// second's draws a frame tell a battle (600 or more) from a loading screen (under 300).
extern "C" unsigned long long bbgpu_draws_total(void) {
    return BbStats::draws.load(std::memory_order_relaxed);
}

// B4S PRESENT, 2026-12-06 (b4s_pacing.h, docs/research/present-gsr2-pacing.md): flips queued and not yet
// presented, for B4S_LOW_LATENCY's hold and the "Latency:" line, and when each request was queued (in step with
// `requests`, under the driver's mutex) and taken by the cap. One driver; not members, to leave driver.h alone.
#include <condition_variable>
#include <deque>
#include "../../../../../b4s/input_latency.h" // B4S, 2026-12-10: input -> screen latency, B4S_INPUT_JIT
namespace {
bool TrackFlips() {
    // B4S, 2026-12-10: also for the "Input latency:" line and B4S_INPUT_JIT (b4s/input_latency.c).
    static const bool track = B4sPacing::LatencyStats() || B4sPacing::InputStats() || b4s_lat_jit_enabled();
    return track;
}
std::mutex g_inflight_mutex;
std::condition_variable g_inflight_cv;
u32 g_inflight = 0;               ///< under g_inflight_mutex
int64_t g_last_queued_ns = 0;     ///< under g_inflight_mutex: when the last flip left the hold
std::deque<int64_t> g_flip_times; ///< under the driver's mutex
std::deque<u32> g_flip_seqs;      ///< B4S, 2026-12-10: the game frame of each request (0: none), in step
int64_t g_taken_flip_ns = 0;      ///< PresentThread only: the request it took last
int64_t g_taken_release_ns = 0;
u32 g_taken_seq = 0;
/// B4S, 2026-12-10: the last release (PresentThread), for the hold's give-up (a present that blocks).
std::atomic<int64_t> g_last_release_ns{0};
std::atomic<int64_t> g_cap_period_ns{0};
Libraries::VideoOut::VideoOutDriver* g_b4s_driver = nullptr; ///< B4S, 2026-12-08: for the stall snapshot
} // namespace
#include "../../../../../b4s/gpu_stall.h" // B4S, 2026-12-08: the stall snapshot (runtime/b4s)

// B4S, 2026-12-08 (docs/research/gpu-stall-transition-2026-12-08.md): the stall snapshot's GPU side, called by
// b4s/gpu_stall.c on its own thread: the GPU command thread, the flips, then the Vulkan timelines (last: a driver
// that hung may not answer).
extern "C" void bbgpu_stall_report(void) {
    if (liverpool) {
        liverpool->B4sStallReport();
    }
    if (g_b4s_driver) {
        g_b4s_driver->B4sStallReport();
    }
    if (presenter) {
        presenter->B4sStallReport();
    }
}
#endif

namespace Libraries::VideoOut {

constexpr static bool Is32BppPixelFormat(PixelFormat format) {
    switch (format) {
    case PixelFormat::A8R8G8B8Srgb:
    case PixelFormat::A8B8G8R8Srgb:
    case PixelFormat::A2R10G10B10:
    case PixelFormat::A2R10G10B10Srgb:
    case PixelFormat::A2R10G10B10Bt2020Pq:
        return true;
    default:
        return false;
    }
}

constexpr u32 PixelFormatBpp(PixelFormat pixel_format) {
    switch (pixel_format) {
    case PixelFormat::A16R16G16B16Float:
        return 8;
    default:
        return 4;
    }
}

VideoOutDriver::VideoOutDriver(u32 width, u32 height) {
    main_port.resolution.full_width = width;
    main_port.resolution.full_height = height;
    main_port.resolution.pane_width = width;
    main_port.resolution.pane_height = height;
    const char* separate = std::getenv("BB_PRESENT_THREAD");
    separate_swap = !(separate && separate[0] == '0');
#ifdef B4S_ANDROID
    g_b4s_driver = this; // B4S, 2026-12-08: the stall snapshot (bbgpu_stall_report)
#endif
    if (separate_swap) {
        swap_thread = std::jthread([&](std::stop_token token) { SwapThread(token); });
    }
    present_thread = std::jthread([&](std::stop_token token) { PresentThread(token); });
}

void VideoOutDriver::RunPresenter(std::function<void()> work, bool if_idle) {
    if (!separate_swap) {
        work();
        return;
    }
    {
        std::scoped_lock lock{swap_mutex};
        if (if_idle && (swap_busy || !swap_queue.empty())) {
            return; // a redraw of the last frame is pointless while frames are queued
        }
        swap_queue.push_back(std::move(work));
    }
    swap_cv.notify_one();
}

void VideoOutDriver::SwapThread(std::stop_token token) {
    Common::SetCurrentThreadName("bb:Present");
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    std::fprintf(stderr, "[PRIORITY] thread_present(swap)=above_normal\n");
#endif
    while (true) {
        std::function<void()> work;
        {
            std::unique_lock lock{swap_mutex};
            swap_busy = false;
#ifdef B4S_ANDROID
            B4sWaitScope wait_scope{"present thread idle: no frame to present"}; // B4S, 2026-12-08
#endif
            if (!swap_cv.wait(lock, token, [this] { return !swap_queue.empty(); })) {
                return;
            }
            work = std::move(swap_queue.front());
            swap_queue.pop_front();
            swap_busy = true;
        }
        work();
    }
}

VideoOutDriver::~VideoOutDriver() = default;

int VideoOutDriver::Open(const ServiceThreadParams* params) {
    if (main_port.is_open) {
        return ORBIS_VIDEO_OUT_ERROR_RESOURCE_BUSY;
    }
    main_port.is_open = true;
    liverpool->SetVoPort(&main_port);
    return 1;
}

void VideoOutDriver::Close(s32 handle) {
    std::scoped_lock lock{mutex};

    // Mark as closed
    main_port.is_open = false;
    main_port.flip_rate = 0;
    main_port.prev_index = -1;

    // Clear port information
    std::memset(main_port.buffer_labels.data(), 0, sizeof(main_port.buffer_labels));
    std::memset(main_port.groups.data(), 0, sizeof(main_port.groups));
    std::memset(&main_port.vblank_status, 0, sizeof(main_port.vblank_status));
    main_port.flip_status = FlipStatus{};

    // Re-initialize buffers
    std::memset(main_port.buffer_slots.data(), 0, sizeof(main_port.buffer_slots));
    for (auto& buffer : main_port.buffer_slots) {
        buffer.group_index = -1;
    }

    // Clear events
    for (auto event : main_port.flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.flip_events.clear();
    for (auto event : main_port.vblank_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.vblank_events.clear();
}

VideoOutPort* VideoOutDriver::GetPort(int handle) {
    if (handle != 1) [[unlikely]] {
        return nullptr;
    }
    return &main_port;
}

int VideoOutDriver::RegisterBuffers(VideoOutPort* port, s32 startIndex, void* const* addresses,
                                    s32 bufferNum, const BufferAttribute* attribute) {
    const s32 group_index = port->FindFreeGroup();
    if (group_index >= MaxDisplayBufferGroups) {
        return ORBIS_VIDEO_OUT_ERROR_NO_EMPTY_SLOT;
    }

    if (startIndex + bufferNum > MaxDisplayBuffers || startIndex > MaxDisplayBuffers ||
        bufferNum > MaxDisplayBuffers) {
        LOG_ERROR(Lib_VideoOut,
                  "Attempted to register too many buffers startIndex = {}, bufferNum = {}",
                  startIndex, bufferNum);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    const s32 end_index = startIndex + bufferNum;
    if (bufferNum > 0 &&
        std::any_of(port->buffer_slots.begin() + startIndex, port->buffer_slots.begin() + end_index,
                    [](auto& buffer) { return buffer.group_index != -1; })) {
        return ORBIS_VIDEO_OUT_ERROR_SLOT_OCCUPIED;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "startIndex = {}, bufferNum = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             startIndex, bufferNum, GetPixelFormatString(attribute->pixel_format),
             attribute->aspect_ratio, static_cast<u32>(attribute->tiling_mode), attribute->width,
             attribute->height, attribute->pitch_in_pixel, attribute->option);

    auto& group = port->groups[group_index];
    std::memcpy(&group.attrib, attribute, sizeof(BufferAttribute));
    group.is_occupied = true;

    for (u32 i = 0; i < bufferNum; i++) {
        const uintptr_t address = reinterpret_cast<uintptr_t>(addresses[i]);
        port->buffer_slots[startIndex + i] = VideoOutBuffer{
            .group_index = group_index,
            .address_left = address,
            .address_right = 0,
        };
        Vulkan::FrameCapture::AddDisplayBuffer(address);

        // Reset flip label also when registering buffer
        port->buffer_labels[startIndex + i] = 0;
        port->SignalVoLabel();

        presenter->RegisterVideoOutSurface(group, address);
        LOG_INFO(Lib_VideoOut, "buffers[{}] = {:#x}", i + startIndex, address);
    }

    return group_index;
}

int VideoOutDriver::UnregisterBuffers(VideoOutPort* port, s32 attributeIndex) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    auto& group = port->groups[attributeIndex];
    group.is_occupied = false;

    for (auto& buffer : port->buffer_slots) {
        if (buffer.group_index != attributeIndex) {
            continue;
        }
        buffer.group_index = -1;
    }

    return ORBIS_OK;
}

int VideoOutDriver::ChangeBufferAttribute(VideoOutPort* port, s32 attributeIndex,
                                          const BufferAttribute* attribute) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "attributeIndex = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             attributeIndex, GetPixelFormatString(attribute->pixel_format), attribute->aspect_ratio,
             static_cast<u32>(attribute->tiling_mode), attribute->width, attribute->height,
             attribute->pitch_in_pixel, attribute->option);

    std::unique_lock lock{port->port_mutex};
    std::memcpy(&port->groups[attributeIndex].attrib, attribute, sizeof(BufferAttribute));
    return 0;
}

/// bbport: memory per statistics window: the kernel's count for the game (VRAM and GTT of its
/// DRM clients, RSS) and the parts we know of. GTT holds the game's direct memory (fixed).
static void PrintMemory() {
    u64 vram_kib = 0, gtt_kib = 0;
    std::vector<u64> clients;
    if (DIR* dir = opendir("/proc/self/fdinfo")) {
        while (const dirent* entry = readdir(dir)) {
            char path[64];
            std::snprintf(path, sizeof(path), "/proc/self/fdinfo/%s", entry->d_name);
            FILE* file = std::fopen(path, "r");
            if (!file) {
                continue;
            }
            char line[160];
            bool drm = false;
            unsigned long long client = 0, vram = 0, gtt = 0;
            while (std::fgets(line, sizeof(line), file)) {
                drm |= std::strncmp(line, "drm-driver:", 11) == 0;
                std::sscanf(line, "drm-client-id: %llu", &client);
                std::sscanf(line, "drm-memory-vram: %llu", &vram);
                std::sscanf(line, "drm-memory-gtt: %llu", &gtt);
            }
            std::fclose(file);
            // Duplicated descriptors share a client.
            if (drm && std::find(clients.begin(), clients.end(), client) == clients.end()) {
                clients.push_back(client);
                vram_kib += vram;
                gtt_kib += gtt;
            }
        }
        closedir(dir);
    }
    unsigned long long size_pages = 0, rss_pages = 0;
    if (FILE* statm = std::fopen("/proc/self/statm", "r")) {
        if (std::fscanf(statm, "%llu %llu", &size_pages, &rss_pages) != 2) {
            rss_pages = 0;
        }
        std::fclose(statm);
    }
#ifdef _WIN32
    const u64 rss = u64(rss_pages) * 4096; // no /proc on Windows: 0
#else
    const u64 rss = u64(rss_pages) * u64(sysconf(_SC_PAGESIZE));
#endif
    const u64 device = BbStats::device_alloc_bytes.load() - BbStats::device_free_bytes.load();
    u64 vma_blocks = 0, vma_used = 0;
    Vulkan::VmaDeviceUsage(vma_blocks, vma_used);
    std::printf("Memory: VRAM %llu MiB, GTT %llu MiB, RSS %llu MiB; Vulkan memory %llu MiB "
                "allocated (VMA blocks %llu MiB, %llu MiB of them used); Vulkan images %llu MiB; "
                "cached images %llu MiB in %llu; guest blocks in VRAM %llu MiB allocated, "
                "%llu MiB of it unused (%llu MiB moved back idle, %llu MiB unmapped, %llu MiB freed; %llu chunks, %llu emptied, blocks kept: %llu GPU-written, %llu not direct memory); texture collector: usage %llu MiB, starts at %llu MiB, %llu images freed, %llu GPU-written kept\n",
                (unsigned long long)(vram_kib >> 10), (unsigned long long)(gtt_kib >> 10),
                (unsigned long long)(rss >> 20), (unsigned long long)(device >> 20),
                (unsigned long long)(vma_blocks >> 20), (unsigned long long)(vma_used >> 20),
                (unsigned long long)(BbStats::vk_image_bytes.load() >> 20),
                (unsigned long long)(BbStats::live_image_bytes.load() >> 20),
                (unsigned long long)BbStats::live_images.load(),
                (unsigned long long)(BbStats::residency_alloc_bytes.load() >> 20),
                (unsigned long long)(BbStats::residency_unused_bytes.load() >> 20),
                (unsigned long long)(BbStats::vram_idle_bytes.exchange(0) >> 20),
                (unsigned long long)(BbStats::vram_unmapped_bytes.exchange(0) >> 20),
                (unsigned long long)(BbStats::vram_chunks_freed_bytes.exchange(0) >> 20),
                (unsigned long long)BbStats::residency_chunk_count.load(),
                (unsigned long long)BbStats::evacuations.exchange(0),
                (unsigned long long)BbStats::evac_kept_gpu.exchange(0),
                (unsigned long long)BbStats::evac_kept_other.exchange(0),
                (unsigned long long)(BbStats::gc_used_bytes.load() >> 20),
                (unsigned long long)(BbStats::gc_trigger_bytes.load() >> 20),
                (unsigned long long)BbStats::gc_freed_images.exchange(0),
                (unsigned long long)BbStats::gc_kept_images.exchange(0));
}

namespace {
/// B4S, 2026-12-10 (optimize-plan-2026-12-09.md Q1): BB_FRAME_STATS's "Ringkasan 60 s" line, once a minute at the end
/// of a stats window, so a tester's log reads without a script: fps median and p10 over the minute's whole seconds,
/// frames of 50 and 100 ms or more (those with 10 ms or more of shader work on the GPU thread: compile hitches),
/// flips over 500 ms apart (loading, a pause) as gaps, the compiles, and the 5 s "Frame pacing:" windows that were
/// even (stddev under 2 ms). The battle-only split is tools/phone/bench_clean.py's.
struct MinuteSummary {
    using Clock = std::chrono::steady_clock;
    Clock::time_point start{}, second{};
    u32 second_flips = 0;
    std::vector<u32> seconds; ///< flips in each whole second the game presented in
    u32 hitches50 = 0, hitches100 = 0, compiling = 0, gaps = 0, compiles = 0;
    double compile_ms = 0.0;
    u32 windows = 0, even = 0, spikes = 0;
    std::vector<double> draws; ///< draws a frame, per stats window

    void OnFlip(Clock::time_point now, double frame_ms, double shader_ms) {
        if (start == Clock::time_point{}) {
            start = second = now;
        }
        if (now - second >= std::chrono::seconds(1)) {
            if (now - second < std::chrono::seconds(2)) {
                seconds.push_back(second_flips); // not a load or a pause
            }
            second = now;
            second_flips = 0;
        }
        ++second_flips;
        if (frame_ms > 500.0) {
            ++gaps;
        } else if (frame_ms >= 50.0) {
            ++hitches50;
            hitches100 += frame_ms >= 100.0;
            compiling += shader_ms >= 10.0;
        }
    }

    void OnWindow(u32 window_compiles, double window_compile_ms, double draws_per_frame) {
        compiles += window_compiles;
        compile_ms += window_compile_ms;
        draws.push_back(draws_per_frame);
    }

    void OnPacing(double stddev_ms, u32 window_spikes) {
        ++windows;
        even += stddev_ms < 2.0;
        spikes += window_spikes;
    }

    void Report(Clock::time_point now) {
        if (now - start < std::chrono::seconds(60)) {
            return;
        }
        char fps[64] = "fps n/a";
        if (!seconds.empty()) {
            std::sort(seconds.begin(), seconds.end());
            std::snprintf(fps, sizeof(fps), "fps median %u / p10 %u over %zu s", seconds[seconds.size() / 2],
                          seconds[seconds.size() / 10], seconds.size());
        }
        char cap[24] = "";
#ifdef B4S_ANDROID
        if (const unsigned fps_cap = bbgpu_frame_cap()) {
            std::snprintf(cap, sizeof(cap), " (cap %u)", fps_cap);
        }
#endif
        std::sort(draws.begin(), draws.end());
        std::printf("Ringkasan 60 s: %s%s, %.0f draws/frame; frames >= 50 ms %u (%u with >= 10 ms of shader work), "
                    ">= 100 ms %u, gaps over 500 ms %u; %u shader/pipeline compiles %.0f ms; Frame pacing even "
                    "(stddev < 2 ms) in %u of %u windows, %u frames over 1.5x median\n",
                    fps, cap, draws.empty() ? 0.0 : draws[draws.size() / 2], hitches50, compiling, hitches100, gaps,
                    compiles, compile_ms, even, windows, spikes);
        *this = MinuteSummary{};
        start = second = now;
    }
};
} // namespace

void VideoOutDriver::Flip(const Request& req) {
    static int flip_log_count = 0;
    if (flip_log_count++ < 20 || flip_log_count % 300 == 0) {
        std::fprintf(stderr, "[VideoOutDriver] Flip(count=%d, index=%d, frame=%p)\n", flip_log_count, req.index, (void*)req.frame);
        std::fflush(stderr);
    }
    // Update HDR status before presenting, then present the frame (bbport: on the swap thread).
#ifdef B4S_ANDROID
    // B4S PRESENT: when the flip was queued and released (g_taken_*), and the in-flight count dropped once its
    // present returned (B4S_LOW_LATENCY's hold waits for that).
    RunPresenter([this, frame = req.frame, hdr = req.port->is_hdr, flip_ns = g_taken_flip_ns,
                  release_ns = g_taken_release_ns, seq = g_taken_seq] {
        presenter->SetHDR(hdr);
        // B4S, 2026-12-10: the game frame being presented (B4S_INPUT_JIT's GPU watch), and when (b4s/input_latency.c).
        B4sPacing::SetPresenting(seq);
        const int64_t present_start = seq ? B4sPacing::NowNs() : 0;
        presenter->Present(frame);
        B4sPacing::SetPresenting(0);
        if (seq) {
            b4s_lat_note_present(seq, present_start, B4sPacing::NowNs());
        }
        if (TrackFlips()) {
            B4sPacing::NotePresented(flip_ns, release_ns, B4sPacing::NowNs());
            {
                std::scoped_lock lock{g_inflight_mutex};
                if (g_inflight) {
                    --g_inflight;
                }
            }
            g_inflight_cv.notify_all();
        }
    });
#else
    RunPresenter([this, frame = req.frame, hdr = req.port->is_hdr] {
        presenter->SetHDR(hdr);
        presenter->Present(frame);
    });
#endif
    Vulkan::FrameCapture::OnFlip(req.index >= 0 ? req.port->buffer_slots[req.index].address_left
                                                : 0);

    // bbport: BB_FRAME_STATS=1 prints flip rate and frame time spread every 5 seconds.
    static const bool frame_stats = EmulatorSettingsImpl::Flag("BB_FRAME_STATS", false);
    if (frame_stats) {
        BbFrameGap::OnFlip(); // B4S: "Frame gap:" lines for flips over 500 ms apart (bbport_frame_gap.h)
        using Clock = std::chrono::steady_clock;
        static Clock::time_point window_start = Clock::now(), last = window_start;
        static u32 frames;
        static double worst_ms;
        const auto now = Clock::now();
        const double frame_ms = std::chrono::duration<double, std::milli>(now - last).count();
        worst_ms = std::max(worst_ms, frame_ms);
        static std::vector<double> intervals;
        intervals.push_back(frame_ms);
        last = now;
        static MinuteSummary minute; // B4S, 2026-12-10: the "Ringkasan 60 s" line
        // Stall diagnostics: what happened during a long frame.
        static u64 last_gpu_ns, last_images, last_image_bytes, last_buffer_bytes;
        static u64 last_t[6], last_minflt, last_sigf, last_pc, last_pp, last_rc, last_rp;
        const u64 pc = BbStats::protect_calls.load(), pp = BbStats::protect_pages.load(),
                  rc = BbStats::protect_revoke_calls.load(), rp = BbStats::protect_revoke_pages.load();
        const u64 minflt = BbStats::gpu_minor_faults.load(), sigf = BbStats::gpu_signal_faults.load();
        static u64 last_copy_cpu, last_copy_sys, last_copy_flt;
        const u64 copy_cpu = BbStats::t_copy_cpu.load(), copy_sys = BbStats::copy_sys_us.load(),
                  copy_flt = BbStats::copy_minflt.load();
        static u64 last_proc_flt, last_copy_ns, last_copy_bytes, last_rf, last_trf, last_twf;
        const u64 rf = BbStats::read_faults.load(), trf = BbStats::t_read_faults.load(),
                  twf = BbStats::t_write_faults.load();
        if (frame_ms > 40.0 && last_gpu_ns != 0) {
            std::printf("       fault handlers: %llu read faults %.1f ms, write faults %.1f ms\n",
                        static_cast<unsigned long long>(rf - last_rf), (trf - last_trf) / 1e6,
                        (twf - last_twf) / 1e6);
        }
        last_rf = rf;
        last_trf = trf;
        last_twf = twf;
        const u64 copy_ns = BbStats::t_copy.load(), copy_bytes = BbStats::copy_bytes.load();
        u64 proc_flt = 0;
#ifndef _WIN32
        if (rusage usage{}; getrusage(RUSAGE_SELF, &usage) == 0) {
            proc_flt = usage.ru_minflt;
        }
#endif
        static u64 last_k[3];
        const u64 k_now[3] = {BbStats::k_resident_us.load(), BbStats::k_image_create_us.load(),
                              BbStats::k_refresh_us.load()};
        const u64 t_now[6] = {BbStats::t_resident.load(), BbStats::t_protect.load(),
                              BbStats::t_image_create.load(), BbStats::t_refresh.load(),
                              BbStats::t_staging.load(), BbStats::t_host_wait.load()};
        static u64 last_draws, last_dispatches, last_subs, last_sys, last_user, last_invol, last_vol;
        const u64 draws = BbStats::draws.load(), dispatches = BbStats::dispatches.load(),
                  subs = BbStats::submissions.load(), sys_us = BbStats::gpu_sys_us.load(),
                  user_us = BbStats::gpu_user_us.load(), invol = BbStats::gpu_invol_switches.load(),
                  vol = BbStats::gpu_vol_switches.load();
        u64 gpu_ns = 0;
        if (const int clock = BbStats::gpu_thread_clock.load(); clock != -1) {
            timespec ts{};
            clock_gettime(static_cast<clockid_t>(clock), &ts);
            gpu_ns = u64(ts.tv_sec) * 1000000000ull + u64(ts.tv_nsec);
        }
        const u64 images = BbStats::images_registered.load();
        const u64 image_bytes = BbStats::image_upload_bytes.load();
        const u64 buffer_bytes = BbStats::buffer_upload_bytes.load();
        if (frame_ms > 40.0 && last_gpu_ns != 0) {
            std::printf("Stall: %.1f ms frame; GPU thread on CPU %.1f ms; %llu images registered, "
                        "%.1f MB image uploads, %.1f MB buffer uploads\n",
                        frame_ms, (gpu_ns - last_gpu_ns) / 1e6,
                        static_cast<unsigned long long>(images - last_images),
                        (image_bytes - last_image_bytes) / 1e6,
                        (buffer_bytes - last_buffer_bytes) / 1e6);
            std::printf("       %llu draws, %llu dispatches, %llu submissions; GPU thread user %.1f ms, "
                        "kernel %.1f ms, %llu preempted, %llu waits\n",
                        static_cast<unsigned long long>(draws - last_draws),
                        static_cast<unsigned long long>(dispatches - last_dispatches),
                        static_cast<unsigned long long>(subs - last_subs), (user_us - last_user) / 1e3,
                        (sys_us - last_sys) / 1e3, static_cast<unsigned long long>(invol - last_invol),
                        static_cast<unsigned long long>(vol - last_vol));
        }
        {
            // B4S, 2026-12-08: shader work the GPU thread did in this frame, by kind (a slow frame's compile share)
            static u64 last_translate, last_pipeline, last_wait;
            const u64 translate = Vulkan::g_b4s_translate_ns.load(std::memory_order_relaxed),
                      pipeline = Vulkan::g_b4s_pipeline_ns.load(std::memory_order_relaxed),
                      wait = Vulkan::g_b4s_wait_ns.load(std::memory_order_relaxed);
            minute.OnFlip(now, frame_ms, (translate - last_translate + pipeline - last_pipeline + wait - last_wait) / 1e6);
            if (frame_ms > 40.0 && last_gpu_ns != 0 &&
                (translate != last_translate || pipeline != last_pipeline || wait != last_wait)) {
                std::printf("       compiles on the GPU thread: translations %.1f ms, pipelines %.1f ms, waits for "
                            "background jobs %.1f ms\n",
                            (translate - last_translate) / 1e6, (pipeline - last_pipeline) / 1e6,
                            (wait - last_wait) / 1e6);
            }
            last_translate = translate;
            last_pipeline = pipeline;
            last_wait = wait;
        }
        if (frame_ms > 40.0 && last_gpu_ns != 0) {
            std::printf("       ms in: resident %.1f, protect %.1f, image create %.1f, "
                        "image refresh %.1f, staging %.1f, waiting for host copies %.1f; of it in the kernel: "
                        "resident %.1f, image create %.1f, image refresh %.1f\n",
                        (t_now[0] - last_t[0]) / 1e6, (t_now[1] - last_t[1]) / 1e6,
                        (t_now[2] - last_t[2]) / 1e6, (t_now[3] - last_t[3]) / 1e6,
                        (t_now[4] - last_t[4]) / 1e6, (t_now[5] - last_t[5]) / 1e6,
                        (k_now[0] - last_k[0]) / 1e3, (k_now[1] - last_k[1]) / 1e3, (k_now[2] - last_k[2]) / 1e3);
            std::printf("       GPU thread page faults %llu (process %llu), protection faults %llu; "
                        "protect calls %llu (%llu pages), of which write-revoking %llu (%llu pages)\n",
                        static_cast<unsigned long long>(minflt - last_minflt),
                        static_cast<unsigned long long>(proc_flt - last_proc_flt),
                        static_cast<unsigned long long>(sigf - last_sigf),
                        static_cast<unsigned long long>(pc - last_pc),
                        static_cast<unsigned long long>(pp - last_pp),
                        static_cast<unsigned long long>(rc - last_rc),
                        static_cast<unsigned long long>(rp - last_rp));
        }
        last_pc = pc;
        last_pp = pp;
        last_rc = rc;
        last_rp = rp;
        last_minflt = minflt;
        if (frame_ms > 40.0 && last_gpu_ns != 0 && copy_ns > last_copy_ns) {
            std::printf("       guest copies %.1f MB in %.1f thread-ms, %.1f ms on CPU (kernel %.1f ms, "
                        "%llu page faults in large copies) (%.2f GB/s per thread)\n",
                        (copy_bytes - last_copy_bytes) / 1e6, (copy_ns - last_copy_ns) / 1e6,
                        (copy_cpu - last_copy_cpu) / 1e6, (copy_sys - last_copy_sys) / 1e3,
                        static_cast<unsigned long long>(copy_flt - last_copy_flt),
                        double(copy_bytes - last_copy_bytes) / double(copy_ns - last_copy_ns));
        }
        // bbport: BB_FRAME_LOG=path (with BB_FRAME_STATS): one line per flip, to find what the
        // long frames (stutter) have in common.
        static FILE* const frame_log = [] () -> FILE* {
            const char* path = std::getenv("BB_FRAME_LOG");
            FILE* file = path && *path ? std::fopen(path, "w") : nullptr;
            if (file) {
                std::fprintf(file, "t_s,frame_ms,present_wait_ms,tick_wait_ms,stage_a_cpu_ms,"
                                   "images,image_mb,buffer_mb,protect_ms,resident_ms,create_ms,"
                                   "refresh_ms,write_fault_ms,read_faults,guest_copy_mb,draws,"
                                   "dispatches,submissions,compiles,preupload_mb,kernel_ms,alloc_mb,"
                                   "free_mb\n");
            }
            return file;
        }();
        if (frame_log) {
            static const auto log_start = now;
            static u64 log_twf, log_tick, log_present, log_compiles, log_rf, log_preupload;
            static u64 log_alloc, log_free;
            const u64 tick = BbStats::tick_wait_ns.load(), present = BbStats::present_wait_ns.load();
            const u64 compiles_now = Vulkan::g_bb_compiles.load();
            // tick_wait_ns and the compile count are reset every stats window.
            const auto delta = [](u64 now_value, u64& last_value) {
                const u64 d = now_value >= last_value ? now_value - last_value : now_value;
                last_value = now_value;
                return d;
            };
            std::fprintf(frame_log,
                         "%.4f,%.2f,%.2f,%.2f,%.2f,%llu,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%llu,"
                         "%.2f,%llu,%llu,%llu,%llu,%.2f,%.2f,%.1f,%.1f\n",
                         std::chrono::duration<double>(now - log_start).count(), frame_ms,
                         delta(present, log_present) / 1e6, delta(tick, log_tick) / 1e6,
                         last_gpu_ns ? (gpu_ns - last_gpu_ns) / 1e6 : 0.0,
                         static_cast<unsigned long long>(images - last_images),
                         (image_bytes - last_image_bytes) / 1e6,
                         (buffer_bytes - last_buffer_bytes) / 1e6, (t_now[1] - last_t[1]) / 1e6,
                         (t_now[0] - last_t[0]) / 1e6, (t_now[2] - last_t[2]) / 1e6,
                         (t_now[3] - last_t[3]) / 1e6, delta(twf, log_twf) / 1e6,
                         static_cast<unsigned long long>(delta(rf, log_rf)),
                         (copy_bytes - last_copy_bytes) / 1e6,
                         static_cast<unsigned long long>(draws - last_draws),
                         static_cast<unsigned long long>(dispatches - last_dispatches),
                         static_cast<unsigned long long>(subs - last_subs),
                         static_cast<unsigned long long>(delta(compiles_now, log_compiles)),
                         delta(BbStats::preupload_bytes.load(), log_preupload) / 1e6,
                         last_gpu_ns ? (sys_us - last_sys) / 1e3 : 0.0,
                         delta(BbStats::device_alloc_bytes.load(), log_alloc) / 1e6,
                         delta(BbStats::device_free_bytes.load(), log_free) / 1e6);
            static u32 unflushed = 0;
            if (++unflushed >= 120) {
                std::fflush(frame_log);
                unflushed = 0;
            }
        }
        last_copy_ns = copy_ns;
        last_copy_cpu = copy_cpu;
        last_copy_sys = copy_sys;
        last_copy_flt = copy_flt;
        last_copy_bytes = copy_bytes;
        last_proc_flt = proc_flt;
        last_sigf = sigf;
        std::copy(std::begin(t_now), std::end(t_now), std::begin(last_t));
        std::copy(std::begin(k_now), std::end(k_now), std::begin(last_k));
        last_draws = draws;
        last_dispatches = dispatches;
        last_subs = subs;
        last_sys = sys_us;
        last_user = user_us;
        last_invol = invol;
        last_vol = vol;
        last_gpu_ns = gpu_ns;
        last_images = images;
        last_image_bytes = image_bytes;
        last_buffer_bytes = buffer_bytes;
        ++frames;
        const double window = std::chrono::duration<double>(now - window_start).count();
        if (window >= 5.0) {
            const u32 compiles = Vulkan::g_bb_compiles.exchange(0);
            const u64 compile_ns = Vulkan::g_bb_compile_ns.exchange(0);
            BbFrameGap::NoteCompilesTaken(compiles, compile_ns);
            const u64 direct = Vulkan::Scheduler::direct_recordings.exchange(0);
            const u64 faults = BbStats::tracker_faults.exchange(0);
            // GPU command thread CPU time per draw: comparable between builds even when the scene
            // (and so the frame rate) differs a little.
            static u64 window_draws = 0, window_gpu_us = 0;
            const u64 all_draws = BbStats::draws.load();
            const u64 gpu_us = BbStats::gpu_user_us.load() + BbStats::gpu_sys_us.load();
            const double us_per_draw = all_draws > window_draws
                                           ? double(gpu_us - window_gpu_us) / (all_draws - window_draws)
                                           : 0.0;
            const double draws_per_frame = frames ? double(all_draws - window_draws) / frames : 0.0;
            window_draws = all_draws;
            window_gpu_us = gpu_us;
            minute.OnWindow(compiles, compile_ns / 1e6, draws_per_frame);
            std::printf("Frame stats: %.1f FPS, worst frame %.1f ms (vblank %u Hz); "
                        "%u shader/pipeline compiles, %.1f ms; %llu recorder syncs; "
                        "%.0f write faults/s, %lld hot pages; GPU thread %.2f us/draw, "
                        "%.0f draws/frame, idle %.1f%%; blocked: recorder %.1f%%, host copies "
                        "%.1f%% (%.0f/frame, %.0f/frame not needed), copy threads %.1f%%, GPU ticks %.1f%%; "
                        "reduced-size draws %.0f/frame of %.0f in the scene\n",
                        frames / window, worst_ms, EmulatorSettings.GetVblankFrequency(), compiles,
                        compile_ns / 1e6, static_cast<unsigned long long>(direct),
                        faults / window, static_cast<long long>(BbStats::hot_pages.load()),
                        us_per_draw, draws_per_frame,
                        BbStats::gpu_idle_ns.exchange(0) / (window * 1e7),
                        BbStats::sync_recording_ns.exchange(0) / (window * 1e7),
                        BbStats::host_copies_wait_ns.exchange(0) / (window * 1e7),
                        frames ? double(BbStats::host_copy_waits.exchange(0)) / frames : 0.0,
                        frames ? double(BbStats::host_copy_waits_skipped.exchange(0)) / frames : 0.0,
                        BbStats::copy_threads_wait_ns.exchange(0) / (window * 1e7),
                        BbStats::tick_wait_ns.exchange(0) / (window * 1e7),
                        frames ? double(BbStats::reduced_draws.exchange(0)) / frames : 0.0,
                        frames ? double(BbStats::scene_draws.exchange(0)) / frames : 0.0);
            BbFrameMemory::Report(frames, window); // B4S BB_EARLY_LABEL
            BbNdraw::Report(frames, window);       // B4S B4S_NDRAW_NATIVE=shadow
            B4sA2m::Report(frames);                // B4S alpha-to-mask (b4s_a2m.h)
            VideoCore::PageManager::ReportFaultSites();
            if (const u64 notes = BbStats::cpu_write_notes.exchange(0)) {
                std::printf("Write notices: %.0f/s, %.2f MB/s (libc copies over pages the GPU side "
                            "watches)\n",
                            notes / window, BbStats::cpu_write_note_bytes.exchange(0) / (window * 1e6));
            }
            Vulkan::Breadcrumbs::PrintProgress();
            PrintMemory();
            if (const u64 in_place = BbStats::bound_in_place_bytes.exchange(0)) {
                std::printf("Buffer bindings: %.1f MB/frame in place (%.1f GPU-written), %.1f MB/frame "
                            "VRAM copies\n",
                            in_place / (frames * 1e6),
                            BbStats::bound_in_place_written_bytes.exchange(0) / (frames * 1e6),
                            BbStats::bound_vram_bytes.exchange(0) / (frames * 1e6));
            }
            {
                const u64 updates = BbStats::gpu_data_updates.exchange(0);
                const u64 copied_back = BbStats::copied_back_blocks.exchange(0);
                const u64 readbacks = BbStats::readbacks.exchange(0);
                const u64 late = BbStats::late_vram_writes.exchange(0);
                if (updates + copied_back + readbacks + late != 0) {
                    std::printf("GPU data in VRAM: %.1f command writes/s put into it, %.1f exact writes/s "
                                "(labels, CPU bytes beside GPU data), %.1f blocks/s copied back, "
                                "%.1f readbacks/s\n",
                                updates / window, late / window, copied_back / window,
                                readbacks / window);
                }
            }
            Libraries::Kernel::ReportEqueueWaits(frames);
            if (static int heap_reports = 0; ++heap_reports % 6 == 1) {
                BbHeapSites::Report();
            }
            runtime_wait_report(frames);
            for (std::size_t i = 0; i < BbStats::range_allocators.size(); ++i) {
                if (const u64 a = BbStats::range_allocators[i].load()) {
                    std::printf("%s %#llx: %llu live, %.1f MB", i ? ";" : "GPU range allocators:",
                                (unsigned long long)a, (unsigned long long)BbStats::range_live[i].load(),
                                BbStats::range_bytes[i].load() / 1e6);
                }
            }
            if (BbStats::range_allocators[0].load()) {
                std::printf("\n");
            }
            std::printf("Gnm: %.1f sceGnmSubmitDone/frame, %.1f sceGnmAreSubmitsAllowed/frame, %.1f refused/frame; "
                        "guest waited for the previous frame %.1fx %.2f ms/frame; %.1f compute queue submissions/frame\n",
                        BbStats::submit_done_calls.exchange(0) / double(frames),
                        BbStats::submits_allowed_queries.exchange(0) / double(frames),
                        BbStats::submits_refused.exchange(0) / double(frames),
                        BbStats::gnm_frame_waits.exchange(0) / double(frames),
                        BbStats::gnm_frame_wait_ns.exchange(0) / (1e6 * double(frames)),
                        BbStats::asc_submits.exchange(0) / double(frames));
            std::printf("EOP fences: %llu decoded, %llu labels written, %lld pending\n",
                        (unsigned long long)BbStats::eop_decoded.load(),
                        (unsigned long long)BbStats::eop_written.load(),
                        (long long)(BbStats::eop_decoded.load() - BbStats::eop_written.load()));
            if (const u64 early = BbStats::idle_flushes.exchange(0)) {
                std::printf("Honest labels: %.1f submissions/frame sent early (GPU idle)\n",
                            early / double(frames));
            }
            {
                uint64_t sleeps = 0, sleep_ns = 0;
                runtime_sleep_stats(&sleeps, &sleep_ns);
                if (sleeps != 0 && frames != 0) {
                    std::printf("Guest sleeps per frame: %.1f, %.2f ms\n", sleeps / double(frames),
                                sleep_ns / (frames * 1e6));
                }
            }
            if (const u64 copies = BbStats::shadow_copies.exchange(0)) {
                std::printf("Shadow copies: %.0f/frame, %.1f MB/frame (in-place data the CPU writes, "
                            "copied into VRAM for reading)\n",
                            copies / double(frames), BbStats::shadow_bytes.exchange(0) / (frames * 1e6));
            }
            if (const u64 allocs = BbStats::gpu_range_allocs.exchange(0)) {
                std::printf("Guest GPU memory: %.0f ranges/s handed out, %.2f MB/s\n", allocs / window,
                            BbStats::gpu_range_alloc_bytes.exchange(0) / (window * 1e6));
            }
            // bbport: parallel Vulkan recording (vk_scheduler.h): command buffer segments.
            if (const u64 submits = Vulkan::Scheduler::recorded_submissions.exchange(0)) {
                const u64 segments = Vulkan::Scheduler::recorded_segments.exchange(0);
                std::printf("Recording: %.1f submissions/frame, %.2f command buffers each\n",
                            frames ? double(submits) / frames : 0.0, double(segments) / submits);
            }
            BbWaitTrace::Report(window);
            // Frame pacing: spread of the guest flip intervals (judder that the mean hides).
            if (intervals.size() > 2) {
                std::vector<double> sorted = intervals;
                std::sort(sorted.begin(), sorted.end());
                const double median = sorted[sorted.size() / 2];
                double sum = 0, sq = 0;
                u32 spikes = 0;
                for (const double ms : intervals) {
                    sum += ms;
                    sq += ms * ms;
                    spikes += ms > 1.5 * median;
                }
                const double mean = sum / intervals.size();
                const double stddev = std::sqrt(std::max(0.0, sq / intervals.size() - mean * mean));
                std::printf("Frame pacing: median %.2f ms, stddev %.2f ms, p99 %.2f ms, "
                            "%u frames over 1.5x median\n",
                            median, stddev, sorted[std::min(sorted.size() - 1, sorted.size() * 99 / 100)], spikes);
                minute.OnPacing(stddev, spikes);
            }
            intervals.clear();
            window_start = now;
            frames = 0;
            worst_ms = 0;
            minute.Report(now);
        }
    }

    // Update flip status.
    auto* port = req.port;
    {
        std::unique_lock lock{port->port_mutex};
        auto& flip_status = port->flip_status;
        flip_status.count++;
        flip_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
        flip_status.tsc = Libraries::Kernel::sceKernelReadTsc();
        flip_status.flip_arg = req.flip_arg;
        flip_status.current_buffer = req.index;
        if (req.eop) {
            --flip_status.gc_queue_num;
        }
        --flip_status.flip_pending_num;
    }

    // Trigger flip events for the port.
    for (auto event : port->flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->TriggerEvent(
                static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                Kernel::OrbisKernelEvent::Filter::VideoOut,
                reinterpret_cast<void*>(static_cast<u64>(OrbisVideoOutInternalEventId::Flip) |
                                        (req.flip_arg << 16)));
        }
    }

    // Reset prev flip label
    if (port->prev_index != -1) {
        port->buffer_labels[port->prev_index] = 0;
        port->SignalVoLabel();
    }
    // save to prev buf index
    port->prev_index = req.index;
}

void VideoOutDriver::DrawBlankFrame() {
    RunPresenter([this] {
        const auto empty_frame = presenter->PrepareBlankFrame(true);
        presenter->Present(empty_frame, false, false);
    }, true);
}

void VideoOutDriver::DrawLastFrame() {
    RunPresenter([this] {
        const auto frame = presenter->PrepareLastFrame();
        if (frame != nullptr) {
            presenter->Present(frame, true);
        }
    }, true);
}

bool VideoOutDriver::SubmitFlip(VideoOutPort* port, s32 index, s64 flip_arg,
                                bool is_eop /*= false*/) {
    {
        std::unique_lock lock{port->port_mutex};
        if (index != -1 && port->flip_status.flip_pending_num > 16) {
            LOG_ERROR(Lib_VideoOut, "Flip queue is full");
            return false;
        }

        if (is_eop) {
            ++port->flip_status.gc_queue_num;
        }
        ++port->flip_status.flip_pending_num; // integral GPU and CPU pending flips counter
        port->flip_status.submit_tsc = Libraries::Kernel::sceKernelReadTsc();
        static uint32_t s_sf_log = 0;
        if (s_sf_log++ < 5 || s_sf_log % 300 == 0) {
            std::fprintf(stderr, "[VideoOutDriver] SubmitFlip(port=%p, index=%d, is_eop=%d, pending=%d, count=%u)\n",
                         (void*)port, index, (int)is_eop, (int)port->flip_status.flip_pending_num, s_sf_log);
        }
    }

    if (!is_eop) {
        // Non EOP flips can arrive from any thread so ask GPU thread to perform them
        liverpool->SendCommand([=, this]() { SubmitFlipInternal(port, index, flip_arg, is_eop); });
    } else {
        SubmitFlipInternal(port, index, flip_arg, is_eop);
    }

    return true;
}

void VideoOutDriver::SubmitFlipInternal(VideoOutPort* port, s32 index, s64 flip_arg, bool is_eop) {
#ifdef B4S_ANDROID
    // B4S, 2026-12-10: the game frame of an end-of-pipe flip (its SubmitAndFlip numbered it, video_out.cpp).
    const u32 seq = is_eop && index != -1 ? b4s_lat_take_flip() : 0;
#endif
    Vulkan::Frame* frame;
    if (index == -1) {
        frame = presenter->PrepareBlankFrame(false);
    } else {
        const auto& buffer = port->buffer_slots[index];
        ASSERT_MSG(buffer.group_index >= 0, "Trying to flip an unregistered buffer!");
        const auto& group = port->groups[buffer.group_index];
        frame = presenter->PrepareFrame(group, buffer.address_left);
    }

#ifdef B4S_ANDROID
    // B4S_LOW_LATENCY=1 (b4s_pacing.h): this thread (the GPU command thread for EOP flips and for the others,
    // SubmitFlip) holds the flip until the previous one is presented. The game then cannot render a frame
    // ahead while the cap holds the last one: each frame queued there is a frame time of input latency (33 ms
    // at 30 fps; 0.1.3 testers had 1-2 queued). The frame's own GPU work (PrepareFrame) is already submitted. At
    // most 100 ms: a present that never comes (a lost surface) does not stop the game.
    // B4S, 2026-12-10 (docs/research/input-latency-2026-12-10.md): the hold is a part of its own (LowLatencyHold: not
    // with frame generation, not in B4S_LOW_LATENCY_OFF), and it gives up once the previous flip has been released
    // for half a cap period: a present that waits for the display (frame generation's two FIFO presents, 44-48 ms
    // after the release on a 60 Hz Adreno 830) held every next flip past its slot, and the real frames ran at 20 fps.
    const int64_t ready_ns = B4sPacing::NowNs();
    int64_t queued_ns = ready_ns;
    if (TrackFlips()) {
        std::unique_lock lock{g_inflight_mutex};
        if (B4sPacing::LowLatencyHold()) {
            const int64_t start = ready_ns, deadline = start + 100'000'000;
            while (g_inflight != 0) {
                const int64_t now = B4sPacing::NowNs();
                const int64_t period = g_cap_period_ns.load(std::memory_order_relaxed);
                const int64_t released = g_last_release_ns.load(std::memory_order_relaxed);
                int64_t until = deadline;
                // The previous flip (the one in flight) was released when the last release is after this wait began
                // or after the flip before this one was queued: its present has been running since.
                if (period > 0 && released > g_last_queued_ns) {
                    const int64_t give_up = released + period / 2;
                    if (now >= give_up) {
                        break;
                    }
                    until = std::min(until, give_up);
                }
                if (now >= deadline) {
                    break;
                }
                g_inflight_cv.wait_for(lock, std::chrono::nanoseconds(until - now));
            }
            queued_ns = B4sPacing::NowNs();
            B4sPacing::NoteFlipHeld(queued_ns - start);
        }
        B4sPacing::NoteFlipQueued(g_inflight);
        ++g_inflight;
        g_last_queued_ns = queued_ns;
    }
    b4s_lat_note_flip(seq, ready_ns, queued_ns);
#endif
    {
        std::scoped_lock lock{mutex};
        requests.push({
            .frame = frame,
            .port = port,
            .flip_arg = flip_arg,
            .index = index,
            .eop = is_eop,
        });
#ifdef B4S_ANDROID
        if (TrackFlips()) {
            g_flip_times.push_back(B4sPacing::NowNs());
            g_flip_seqs.push_back(seq);
        }
#endif
    }
    request_cv.notify_one();
}

namespace {
/// The next flip slot after one taken at `now`: one period on (no drift), never more than a period behind.
/// B4S: with B4S_PACE_VSYNC=1 the period is whole refresh periods (B4sPacing::PeriodNs) and the slot sits on
/// the vsync grid (B4sPacing::Snap), so a flip that waits for its slot leaves at the same point of a
/// refresh every time. B4S, 2026-12-09: `whole` (B4sPacing::Even): only a period of whole refresh periods is
/// snapped; a custom cap that is not one (50 fps at 120 Hz) keeps its 1/fps slots (snapping each would drop the
/// remainder every time and run at 2 periods = 60 fps).
std::chrono::steady_clock::time_point NextFlipSlot(std::chrono::steady_clock::time_point next_flip,
                                                   std::chrono::steady_clock::time_point now,
                                                   std::chrono::nanoseconds frame_period, bool whole) {
    auto slot = std::max(next_flip + frame_period, now - frame_period);
#ifdef B4S_ANDROID
    if (whole && B4sPacing::Enabled()) {
        using Clock = std::chrono::steady_clock;
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(slot.time_since_epoch());
        slot = Clock::time_point(std::chrono::duration_cast<Clock::duration>(
            std::chrono::nanoseconds(B4sPacing::Snap(ns.count()))));
    }
#else
    (void)whole;
#endif
    return slot;
}

/// SacredFire: a flip slot is kept to well under a millisecond. Windows sleeps in steps of the
/// timer resolution (1 ms at best, SDL's request): the last stretch is waited out in a yield loop.
void SleepUntilPrecise(std::chrono::steady_clock::time_point deadline) {
#ifdef _WIN32
    constexpr auto margin = std::chrono::microseconds(1500);
    if (deadline - std::chrono::steady_clock::now() > margin) {
        std::this_thread::sleep_until(deadline - margin);
    }
    while (std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
#else
    std::this_thread::sleep_until(deadline);
#endif
}
} // namespace

#ifdef B4S_ANDROID
namespace {
/// B4S, 2026-12-10 (b4s/input_latency.c): the request PresentThread just took (g_taken_*), released at its slot
/// `slot` (late: it was queued more than 1 ms after it); the cap's next slot and period (0: no cap) for B4S_INPUT_JIT.
void NoteRelease(std::chrono::steady_clock::time_point slot, std::chrono::steady_clock::time_point next,
                 int64_t period_ns) {
    const auto ns = [](std::chrono::steady_clock::time_point t) {
        return int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count());
    };
    const int64_t slot_ns = ns(slot);
    const bool late = period_ns > 0 && g_taken_flip_ns > slot_ns + 1'000'000;
    g_cap_period_ns.store(period_ns, std::memory_order_relaxed);
    g_last_release_ns.store(g_taken_release_ns, std::memory_order_relaxed);
    g_inflight_cv.notify_all(); // the hold's give-up time is counted from here
    b4s_lat_note_slot(period_ns > 0 ? ns(next) : 0, period_ns);
    b4s_lat_note_release(g_taken_seq, g_taken_release_ns, late);
}
} // namespace
#endif

void VideoOutDriver::PresentThread(std::stop_token token) {
    const std::chrono::nanoseconds vblank_period(1000000000 /
                                                 EmulatorSettings.GetVblankFrequency());

    Common::SetCurrentThreadName("shadPS4:PresentThread");
    Common::SetCurrentThreadRealtime(vblank_period);
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    std::fprintf(stderr, "[PRIORITY] thread_present(vblank)=above_normal\n");
#endif

    Common::AccurateTimer timer{vblank_period};

    // bbport: frame limit (see EmulatorSettings::GetFrameLimit). A request waits in the queue
    // until its slot; slots advance by one period (no drift) but never lag behind by more.
    // SacredFire: BB_FPS_LIMIT when set, else the in-game menu's limit, read every tick.
    const char* const limit_env = std::getenv("BB_FPS_LIMIT");
    const auto current_limit = [limit_env]() -> u32 {
        u32 limit = limit_env && *limit_env
                        ? EmulatorSettings.GetFrameLimit()
                        : u32(std::max(0, BbSettings::Get().fps_limit.load(std::memory_order_relaxed)));
#ifdef B4S_ANDROID
        if (const u32 cap = bbgpu_frame_cap(); cap && (!limit || cap < limit)) {
            limit = cap; // B4S: the app's cap / the thermal governor
        }
#endif
        return limit;
    };
    auto next_flip = std::chrono::steady_clock::now();
    std::printf("VideoOut: vblank %u Hz, frame limit %u FPS\n",
                EmulatorSettings.GetVblankFrequency(), current_limit());
#ifdef B4S_ANDROID
    B4sPacing::Start(); // B4S_PACE_VSYNC=1 only: the Choreographer thread (vsync phase, rate changes)
#endif

    const auto receive_request = [this] -> Request {
        std::scoped_lock lk{mutex};
        if (!requests.empty()) {
            const auto request = requests.front();
            requests.pop();
#ifdef B4S_ANDROID
            if (TrackFlips() && !g_flip_times.empty()) { // B4S PRESENT: the "Latency:" line
                g_taken_flip_ns = g_flip_times.front();
                g_flip_times.pop_front();
                g_taken_release_ns = B4sPacing::NowNs();
                g_taken_seq = 0;
                if (!g_flip_seqs.empty()) { // B4S, 2026-12-10
                    g_taken_seq = g_flip_seqs.front();
                    g_flip_seqs.pop_front();
                }
            }
#endif
            return request;
        }
        return {};
    };

    while (!token.stop_requested()) {
        const u32 frame_limit = current_limit();
#ifdef B4S_ANDROID
        // B4S: 1/limit, or with B4S_PACE_VSYNC=1 whole display refresh periods when the limit is a whole number of
        // them (B4S, 2026-12-09: else 1/limit, and its slots stay off the vsync grid).
        const auto frame_period = std::chrono::nanoseconds(B4sPacing::PeriodNs(frame_limit));
        const bool whole_periods = B4sPacing::Even(frame_limit);
#else
        const auto frame_period = frame_limit ? std::chrono::nanoseconds(1000000000 / frame_limit)
                                              : std::chrono::nanoseconds(0);
        constexpr bool whole_periods = false;
#endif
        // bbport: with a frame limit, uncapped limit (0), or uncapped presets a queued flip is presented as soon
        // as it arrives and its slot allows (no limit: at once), between vblanks, instead of on
        // the next vblank tick.
        const bool immediate_flips = (frame_limit == 0) || (frame_limit != 0) || EmulatorSettings.IsUncappedVblank();
        timer.Start();
        const auto tick_deadline = std::chrono::steady_clock::now() + vblank_period;

        if (DebugState.IsGuestThreadsPaused()) {
            DrawLastFrame();
            timer.End();
            continue;
        }

        // Check if it's time to take a request.
        auto& vblank_status = main_port.vblank_status;
        const auto now = std::chrono::steady_clock::now();
        const bool flip_slot = !frame_limit || now >= next_flip;
        if (flip_slot && (immediate_flips || vblank_status.count % (main_port.flip_rate + 1) == 0)) {
            const auto request = receive_request();
#ifdef B4S_ANDROID
            const auto slot = next_flip; // B4S, 2026-12-10: the slot this request was released at
#endif
            if (request && frame_limit) {
                next_flip = NextFlipSlot(next_flip, now, frame_period, whole_periods);
            }
#ifdef B4S_ANDROID
            if (request) {
                NoteRelease(frame_limit ? slot : now, frame_limit ? next_flip : now, frame_limit ? frame_period.count() : 0);
            }
#endif
            if (!request) {
                if (timer.GetTotalWait().count() < 0) { // Dont draw too fast
                    if (!main_port.is_open) {
                        DrawBlankFrame();
                    } else if (ImGui::Core::MustKeepDrawing()) {
                        DrawLastFrame();
                    }
                }
            } else {
                Flip(request);
#ifdef B4S_ANDROID
                B4sPacing::OnFlip(frame_limit); // B4S_PACE_VSYNC: the "Pacing:" line
#endif
                FRAME_END;
            }
        }

        {
            // Needs lock here as can be concurrently read by `sceVideoOutGetVblankStatus`
            std::scoped_lock lock{main_port.vo_mutex};

            // Trigger flip events for the port
            for (auto event : main_port.vblank_events) {
                auto equeue = Kernel::GetEqueue(event);
                if (equeue != nullptr) {
                    equeue->TriggerEvent(
                        static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                        Kernel::OrbisKernelEvent::Filter::VideoOut,
                        reinterpret_cast<void*>(
                            static_cast<u64>(OrbisVideoOutInternalEventId::Vblank) |
                            (vblank_status.count << 16)));
                }
            }

            // Update vblank status
            vblank_status.count++;
            vblank_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
            vblank_status.tsc = Libraries::Kernel::sceKernelReadTsc();
            main_port.vblank_cv.notify_all();
        }

        if (!immediate_flips) {
            timer.End();
            continue;
        }
        while (!token.stop_requested()) {
            {
                std::unique_lock lk{mutex};
                if (!request_cv.wait_until(lk, tick_deadline,
                                           [&] { return !requests.empty(); })) {
                    break; // next vblank
                }
            }
            if (std::chrono::steady_clock::now() < next_flip) {
                if (next_flip >= tick_deadline) {
                    break;
                }
                SleepUntilPrecise(next_flip);
            }
            const auto now = std::chrono::steady_clock::now();
            const auto request = receive_request();
            if (request) {
#ifdef B4S_ANDROID
                const auto slot = next_flip; // B4S, 2026-12-10
#endif
                next_flip = NextFlipSlot(next_flip, now, frame_period, whole_periods);
#ifdef B4S_ANDROID
                NoteRelease(frame_limit ? slot : now, frame_limit ? next_flip : now,
                            frame_limit ? frame_period.count() : 0);
#endif
                Flip(request);
#ifdef B4S_ANDROID
                B4sPacing::OnFlip(frame_limit); // B4S_PACE_VSYNC: the "Pacing:" line
#endif
                FRAME_END;
            }
        }
        std::this_thread::sleep_until(tick_deadline);
    }
}

#ifdef B4S_ANDROID
// B4S, 2026-12-08: the flips for the stall snapshot (bbgpu_stall_report). Flips the game queued and the present
// thread has not taken, frames queued for the swap thread, and the flip count (the next snapshot shows whether it
// moved). Only try_lock.
void VideoOutDriver::B4sStallReport() {
    auto& port = main_port;
    char flips[200] = "the flip status is locked";
    {
        std::unique_lock lock{port.port_mutex, std::try_to_lock};
        if (lock.owns_lock()) {
            std::snprintf(flips, sizeof(flips),
                          "flips %llu, pending %d (EOP flips %d), current buffer %d, vblanks %llu",
                          (unsigned long long)port.flip_status.count, int(port.flip_status.flip_pending_num),
                          int(port.flip_status.gc_queue_num), int(port.flip_status.current_buffer),
                          (unsigned long long)port.vblank_status.count);
        }
    }
    long queued = -1, swaps = -1, inflight = -1;
    int busy = -1;
    {
        std::unique_lock lock{mutex, std::try_to_lock};
        if (lock.owns_lock()) {
            queued = long(requests.size());
        }
    }
    {
        std::unique_lock lock{swap_mutex, std::try_to_lock};
        if (lock.owns_lock()) {
            swaps = long(swap_queue.size());
            busy = swap_busy ? 1 : 0;
        }
    }
    {
        std::unique_lock lock{g_inflight_mutex, std::try_to_lock};
        if (lock.owns_lock()) {
            inflight = long(g_inflight);
        }
    }
    b4s_stall_printf("VideoOut: port %s; %s; flip requests waiting for the present thread %ld, frames queued for the "
                     "swap thread %ld (busy %d), flips not presented yet %ld (low latency %s); frame cap %u "
                     "(-1: locked)",
                     port.is_open ? "open" : "closed", flips, queued, swaps, busy, inflight,
                     B4sPacing::LowLatency() ? "on" : "off", bbgpu_frame_cap());
}
#endif

} // namespace Libraries::VideoOut
