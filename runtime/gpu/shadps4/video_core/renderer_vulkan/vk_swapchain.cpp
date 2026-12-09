// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include "common/assert.h"
#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "imgui/renderer/imgui_core.h"
#include "sdl_window.h"
#include "bbport_settings.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_low_latency.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include <vk_mem_alloc.h> // B4S: headless images (after vk_common.h: beta extensions)
#ifdef B4S_ANDROID
#include <array>
#include <atomic>
#include <chrono>
#include <ctime>
#include "b4s_framegen.h" // B4S FRAMEGEN: optional frame generation at present time (B4S_FRAMEGEN=1)
#include "video_core/renderer_vulkan/b4s_mali_surface.h" // B4S, 2026-12-09: B4S_MALI_SURFACE
#include "b4s_pacing.h" // B4S PRESENT: B4S_LOW_LATENCY, B4S_PACE_VSYNC, the Pacing/Latency lines
#include "bbport_toggles.h"
#include "video_core/renderer_vulkan/vk_scheduler.h" // B4S: Scheduler::submit_stats
/// B4S: the frame cap in force (0: none): B4S_FRAME_CAP, then the thermal governor (driver.cpp).
extern "C" unsigned bbgpu_frame_cap(void);
#endif

namespace Vulkan {

#ifdef B4S_ANDROID
extern bool g_b4s_display_timing; // B4S: VK_GOOGLE_display_timing is enabled (vk_instance.cpp)

namespace {
// B4S: present pacing state (one swapchain at a time; kept here, not in vk_swapchain.h, which
// half the renderer includes through vk_presenter.h).
u64 pace_target_ns = 0; ///< the last paced frame's slot
u64 refresh_ns = 0;     ///< the display's refresh period (VK_GOOGLE_display_timing)
u32 paced_presents = 0; ///< presents since pacing started

void ResetPacing() {
    pace_target_ns = 0;
    refresh_ns = 0;
}

/// The earliest time (CLOCK_MONOTONIC ns) to show the next frame at `fps`, or 0 (no pacing).
u64 PacedPresentTime(vk::Device device, vk::SwapchainKHR swapchain, u32 fps) {
    if (fps == 0 || fps > 120 || !swapchain) {
        pace_target_ns = 0;
        return 0;
    }
    // The refresh period changes with the panel's mode (setFrameRate, the system's own choice):
    // read again every 240 presents.
    if (refresh_ns == 0 || paced_presents % 240 == 0) {
        vk::RefreshCycleDurationGOOGLE refresh{};
        if (device.getRefreshCycleDurationGOOGLE(swapchain, &refresh) ==
                vk::Result::eSuccess &&
            refresh.refreshDuration > 1'000'000 && refresh.refreshDuration < 100'000'000) {
            // The reported period wobbles by a few microseconds: only a mode change is logged.
            static double logged_hz = 0.0;
            const double hz = 1e9 / double(refresh.refreshDuration);
            if (hz > logged_hz + 0.5 || hz < logged_hz - 0.5) {
                logged_hz = hz;
                std::printf("B4S: display refresh %.2f Hz, frames paced at %u fps\n", hz, fps);
            }
            refresh_ns = refresh.refreshDuration;
            // B4S, 2026-12-09 (custom FPS lock): the period for the thermal governor's steps on every GPU
            // (bbgpu_display_refresh_ns, b4s/perf_android.c); without B4S_PACE_VSYNC it only stores and logs it.
            B4sPacing::NoteRefresh(refresh.refreshDuration, "VK_GOOGLE_display_timing");
        } else if (refresh_ns == 0) {
            refresh_ns = 16'666'667;
        }
    }
    timespec now_ts{};
    clock_gettime(CLOCK_MONOTONIC, &now_ts);
    const u64 now = u64(now_ts.tv_sec) * 1'000'000'000ull + u64(now_ts.tv_nsec);
    // B4S PRESENT (b4s_pacing.h): B4S_LOW_LATENCY / B4S_PACE_VSYNC: no hold. The cap already releases each
    // frame at its time; this rhythm of its own held frames past it and kept frames queued (an 8 Elite showed
    // them 68 ms after their present returned). The presentID still brings the display times back.
    if (B4sPacing::NoDisplayHold()) {
        pace_target_ns = 0;
        return now;
    }
    const u64 period = 1'000'000'000ull / fps;
    // The next slot is one period after the last. A frame late by less than half a period keeps
    // the rhythm (shown at once); one later than that starts a new rhythm from now.
    u64 target = pace_target_ns ? pace_target_ns + period : now;
    if (now > target + period / 2) {
        target = now;
    }
    pace_target_ns = target;
    // Half a refresh early: the compositor shows a frame at the first vsync at or after the
    // desired time, so this lands on the vsync nearest the slot instead of the one after it.
    return target > refresh_ns / 2 ? target - refresh_ns / 2 : target;
}

/// B4S (BB_FRAME_STATS): when each paced present returned (CLOCK_MONOTONIC), by presentID, and
/// what VK_GOOGLE_display_timing reports of the frames shown ("Present:" line): whether
/// vkQueuePresentKHR returns before its frame is on screen, or only after (a present that waits
/// for the display).
std::array<std::pair<u32, u64>, 64> present_returns{};
u64 last_shown_ns = 0;

// B4S PRESENT (2026-12-03): Android's loader answers VK_SUBOPTIMAL_KHR to every vkQueuePresentKHR
// whose swapchain preTransform differs from the window's transform hint (swapchain.cpp,
// PresentOneSwapchain, Android 16). In landscape on the Poco X6's portrait panel the hint is
// ROTATE_90 and ours is IDENTITY, so each present recreated the swapchain: device idle, a new
// BufferQueue connection, new gralloc buffers imported by the driver (logcat 2026-12-01: one
// BufferQueue disconnect per frame). The swapchain stays valid after it (the loader orphans it
// only on errors; the compositor rotates). The swapchain is kept by default since 2026-12-06 (Poco
// X6: menu 15.9 -> ~30 fps, battle 21.6 -> 25.2 fps); BB_PRESENT_SUBOPTIMAL=recreate brings back the
// recreation.
vk::SurfaceTransformFlagBitsKHR surface_transform = vk::SurfaceTransformFlagBitsKHR::eIdentity;

bool KeepSuboptimal() {
    static const bool keep = [] {
        const char* env = std::getenv("BB_PRESENT_SUBOPTIMAL");
        return !(env && std::string{env} == "recreate");
    }();
    return keep;
}

void AddNs(std::atomic<u64>& total, std::chrono::steady_clock::time_point start) {
    total.fetch_add(u64((std::chrono::steady_clock::now() - start).count()),
                    std::memory_order_relaxed);
}

void NoteDisplayTiming(vk::Device device, vk::SwapchainKHR swapchain, u32 present_id) {
    timespec now_ts{};
    clock_gettime(CLOCK_MONOTONIC, &now_ts);
    const u64 now = u64(now_ts.tv_sec) * 1'000'000'000ull + u64(now_ts.tv_nsec);
    present_returns[present_id % present_returns.size()] = {present_id, now};
    std::array<vk::PastPresentationTimingGOOGLE, 16> timings{};
    u32 count = u32(timings.size());
    const vk::Result result =
        device.getPastPresentationTimingGOOGLE(swapchain, &count, timings.data());
    if (result != vk::Result::eSuccess && result != vk::Result::eIncomplete) {
        return;
    }
    auto& s = Scheduler::submit_stats;
    constexpr auto relaxed = std::memory_order_relaxed;
    for (u32 i = 0; i < count && i < timings.size(); ++i) {
        const auto& t = timings[i];
        if (t.actualPresentTime == 0) {
            continue;
        }
        s.shown.fetch_add(1, relaxed);
        if (t.desiredPresentTime && t.actualPresentTime > t.desiredPresentTime) {
            s.shown_late_ns.fetch_add(t.actualPresentTime - t.desiredPresentTime, relaxed);
        }
        if (t.earliestPresentTime && t.actualPresentTime > t.earliestPresentTime) {
            s.shown_held_ns.fetch_add(t.actualPresentTime - t.earliestPresentTime, relaxed);
        }
        s.shown_margin_ns.fetch_add(t.presentMargin, relaxed);
        if (last_shown_ns && t.actualPresentTime > last_shown_ns) {
            s.shown_interval_ns.fetch_add(t.actualPresentTime - last_shown_ns, relaxed);
            s.shown_intervals.fetch_add(1, relaxed);
        }
        last_shown_ns = t.actualPresentTime;
        const auto& [id, returned] = present_returns[t.presentID % present_returns.size()];
        bbgpu_pace_note_shown(t.actualPresentTime, id == t.presentID ? returned : 0); // B4S PRESENT
        if (id == t.presentID && returned) {
            if (t.actualPresentTime <= returned) {
                s.shown_before_return.fetch_add(1, relaxed);
                s.shown_before_return_ns.fetch_add(returned - t.actualPresentTime, relaxed);
            } else {
                s.shown_after_return.fetch_add(1, relaxed);
                s.shown_after_return_ns.fetch_add(t.actualPresentTime - returned, relaxed);
            }
        }
    }
}
} // namespace
#endif

static constexpr vk::SurfaceFormatKHR SURFACE_FORMAT_HDR = {
    .format = vk::Format::eA2B10G10R10UnormPack32,
    .colorSpace = vk::ColorSpaceKHR::eHdr10St2084EXT,
};

Swapchain::Swapchain(const Instance& instance_, const Frontend::WindowSDL& window_)
    : instance{instance_}, window{window_} {
    // B4S: a headless window (B4S_HEADLESS=1) has no surface.
    headless = window.GetWindowInfo().type == Frontend::WindowSystemType::Headless;
    if (!headless) {
#ifdef B4S_ANDROID
        surface_generation = CurrentSurfaceGeneration();
#endif
        surface = CreateSurface(instance.GetInstance(), window);
#ifdef B4S_ANDROID
        surface_lost = !surface; // made again by the first Create once the app's surface is usable
#endif
    }
    FindPresentFormat();
    FindPresentMode();

    Create(window.GetWidth(), window.GetHeight());
    ImGui::Core::Initialize(instance, window, image_count, surface_format.format);
}

Swapchain::~Swapchain() {
    Destroy();
#ifdef B4S_ANDROID
    B4sFramegen::Shutdown(); // B4S FRAMEGEN: its context and images on this device (idle after Destroy)
#endif
    if (surface) {
        instance.GetInstance().destroySurfaceKHR(surface);
    }
}

void Swapchain::Create(u32 width_, u32 height_) {
    width = width_;
    height = height_;
    needs_recreation = false;

#ifdef B4S_ANDROID
    // B4S PRESENT (BB_FRAME_STATS): what a recreation costs ("Present:" line).
    const auto create_start = std::chrono::steady_clock::now();
    ResetPacing(); // a new swapchain: pacing starts again and reads the refresh period
    // B4S, 2026-12-02: no surface now (another app in front, or it went away during a long frame):
    // nothing is made on it; the swapchain is not presentable until the next surface, whose new
    // generation makes the presenter call Create again. A tester's Adreno 830 recreated the
    // swapchain after a 10 s GPU stall with the surface already gone (same generation), and
    // createSwapchainKHR's ErrorSurfaceLostKHR stopped the game (exit 23).
    if (!headless && !Frontend::WindowSDL::SurfaceUsable()) {
        zero_extent = true;
        needs_recreation = true;
        return;
    }
    // B4S: the app came back with a new surface (the old ANativeWindow is gone), or Vulkan lost
    // the one we had: a new VkSurfaceKHR.
    if (!headless && (surface_lost || surface_generation != CurrentSurfaceGeneration())) {
        if (!RecreateSurface()) {
            zero_extent = true;
            needs_recreation = true;
            return;
        }
    }
#endif

    // engine: a minimised window has a 0x0 surface (issue #31); no swapchain can have that extent.
    // The old one stays (presents are skipped) until the window is back.
    SetSurfaceProperties();
    if (extent.width == 0 || extent.height == 0) {
        zero_extent = true;
        needs_recreation = true;
        return;
    }
    zero_extent = false;

    if (headless) { // B4S
        Destroy();
        CreateHeadlessImages();
        RefreshSemaphores();
        return;
    }

    // engine: the old swapchain is retired through oldSwapchain instead of destroyed first.
    // NVIDIA's Wayland WSI keeps a wp_tearing_control per swapchain; a fresh swapchain on the
    // same surface was rejected ("Surface already has a tearing controller", SurfaceLost).
    const vk::SwapchainKHR old_swapchain = swapchain;
    if (old_swapchain) {
        LowLatency::OnSwapchain({});
    }
    swapchain = nullptr;
    Destroy();

    const std::array queue_family_indices = {
        instance.GetGraphicsQueueFamilyIndex(),
        instance.GetPresentQueueFamilyIndex(),
    };

    const bool exclusive = queue_family_indices[0] == queue_family_indices[1];
    const u32 queue_family_indices_count = exclusive ? 1u : 2u;
    const vk::SharingMode sharing_mode =
        exclusive ? vk::SharingMode::eExclusive : vk::SharingMode::eConcurrent;
    const auto format = needs_hdr ? SURFACE_FORMAT_HDR : surface_format;
    const vk::SwapchainCreateInfoKHR swapchain_info = {
        .pNext = LowLatency::SwapchainCreateNext(),
        .surface = surface,
        .minImageCount = image_count,
        .imageFormat = format.format,
        .imageColorSpace = format.colorSpace,
        .imageExtent = extent,
        .imageArrayLayers = 1,
        .imageUsage = vk::ImageUsageFlagBits::eColorAttachment |
                      vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        .imageSharingMode = sharing_mode,
        .queueFamilyIndexCount = queue_family_indices_count,
        .pQueueFamilyIndices = queue_family_indices.data(),
        .preTransform = transform,
        .compositeAlpha = composite_alpha,
        .presentMode = present_mode,
        .clipped = true,
        .oldSwapchain = old_swapchain,
    };

    const auto try_create = [&](vk::PresentModeKHR mode) {
        auto info = swapchain_info;
        info.presentMode = mode;
#ifdef B4S_ANDROID
        const auto call_start = std::chrono::steady_clock::now();
        auto created = instance.GetDevice().createSwapchainKHR(info);
        if (BbStats::enabled) {
            AddNs(Scheduler::submit_stats.recreate_create_ns, call_start);
        }
        return created;
#else
        return instance.GetDevice().createSwapchainKHR(info);
#endif
    };

    auto [swapchain_result, chain] = try_create(present_mode);
    if (swapchain_result != vk::Result::eSuccess &&
        present_mode == vk::PresentModeKHR::eImmediate) {
        LOG_WARNING(Render_Vulkan,
                    "[VULKAN] WARNING: eImmediate rejected by driver, trying eMailbox.");
        std::fprintf(stderr,
                     "[VULKAN] WARNING: eImmediate rejected by driver, trying eMailbox.\n");
        auto [mailbox_result, mailbox_chain] = try_create(vk::PresentModeKHR::eMailbox);
        swapchain_result = mailbox_result;
        chain = mailbox_chain;
        if (swapchain_result == vk::Result::eSuccess) {
            present_mode = vk::PresentModeKHR::eMailbox;
        }
    }
    if (swapchain_result != vk::Result::eSuccess &&
        present_mode != vk::PresentModeKHR::eFifo) {
        LOG_WARNING(Render_Vulkan,
                    "[VULKAN] WARNING: eMailbox/eImmediate not supported. V-Sync will lock FPS "
                    "to 60Hz.");
        std::fprintf(stderr,
                     "[VULKAN] WARNING: eMailbox/eImmediate not supported. V-Sync will lock FPS "
                     "to 60Hz.\n");
        present_mode = vk::PresentModeKHR::eFifo;
        auto [retry_result, retry_chain] = try_create(present_mode);
        swapchain_result = retry_result;
        chain = retry_chain;
    }
#ifdef B4S_ANDROID
    // B4S: the surface went away between the check above and the call (or the driver refused it):
    // not presentable for now instead of a stop. The old swapchain is retired by the call even when
    // it fails, so it goes too; the surface is made again with the next one.
    static std::chrono::steady_clock::time_point failing_since{};
    if (swapchain_result == vk::Result::eSuccess) {
        failing_since = {};
    }
    if (swapchain_result != vk::Result::eSuccess && !headless) {
        static int reported = 0;
        if (reported++ < 8) {
            LOG_WARNING(Render_Vulkan, "Swapchain not created ({}): waiting for the next surface",
                        vk::to_string(swapchain_result));
        }
        // B4S, 2026-12-07: a driver that refuses every swapchain for 15 s (a Mali-G52 tester's PanVK:
        // ErrorInvalidExternalHandle ~24 times a second, nothing ever shown) stops with the reason. A lost or
        // changing surface (pausing, rotating) does not count.
        const bool surface_error = swapchain_result == vk::Result::eErrorSurfaceLostKHR ||
                                   swapchain_result == vk::Result::eErrorOutOfDateKHR ||
                                   swapchain_result == vk::Result::eErrorNativeWindowInUseKHR;
        const auto now = std::chrono::steady_clock::now();
        if (surface_error) {
            failing_since = {};
        } else if (failing_since == std::chrono::steady_clock::time_point{}) {
            failing_since = now;
        } else {
            ASSERT_MSG(now - failing_since < std::chrono::seconds(15),
                       "The GPU driver cannot create a swapchain ({} for 15 s): nothing can be shown",
                       vk::to_string(swapchain_result));
        }
        if (old_swapchain) {
            instance.GetDevice().destroySwapchainKHR(old_swapchain);
        }
        swapchain = nullptr;
        surface_lost = true;
        zero_extent = true;
        needs_recreation = true;
        return;
    }
#endif
    ASSERT_MSG(swapchain_result == vk::Result::eSuccess, "Failed to create swapchain: {}",
               vk::to_string(swapchain_result));
    swapchain = chain;
    if (old_swapchain) {
#ifdef B4S_ANDROID
        const auto destroy_start = std::chrono::steady_clock::now();
        instance.GetDevice().destroySwapchainKHR(old_swapchain);
        if (BbStats::enabled) {
            AddNs(Scheduler::submit_stats.recreate_destroy_ns, destroy_start);
        }
#else
        instance.GetDevice().destroySwapchainKHR(old_swapchain);
#endif
    }
    LowLatency::OnSwapchain(swapchain);

    SetupImages();
    RefreshSemaphores();
#ifdef B4S_ANDROID
    // B4S FRAMEGEN: the new swapchain's images (a new size rebuilds its context, off this thread).
    if (B4sFramegen::Wanted()) {
        std::vector<VkImage> raw;
        for (const vk::Image image : images) {
            raw.push_back(static_cast<VkImage>(image));
        }
        B4sFramegen::OnSwapchain(
            {VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr, static_cast<VkInstance>(instance.GetInstance()),
             static_cast<VkPhysicalDevice>(instance.GetPhysicalDevice()), static_cast<VkDevice>(instance.GetDevice()),
             static_cast<VkQueue>(instance.GetPresentQueue()), instance.GetPresentQueueFamilyIndex()},
            {static_cast<VkSwapchainKHR>(swapchain), raw.data(), image_count,
             static_cast<VkFormat>(format.format), static_cast<VkExtent2D>(extent), g_b4s_display_timing});
    }
    if (BbStats::enabled) {
        Scheduler::submit_stats.recreates.fetch_add(1, std::memory_order_relaxed);
        AddNs(Scheduler::submit_stats.recreate_ns, create_start);
    }
#endif
}

#ifdef B4S_ANDROID
u32 Swapchain::CurrentSurfaceGeneration() {
    return Frontend::WindowSDL::GetSurfaceGeneration();
}

bool Swapchain::RecreateSurface() {
    Destroy(); // waits for the device, destroys the swapchain made on the old surface
    swapchain = nullptr;
    if (surface) {
        instance.GetInstance().destroySurfaceKHR(surface);
        surface = nullptr;
    }
    surface_generation = CurrentSurfaceGeneration();
    surface = CreateSurface(instance.GetInstance(), window);
    surface_lost = !surface;
    if (surface_lost) {
        return false;
    }
    FindPresentFormat(); // B4S: sets surface_lost when the new surface cannot be queried
    if (surface_lost) {
        return false;
    }
    FindPresentMode();
    LOG_INFO(Render_Vulkan, "New Android surface (generation {}): {}x{}", surface_generation,
             window.GetWidth(), window.GetHeight());
    return true;
}

#endif

void Swapchain::Recreate(u32 width_, u32 height_) {
    LOG_DEBUG(Render_Vulkan, "Recreate the swapchain: width={} height={} HDR={}", width_, height_,
              needs_hdr);
    if (BbSettings::Get().fps_limit.load(std::memory_order_relaxed) != active_fps_limit) {
        FindPresentMode();
    }
    Create(width_, height_);
}

void Swapchain::SetHDR(bool hdr) {
    if (needs_hdr == hdr) {
        return;
    }

    auto result = instance.GetDevice().waitIdle();
    if (result != vk::Result::eSuccess) {
        LOG_WARNING(ImGui, "Failed to wait for Vulkan device idle on mode change: {}",
                    vk::to_string(result));
    }

    needs_hdr = hdr;
    Recreate(width, height);
    ImGui::Core::OnSurfaceFormatChange(needs_hdr ? SURFACE_FORMAT_HDR.format
                                                 : surface_format.format);
}

bool Swapchain::AcquireNextImage() {
    // The in-game Performance menu can change the limit while the game is running. Recreate so
    // the present mode follows it instead of keeping the FIFO chosen at startup.
    if (BbSettings::Get().fps_limit.load(std::memory_order_relaxed) != active_fps_limit) {
        needs_recreation = true;
        return false;
    }

    if (headless) { // B4S: the images are used in turn
        image_index = (image_index + 1) % image_count;
        return true;
    }

    vk::Device device = instance.GetDevice();
    vk::Result result =
        device.acquireNextImageKHR(swapchain, std::numeric_limits<u64>::max(),
                                   image_acquired[frame_index], VK_NULL_HANDLE, &image_index);

    switch (result) {
    case vk::Result::eSuccess:
        break;
    case vk::Result::eErrorSurfaceLostKHR:
#ifdef B4S_ANDROID
        surface_lost = true; // B4S: the next Create makes a new VkSurfaceKHR
#endif
        [[fallthrough]];
    case vk::Result::eSuboptimalKHR:
    case vk::Result::eErrorOutOfDateKHR:
    case vk::Result::eErrorUnknown:
        needs_recreation = true;
        break;
    default:
        LOG_CRITICAL(Render_Vulkan, "Swapchain acquire returned unknown result {}",
                     vk::to_string(result));
        UNREACHABLE();
        break;
    }

    return !needs_recreation;
}

bool Swapchain::Present(u64 present_id) {
    if (headless) { // B4S: nothing to show; the frame's fence still signals completion
        frame_index = (frame_index + 1) % image_count;
        return true;
    }
    const vk::PresentIdKHR present_ids = {
        .swapchainCount = 1,
        .pPresentIds = &present_id,
    };
    const void* present_next = present_id && instance.IsPresentIdEnabled() ? &present_ids : nullptr;
    vk::Semaphore wait_semaphore = present_ready[image_index];
#ifdef B4S_ANDROID
    // B4S FRAMEGEN (b4s_framegen.h, B4S_FRAMEGEN=1): the frames generated between the last real frame and this
    // one are presented first (FIFO, one refresh or more each); this one then waits for frame generation's copy
    // of it. Not with the engine's own FSR 3 frame generation (basara.ini framegen).
    B4sFramegen::RealPresent fg_real{};
    const bool framegen =
        B4sFramegen::Wanted() &&
        BbSettings::Get().framegen.load(std::memory_order_relaxed) == BbSettings::FrameGenOff &&
        B4sFramegen::BeforePresent(image_index, static_cast<VkSemaphore>(present_ready[image_index]),
                                   bbgpu_frame_cap(), &fg_real);
    if (framegen) {
        wait_semaphore = vk::Semaphore{fg_real.wait};
    }
    // B4S: frame pacing. With a frame cap (B4S_FRAME_CAP, the app's 30 fps option, or the thermal
    // governor) each present carries the earliest time to show it, one period after the last, so
    // the compositor shows frames at an even rhythm instead of on whichever vsync the GPU finished
    // before (4 or 5 refreshes of a 120 Hz panel at ~30 fps). B4S_PACE=0 turns it off.
    vk::PresentTimeGOOGLE present_time{};
    vk::PresentTimesInfoGOOGLE present_times{
        .pNext = present_next,
        .swapchainCount = 1,
        .pTimes = &present_time,
    };
    static const bool pace = [] {
        const char* env = std::getenv("B4S_PACE");
        return !env || env[0] != '0';
    }();
    if (framegen) {
        // B4S FRAMEGEN: FIFO with the automatic timestamp (desiredPresentTime 0: Android sets none); the
        // presentID only, for its queue-depth check.
        if (fg_real.present_id) {
            present_time.desiredPresentTime = fg_real.desired_ns;
            present_time.presentID = fg_real.present_id;
            present_next = &present_times;
        }
    } else if (pace && g_b4s_display_timing && !B4sFramegen::Wanted()) {
        // (Not while frame generation may run: an explicit time stays on Android's window and its queued
        // generated frames would then be dropped for the real ones behind them.)
        present_time.desiredPresentTime =
            PacedPresentTime(instance.GetDevice(), swapchain, bbgpu_frame_cap());
        if (present_time.desiredPresentTime) {
            present_time.presentID = ++paced_presents;
            present_next = &present_times;
        }
    }
#endif
    const vk::PresentInfoKHR present_info = {
        .pNext = present_next,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &wait_semaphore,
        .swapchainCount = 1,
        .pSwapchains = &swapchain,
        .pImageIndices = &image_index,
    };

#ifdef B4S_ANDROID
    const auto call_start = std::chrono::steady_clock::now();
#endif
    auto result = instance.GetPresentQueue().presentKHR(present_info);
#ifdef B4S_ANDROID
    // B4S PRESENT (BB_FRAME_STATS): the call alone, without a recreation after it ("Present:" line).
    if (BbStats::enabled) {
        auto& s = Scheduler::submit_stats;
        const u64 ns = u64((std::chrono::steady_clock::now() - call_start).count());
        s.queue_present_ns.fetch_add(ns, std::memory_order_relaxed);
        u64 max = s.max_queue_present_ns.load(std::memory_order_relaxed);
        while (ns > max &&
               !s.max_queue_present_ns.compare_exchange_weak(max, ns, std::memory_order_relaxed)) {
        }
        s.queue_presents.fetch_add(1, std::memory_order_relaxed);
        if (result == vk::Result::eSuboptimalKHR) {
            s.suboptimal.fetch_add(1, std::memory_order_relaxed);
        }
    }
    // B4S PRESENT: VK_SUBOPTIMAL_KHR from the transform alone (see KeepSuboptimal) keeps the
    // swapchain with BB_PRESENT_SUBOPTIMAL=keep. A size change still recreates it (the presenter
    // compares the window's size), and so does VK_ERROR_OUT_OF_DATE_KHR.
    if (result == vk::Result::eSuboptimalKHR) {
        static bool noted = false;
        if (!noted) {
            noted = true;
            std::printf("B4S: vkQueuePresentKHR returned VK_SUBOPTIMAL_KHR: swapchain preTransform "
                        "%s, window transform %s (Android answers it to every present until they "
                        "match); %s\n",
                        vk::to_string(transform).c_str(), vk::to_string(surface_transform).c_str(),
                        KeepSuboptimal() ? "the swapchain is kept (BB_PRESENT_SUBOPTIMAL=recreate "
                                           "recreates it)"
                                         : "the swapchain is recreated after every present "
                                           "(BB_PRESENT_SUBOPTIMAL=recreate)");
            std::fflush(stdout);
        }
        if (KeepSuboptimal()) {
            result = vk::Result::eSuccess;
        }
    }
    // B4S PRESENT: also for the Latency/Pacing lines (BB_FRAME_STATS, B4S_LOW_LATENCY, B4S_PACE_VSYNC).
    if ((BbStats::enabled || B4sPacing::LatencyStats()) && present_time.desiredPresentTime &&
        result == vk::Result::eSuccess) {
        NoteDisplayTiming(instance.GetDevice(), swapchain, present_time.presentID);
    }
#endif
    if (result == vk::Result::eErrorOutOfDateKHR || result == vk::Result::eSuboptimalKHR) {
        needs_recreation = true;
#ifdef B4S_ANDROID
    } else if (result == vk::Result::eErrorSurfaceLostKHR) {
        // B4S: the app's surface went away under the present (sent to the background); the
        // next Recreate waits for the new one.
        LOG_INFO(Render_Vulkan, "Present: surface lost");
        needs_recreation = true;
        surface_lost = true;
#endif
    } else {
        ASSERT_MSG(result == vk::Result::eSuccess, "Swapchain presentation failed: {}",
                   vk::to_string(result));
    }

    frame_index = (frame_index + 1) % image_count;

    return !needs_recreation;
}

void Swapchain::FindPresentFormat() {
    if (headless) { // B4S
        surface_format = {vk::Format::eB8G8R8A8Unorm, vk::ColorSpaceKHR::eSrgbNonlinear};
        supports_hdr = false;
        return;
    }
    const auto [formats_result, formats] =
        instance.GetPhysicalDevice().getSurfaceFormatsKHR(surface);
#ifdef B4S_ANDROID
    // B4S: lost between its creation and this query (the app's surface went away): the format
    // chosen before stays, the next Create makes the surface again.
    if (formats_result != vk::Result::eSuccess || formats.empty()) {
        LOG_WARNING(Render_Vulkan, "Surface formats: {}: tried again later", vk::to_string(formats_result));
        surface_lost = true;
        if (surface_format.format == vk::Format::eUndefined) {
            surface_format = {vk::Format::eB8G8R8A8Unorm, vk::ColorSpaceKHR::eSrgbNonlinear};
        }
        return;
    }
#endif
    ASSERT_MSG(formats_result == vk::Result::eSuccess, "Failed to query surface formats: {}",
               vk::to_string(formats_result));

    // Check if the device supports HDR formats. Here we care of Rec.2020 PQ only as it is expected
    // game output. Other variants as e.g. linear Rec.2020 will require additional color space
    // rotation
    supports_hdr =
        std::find_if(formats.begin(), formats.end(), [](const vk::SurfaceFormatKHR& format) {
            return format == SURFACE_FORMAT_HDR;
        }) != formats.end();
    // Also make sure that user allowed us to use HDR
    supports_hdr &= EmulatorSettings.IsHdrAllowed();

    // If there is a single undefined surface format, the device doesn't care, so we'll use UNORM
    if (formats[0].format == vk::Format::eUndefined) {
        surface_format.format = vk::Format::eB8G8R8A8Unorm;
        surface_format.colorSpace = vk::ColorSpaceKHR::eSrgbNonlinear;
        return;
    }

    // Prefer UNORM formats to avoid double-gamma correction (the game engine's backbuffer
    // is already tonemapped and gamma-corrected in shaders; presenting on an sRGB
    // swapchain applies a second gamma curve, causing washed-out milky colors and banding).
    for (const vk::SurfaceFormatKHR& sformat : formats) {
        const vk::Format format = sformat.format;
        if (format == vk::Format::eB8G8R8A8Unorm || format == vk::Format::eR8G8B8A8Unorm) {
            surface_format = sformat;
            return;
        }
    }

    // Fallback to sRGB formats if UNORM is not supported by the surface
    for (const vk::SurfaceFormatKHR& sformat : formats) {
        const vk::Format format = sformat.format;
        if ((format == vk::Format::eB8G8R8A8Srgb || format == vk::Format::eR8G8B8A8Srgb) &&
            sformat.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear) {
            surface_format = sformat;
            return;
        }
    }

    UNREACHABLE_MSG("Unable to find required swapchain format!");
}

void Swapchain::FindPresentMode() {
    if (headless) { // B4S: no display paces the frames
        active_fps_limit = BbSettings::Get().fps_limit.load(std::memory_order_relaxed);
        present_mode = vk::PresentModeKHR::eImmediate;
        return;
    }
    const auto [modes_result, modes] =
        instance.GetPhysicalDevice().getSurfacePresentModesKHR(surface);
    const int limit = BbSettings::Get().fps_limit.load(std::memory_order_relaxed);
    active_fps_limit = limit;
    const auto has_mode = [&](vk::PresentModeKHR m) {
        return std::ranges::find(modes, m) != modes.cend();
    };
    const auto mode_name = [](vk::PresentModeKHR m) {
        switch (m) {
        case vk::PresentModeKHR::eImmediate:
            return "IMMEDIATE";
        case vk::PresentModeKHR::eMailbox:
            return "MAILBOX";
        case vk::PresentModeKHR::eFifo:
            return "FIFO";
        default:
            return "OTHER";
        }
    };

    if (modes_result != vk::Result::eSuccess) {
        LOG_ERROR(Render, "Failed to query available present modes.");
        if (limit > 60) {
            present_mode = vk::PresentModeKHR::eImmediate;
            LOG_WARNING(Render_Vulkan,
                        "[VULKAN] eImmediate not advertised; forcing eImmediate for FPS unlock.");
        } else {
            present_mode = vk::PresentModeKHR::eFifo;
        }
        LOG_INFO(Render_Vulkan, "[VULKAN] Requested FPS: {}. Using Present Mode: {}.", limit,
                 mode_name(present_mode));
        std::fprintf(stderr, "[VULKAN] Requested FPS: %d. Using Present Mode: %s.\n", limit,
                     mode_name(present_mode));
        return;
    }

#ifdef B4S_ANDROID
    // B4S FRAMEGEN: generated frames are queued together with their real frame, each with its own time; FIFO
    // keeps them all (MAILBOX would let the real frame replace the generated one before it is shown, and an
    // unlocked limit's IMMEDIATE the same). B4S_PRESENT_MODE and the fps limit do not apply while it is on.
    if (B4sFramegen::Wanted()) {
        present_mode = vk::PresentModeKHR::eFifo;
        std::fprintf(stderr, "[VULKAN] Frame generation (B4S_FRAMEGEN=1): Present Mode FIFO.\n");
        return;
    }
#endif
    // B4S: B4S_PRESENT_MODE=mailbox|fifo_relaxed|immediate|fifo picks the mode outright when the
    // surface offers it (the app's env.txt). FIFO at the 60 fps limit rounds every frame up to a
    // whole vsync: on the Poco X6 a battle frame that renders at ~28 fps headless showed at a flat
    // 20.9 (3 vsyncs). MAILBOX or FIFO_RELAXED present it when ready; the frame limit still paces.
#ifdef B4S_ANDROID
    // B4S PRESENT: B4S_LOW_LATENCY=1 asks for MAILBOX (else FIFO_RELAXED) when B4S_PRESENT_MODE does not say.
    const char* const want_mode = B4sPacing::PresentModeRequest(has_mode(vk::PresentModeKHR::eMailbox),
                                                                has_mode(vk::PresentModeKHR::eFifoRelaxed));
#else
    const char* const want_mode = std::getenv("B4S_PRESENT_MODE");
#endif
    if (const char* want = want_mode; want && *want) {
        const std::string w{want};
        const vk::PresentModeKHR m = w == "mailbox"        ? vk::PresentModeKHR::eMailbox
                                     : w == "fifo_relaxed" ? vk::PresentModeKHR::eFifoRelaxed
                                     : w == "immediate"    ? vk::PresentModeKHR::eImmediate
                                                           : vk::PresentModeKHR::eFifo;
        std::fprintf(stderr, "[VULKAN] B4S_PRESENT_MODE=%s: %s (surface offers %zu modes)\n", want,
                     has_mode(m) ? "using it" : "not offered, ignored", modes.size());
        if (has_mode(m)) {
            present_mode = m;
            return;
        }
    }

    if (limit > 60) {
        // >60 FPS must not use FIFO. Force Immediate even when the driver did not advertise it;
        // Create() retries Mailbox/FIFO only if the driver hard-rejects it.
        present_mode = vk::PresentModeKHR::eImmediate;
        if (!has_mode(vk::PresentModeKHR::eImmediate)) {
            LOG_WARNING(Render_Vulkan,
                        "[VULKAN] eImmediate not advertised; forcing eImmediate for FPS unlock.");
            std::fprintf(stderr,
                         "[VULKAN] eImmediate not advertised; forcing eImmediate for FPS unlock.\n");
        }
    } else if (limit == 0) {
        // Max FPS / Unlimited: Immediate first, Mailbox second.
        if (has_mode(vk::PresentModeKHR::eImmediate)) {
            present_mode = vk::PresentModeKHR::eImmediate;
        } else if (has_mode(vk::PresentModeKHR::eMailbox)) {
            present_mode = vk::PresentModeKHR::eMailbox;
        } else {
            present_mode = vk::PresentModeKHR::eFifo;
            LOG_WARNING(Render_Vulkan,
                        "[VULKAN] WARNING: eMailbox/eImmediate not supported. V-Sync will lock "
                        "FPS to 60Hz.");
            std::fprintf(stderr,
                         "[VULKAN] WARNING: eMailbox/eImmediate not supported. V-Sync will lock "
                         "FPS to 60Hz.\n");
        }
    } else {
        // 60 FPS or lower: FIFO gives smooth frame pacing without tearing.
        present_mode = vk::PresentModeKHR::eFifo;
    }

    LOG_INFO(Render_Vulkan, "[VULKAN] Requested FPS: {}. Using Present Mode: {}.", limit,
             mode_name(present_mode));
    std::fprintf(stderr, "[VULKAN] Requested FPS: %d. Using Present Mode: %s.\n", limit,
                 mode_name(present_mode));
}

void Swapchain::SetSurfaceProperties() {
    if (headless) { // B4S
        extent = vk::Extent2D{width, height};
        image_count = 3;
        transform = vk::SurfaceTransformFlagBitsKHR::eIdentity;
        composite_alpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
        return;
    }
    const auto [capabilities_result, capabilities] =
        instance.GetPhysicalDevice().getSurfaceCapabilitiesKHR(surface);
#ifdef B4S_ANDROID
    // B4S: a surface lost in the meantime (the app went to the background): a 0x0 extent, so the
    // swapchain is not presentable until the next surface arrives.
    if (capabilities_result != vk::Result::eSuccess) {
        LOG_WARNING(Render_Vulkan, "Surface capabilities: {}", vk::to_string(capabilities_result));
        extent = vk::Extent2D{0, 0};
        return;
    }
#endif
    ASSERT_MSG(capabilities_result == vk::Result::eSuccess,
               "Failed to query surface capabilities: {}", vk::to_string(capabilities_result));

    extent = capabilities.currentExtent;
    if (capabilities.currentExtent.width == std::numeric_limits<u32>::max()) {
        extent.width = std::max(capabilities.minImageExtent.width,
                                std::min(capabilities.maxImageExtent.width, width));
        extent.height = std::max(capabilities.minImageExtent.height,
                                 std::min(capabilities.maxImageExtent.height, height));
    }
#ifdef B4S_ANDROID
    // B4S, 2026-12-09 (b4s_mali_surface.h; docs/research/mali-0x88-native-surface-2026-12-09.md): on a Mali, a surface
    // of more than 1080 lines (the screen's own size) gets a swapchain of 1080 lines, width a multiple of 16; Android's
    // swapchain scales it to the window. JimVulkan r10 lost the device (kbase 0x88) in every session at the screen's
    // size. B4S_MALI_SURFACE=native keeps the window's size.
    {
        static const B4sMaliSurface::Mode mali_mode = B4sMaliSurface::ModeFromEnv();
        const B4sMaliSurface::Extent fitted =
            B4sMaliSurface::Fit(extent.width, extent.height, instance.GetVendorID(), mali_mode);
        const bool fit = fitted.width != extent.width || fitted.height != extent.height;
        const auto clamp_to = [](u32 value, u32 lo, u32 hi) { return std::max(lo, std::min(hi, value)); };
        const vk::Extent2D chosen =
            fit ? vk::Extent2D{clamp_to(fitted.width, capabilities.minImageExtent.width,
                                        capabilities.maxImageExtent.width),
                               clamp_to(fitted.height, capabilities.minImageExtent.height,
                                        capabilities.maxImageExtent.height)}
                : extent;
        static u64 told = 0; // the last window size reported, so each size is said once
        const u64 key = (u64(extent.width) << 32) | extent.height;
        const bool arm = instance.GetVendorID() == B4sMaliSurface::kVendorArm;
        if (arm && told != key) {
            told = key;
            if (fit) {
                std::printf("B4S: Mali surface %ux%u: swapchain %ux%u (at most %u lines, width a multiple of 16; "
                            "B4S_MALI_SURFACE=native keeps the window's size)\n",
                            extent.width, extent.height, chosen.width, chosen.height, B4sMaliSurface::kMaxLines);
            } else {
                std::printf("B4S: Mali surface %ux%u: swapchain at that size (%s)\n", extent.width, extent.height,
                            mali_mode == B4sMaliSurface::Mode::Native ? "B4S_MALI_SURFACE=native"
                                                                       : "1080 lines or fewer");
            }
            std::fflush(stdout);
        }
        extent = chosen;
    }
#endif

    // Select number of images in swap chain, we prefer one buffer in the background to work on
    // Engine: frame generation presents two images per game frame: one more to work on.
    const bool framegen = BbSettings::Get().framegen.load() != BbSettings::FrameGenOff;
#ifdef B4S_ANDROID
    // B4S PRESENT: B4S_LOW_LATENCY=1: the surface's minimum, no image to queue a frame ahead in.
    image_count = capabilities.minImageCount + (framegen ? 2 : B4sPacing::ExtraSwapchainImages());
#else
    image_count = capabilities.minImageCount + (framegen ? 2 : 1);
#endif
#ifdef B4S_ANDROID
    image_count += B4sFramegen::ExtraImages(); // B4S FRAMEGEN: one per generated frame queued with a real one
#endif
    if (capabilities.maxImageCount > 0) {
        image_count = std::min(image_count, capabilities.maxImageCount);
    }

    // Prefer identity transform if possible
    transform = vk::SurfaceTransformFlagBitsKHR::eIdentity;
    if (!(capabilities.supportedTransforms & transform)) {
        transform = capabilities.currentTransform;
    }
#ifdef B4S_ANDROID
    surface_transform = capabilities.currentTransform; // B4S PRESENT: the VK_SUBOPTIMAL_KHR note
#endif

    // Opaque is not supported everywhere.
    composite_alpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
    if (!(capabilities.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::eOpaque)) {
        composite_alpha = vk::CompositeAlphaFlagBitsKHR::eInherit;
    }
}

void Swapchain::Destroy() {
    vk::Device device = instance.GetDevice();
#ifdef B4S_ANDROID
    // B4S PRESENT (BB_FRAME_STATS): the device idle of a recreation ("Present:" line).
    const auto idle_start = std::chrono::steady_clock::now();
    const auto wait_result = device.waitIdle();
    if (BbStats::enabled) {
        AddNs(Scheduler::submit_stats.recreate_idle_ns, idle_start);
    }
#else
    const auto wait_result = device.waitIdle();
#endif
    if (wait_result != vk::Result::eSuccess) {
        LOG_WARNING(Render_Vulkan, "Failed to wait for device to become idle: {}",
                    vk::to_string(wait_result));
    }
#ifdef B4S_ANDROID
    B4sFramegen::OnSwapchainDestroyed(); // B4S FRAMEGEN: its semaphores for these images
#endif

    for (auto& image_view : images_view) {
        device.destroyImageView(image_view);
    }
    images_view.clear();

    if (swapchain) {
        LowLatency::OnSwapchain({});
        device.destroySwapchainKHR(swapchain);
    }
    DestroyHeadlessImages();

    for (const auto& sem : image_acquired) {
        device.destroySemaphore(sem);
    }
    for (const auto& sem : present_ready) {
        device.destroySemaphore(sem);
    }

    image_acquired.clear();
    present_ready.clear();
}

void Swapchain::RefreshSemaphores() {
    const vk::Device device = instance.GetDevice();
    image_acquired.resize(image_count);
    present_ready.resize(image_count);

    for (vk::Semaphore& semaphore : image_acquired) {
        auto [semaphore_result, sem] = device.createSemaphore({});
        ASSERT_MSG(semaphore_result == vk::Result::eSuccess,
                   "Failed to create image acquired semaphore: {}",
                   vk::to_string(semaphore_result));
        semaphore = sem;
    }
    for (vk::Semaphore& semaphore : present_ready) {
        auto [semaphore_result, sem] = device.createSemaphore({});
        ASSERT_MSG(semaphore_result == vk::Result::eSuccess,
                   "Failed to create present ready semaphore: {}", vk::to_string(semaphore_result));
        semaphore = sem;
    }

    for (u32 i = 0; i < image_count; ++i) {
        SetObjectName(device, image_acquired[i], "Swapchain Semaphore: image_acquired {}", i);
        SetObjectName(device, present_ready[i], "Swapchain Semaphore: present_ready {}", i);
    }
}

void Swapchain::CreateHeadlessImages() {
    const vk::Format format = surface_format.format;
    const VkImageCreateInfo image_ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = static_cast<VkFormat>(format),
        .extent = {extent.width, extent.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                 VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    const VmaAllocationCreateInfo alloc_ci = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    vk::Device device = instance.GetDevice();
    images.resize(image_count);
    images_view.resize(image_count);
    headless_memory.resize(image_count);
    for (u32 i = 0; i < image_count; ++i) {
        VkImage image{};
        const VkResult result = vmaCreateImage(instance.GetAllocator(), &image_ci, &alloc_ci,
                                               &image, &headless_memory[i], nullptr);
        ASSERT_MSG(result == VK_SUCCESS, "Failed to create headless image: {}",
                   vk::to_string(vk::Result(result)));
        images[i] = image;
        auto [view_result, view] = device.createImageView(vk::ImageViewCreateInfo{
            .image = images[i],
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = {.aspectMask = vk::ImageAspectFlagBits::eColor,
                                 .levelCount = 1,
                                 .layerCount = 1},
        });
        ASSERT_MSG(view_result == vk::Result::eSuccess, "Failed to create image view: {}",
                   vk::to_string(view_result));
        images_view[i] = view;
    }
    LOG_INFO(Render_Vulkan, "Headless swapchain: {} images {}x{} {}", image_count, extent.width,
             extent.height, vk::to_string(format));
}

void Swapchain::DestroyHeadlessImages() {
    for (size_t i = 0; i < headless_memory.size(); ++i) {
        vmaDestroyImage(instance.GetAllocator(), images[i], headless_memory[i]);
    }
    if (!headless_memory.empty()) {
        images.clear();
    }
    headless_memory.clear();
}

void Swapchain::SetupImages() {
    vk::Device device = instance.GetDevice();
    auto [images_result, imgs] = device.getSwapchainImagesKHR(swapchain);
    ASSERT_MSG(images_result == vk::Result::eSuccess, "Failed to create swapchain images: {}",
               vk::to_string(images_result));
    images = std::move(imgs);
    image_count = static_cast<u32>(images.size());
    images_view.resize(image_count);
    for (u32 i = 0; i < image_count; ++i) {
        if (images_view[i]) {
            device.destroyImageView(images_view[i]);
        }
        auto [im_view_result, im_view] = device.createImageView(vk::ImageViewCreateInfo{
            .image = images[i],
            .viewType = vk::ImageViewType::e2D,
            .format = needs_hdr ? SURFACE_FORMAT_HDR.format : surface_format.format,
            .subresourceRange =
                {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .levelCount = 1,
                    .layerCount = 1,
                },
        });
        ASSERT_MSG(im_view_result == vk::Result::eSuccess, "Failed to create image view: {}",
                   vk::to_string(im_view_result));
        images_view[i] = im_view;
    }

    for (u32 i = 0; i < image_count; ++i) {
        SetObjectName(device, images[i], "Swapchain Image {}", i);
        SetObjectName(device, images_view[i], "Swapchain ImageView {}", i);
    }
}

} // namespace Vulkan
