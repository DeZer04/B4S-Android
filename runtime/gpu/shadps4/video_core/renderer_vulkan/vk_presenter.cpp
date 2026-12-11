// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/debug.h"
#include "common/elf_info.h"
#include "common/io_file.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "sdl_window.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderdoc.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "bbport_overlay.h"
#include "bbport_settings.h"
#include "bbport_timeline.h"
#include "video_core/renderer_vulkan/vk_temporal_upscaler.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h" // B4S: presenter label
#include "video_core/renderer_vulkan/vk_checkpoints.h"
#include "video_core/renderer_vulkan/vk_ctr_fsr3.h"
#include "video_core/renderer_vulkan/vk_low_latency.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/texture_cache/image.h"
#include <miniz.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <system_error>
#include <thread>
#include <vector>
#include <vk_mem_alloc.h>
#ifdef MemoryBarrier
#undef MemoryBarrier // engine: winnt.h macro (through fmt), clashes with vk::MemoryBarrier
#endif

#if defined(VULKAN_HPP_NO_EXCEPTIONS)
namespace vk {
using SystemError = std::system_error;
}
#endif

#ifdef B4S_ANDROID
#include "b4s_pacing.h" // B4S_PACE_VSYNC: refresh reads and present intervals
#include "video_core/renderer_vulkan/host_passes/gsr_pass.h" // B4S_UPSCALE=gsr
#include "../../../../b4s/gpu_stall.h" // B4S, 2026-12-08: the stall snapshot's waits (runtime/b4s)
extern "C" void b4s_perf_frame(void); // B4S: b4s/perf_android.c
#define B4S_WAIT_SCOPE(...) B4sWaitScope b4s_wait_scope{__VA_ARGS__}
#else
#define B4S_WAIT_SCOPE(...) (void)0
#endif

namespace Vulkan {

#ifdef B4S_ANDROID
/// B4S: B4S_PRESENT=legacy brings back the PC's present path (FSR 1/RCAS/FXAA at the surface's
/// size); anything else (the default) is the fast one (PrepareFrame).
static bool FastPresent() {
    static const bool fast = [] {
        const char* env = std::getenv("B4S_PRESENT");
        const bool on = !env || std::strcmp(env, "legacy") != 0;
        std::printf("B4S: present path %s\n",
                    on ? "fast (game size, post process only; B4S_PRESENT=legacy for the PC's)"
                       : "legacy (FSR 1/RCAS/FXAA at the surface's size)");
        return on;
    }();
    return fast;
}
/// B4S: the last display buffer's size (fast present path; one presenter. Not a member: the
/// header is in the GNM and VideoOut libraries too).
static vk::Extent2D game_image_size{};

extern bool g_b4s_display_timing; // B4S: VK_GOOGLE_display_timing is enabled (vk_instance.cpp)

/// B4S, 2026-12-06 (docs/research/present-gsr2-pacing.md): B4S_UPSCALE, the fast path's last step, the game
/// frame into the swapchain image. Unset (or blit): the linear blit. gsr (gsr1, sgsr; gsr2 and sgsr2 too, see
/// below): Snapdragon GSR 1 with edge direction, a fragment pass into the swapchain image: upscale and sharpen
/// when the surface is larger than the frame, sharpen only at the same size (the launcher's "Sama dengan
/// game"). gsr-plain: without edge direction. Not on the legacy path (FSR 1 already scales there) or for HDR.
enum class Upscale { Blit, Gsr, GsrPlain };
static Upscale UpscaleMode() {
    static const Upscale mode = [] {
        const char* env = std::getenv("B4S_UPSCALE");
        const std::string value = env ? env : "";
        Upscale m = Upscale::Blit;
        if (value == "gsr" || value == "gsr1" || value == "sgsr" || value == "gsr2" || value == "sgsr2") {
            m = Upscale::Gsr;
        } else if (value == "gsr-plain" || value == "gsr1-plain") {
            m = Upscale::GsrPlain;
        } else if (!value.empty() && value != "blit" && value != "off" && value != "none" && value != "0") {
            std::printf("B4S: B4S_UPSCALE=%s unknown (gsr, gsr-plain, blit): the linear blit\n", value.c_str());
        }
        if (value == "gsr2" || value == "sgsr2") {
            std::printf("B4S: B4S_UPSCALE=%s: Snapdragon GSR 2 is a temporal upscaler (it needs the game's depth, "
                        "motion vectors and camera jitter, which a flipped display buffer does not carry): "
                        "Snapdragon GSR 1, the spatial one, is used\n",
                        value.c_str());
        }
        if (m != Upscale::Blit && !FastPresent()) {
            std::printf("B4S: B4S_UPSCALE=%s: only on the fast present path (B4S_PRESENT=legacy has FSR 1)\n",
                        value.c_str());
            m = Upscale::Blit;
        }
        if (m != Upscale::Blit && !HostPasses::GsrPass::BuiltIn()) {
            std::printf("B4S: B4S_UPSCALE=%s: Snapdragon GSR is not in this build (third_party/deps/"
                        "snapdragon-gsr was missing; tools/deps/fetch_deps.sh deps): the linear blit\n",
                        value.c_str());
            m = Upscale::Blit;
        }
        if (m != Upscale::Blit) {
            std::printf("B4S: present upscale: Snapdragon GSR 1%s (Qualcomm, BSD-3-Clause) into the swapchain "
                        "image: upscale and sharpen to a larger surface, sharpen only at the game's size\n",
                        m == Upscale::Gsr ? " with edge direction" : "");
        }
        std::fflush(stdout);
        return m;
    }();
    return mode;
}

/// B4S: the present thread's GSR pass (for the swapchain's format; reset with the presenter).
static std::unique_ptr<HostPasses::GsrPass> gsr_pass;
static bool gsr_failed = false;

/// B4S: the GSR pass for `format`, made on first use and again when the swapchain's format changes. False
/// (the blit) when it cannot be made; that is logged once.
static bool GsrReady(vk::Device device, vk::Format format) {
    if (gsr_failed) {
        return false;
    }
    if (gsr_pass && gsr_pass->Ready() && gsr_pass->Format() == format) {
        return true;
    }
    if (!gsr_pass) {
        gsr_pass = std::make_unique<HostPasses::GsrPass>();
    }
    if (!gsr_pass->Create(device, format,
                          UpscaleMode() == Upscale::GsrPlain ? HostPasses::GsrPass::Variant::Plain
                                                             : HostPasses::GsrPass::Variant::EdgeDirection)) {
        gsr_failed = true;
        std::printf("B4S: Snapdragon GSR pass could not be made for %s: the linear blit\n",
                    vk::to_string(format).c_str());
        std::fflush(stdout);
        return false;
    }
    return true;
}

/// B4S (BB_GPU_PROFILE): the display pass's GPU time, the GSR draw or the blit into the swapchain image. It
/// runs in the present submission, which the profiler (the draw scheduler's) does not see: timestamps of its
/// own, read when the slot comes round again (8 presents later), printed every 5 s next to the profile as
/// "GPU profile, display pass: ... presenter: GSR ..." (or "... presenter: linear blit ...").
class DisplayPassTimer {
public:
    explicit DisplayPassTimer(const Instance& instance) : device{instance.GetDevice()} {
        period_ns = instance.GetPhysicalDevice().getProperties().limits.timestampPeriod;
        auto [result, created] = device.createQueryPoolUnique(vk::QueryPoolCreateInfo{
            .queryType = vk::QueryType::eTimestamp,
            .queryCount = Slots * 2,
        });
        if (result == vk::Result::eSuccess) {
            pool = std::move(created);
        }
    }

    /// The slot timed for this present (~0u: none); its first timestamp is recorded.
    u32 Begin(vk::CommandBuffer cmdbuf) {
        if (!pool) {
            return ~0u;
        }
        const u32 slot = next;
        if (pending[slot] && !Collect(slot)) {
            return ~0u; // still in flight: this present goes untimed
        }
        next = (next + 1) % Slots;
        cmdbuf.resetQueryPool(*pool, slot * 2, 2);
        cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, *pool, slot * 2);
        return slot;
    }

    void End(vk::CommandBuffer cmdbuf, u32 slot, bool gsr, vk::Extent2D in, vk::Extent2D out) {
        if (slot == ~0u) {
            return;
        }
        cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, *pool, slot * 2 + 1);
        pending[slot] = true;
        kinds[slot] = gsr ? 1 : 0;
        sizes[gsr ? 1 : 0] = {in, out};
        Report();
    }

private:
    static constexpr u32 Slots = 8;

    bool Collect(u32 slot) {
        std::array<u64, 2> stamps{};
        const vk::Result result =
            device.getQueryPoolResults(*pool, slot * 2, 2, sizeof(stamps), stamps.data(), sizeof(u64),
                                       vk::QueryResultFlagBits::e64);
        if (result == vk::Result::eNotReady) {
            return false;
        }
        pending[slot] = false;
        if (result == vk::Result::eSuccess && stamps[1] >= stamps[0]) {
            total_ms[kinds[slot]] += double(stamps[1] - stamps[0]) * period_ns / 1e6;
            ++frames[kinds[slot]];
        }
        return true;
    }

    void Report() {
        const auto now = std::chrono::steady_clock::now();
        if (window.time_since_epoch().count() == 0) {
            window = now;
            return;
        }
        if (now - window < std::chrono::seconds(5)) {
            return;
        }
        window = now;
        for (int k = 1; k >= 0; --k) {
            if (!frames[k]) {
                continue;
            }
            const auto& [in, out] = sizes[k];
            std::printf("GPU profile, display pass: %.3f ms/frame over %llu frames: presenter: %s %ux%u -> %ux%u\n",
                        total_ms[k] / double(frames[k]), static_cast<unsigned long long>(frames[k]),
                        k == 0                                ? "linear blit"
                        : UpscaleMode() == Upscale::GsrPlain ? "GSR 1"
                                                              : "GSR 1 with edge direction",
                        in.width, in.height, out.width, out.height);
            total_ms[k] = 0;
            frames[k] = 0;
        }
        std::fflush(stdout);
    }

    vk::Device device;
    vk::UniqueQueryPool pool{};
    double period_ns = 1.0;
    u32 next = 0;
    std::array<bool, Slots> pending{};
    std::array<u8, Slots> kinds{};
    std::array<std::pair<vk::Extent2D, vk::Extent2D>, 2> sizes{};
    double total_ms[2]{};
    u64 frames[2]{};
    std::chrono::steady_clock::time_point window{};
};
static std::unique_ptr<DisplayPassTimer> display_timer;

/// B4S_PACE_VSYNC: the display's refresh period from VK_GOOGLE_display_timing twice a second, so a panel that
/// switches rate mid-session (121.58 -> 60.70 Hz in a tester's log) re-paces the cap within half a second
/// (b4s_pacing.h; the Choreographer's callback is usually first). A binder call to SurfaceFlinger: not per
/// frame. On the present thread, like the swapchain's own reads.
static void ReadDisplayRefresh(vk::Device device, vk::SwapchainKHR handle) {
    if (!B4sPacing::Enabled() || !g_b4s_display_timing || !handle) {
        return;
    }
    static int64_t last = 0;
    const int64_t now = B4sPacing::NowNs();
    if (last && now - last < 500'000'000) {
        return;
    }
    last = now;
    vk::RefreshCycleDurationGOOGLE refresh{};
    if (device.getRefreshCycleDurationGOOGLE(handle, &refresh) == vk::Result::eSuccess) {
        B4sPacing::NoteRefresh(refresh.refreshDuration, "VK_GOOGLE_display_timing");
    }
}
#endif

/// B4S, 2026-12-07: the overlay drawn into the game's frame before the blit instead of into the swapchain image after
/// it. Malis with PanVK went wrong when a pass loaded the swapchain image the blit had just written: rows of black
/// lines under the performance overlay (G57, faux123) and the device lost at each new scene (G615, JimVulkan r10).
/// The frame is our own image; the swapchain image then gets the blit alone, as without an overlay. On Arm's GPUs
/// by default; B4S_OVERLAY_IN_FRAME=1 or 0 forces it either way.
static bool OverlayInFrame(const Vulkan::Instance& instance) {
    static const bool in_frame = [&] {
        if (const char* env = std::getenv("B4S_OVERLAY_IN_FRAME"); env && env[0]) {
            return env[0] == '1';
        }
        return instance.GetVendorID() == 0x13B5; // Arm
    }();
    return in_frame;
}

bool CanBlitToSwapchain(const vk::PhysicalDevice physical_device, vk::Format format) {
    const vk::FormatProperties props{physical_device.getFormatProperties(format)};
    return static_cast<bool>(props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst);
}

[[nodiscard]] vk::ImageSubresourceLayers MakeImageSubresourceLayers() {
    return vk::ImageSubresourceLayers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlit(s32 frame_width, s32 frame_height, s32 dst_width,
                                          s32 dst_height, s32 offset_x, s32 offset_y) {
    return vk::ImageBlit{
        .srcSubresource = MakeImageSubresourceLayers(),
        .srcOffsets =
            std::array{
                vk::Offset3D{
                    .x = 0,
                    .y = 0,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = frame_width,
                    .y = frame_height,
                    .z = 1,
                },
            },
        .dstSubresource = MakeImageSubresourceLayers(),
        .dstOffsets =
            std::array{
                vk::Offset3D{
                    .x = offset_x,
                    .y = offset_y,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = offset_x + dst_width,
                    .y = offset_y + dst_height,
                    .z = 1,
                },
            },
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlitStretch(s32 frame_width, s32 frame_height,
                                                 s32 swapchain_width, s32 swapchain_height) {
    return MakeImageBlit(frame_width, frame_height, swapchain_width, swapchain_height, 0, 0);
}

static vk::Rect2D FitImage(s32 frame_width, s32 frame_height, s32 swapchain_width,
                           s32 swapchain_height) {
    float frame_aspect = static_cast<float>(frame_width) / frame_height;
    float swapchain_aspect = static_cast<float>(swapchain_width) / swapchain_height;

    u32 dst_width = swapchain_width;
    u32 dst_height = swapchain_height;

    if (frame_aspect > swapchain_aspect) {
        dst_height = static_cast<s32>(swapchain_width / frame_aspect);
    } else {
        dst_width = static_cast<s32>(swapchain_height * frame_aspect);
    }

    const s32 offset_x = (swapchain_width - dst_width) / 2;
    const s32 offset_y = (swapchain_height - dst_height) / 2;

    return vk::Rect2D{{offset_x, offset_y}, {dst_width, dst_height}};
}

[[nodiscard]] vk::ImageBlit MakeImageBlitFit(s32 frame_width, s32 frame_height, s32 swapchain_width,
                                             s32 swapchain_height) {
    const auto& dst_rect = FitImage(frame_width, frame_height, swapchain_width, swapchain_height);

    return MakeImageBlit(frame_width, frame_height, dst_rect.extent.width, dst_rect.extent.height,
                         dst_rect.offset.x, dst_rect.offset.y);
}

namespace {

float PqToNits(float encoded) {
    constexpr float m1 = 2610.0f / 16384.0f;
    constexpr float m2 = 2523.0f / 32.0f;
    constexpr float c1 = 3424.0f / 4096.0f;
    constexpr float c2 = 2413.0f / 128.0f;
    constexpr float c3 = 2392.0f / 128.0f;
    const float vp = std::pow(std::clamp(encoded, 0.0f, 1.0f), 1.0f / m2);
    return 10000.0f * std::pow(std::max(vp - c1, 0.0f) / std::max(c2 - c3 * vp, 1e-6f), 1.0f / m1);
}

u8 HdrToSrgb8(float nits) {
    const float x = std::max(nits, 0.0f) / 100.0f;
    const float linear = std::clamp(2.0f * x / (1.0f + x), 0.0f, 1.0f);
    const float srgb = linear <= 0.0031308f ? 12.92f * linear : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
    return u8(std::clamp(srgb, 0.0f, 1.0f) * 255.0f + 0.5f);
}

bool ScreenshotToRgba8(const u8* src, u32 width, u32 height, vk::Format format, bool hdr,
                       std::vector<u8>& rgba) {
    const size_t pixels = size_t(width) * height;
    rgba.resize(pixels * 4);
    switch (format) {
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eR8G8B8A8Srgb:
        for (size_t i = 0; i < pixels; ++i) {
            std::memcpy(&rgba[i * 4], &src[i * 4], 3);
            rgba[i * 4 + 3] = 255;
        }
        return true;
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eB8G8R8A8Srgb:
        for (size_t i = 0; i < pixels; ++i) {
            rgba[i * 4 + 0] = src[i * 4 + 2];
            rgba[i * 4 + 1] = src[i * 4 + 1];
            rgba[i * 4 + 2] = src[i * 4 + 0];
            rgba[i * 4 + 3] = 255;
        }
        return true;
    case vk::Format::eA2B10G10R10UnormPack32: {
        static const auto nits = [] {
            std::array<float, 1024> lut{};
            for (size_t i = 0; i < lut.size(); ++i) {
                lut[i] = PqToNits(float(i) / 1023.0f);
            }
            return lut;
        }();
        for (size_t i = 0; i < pixels; ++i) {
            u32 packed;
            std::memcpy(&packed, &src[i * 4], 4);
            const u32 r = packed & 0x3FF, g = (packed >> 10) & 0x3FF, b = (packed >> 20) & 0x3FF;
            if (hdr) {
                const float r2020 = nits[r], g2020 = nits[g], b2020 = nits[b];
                rgba[i * 4 + 0] = HdrToSrgb8(1.6605f * r2020 - 0.5876f * g2020 - 0.0728f * b2020);
                rgba[i * 4 + 1] = HdrToSrgb8(-0.1246f * r2020 + 1.1329f * g2020 - 0.0083f * b2020);
                rgba[i * 4 + 2] = HdrToSrgb8(-0.0182f * r2020 - 0.1006f * g2020 + 1.1187f * b2020);
            } else {
                rgba[i * 4 + 0] = u8((r * 255 + 511) / 1023);
                rgba[i * 4 + 1] = u8((g * 255 + 511) / 1023);
                rgba[i * 4 + 2] = u8((b * 255 + 511) / 1023);
            }
            rgba[i * 4 + 3] = 255;
        }
        return true;
    }
    default:
        return false;
    }
}

std::filesystem::path ScreenshotPath() {
    std::filesystem::path dir = "user/screenshots";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const auto now = std::chrono::system_clock::now();
    const std::time_t now_time = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now_time);
#else
    localtime_r(&now_time, &local);
#endif
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    char name[96];
    std::snprintf(name, sizeof(name), "basara4_%04d%02d%02d_%02d%02d%02d_%03d.png",
                  local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min,
                  local.tm_sec, int(ms));
    return dir / name;
}

void CaptureScreenshot(const Instance& instance, Scheduler& scheduler, vk::CommandBuffer cmdbuf,
                       const Frame& frame) {
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = VkDeviceSize(frame.width) * frame.height * 4,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    const VmaAllocationCreateInfo alloc_ci{
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation, &info) !=
        VK_SUCCESS) {
        LOG_ERROR(Render_Vulkan, "Screenshot: no memory for the readback");
        return;
    }
    cmdbuf.copyImageToBuffer(frame.image, vk::ImageLayout::eTransferSrcOptimal, buffer,
                             vk::BufferImageCopy{.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                                 .imageExtent = {frame.width, frame.height, 1}});
    const vk::MemoryBarrier to_host{
        .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
        .dstAccessMask = vk::AccessFlagBits::eHostRead,
    };
    cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eHost,
                           vk::DependencyFlags{}, to_host, {}, {});
    scheduler.DeferPriorityOperation([allocator = instance.GetAllocator(), buffer, allocation, info,
                                      width = frame.width, height = frame.height, format = frame.format,
                                      hdr = frame.is_hdr, path = ScreenshotPath()] {
        vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        std::vector<u8> rgba;
        const bool converted =
            ScreenshotToRgba8(static_cast<const u8*>(info.pMappedData), width, height, format, hdr, rgba);
        vmaDestroyBuffer(allocator, buffer, allocation);
        if (!converted) {
            LOG_ERROR(Render_Vulkan, "Screenshot: unsupported format {}", vk::to_string(format));
            BbOverlay::Notify("Screenshot", "Failed: unsupported format", "", 1);
            return;
        }
        size_t png_size = 0;
        void* png = tdefl_write_image_to_png_file_in_memory_ex(rgba.data(), int(width), int(height), 4,
                                                               &png_size, 6, MZ_FALSE);
        bool saved = false;
        if (png) {
#ifdef _WIN32
            FILE* f = _wfopen(path.wstring().c_str(), L"wb");
#else
            FILE* f = std::fopen(path.c_str(), "wb");
#endif
            if (f) {
                saved = std::fwrite(png, 1, png_size, f) == png_size;
                saved = std::fclose(f) == 0 && saved;
            }
            mz_free(png);
        }
        if (saved) {
            std::printf("Screenshot: %s (%ux%u)\n", path.string().c_str(), width, height);
            BbOverlay::Notify("Screenshot", "Saved to user/screenshots/", path.filename().string(), 0);
        } else {
            LOG_ERROR(Render_Vulkan, "Screenshot: cannot write {}", path.string());
        }
    });
}

} // namespace

Presenter::Presenter(Frontend::WindowSDL& window_, AmdGpu::Liverpool* liverpool_)
    : window{window_}, liverpool{liverpool_},
      instance{window, EmulatorSettings.GetGpuId(), EmulatorSettings.IsVkValidationEnabled(),
               EmulatorSettings.IsVkCrashDiagnosticEnabled()},
      draw_scheduler{instance, true}, present_scheduler{instance}, flip_scheduler{instance},
      swapchain{instance, window}, runtime{instance, draw_scheduler},
      rasterizer{std::make_unique<Rasterizer>(instance, draw_scheduler, runtime, liverpool)},
      texture_cache{rasterizer->GetTextureCache()}, framegen{instance, draw_scheduler} {
    const u32 num_images = swapchain.GetImageCount();
    const vk::Device device = instance.GetDevice();

    // Create presentation frames.
    present_frames.resize(num_images);
    for (u32 i = 0; i < num_images; i++) {
        Frame& frame = present_frames[i];
        frame.id = i;
        auto fence = Check<"create present done fence">(
            device.createFence({.flags = vk::FenceCreateFlagBits::eSignaled}));
        frame.present_done = fence;
        free_queue.push(&frame);
    }

    fsr_settings.enable = EmulatorSettings.IsFsrEnabled();
    fsr_settings.use_rcas = EmulatorSettings.IsRcasEnabled();
    fsr_settings.rcas_attenuation =
        static_cast<float>(EmulatorSettings.GetRcasAttenuation() / 1000.f);

    fsr_pass.Create(device, instance.GetAllocator(), num_images);
    aa_pass.Create(device, instance.GetAllocator(), num_images * 2);
    pp_pass.Create(device, swapchain.GetSurfaceFormat().format);
    try {
        fxaa_pass.Create(device, instance.GetAllocator(), swapchain.GetSurfaceFormat().format);
    } catch (const vk::SystemError& e) {
        LOG_CRITICAL(Render_Vulkan, "FXAA CREATE EXCEPTION: {}", e.what());
        fprintf(stderr, "\n[FXAA_CREATE_ERROR] %s\n", e.what());
        BbSettings::Get().anti_aliasing = 0;
    } catch (const std::exception& e) {
        LOG_CRITICAL(Render_Vulkan, "FXAA CREATE STD EXCEPTION: {}", e.what());
        fprintf(stderr, "\n[FXAA_CREATE_ERROR] %s\n", e.what());
        BbSettings::Get().anti_aliasing = 0;
    }
    BbOverlay::Init(instance, swapchain.GetSurfaceFormat().format, num_images);

    const char* env_async = std::getenv("BB_ASYNC_PIPELINES");
    const bool is_async = (env_async && *env_async) ? (env_async[0] != '0') : BbSettings::Get().async_pipelines.load();
    if (!is_async) {
        LOG_WARNING(Render_Vulkan, "[PERF] WARNING: async_pipelines is OFF. This WILL cause shader stutter.");
        std::fprintf(stderr, "\n[PERF] WARNING: async_pipelines is OFF. This WILL cause shader stutter.\n");
    } else {
        LOG_INFO(Render_Vulkan, "[PERF] async_pipelines is ON (worker thread shader compilation active).");
        std::fprintf(stderr, "[PERF] async_pipelines is ON (worker thread shader compilation active).\n");
    }
}

Presenter::~Presenter() {
    framegen.Reset(); // Engine: before the schedulers stop
    if (fg_hudless_view) {
        draw_scheduler.Finish();
        instance.GetDevice().destroyImageView(fg_hudless_view);
        fg_hudless_view = nullptr;
    }
    fg_hudless_image.Destroy();

    draw_scheduler.Finish();
    present_scheduler.Finish();
    flip_scheduler.Finish();
#ifdef B4S_ANDROID
    gsr_pass.reset();      // B4S: before the device goes
    display_timer.reset();
#endif
    Check(draw_scheduler.CommandBuffer().reset());
    Check(present_scheduler.CommandBuffer().reset());
    Check(flip_scheduler.CommandBuffer().reset());

    const vk::Device device = instance.GetDevice();
    for (auto& frame : present_frames) {
        vmaDestroyImage(instance.GetAllocator(), frame.image, frame.allocation);
        device.destroyImageView(frame.image_view);
        device.destroyFence(frame.present_done);
    }
}

bool Presenter::IsVideoOutSurface(const AmdGpu::ColorBuffer& color_buffer) const {
    return std::ranges::find(vo_buffers_addr, color_buffer.Address()) != vo_buffers_addr.cend();
}

void Presenter::RecreateFrame(Frame* frame, u32 width, u32 height) {
    const vk::Device device = instance.GetDevice();
    if (frame->image_view) {
        device.destroyImageView(frame->image_view);
    }
    if (frame->image) {
        vmaDestroyImage(instance.GetAllocator(), frame->image, frame->allocation);
    }

    const vk::Format format = swapchain.GetSurfaceFormat().format;
    const vk::ImageCreateInfo image_info = {
        .flags = vk::ImageCreateFlagBits::eMutableFormat,
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
                 vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled,
    };

    const VmaAllocationCreateInfo alloc_info = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        .requiredFlags = 0,
        .preferredFlags = 0,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
    };

    VkImage unsafe_image{};
    VkImageCreateInfo unsafe_image_info = static_cast<VkImageCreateInfo>(image_info);

    VkResult result = vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &alloc_info,
                                     &unsafe_image, &frame->allocation, nullptr);
    if (result != VK_SUCCESS) [[unlikely]] {
        LOG_CRITICAL(Render_Vulkan, "Failed allocating texture with error {}",
                     vk::to_string(vk::Result{result}));
        UNREACHABLE();
    }
    frame->image = vk::Image{unsafe_image};
    SetObjectName(device, frame->image, "Frame image #{}", frame->id);

    const vk::ImageViewCreateInfo view_info = {
        .image = frame->image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };
    auto view = Check<"create frame image view">(device.createImageView(view_info));
    frame->image_view = view;
    frame->width = width;
    frame->height = height;

    frame->is_hdr = swapchain.GetHDR();
    frame->format = format;
}

Frame* Presenter::PrepareLastFrame() {
    if (last_submit_frame == nullptr) {
        return nullptr;
    }

    Frame* frame = last_submit_frame;

    while (true) {
        vk::Result result = instance.GetDevice().waitForFences(frame->present_done, false,
                                                               std::numeric_limits<u64>::max());
        if (result == vk::Result::eSuccess) {
            break;
        }
        if (result == vk::Result::eTimeout) {
            continue;
        }
        if (result == vk::Result::eErrorDeviceLost) {
            Breadcrumbs::ReportDeviceLost("waiting for a frame");
        }
        ASSERT_MSG(result != vk::Result::eErrorDeviceLost,
                   "Device lost during waiting for a frame");
    }

    auto& scheduler = flip_scheduler;
    scheduler.EndRendering();
    const auto cmdbuf = scheduler.CommandBuffer();

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier =
        vk::ImageMemoryBarrier2{.srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
                                .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
                                .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                                .newLayout = vk::ImageLayout::eGeneral,
                                .image = frame->image,
                                .subresourceRange{frame_subresources}};

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

static vk::Format GetFrameViewFormat(const Libraries::VideoOut::PixelFormat format) {
    switch (format) {
    case Libraries::VideoOut::PixelFormat::A8B8G8R8Srgb:
        return vk::Format::eR8G8B8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A8R8G8B8Srgb:
        return vk::Format::eB8G8R8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A2R10G10B10:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Bt2020Pq:
        return vk::Format::eA2R10G10B10UnormPack32;
    default:
        break;
    }
    UNREACHABLE_MSG("Unknown format={}", static_cast<u32>(format));
    return {};
}

Frame* Presenter::PrepareFrame(const Libraries::VideoOut::BufferAttributeGroup& attribute,
                               VAddr cpu_address) {
    BbTimeline::Note(BbTimeline::PipeTask, 4, draw_scheduler.CurrentTick());
    // engine: scaled upscaler presets: the output-size display buffer drawn by the port.
    TemporalUpscaler::Display display{};
    const bool upscaled = rasterizer->GetUpscaler().DisplayOverride(cpu_address, display);
    VideoCore::ImageId image_id{};
    if (!upscaled) {
        auto desc = VideoCore::TextureCache::ImageDesc{attribute, cpu_address};
        image_id = texture_cache.FindImage(desc);
        texture_cache.UpdateImage(image_id);
    }

    Frame* frame = GetRenderFrame();

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    // engine: recorded like draws, on the recording threads. CommandBuffer() would first wait
    // for them to record everything handed over before (~90 us a frame of the draw recording
    // thread) and then submit from this thread.
    draw_scheduler.EndRendering();
    // B4S: the presenter's own GPU work gets BB_GPU_PROFILE labels instead of adding to the
    // game's last pass: the display image's transitions here, its passes below (reserved here,
    // written where they are recorded).
    auto* const profiler = GpuProfiler::Get();
    const bool profiled = profiler && profiler->Records(&draw_scheduler);
    if (profiled) {
        profiler->Mark(0xB45F'0001ull, [] { return std::string{"presenter: display image"}; });
    }

    VideoCore::ImageViewInfo view_info{};
    view_info.format = GetFrameViewFormat(attribute.attrib.pixel_format);
    // Exclude alpha from output frame to avoid blending with UI.
    view_info.mapping.a = vk::ComponentSwizzle::eOne;

    vk::ImageView image_view{};
    vk::Extent2D image_size{};
    if (upscaled) {
        const auto device = instance.GetDevice();
        image_view = Check(device.createImageView({
            .image = display.image,
            .viewType = vk::ImageViewType::e2D,
            .format = view_info.format,
            .components = {vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eIdentity,
                           vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eOne},
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        draw_scheduler.DeferOperation([device, image_view] { device.destroyImageView(image_view); });
        image_size = vk::Extent2D{display.width, display.height};
        draw_scheduler.Record([image = display.image](vk::CommandBuffer cmdbuf) {
            const vk::ImageMemoryBarrier2 to_read{
                .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
                .oldLayout = vk::ImageLayout::eGeneral,
                .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                .image = image,
                .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
            };
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_read});
        });
    } else {
        auto& image = texture_cache.GetImage(image_id);
        auto& view = image.FindView(view_info);
        VideoCore::Image* present_image = &image;
        if (view.IsValid()) {
            image_view = *view.image_view;
            image_size = vk::Extent2D{image.info.size.width, image.info.size.height};
        } else {
            // The display buffer was an unparseable image (or its view format was not
            // supported). Present the valid 1x1 fallback instead of a null image view.
            LOG_ERROR(Render_Vulkan,
                      "Present: image {:#x}:{:#x} produced an invalid view; using fallback",
                      image.info.guest_address, image.info.guest_size);
            auto& fallback_view = texture_cache.GetFallbackView();
            if (!fallback_view.IsValid()) {
                LOG_ERROR(Render_Vulkan, "Present: no valid fallback view");
                return nullptr;
            }
            present_image = &texture_cache.GetFallbackImage();
            image_view = *fallback_view.image_view;
            image_size = vk::Extent2D{1, 1};
        }
        // engine: BB_PRESENT_DUMP_TRIGGER for the game's own display buffer too.
        if (auto& upscaler = rasterizer->GetUpscaler(); upscaler.PresentDumpDue()) {
            runtime.Transit(present_image, vk::ImageLayout::eGeneral,
                            vk::PipelineStageFlagBits2::eTransfer,
                            vk::AccessFlagBits2::eTransferRead);
            runtime.FlushBarriers();
            upscaler.DumpPresented(present_image->GetImage(), image_size.width, image_size.height,
                                   view_info.format);
        }
        runtime.Transit(present_image, vk::ImageLayout::eShaderReadOnlyOptimal,
                        vk::PipelineStageFlagBits2::eFragmentShader,
                        vk::AccessFlagBits2::eShaderRead);
        runtime.FlushBarriers();
    }
    expected_ratio = static_cast<float>(image_size.width) / static_cast<float>(image_size.height);

    // Vulkan has no sRGB variant of the 10-bit format, so an A2R10G10B10Srgb buffer reaches
    // the post process pass still sRGB encoded and has to be decoded there instead.
    pp_settings.srgb_input =
        attribute.attrib.pixel_format == Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb;

    // Live AMD FSR 1.0 (EASU + RCAS) settings from BbSettings (basara.ini / launcher)
    const auto& bb_settings = BbSettings::Get();
    const int mode = bb_settings.fsr_mode.load(std::memory_order_relaxed);
    if (mode == BbSettings::FsrModeFsr1) {
        fsr_settings.enable = true;
        fsr_settings.use_rcas = bb_settings.rcas.load(std::memory_order_relaxed);
    } else if (mode == BbSettings::FsrModeRcasOnly) {
        fsr_settings.enable = false;
        fsr_settings.use_rcas = true;
    } else if (mode == BbSettings::FsrModeNative) {
        fsr_settings.enable = false;
        fsr_settings.use_rcas = false;
    } else {
        fsr_settings.enable = bb_settings.fsr1.load(std::memory_order_relaxed);
        fsr_settings.use_rcas = bb_settings.rcas.load(std::memory_order_relaxed);
    }
    const int rcas_str = std::clamp(bb_settings.rcas_strength.load(std::memory_order_relaxed), 0, 100);
    fsr_settings.rcas_attenuation = 2.0f * (1.0f - static_cast<float>(rcas_str) / 100.0f);
#ifdef B4S_ANDROID
    // B4S: the fast present path (B4S_PRESENT=fast, the default; legacy: the PC's). The presenter
    // took ~4.3 ms of an Adreno 710 frame with FSR 1 (EASU + RCAS) and FXAA at the surface's size.
    // Here the frame stays at the game's size (SetExpectedGameSize) with only the post process
    // pass (gamma), and the blit to the swapchain scales it; with the app's "game resolution"
    // display setting the surface has the game's size, so the blit is 1:1 and the compositor
    // scales it to the screen for free.
    const bool fast = FastPresent();
    if (fast) {
        fsr_settings.enable = false;
        fsr_settings.use_rcas = false;
    }
    game_image_size = image_size;
#else
    constexpr bool fast = false;
#endif

    // Final polish (SpartanPort): Compute FXAA / SMAA 1x when FSR 1.0 / RCAS is off (Native mode).
    const bool fsr_active = fsr_settings.enable || fsr_settings.use_rcas;
    const int raw_aa = bb_settings.anti_aliasing.load(std::memory_order_relaxed);
    const int aa_mode = fsr_active || fast             ? HostPasses::AaPass::ModeOff
                        : raw_aa == BbSettings::AaFxaa ? HostPasses::AaPass::ModeFxaa
                        : raw_aa == BbSettings::AaSmaa ? HostPasses::AaPass::ModeSmaa
                                                       : HostPasses::AaPass::ModeOff;
    const bool aa_linear = !pp_settings.srgb_input && !frame->is_hdr;

    // Numbered here, in command order; marked where the commands are recorded.
    const u32 stream = draw_scheduler.CrumbStream();
    const bool crumbs = Breadcrumbs::Enabled();
    const u32 fsr_crumb = crumbs ? Breadcrumbs::Note(stream, {.name = "presenter FSR"}) : 0;
    const u32 pp_crumb = crumbs ? Breadcrumbs::Note(stream, {.name = "presenter post process"}) : 0;
    // B4S: the passes' BB_GPU_PROFILE segments, in the order they are recorded below.
    std::array<u32, 3> marks{~0u, ~0u, ~0u};
    if (profiled) {
        marks[0] = profiler->Reserve(0xB45F'0002ull, [] { return std::string{"presenter: FSR 1/RCAS"}; });
        marks[1] = profiler->Reserve(0xB45F'0003ull, [] { return std::string{"presenter: FXAA/SMAA"}; });
        marks[2] = profiler->Reserve(0xB45F'0004ull, [] { return std::string{"presenter: post process"}; });
    }
    draw_scheduler.Record([this, frame, image_view, image_size, frame_subresources, stream,
                           fsr_crumb, pp_crumb, fsr = fsr_settings, pp = pp_settings, aa_mode,
                           aa_linear, marks, profiler](vk::CommandBuffer cmdbuf) {
        // Frames of different submissions may be recorded on two threads at once.
        std::scoped_lock lock{passes_mutex};
        const auto pre_barrier = vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .image = frame->image,
            .subresourceRange{frame_subresources},
        };
        cmdbuf.pipelineBarrier2(vk::DependencyInfo{
            .imageMemoryBarrierCount = 1,
            .pImageMemoryBarriers = &pre_barrier,
        });
        if (profiler) {
            profiler->Write(cmdbuf, marks[0]);
        }
        if (fsr_crumb) {
            Breadcrumbs::Mark(cmdbuf, stream, fsr_crumb, false);
        }
        vk::ImageView input = fsr_pass.Render(cmdbuf, image_view, image_size,
                                              {frame->width, frame->height}, fsr,
                                              frame->is_hdr);
        if (fsr_crumb) {
            Breadcrumbs::Mark(cmdbuf, stream, fsr_crumb, true);
        }
        if (profiler) {
            profiler->Write(cmdbuf, marks[1]);
        }
        if (aa_mode != HostPasses::AaPass::ModeOff) {
            input = aa_pass.Render(cmdbuf, input, image_size, aa_mode, aa_linear);
            static int logged_aa = -1;
            const bool active = !aa_pass.Failed(aa_mode);
            const int reported = active ? aa_mode : 0;
            if (reported != logged_aa) {
                logged_aa = reported;
                std::printf("Anti-aliasing: %s%s (%ux%u)\n",
                            aa_mode == HostPasses::AaPass::ModeSmaa ? "SMAA 1x" : "FXAA",
                            active ? " active" : " failed (off)", image_size.width,
                            image_size.height);
                std::fflush(stdout);
            }
        }
        if (profiler) {
            profiler->Write(cmdbuf, marks[2]);
        }
        if (pp_crumb) {
            Breadcrumbs::Mark(cmdbuf, stream, pp_crumb, false);
        }
        pp_pass.Render(cmdbuf, input, image_size, *frame, pp);

        if (pp_crumb) {
            Breadcrumbs::Mark(cmdbuf, stream, pp_crumb, true);
        }
    });

    // Engine: frame generation on the finished frame (HUD included), recorded right after
    // the post-processing pass on the same command stream. No-op while the setting is off.
    vk::Image hudless{};
    if (framegen.Enabled() && !upscaled) {
        hudless = PrepareHudless(frame, cpu_address, image_size, view_info.format);
    }
    GenerateFrame(frame, hudless);

    // Flush frame creation commands.
    BbStats::frame_number.fetch_add(1, std::memory_order_relaxed); // engine: game frames shown
    frame->ready_semaphore = draw_scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = draw_scheduler.CurrentTick();
    SubmitInfo info{};
    draw_scheduler.Flush(info);
    BbTimeline::Note(BbTimeline::PipeTask, 5, frame->ready_tick);
#ifdef B4S_ANDROID
    B4sPacing::SetWatchDevice(static_cast<VkDevice>(instance.GetDevice())); // B4S, 2026-12-11 (b): the JIT's GPU watch
#endif

    // engine: the GPU command thread runs at most BB_FRAMES_AHEAD (default 1) guest frames
    // ahead of the GPU: it waits here for the frame that many flips back. When the GPU is the
    // bottleneck it finishes frames at an even rate; without this bound the command thread ran
    // ahead and then blocked wherever a resource ran out, so flips (and the guest's frame
    // timing) came in bursts: 12.5/25 ms alternation at 80 FPS. 0 turns it off.
    static const u32 frames_ahead = [] {
        const char* env = std::getenv("BB_FRAMES_AHEAD");
#ifdef B4S_ANDROID
        // B4S: two on the phone: CPU and GPU overlap better (battle on the Poco X6 at the game's
        // 540p: ~15 -> ~19 FPS, GPU busy 55 -> 74 %); three gained nothing more. B4S_LOW_LATENCY=1: one
        // (a frame less between the game and the display; b4s_pacing.h).
        const u32 default_ahead = B4sPacing::DefaultFramesAhead();
#else
        constexpr u32 default_ahead = 1;
#endif
        return env ? u32(std::max(0, std::atoi(env))) : default_ahead;
    }();
    if (frames_ahead) {
        recent_frame_ticks.push_back(frame->ready_tick);
        while (recent_frame_ticks.size() > frames_ahead) {
            const u64 tick = recent_frame_ticks.front();
            recent_frame_ticks.pop_front();
            if (recent_frame_ticks.size() == frames_ahead) {
                BbStats::WaitTimer timer{BbStats::present_wait_ns};
                draw_scheduler.Wait(tick);
            }
        }
    }
    return frame;
}

Frame* Presenter::PrepareBlankFrame(bool present_thread) {
    // Request a free presentation frame.
    Frame* frame = GetRenderFrame();
    frame->fg_ready = false;

    auto& scheduler = present_thread ? present_scheduler : draw_scheduler;
    scheduler.EndRendering();

    const auto cmdbuf = scheduler.CommandBuffer();

    constexpr vk::ImageSubresourceRange simple_subresource = {
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = 1,
    };
    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const auto post_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const vk::RenderingAttachmentInfo attachment = {
        .imageView = frame->image_view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    const vk::RenderingInfo rendering_info = {
        .renderArea =
            {
                .extent = {frame->width, frame->height},
            },
        .layerCount = 1,
        .colorAttachmentCount = 1u,
        .pColorAttachments = &attachment,
    };

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    cmdbuf.beginRendering(rendering_info);
    cmdbuf.endRendering();

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &post_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

void Presenter::Present(Frame* frame, bool is_reusing_frame, bool is_game_frame) {
    // Free the frame for reuse
    const auto free_frame = [&] {
        if (!is_reusing_frame) {
            last_submit_frame = frame;
            std::scoped_lock fl{free_mutex};
            free_queue.push(frame);
            free_cv.notify_one();
        }
    };

    // SacredFire (from OCTR): a frame not presented (minimised window, swapchain not presentable)
    // still completes its flip only once the GPU has drawn it, as a present would. Completed at
    // once, it let the game run ahead of the GPU and reuse command/constant memory still in use
    // (late fences, garbage buffers: device lost a few minutes after minimising).
    // Never called under submit_mutex: the draw thread needs it to submit the frame.
    const auto skip_frame = [&] {
        if (frame->ready_semaphore == draw_scheduler.GetWorkSemaphore()->Handle()) {
            draw_scheduler.WaitSubmitted(frame->ready_tick);
            draw_scheduler.GetWorkSemaphore()->Wait(frame->ready_tick);
        }
        free_frame();
    };

#ifdef B4S_ANDROID
    // B4S, 2026-12-07: GameActivity's in-game menu is open: the flip waits here until it closes (the frame is shown
    // after it), as in the background, so the game behind the menu stands still (window.cpp WaitWhileMenuPaused).
    Frontend::WindowSDL::WaitWhileMenuPaused();
#endif
    // engine: nothing to present to while the window is minimised (a 0x0 surface, issue #31).
    if (window.GetWidth() == 0 || window.GetHeight() == 0) {
        skip_frame();
#ifdef B4S_ANDROID
        // B4S: the app is in the background (no surface): hold the flip here until it is back,
        // so the game pauses instead of running unseen (B4S_BACKGROUND_PAUSE=0 lets it run).
        Frontend::WindowSDL::WaitWhileBackground();
#endif
        return;
    }
    // Recreate the swapchain if the window was resized (or was minimised at the last try).
    // Engine: Recreate waits for the device to go idle, which needs every queue to itself:
    // the recording threads submit concurrently (submit_mutex). Unlocked, switching to
    // fullscreen in game corrupted the heap on NVIDIA (0xc0000374).
    if (window.GetWidth() != swapchain.GetWidth() || window.GetHeight() != swapchain.GetHeight() ||
        !swapchain.IsPresentable()) {
        bool presentable;
        {
            std::scoped_lock submit_lock{Scheduler::submit_mutex};
            swapchain.Recreate(window.GetWidth(), window.GetHeight());
            presentable = swapchain.IsPresentable();
        }
        if (!presentable) {
            skip_frame();
            return;
        }
    }

    // Engine: frame generation. The generated frame lies halfway between the previous game
    // frame and this one: it goes out first, this frame half a game frame later. FIFO paces
    // the two presents by itself (one per refresh); Mailbox and Immediate need the wait.
    if (is_game_frame && !is_reusing_frame && framegen.Enabled()) {
        ++fg_flips;
        if (!frame->fg_ready) {
            // A history reset (first frame, a load, a size change): the frame goes out alone.
        } else if (!BbOverlay::MenuOpen() && PresentGenerated(frame)) {
            ++fg_presented;
            if (swapchain.GetPresentMode() != vk::PresentModeKHR::eFifo &&
                swapchain.GetPresentMode() != vk::PresentModeKHR::eFifoRelaxed) {
                const auto half = std::chrono::duration<float, std::milli>(
                    std::clamp(frame->fg_interval_ms * 0.5f, 0.0f, 25.0f));
                std::this_thread::sleep_until(
                    std::chrono::steady_clock::now() +
                    std::chrono::duration_cast<std::chrono::steady_clock::duration>(half));
            }
        } else {
            ++fg_skipped;
        }
        const auto now = std::chrono::steady_clock::now();
        if (fg_stats_since.time_since_epoch().count() == 0) {
            fg_stats_since = now;
        } else if (now - fg_stats_since >= std::chrono::seconds(10)) {
            const auto& stats = framegen.GetStats();
            const float seconds = std::chrono::duration<float>(now - fg_stats_since).count();
            std::printf("FrameGen: %.1f game FPS -> %.1f shown; totals: %llu generated, %llu "
                        "not shown, %llu history resets, %llu with game motion, %llu HUD-less (%s)\n",
                        float(fg_flips) / seconds, float(fg_flips + fg_presented) / seconds,
                        static_cast<unsigned long long>(stats.generated),
                        static_cast<unsigned long long>(fg_skipped),
                        static_cast<unsigned long long>(stats.resets),
                        static_cast<unsigned long long>(stats.game_vectors),
                        static_cast<unsigned long long>(stats.hudless),
                        vk::to_string(swapchain.GetPresentMode()).c_str());
            std::fflush(stdout);
            fg_stats_since = now;
            fg_flips = fg_presented = 0;
        }
        // The generated present may have recreated the swapchain (resize, lost surface).
        if (window.GetWidth() == 0 || window.GetHeight() == 0 || !swapchain.IsPresentable()) {
            frame->fg_ready = false;
            skip_frame();
            return;
        }
    }
    frame->fg_ready = false;

    // B4S (BB_FRAME_STATS): vkAcquireNextImageKHR's time ("Present:" line).
    const auto acquire_start = std::chrono::steady_clock::now();
#ifdef B4S_ANDROID
    B4sWaitState acquire_wait; // B4S, 2026-12-08: the stall snapshot
    b4s_wait_begin("present: vkAcquireNextImageKHR (no timeout)", 0, 0, &acquire_wait);
#endif
    const bool acquired_image = swapchain.AcquireNextImage();
#ifdef B4S_ANDROID
    b4s_wait_end(&acquire_wait);
#endif
#ifdef B4S_ANDROID
    if (B4sPacing::LatencyStats()) { // B4S PRESENT: the "Latency:" line's acquire (a full swapchain waits here)
        B4sPacing::NoteAcquire((std::chrono::steady_clock::now() - acquire_start).count());
    }
#endif
    if (BbStats::enabled) {
        auto& s = Scheduler::submit_stats;
        const u64 ns = u64((std::chrono::steady_clock::now() - acquire_start).count());
        s.acquire_ns.fetch_add(ns, std::memory_order_relaxed);
        u64 max = s.max_acquire_ns.load(std::memory_order_relaxed);
        while (ns > max &&
               !s.max_acquire_ns.compare_exchange_weak(max, ns, std::memory_order_relaxed)) {
        }
    }
    if (!acquired_image) {
        bool acquired = false;
        {
            std::scoped_lock submit_lock{Scheduler::submit_mutex};
            swapchain.Recreate(window.GetWidth(), window.GetHeight());
            acquired = swapchain.AcquireNextImage();
        }
        if (!acquired) {
            // User resizes the window too fast and GPU can't keep up. Skip this frame after waiting.
            LOG_WARNING(Render_Vulkan, "Skipping frame!");
            skip_frame();
            return;
        }
    }

    // Reset fence for queue submission. Do it here instead of GetRenderFrame() because we may
    // skip frame because of slow swapchain recreation. If a frame skip occurs, we skip signal
    // the frame's present fence and future GetRenderFrame() call will hang waiting for this frame.
    const auto reset_result = instance.GetDevice().resetFences(frame->present_done);
    ASSERT_MSG(reset_result == vk::Result::eSuccess,
               "Unexpected error resetting present done fence: {}", vk::to_string(reset_result));

    // engine: the game frame is blitted (letterboxed) straight into the swapchain image.
    const vk::Image swapchain_image = swapchain.Image();
    auto& scheduler = present_scheduler;
    const auto cmdbuf = scheduler.CommandBuffer();
    DumpFinalFrameIfDue(instance, scheduler, cmdbuf, frame->image, frame->width, frame->height,
                        swapchain.GetSurfaceFormat().format);

    if (EmulatorSettings.IsVkHostMarkersEnabled()) {
        cmdbuf.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
            .pLabelName = "Present",
        });
    }

    {
        const vk::Extent2D extent = swapchain.GetExtent();
        SetExpectedGameSize(s32(extent.width), s32(extent.height));
        const vk::ImageSubresourceRange color_range{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = VK_REMAINING_ARRAY_LAYERS,
        };
        // B4S: the black bars only when the frame leaves some (the app's "game resolution"
        // surface has the frame's shape: the blit covers it all).
        const vk::Rect2D fit = FitImage(s32(frame->width), s32(frame->height), s32(extent.width),
                                        s32(extent.height));
        const bool bars = fit.offset.x != 0 || fit.offset.y != 0 || fit.extent.width != extent.width ||
                          fit.extent.height != extent.height;
        // engine: the settings menu / FPS counter over the frame, at display resolution.
        const bool overlay = BbOverlay::Visible();
#ifdef B4S_ANDROID
        // B4S_UPSCALE=gsr (docs/research/present-gsr2-pacing.md): Snapdragon GSR 1 draws the frame into the
        // swapchain image instead of the blit, when the frame is not larger than its place there (no
        // downscale) and not HDR. BB_GPU_PROFILE times this pass, GSR or blit ("GPU profile, display pass").
        const bool gsr = UpscaleMode() != Upscale::Blit && !frame->is_hdr &&
                         fit.extent.width >= frame->width && fit.extent.height >= frame->height &&
                         GsrReady(instance.GetDevice(), swapchain.GetSurfaceFormat().format);
        if (GpuProfiler::Get() && !display_timer) {
            display_timer = std::make_unique<DisplayPassTimer>(instance);
        }
        u32 timer_slot = ~0u;
#else
        constexpr bool gsr = false;
#endif
        // B4S: on Mali the overlay goes into the frame before the blit (OverlayInFrame).
        const bool overlay_in_frame = overlay && !gsr && OverlayInFrame(instance);
        if (gsr) {
#ifdef B4S_ANDROID
            const std::array gsr_pre{
                vk::ImageMemoryBarrier{
                    .srcAccessMask = vk::AccessFlagBits::eNone,
                    .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                    .oldLayout = vk::ImageLayout::eUndefined,
                    .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = swapchain_image,
                    .subresourceRange = color_range,
                },
                vk::ImageMemoryBarrier{
                    .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                    .dstAccessMask = vk::AccessFlagBits::eShaderRead,
                    .oldLayout = vk::ImageLayout::eGeneral,
                    .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = frame->image,
                    .subresourceRange = color_range,
                },
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                                   vk::PipelineStageFlagBits::eColorAttachmentOutput |
                                       vk::PipelineStageFlagBits::eFragmentShader,
                                   vk::DependencyFlagBits::eByRegion, {}, {}, gsr_pre);
            if (display_timer) {
                timer_slot = display_timer->Begin(cmdbuf);
            }
            gsr_pass->Render(cmdbuf, frame->image_view, vk::ImageLayout::eShaderReadOnlyOptimal,
                             {frame->width, frame->height}, swapchain.ImageView(), extent, fit, bars);
            if (display_timer) {
                display_timer->End(cmdbuf, timer_slot, true, {frame->width, frame->height}, fit.extent);
            }
            // The game-only screenshot reads the frame image (game size, before GSR) as a transfer source.
            vk::ImageLayout frame_layout = vk::ImageLayout::eShaderReadOnlyOptimal;
            vk::AccessFlags frame_access = vk::AccessFlagBits::eShaderRead;
            if (VideoCore::ConsumeGameOnlyScreenshotRequests() != 0) {
                const vk::ImageMemoryBarrier to_copy{
                    .srcAccessMask = vk::AccessFlagBits::eShaderRead,
                    .dstAccessMask = vk::AccessFlagBits::eTransferRead,
                    .oldLayout = frame_layout,
                    .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = frame->image,
                    .subresourceRange = color_range,
                };
                cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eFragmentShader,
                                       vk::PipelineStageFlagBits::eTransfer,
                                       vk::DependencyFlagBits::eByRegion, {}, {}, to_copy);
                CaptureScreenshot(instance, scheduler, cmdbuf, *frame);
                frame_layout = vk::ImageLayout::eTransferSrcOptimal;
                frame_access = vk::AccessFlagBits::eTransferRead;
            }
            const std::array gsr_post{
                vk::ImageMemoryBarrier{
                    .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                    .dstAccessMask = overlay ? vk::AccessFlagBits::eColorAttachmentRead |
                                                   vk::AccessFlagBits::eColorAttachmentWrite
                                             : vk::AccessFlagBits::eNone,
                    .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
                    .newLayout = overlay ? vk::ImageLayout::eColorAttachmentOptimal
                                         : vk::ImageLayout::ePresentSrcKHR,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = swapchain_image,
                    .subresourceRange = color_range,
                },
                vk::ImageMemoryBarrier{
                    .srcAccessMask = frame_access,
                    .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                    .oldLayout = frame_layout,
                    .newLayout = vk::ImageLayout::eGeneral,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = frame->image,
                    .subresourceRange = color_range,
                },
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput |
                                       vk::PipelineStageFlagBits::eFragmentShader |
                                       vk::PipelineStageFlagBits::eTransfer,
                                   vk::PipelineStageFlagBits::eAllCommands,
                                   vk::DependencyFlagBits::eByRegion, {}, {}, gsr_post);
#endif
        } else {
            if (overlay_in_frame) {
                // B4S (OverlayInFrame): the overlay into the frame, at the frame's size; the blit scales it with
                // the picture. A game-only screenshot taken below then has the overlay in it.
                const vk::ImageMemoryBarrier to_attachment{
                    .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite | vk::AccessFlagBits::eShaderWrite |
                                     vk::AccessFlagBits::eTransferWrite,
                    .dstAccessMask =
                        vk::AccessFlagBits::eColorAttachmentRead | vk::AccessFlagBits::eColorAttachmentWrite,
                    .oldLayout = vk::ImageLayout::eGeneral,
                    .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = frame->image,
                    .subresourceRange = color_range,
                };
                cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                                       vk::PipelineStageFlagBits::eColorAttachmentOutput, {}, {}, {},
                                       to_attachment);
                BbOverlay::Render(cmdbuf, frame->image_view, {frame->width, frame->height});
            }
            const std::array pre_barriers{
                vk::ImageMemoryBarrier{
                    .srcAccessMask = vk::AccessFlagBits::eNone,
                    .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
                    .oldLayout = vk::ImageLayout::eUndefined,
                    .newLayout = vk::ImageLayout::eTransferDstOptimal,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = swapchain_image,
                    .subresourceRange = color_range,
                },
                vk::ImageMemoryBarrier{
                    .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                    .dstAccessMask = vk::AccessFlagBits::eTransferRead,
                    .oldLayout = overlay_in_frame ? vk::ImageLayout::eColorAttachmentOptimal
                                                  : vk::ImageLayout::eGeneral,
                    .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = frame->image,
                    .subresourceRange = color_range,
                },
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                                   vk::PipelineStageFlagBits::eTransfer,
                                   vk::DependencyFlagBits::eByRegion, {}, {}, pre_barriers);
#ifdef B4S_ANDROID
            if (display_timer) {
                timer_slot = display_timer->Begin(cmdbuf);
            }
#endif
            if (bars) {
                const vk::ClearColorValue black{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}};
                cmdbuf.clearColorImage(swapchain_image, vk::ImageLayout::eTransferDstOptimal, black,
                                       color_range);
                const vk::MemoryBarrier clear_done{
                    .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                    .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
                };
                cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                                       vk::PipelineStageFlagBits::eTransfer,
                                       vk::DependencyFlagBits::eByRegion, clear_done, {}, {});
            }
            cmdbuf.blitImage(frame->image, vk::ImageLayout::eTransferSrcOptimal, swapchain_image,
                             vk::ImageLayout::eTransferDstOptimal,
                             MakeImageBlitFit(frame->width, frame->height, extent.width, extent.height),
                             vk::Filter::eLinear);
#ifdef B4S_ANDROID
            if (display_timer) {
                display_timer->End(cmdbuf, timer_slot, false, {frame->width, frame->height}, fit.extent);
            }
#endif
            if (VideoCore::ConsumeGameOnlyScreenshotRequests() != 0) {
                CaptureScreenshot(instance, scheduler, cmdbuf, *frame);
            }
            const bool overlay_sc = overlay && !overlay_in_frame; // B4S: the overlay over the swapchain image
            const std::array post_barriers{
                vk::ImageMemoryBarrier{
                    .srcAccessMask = overlay_sc ? vk::AccessFlagBits::eTransferWrite |
                                                   vk::AccessFlagBits::eColorAttachmentWrite |
                                                   vk::AccessFlagBits::eShaderWrite
                                             : vk::AccessFlagBits::eTransferWrite,
                    .dstAccessMask = overlay_sc ? vk::AccessFlagBits::eColorAttachmentRead |
                                                   vk::AccessFlagBits::eColorAttachmentWrite
                                             : vk::AccessFlagBits::eNone,
                    .oldLayout = vk::ImageLayout::eTransferDstOptimal,
                    .newLayout = overlay_sc ? vk::ImageLayout::eColorAttachmentOptimal
                                         : vk::ImageLayout::ePresentSrcKHR,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = swapchain_image,
                    .subresourceRange = color_range,
                },
                vk::ImageMemoryBarrier{
                    .srcAccessMask = vk::AccessFlagBits::eTransferRead,
                    .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                    .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
                    .newLayout = vk::ImageLayout::eGeneral,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = frame->image,
                    .subresourceRange = color_range,
                },
            };
            // B4S, 2026-12-07: with the overlay drawn over the blit, a full dependency (every stage, not by region).
            // Mesa's blit runs as its own draw; Malis draw the overlay into the frame instead (OverlayInFrame).
            cmdbuf.pipelineBarrier(overlay_sc ? vk::PipelineStageFlagBits::eAllCommands
                                           : vk::PipelineStageFlagBits::eTransfer,
                                   vk::PipelineStageFlagBits::eAllCommands,
                                   overlay_sc ? vk::DependencyFlags{} : vk::DependencyFlagBits::eByRegion, {}, {},
                                   post_barriers);
        }
        if (overlay && !overlay_in_frame) {
            BbOverlay::Render(cmdbuf, swapchain.ImageView(), extent);
            const vk::ImageMemoryBarrier to_present{
                .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .dstAccessMask = vk::AccessFlagBits::eNone,
                .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
                .newLayout = vk::ImageLayout::ePresentSrcKHR,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                                   vk::PipelineStageFlagBits::eBottomOfPipe,
                                   vk::DependencyFlagBits::eByRegion, {}, {}, to_present);
        }
    }
    if (EmulatorSettings.IsVkHostMarkersEnabled()) {
        cmdbuf.endDebugUtilsLabelEXT();
    }

    // Flush vulkan commands.

    // engine: the frame's submission goes out from a recording thread (BB_ASYNC_SUBMIT); this
    // one, waiting for it on the same queue, must not get there first.
    if (frame->ready_semaphore == draw_scheduler.GetWorkSemaphore()->Handle()) {
        // B4S, 2026-12-08: the stall snapshot (the recording thread has not handed the frame's work to the queue).
        B4S_WAIT_SCOPE("present: the frame's work handed to the queue (tick, handed so far)", frame->ready_tick,
                       draw_scheduler.SubmittedTick());
        draw_scheduler.WaitSubmitted(frame->ready_tick);
    }
    SubmitInfo info{};
    info.AddWait(swapchain.GetImageAcquiredSemaphore());
    info.AddWait(frame->ready_semaphore, frame->ready_tick);
    info.AddSignal(swapchain.GetPresentReadySemaphore());
    info.AddSignal(frame->present_done);
    scheduler.Flush(info);

    // Present to swapchain.
    const u64 latency_id = !is_reusing_frame && is_game_frame ? frame->latency_id : 0;
    LowLatency::WatchGpu(latency_id, frame->ready_semaphore, frame->ready_tick);
#ifdef B4S_ANDROID
    // B4S, 2026-12-10: B4S_INPUT_JIT's GPU watch. B4S, 2026-12-11 (b): handed the frame at PrepareFrame
    // (driver.cpp SubmitFlipInternal), not here after the cap released it; the presenter gives it the device.
    ReadDisplayRefresh(instance.GetDevice(), swapchain.GetHandle()); // B4S_PACE_VSYNC only
#endif
    // B4S (BB_PRESENT_UNLOCKED=1): vkQueuePresentKHR took 13 ms in menus and 30-50 ms in battle on
    // the Poco X6 (Turnip) under Scheduler::submit_mutex, which the game's submissions need too
    // (the recording thread waited 8-41 ms a frame for it: 2026-12-02 man2). With a queue of its
    // own (the graphics family has two or more) the present takes only its own lock. Otherwise
    // the frame's GPU work is waited for here first (present_done, the blit after the frame),
    // outside the lock: the present then has nothing left to wait for on the GPU (inferred: it
    // waited for the frame inside the driver), and the lock is held for the call alone.
    // B4S PRESENT (BB_PRESENT_UNLOCKED=2, 2026-12-03): what the present waits for on the CPU is
    // BufferQueue's throttle in queueBuffer (Android 16 BufferQueueProducer, connected as EGL): the
    // previous present's release fence, i.e. the work queued before the previous present (the
    // release submission inside vkQueuePresentKHR follows it). That work is waited for here,
    // outside the lock, instead of this frame's (=1): the present under the lock then finds it
    // done, and this frame's GPU work can still overlap the next frame's recording.
    // =2 is the default since 2026-12-06 (Poco X6 battle with the kept swapchain: 25.2 -> 26.2 fps,
    // worst frame 83-145 -> 52-57 ms); BB_PRESENT_UNLOCKED=0 turns it off.
    static const int unlocked_mode = [] {
        const char* env = std::getenv("BB_PRESENT_UNLOCKED");
        return env && (env[0] == '0' || env[0] == '1') ? env[0] - '0' : 2;
    }();
    const bool unlocked = unlocked_mode != 0;
    static u64 prev_draw_tick = 0, prev_present_tick = 0, prev_flip_tick = 0;
    const bool own_queue = unlocked && instance.HasSeparatePresentQueue();
    if (unlocked_mode == 2 && !own_queue) {
        const auto wait_start = std::chrono::steady_clock::now();
        if (prev_draw_tick) {
            draw_scheduler.GetWorkSemaphore()->Wait(prev_draw_tick);
        }
        if (prev_present_tick) {
            present_scheduler.GetWorkSemaphore()->Wait(prev_present_tick);
        }
        if (prev_flip_tick) {
            flip_scheduler.GetWorkSemaphore()->Wait(prev_flip_tick);
        }
        if (BbStats::enabled) {
            Scheduler::submit_stats.prev_wait_ns.fetch_add(
                u64((std::chrono::steady_clock::now() - wait_start).count()),
                std::memory_order_relaxed);
        }
    }
    if (unlocked_mode == 1 && !own_queue) {
        const auto wait_start = std::chrono::steady_clock::now();
        (void)instance.GetDevice().waitForFences(frame->present_done, VK_TRUE,
                                                 std::numeric_limits<u64>::max());
        if (BbStats::enabled) {
            Scheduler::submit_stats.present_wait_ns.fetch_add(
                u64((std::chrono::steady_clock::now() - wait_start).count()),
                std::memory_order_relaxed);
        }
    }
    {
        static std::mutex present_queue_mutex; // the present queue of its own
        std::unique_lock submit_lock{Scheduler::submit_mutex, std::defer_lock};
        std::unique_lock queue_lock{present_queue_mutex, std::defer_lock};
#ifdef B4S_ANDROID
        B4sWaitState lock_wait; // B4S, 2026-12-08: the stall snapshot
        b4s_wait_begin("present: the queue lock (Scheduler::submit_mutex)", 0, 0, &lock_wait);
#endif
        if (own_queue) {
            queue_lock.lock();
        } else {
            submit_lock.lock();
        }
#ifdef B4S_ANDROID
        b4s_wait_end(&lock_wait);
#endif
        if (unlocked_mode == 2 && !own_queue) {
            // B4S PRESENT: read under the lock, so nothing is submitted between these and the
            // release submission inside vkQueuePresentKHR (the next present's throttle point).
            prev_draw_tick = draw_scheduler.SubmittedTick();
            prev_present_tick = present_scheduler.SubmittedTick();
            prev_flip_tick = flip_scheduler.SubmittedTick();
        }
        LowLatency::PresentStart(latency_id);
        // B4S (BB_FRAME_STATS): whether the game's submitted GPU work was unfinished when the
        // present began, and finished when it returned ("Present:" line): a present that waits
        // for the queue to drain shows here.
        Semaphore* const work = BbStats::enabled ? draw_scheduler.GetWorkSemaphore() : nullptr;
        u64 queued = 0;
        bool gpu_busy = false;
        if (work) {
            work->Refresh();
            queued = draw_scheduler.SubmittedTick();
            gpu_busy = work->KnownGpuTick() < queued;
        }
        // B4S (BB_FRAME_STATS): time in vkQueuePresentKHR, under the lock the game's submissions
        // need too ("Submit:" line).
        const auto present_start = std::chrono::steady_clock::now();
#ifdef B4S_ANDROID
        B4sWaitState present_wait; // B4S, 2026-12-08: the stall snapshot
        b4s_wait_begin("present: vkQueuePresentKHR (holding the queue lock)", 0, 0, &present_wait);
        const bool presented = swapchain.Present(latency_id);
        b4s_wait_end(&present_wait);
        if (!presented && window.GetWidth() != 0 && window.GetHeight() != 0) {
#else
        if (!swapchain.Present(latency_id) && window.GetWidth() != 0 && window.GetHeight() != 0) {
#endif
            // Recreate waits for the device to go idle: every queue, the graphics one included.
            if (!submit_lock.owns_lock()) {
                submit_lock.lock();
            }
            swapchain.Recreate(window.GetWidth(), window.GetHeight());
        }
        if (BbStats::enabled) {
            auto& s = Scheduler::submit_stats;
            const u64 ns = u64((std::chrono::steady_clock::now() - present_start).count());
            s.present_ns.fetch_add(ns, std::memory_order_relaxed);
            u64 max = s.max_present_ns.load(std::memory_order_relaxed);
            while (ns > max &&
                   !s.max_present_ns.compare_exchange_weak(max, ns, std::memory_order_relaxed)) {
            }
            s.presents.fetch_add(1, std::memory_order_relaxed);
            (gpu_busy ? s.present_busy_ns : s.present_idle_ns).fetch_add(ns, std::memory_order_relaxed);
            if (gpu_busy) {
                s.presents_gpu_busy.fetch_add(1, std::memory_order_relaxed);
                work->Refresh();
                if (work->KnownGpuTick() >= queued) {
                    s.presents_gpu_drained.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
        LowLatency::PresentEnd(latency_id);
    }
#ifdef B4S_ANDROID
    if (!is_reusing_frame && is_game_frame) {
        B4sPacing::OnPresent(); // B4S_PACE_VSYNC: the "Pacing:" line's presents
    }
#endif

    free_frame();
    if (!is_reusing_frame && is_game_frame) {
        DebugState.IncFlipFrameNum();
        Checkpoints::NextFrame();
#ifdef B4S_ANDROID
        b4s_perf_frame(); // B4S: the ADPF hint session's work time, the perf log (b4s/perf_android.c)
#endif
    }
}

Frame* Presenter::GetRenderFrame() {
    // Wait for free presentation frames
    Frame* frame;
    {
        std::unique_lock lock{free_mutex};
        B4S_WAIT_SCOPE("presenter: a free frame (all are queued for the present thread)", present_frames.size());
        free_cv.wait(lock, [this] { return !free_queue.empty(); });
        LOG_DEBUG(Render_Vulkan, "Got render frame, remaining {}", free_queue.size() - 1);

        // Take the frame from the queue
        frame = free_queue.front();
        free_queue.pop();
    }

    const vk::Device device = instance.GetDevice();
    vk::Result result{};

#ifdef B4S_ANDROID
    // B4S, 2026-12-08 (docs/research/gpu-stall-transition-2026-12-08.md): waited in 1 s steps under a stall watch.
    // Without a timeout this was the one wait for the GPU on the GPU command thread no watch saw: a present that
    // never finishes on the GPU stopped the command stream here, and only the game's label wait said "GPU macet".
    // A Mali-G615 lost the device in this wait right after a briefing load (2026-12-07).
    const u64 fence_timeout = 1'000'000'000ull;
    B4sStallWatch watch;
    b4s_stall_watch_begin(&watch);
#else
    const u64 fence_timeout = std::numeric_limits<u64>::max();
#endif
    const auto wait = [&]() {
        result = device.waitForFences(frame->present_done, false, fence_timeout);
        return result;
    };

    // Wait for the presentation to be finished so all frame resources are free
    B4S_WAIT_SCOPE("presenter: the frame's last present on the GPU (present_done fence)");
    while (wait() != vk::Result::eSuccess) {
        if (result == vk::Result::eErrorDeviceLost) {
            Breadcrumbs::ReportDeviceLost("waiting for a frame");
        }
        ASSERT_MSG(result != vk::Result::eErrorDeviceLost,
                   "Device lost during waiting for a frame");
        // Retry if the waiting times out
        if (result == vk::Result::eTimeout) {
#ifdef B4S_ANDROID
            b4s_stall_watch_check(&watch, "a frame's last present on the GPU (present_done)");
#endif
            continue;
        }
    }
#ifdef B4S_ANDROID
    b4s_stall_watch_end(&watch, "a frame's last present on the GPU (present_done)");
#endif

    if (frame->width != expected_frame_width || frame->height != expected_frame_height ||
        frame->is_hdr != swapchain.GetHDR()) {
        RecreateFrame(frame, expected_frame_width, expected_frame_height);
    }
    frame->latency_id = 0;

    return frame;
}

vk::Image Presenter::PrepareHudless(Frame* frame, VAddr cpu_address, vk::Extent2D image_size,
                                    vk::Format view_format) {
    const auto& hud = rasterizer->GetHudless();
    const char* why = !hud.image                        ? "no copy from the display pass"
                      : hud.serial == fg_hudless_serial ? "no new copy this frame"
                      : hud.address != cpu_address      ? "copied from another display buffer"
                      : (hud.width != image_size.width || hud.height != image_size.height)
                          ? "copy size differs from the frame"
                          : nullptr;
    static const char* last_why = "";
    static int reports = 0;
    if (why != last_why && reports < 6) {
        last_why = why;
        ++reports;
        std::printf("FrameGen: HUD-less frame %s%s (copy %ux%u at %llx, frame %ux%u at %llx)\n",
                    why ? "not used: " : "in use", why ? why : "", hud.width, hud.height,
                    static_cast<unsigned long long>(hud.address), image_size.width,
                    image_size.height, static_cast<unsigned long long>(cpu_address));
        std::fflush(stdout);
    }
    if (why) {
        return {};
    }
    fg_hudless_serial = hud.serial;
    // The presenter's own upscale would give the two images different filtering paths.
    if (fsr_settings.enable &&
        (image_size.width < frame->width || image_size.height < frame->height)) {
        return {};
    }
    const auto device = instance.GetDevice();
    const vk::Format format = swapchain.GetSurfaceFormat().format;
    if (!fg_hudless_image || fg_hudless_width != frame->width ||
        fg_hudless_height != frame->height || fg_hudless_format != format) {
        draw_scheduler.Finish();
        if (fg_hudless_view) {
            device.destroyImageView(fg_hudless_view);
            fg_hudless_view = nullptr;
        }
        fg_hudless_image = VideoCore::UniqueImage(device, instance.GetAllocator());
        fg_hudless_image.Create(vk::ImageCreateInfo{
            .flags = vk::ImageCreateFlagBits::eMutableFormat,
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent = {frame->width, frame->height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eTransferSrc,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        fg_hudless_view = Check(device.createImageView({
            .image = vk::Image(fg_hudless_image),
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        fg_hudless_width = frame->width;
        fg_hudless_height = frame->height;
        fg_hudless_format = format;
    }
    // Sampled exactly like the display buffer (same view format, alpha excluded).
    const vk::ImageView input = Check(device.createImageView({
        .image = hud.image,
        .viewType = vk::ImageViewType::e2D,
        .format = view_format,
        .components = {vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eIdentity,
                       vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eOne},
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    }));
    draw_scheduler.DeferOperation([device, input] { device.destroyImageView(input); });
    Frame target{};
    target.width = frame->width;
    target.height = frame->height;
    target.image = vk::Image(fg_hudless_image);
    target.image_view = fg_hudless_view;
    target.is_hdr = frame->is_hdr;
    const auto& bb_settings = BbSettings::Get();
    const bool fsr_active = fsr_settings.enable || fsr_settings.use_rcas;
    const int raw_aa = bb_settings.anti_aliasing.load(std::memory_order_relaxed);
    const int aa_mode = fsr_active                     ? HostPasses::AaPass::ModeOff
                        : raw_aa == BbSettings::AaFxaa ? HostPasses::AaPass::ModeFxaa
                        : raw_aa == BbSettings::AaSmaa ? HostPasses::AaPass::ModeSmaa
                                                       : HostPasses::AaPass::ModeOff;
    const bool aa_linear = !pp_settings.srgb_input && !target.is_hdr;
    draw_scheduler.Record([this, target, input, image_size, fsr = fsr_settings, pp = pp_settings,
                           aa_mode, aa_linear](vk::CommandBuffer cmdbuf) mutable {
        std::scoped_lock lock{passes_mutex};
        const auto pre_barrier = vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .image = target.image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &pre_barrier});
        vk::ImageView source = fsr_pass.Render(cmdbuf, input, image_size,
                                               {target.width, target.height}, fsr,
                                               target.is_hdr);
        if (aa_mode != HostPasses::AaPass::ModeOff) {
            source = aa_pass.Render(cmdbuf, source, image_size, aa_mode, aa_linear);
        }
        pp_pass.Render(cmdbuf, source, image_size, target, pp);
    });
    return vk::Image(fg_hudless_image);
}

void Presenter::GenerateFrame(Frame* frame, vk::Image hudless) {
    frame->fg_ready = false;
    const auto now = std::chrono::steady_clock::now();
    float frame_ms = 100.0f;
    if (fg_last_prepare.time_since_epoch().count() != 0) {
        frame_ms = std::chrono::duration<float, std::milli>(now - fg_last_prepare).count();
    }
    fg_last_prepare = now;
    if (frame_ms < 100.0f) {
        fg_interval_ms += (std::clamp(frame_ms, 2.0f, 50.0f) - fg_interval_ms) * 0.2f;
    }
    frame->fg_interval_ms = fg_interval_ms;

    CtrFrameGen::Inputs in{};
    in.slot = frame->id;
    in.color = frame->image;
    in.color_format = swapchain.GetSurfaceFormat().format;
    in.width = frame->width;
    in.height = frame->height;
    in.frame_ms = frame_ms;
    in.hudless = hudless;
    // A load, a pause or a hitch: interpolating across it would only smear two unrelated
    // frames, so the history starts over.
    in.reset = frame_ms >= 100.0f;
    if (auto* upscaler = rasterizer->CtrUpscaler()) {
        const CtrFsr3::FrameVectors v = upscaler->LastVectors();
        auto& out = in.vectors;
        out.fresh = v.valid && v.sequence != fg_vector_sequence;
        fg_vector_sequence = v.sequence;
        out.depth = v.depth;
        out.motion = v.motion;
        out.width = v.width;
        out.height = v.height;
        out.jitter[0] = v.jitter[0];
        out.jitter[1] = v.jitter[1];
        out.near_plane = v.near_plane;
        out.far_plane = v.far_plane;
        out.fov = v.fov;
        for (int i = 0; i < 3; ++i) {
            out.position[i] = v.position[i];
            out.up[i] = v.up[i];
            out.right[i] = v.right[i];
            out.forward[i] = v.forward[i];
        }
    }
    frame->fg_ready = framegen.Record(in);
    frame->fg_hudless = bool(hudless);
}

bool Presenter::PresentGenerated(Frame* frame) {
    const vk::Image image = framegen.OutputImage(frame->id);
    if (!image || window.GetWidth() == 0 || window.GetHeight() == 0) {
        return false;
    }
    if (window.GetWidth() != swapchain.GetWidth() || window.GetHeight() != swapchain.GetHeight() ||
        !swapchain.IsPresentable()) {
        return false; // the real frame's path recreates the swapchain
    }
    if (!swapchain.AcquireNextImage()) {
        // Out of date or suboptimal (an image may be held): recreate like the real frame's
        // path does, and let the real frame go out alone.
        std::scoped_lock submit_lock{Scheduler::submit_mutex};
        swapchain.Recreate(window.GetWidth(), window.GetHeight());
        return false;
    }
    const vk::Image swapchain_image = swapchain.Image();
    const vk::Extent2D extent = swapchain.GetExtent();
    auto& scheduler = present_scheduler;
    const auto cmdbuf = scheduler.CommandBuffer();
    DumpFrameGenIfDue(instance, scheduler, cmdbuf, image, frame->image,
                      frame->fg_hudless ? vk::Image(fg_hudless_image) : vk::Image{},
                      frame->width, frame->height, swapchain.GetSurfaceFormat().format);
    const vk::ImageSubresourceRange color_range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
    const std::array pre_barriers{
        vk::ImageMemoryBarrier{
            .srcAccessMask = vk::AccessFlagBits::eNone,
            .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = swapchain_image,
            .subresourceRange = color_range,
        },
        vk::ImageMemoryBarrier{
            .srcAccessMask = vk::AccessFlagBits::eShaderWrite,
            .dstAccessMask = vk::AccessFlagBits::eTransferRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eTransferSrcOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = color_range,
        },
    };
    cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                           vk::PipelineStageFlagBits::eTransfer, vk::DependencyFlagBits::eByRegion,
                           {}, {}, pre_barriers);
    const vk::ClearColorValue black{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}};
    cmdbuf.clearColorImage(swapchain_image, vk::ImageLayout::eTransferDstOptimal, black,
                           color_range);
    const vk::MemoryBarrier clear_done{
        .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
        .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
    };
    cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                           vk::PipelineStageFlagBits::eTransfer, vk::DependencyFlagBits::eByRegion,
                           clear_done, {}, {});
    cmdbuf.blitImage(image, vk::ImageLayout::eTransferSrcOptimal, swapchain_image,
                     vk::ImageLayout::eTransferDstOptimal,
                     MakeImageBlitFit(frame->width, frame->height, extent.width, extent.height),
                     vk::Filter::eLinear);
    // B4S: not over a generated frame's swapchain image on Mali (OverlayInFrame: the game's frames carry it).
    const bool overlay = BbOverlay::Visible() && !OverlayInFrame(instance);
    const std::array post_barriers{
        vk::ImageMemoryBarrier{
            .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
            .dstAccessMask = overlay ? vk::AccessFlagBits::eColorAttachmentRead |
                                           vk::AccessFlagBits::eColorAttachmentWrite
                                     : vk::AccessFlagBits::eNone,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = overlay ? vk::ImageLayout::eColorAttachmentOptimal
                                 : vk::ImageLayout::ePresentSrcKHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = swapchain_image,
            .subresourceRange = color_range,
        },
        vk::ImageMemoryBarrier{
            .srcAccessMask = vk::AccessFlagBits::eTransferRead,
            .dstAccessMask = vk::AccessFlagBits::eShaderWrite,
            .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
            .newLayout = vk::ImageLayout::eGeneral,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = color_range,
        },
    };
    // B4S, 2026-12-07: a full dependency under the overlay, as for the game's frames (Present).
    cmdbuf.pipelineBarrier(overlay ? vk::PipelineStageFlagBits::eAllCommands : vk::PipelineStageFlagBits::eTransfer,
                           vk::PipelineStageFlagBits::eAllCommands,
                           overlay ? vk::DependencyFlags{} : vk::DependencyFlagBits::eByRegion, {}, {},
                           post_barriers);
    if (overlay) {
        // The FPS counter and the menu over the generated frame too, so they do not flicker.
        BbOverlay::Render(cmdbuf, swapchain.ImageView(), extent);
        const vk::ImageMemoryBarrier to_present{
            .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
            .dstAccessMask = vk::AccessFlagBits::eNone,
            .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .newLayout = vk::ImageLayout::ePresentSrcKHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = swapchain_image,
            .subresourceRange = color_range,
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                               vk::PipelineStageFlagBits::eBottomOfPipe,
                               vk::DependencyFlagBits::eByRegion, {}, {}, to_present);
    }
    // The generated image was written by this frame's draw submission.
    if (frame->ready_semaphore == draw_scheduler.GetWorkSemaphore()->Handle()) {
        draw_scheduler.WaitSubmitted(frame->ready_tick);
    }
    SubmitInfo info{};
    info.AddWait(swapchain.GetImageAcquiredSemaphore());
    info.AddWait(frame->ready_semaphore, frame->ready_tick);
    info.AddSignal(swapchain.GetPresentReadySemaphore());
    scheduler.Flush(info);
    {
        std::scoped_lock submit_lock{Scheduler::submit_mutex};
        if (!swapchain.Present() && window.GetWidth() != 0 && window.GetHeight() != 0) {
            swapchain.Recreate(window.GetWidth(), window.GetHeight());
        }
    }
    return true;
}

void Presenter::SetExpectedGameSize(s32 width, s32 height) {
    if (width <= 0 || height <= 0) {
        return; // minimised: keep the last size (a 0x0 frame image cannot be made, issue #31)
    }
    const float ratio = (float)width / (float)height;

    expected_frame_height = height;
    expected_frame_width = width;
    if (ratio > expected_ratio) {
        expected_frame_width = static_cast<s32>(height * expected_ratio);
    } else {
        expected_frame_height = static_cast<s32>(width / expected_ratio);
    }
#ifdef B4S_ANDROID
    // B4S: fast present path: the frame no larger than the game's image (no upscaling pass; the
    // blit to the swapchain scales).
    if (FastPresent() && game_image_size.width && expected_frame_width > game_image_size.width) {
        expected_frame_width = game_image_size.width;
        expected_frame_height = game_image_size.height;
    }
#endif
}

#ifdef B4S_ANDROID
// B4S, 2026-12-08 (docs/research/gpu-stall-transition-2026-12-08.md): for the stall snapshot. Each Vulkan timeline:
// the last tick flushed (recorded), the last handed to vkQueueSubmit, the last the GPU finished (read now). Work
// handed to the queue and not finished over seconds, and the same in the next snapshot, is a GPU (or driver)
// that hung; all finished means the GPU owes nothing and the stall is on the CPU side.
void Presenter::B4sStallReport() {
    const auto timeline = [this](const char* name, Scheduler& scheduler) {
        Semaphore* semaphore = scheduler.GetWorkSemaphore();
        const u64 flushed = semaphore->CurrentTick() - 1, submitted = scheduler.SubmittedTick();
        const u64 known = semaphore->KnownGpuTick();
        const auto [result, counter] = instance.GetDevice().getSemaphoreCounterValue(semaphore->Handle());
        const bool read = result == vk::Result::eSuccess;
        const char* verdict = !read                ? "could not read the GPU's progress"
                              : counter < submitted ? "SUBMITTED WORK NOT FINISHED"
                              : submitted < flushed ? "recorded work not handed to the queue yet"
                                                    : "all finished";
        b4s_stall_printf("timeline %s: recorded up to tick %llu, handed to the queue %llu, the GPU finished %llu "
                         "(%s; known before %llu): %s",
                         name, (unsigned long long)flushed, (unsigned long long)submitted,
                         (unsigned long long)(read ? counter : 0), vk::to_string(result).c_str(),
                         (unsigned long long)known, verdict);
    };
    timeline("draw (the game's work)", draw_scheduler);
    timeline("present", present_scheduler);
    timeline("flip", flip_scheduler);
    std::unique_lock lock{free_mutex, std::try_to_lock};
    if (lock.owns_lock()) {
        b4s_stall_printf("presenter: %zu of %zu frames free (the GPU command thread waits for one at each flip)",
                         free_queue.size(), present_frames.size());
    } else {
        b4s_stall_printf("presenter: the frame pool is locked");
    }
    std::unique_lock submit_lock{Scheduler::submit_mutex, std::try_to_lock};
    b4s_stall_printf("queue lock (Scheduler::submit_mutex): %s; swapchain %ux%u, %s",
                     submit_lock.owns_lock() ? "free" : "held", swapchain.GetWidth(), swapchain.GetHeight(),
                     vk::to_string(swapchain.GetPresentMode()).c_str());
}
#endif

} // namespace Vulkan
