// SPDX-FileCopyrightText: Copyright 2026 B4S-Android
// SPDX-License-Identifier: GPL-2.0-or-later
//
// B4S B4S_TEX_MEM (tex_mem.h, docs/research/mali-texture-memory.md): the driver probe, the mode and the
// accounting of the low-memory texture mode.

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include "video_core/amdgpu/resource.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/tex_mem.h"

namespace VideoCore::TexMem {

namespace {

// BC stored at more than this many times its block size: the driver decompresses it (PanVK on Mali
// without BC hardware: BC1 8x, BC7 4x, BC5 SNORM up to 12x with mips). Native drivers: ~1x.
constexpr double EmulatedRatio = 2.5;
constexpr u32 ProbeSide = 256;

std::atomic<bool> low{false};
u32 min_side = 1024;
u32 cap_side = 1024;
const char* mode_name = "auto";

std::atomic<u64> live_images{0}, live_bytes{0}, live_full_bytes{0};
std::atomic<u64> made{0}, promoted{0};
u64 last_report = 0;

/// The driver's size for a 256x256 single-level image of `format`, made as guest BC textures are
/// (Image::Image: mutable format, extended usage, storage when the format takes it); 0: not supported.
u64 ProbeSize(const Vulkan::Instance& instance, vk::Format format) {
    constexpr vk::FormatFeatureFlags2 features = vk::FormatFeatureFlagBits2::eTransferSrc |
                                                 vk::FormatFeatureFlagBits2::eTransferDst |
                                                 vk::FormatFeatureFlagBits2::eSampledImage;
    if (!instance.IsFormatSupported(format, features)) {
        return 0;
    }
    vk::ImageCreateFlags flags =
        vk::ImageCreateFlagBits::eMutableFormat | vk::ImageCreateFlagBits::eExtendedUsage;
    if (instance.IsBlockTexelViewSupported()) {
        flags |= vk::ImageCreateFlagBits::eBlockTexelViewCompatible;
    }
    vk::ImageUsageFlags usage = vk::ImageUsageFlagBits::eTransferSrc |
                                vk::ImageUsageFlagBits::eTransferDst |
                                vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage;
    vk::PhysicalDeviceImageFormatInfo2 format_info{
        .format = format,
        .type = vk::ImageType::e2D,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = usage,
        .flags = flags,
    };
    auto properties = instance.GetPhysicalDevice().getImageFormatProperties2(format_info);
    if (properties.result != vk::Result::eSuccess) {
        usage &= ~vk::ImageUsageFlagBits::eStorage;
        format_info.usage = usage;
        properties = instance.GetPhysicalDevice().getImageFormatProperties2(format_info);
        if (properties.result != vk::Result::eSuccess) {
            return 0;
        }
    }
    const vk::ImageCreateInfo image_ci = {
        .flags = flags,
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {.width = ProbeSide, .height = ProbeSide, .depth = 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = usage,
        .initialLayout = vk::ImageLayout::eUndefined,
    };
    const vk::Device device = instance.GetDevice();
    vk::Image image{};
    if (device.createImage(&image_ci, nullptr, &image) != vk::Result::eSuccess) {
        return 0;
    }
    const u64 size = device.getImageMemoryRequirements(image).size;
    device.destroyImage(image);
    return size;
}

u32 EnvSide(const char* name, u32 fallback) {
    const char* env = std::getenv(name);
    if (!env || !env[0]) {
        return fallback;
    }
    const unsigned long value = std::strtoul(env, nullptr, 10);
    return value >= 16 && value <= 16384 ? u32(value) : fallback;
}

bool Is(const char* value, std::initializer_list<const char*> names) {
    for (const char* name : names) {
        if (std::strcmp(value, name) == 0) {
            return true;
        }
    }
    return false;
}

} // Anonymous namespace

void Init(const Vulkan::Instance& instance) {
    static std::once_flag once;
    std::call_once(once, [&] {
        const char* env = std::getenv("B4S_TEX_MEM");
        enum class Want { Auto, Low, Full } want = Want::Auto;
        if (env && env[0]) {
            if (Is(env, {"low", "rendah", "1", "on"})) {
                want = Want::Low;
            } else if (Is(env, {"full", "penuh", "0", "off"})) {
                want = Want::Full;
            } else if (!Is(env, {"auto", "otomatis"})) {
                std::printf("Texture memory: unknown B4S_TEX_MEM=%s (auto|low|full): auto\n", env);
            }
        }
        min_side = EnvSide("B4S_TEX_MEM_MIN", 1024);
        cap_side = EnvSide("B4S_TEX_MEM_CAP", 1024);

        // Bytes of BC blocks in the probe image: 4x4 texels in 8 (BC1) or 16 (BC7) bytes.
        constexpr u64 blocks = u64(ProbeSide / 4) * (ProbeSide / 4);
        const u64 bc1 = ProbeSize(instance, vk::Format::eBc1RgbaUnormBlock);
        const u64 bc7 = ProbeSize(instance, vk::Format::eBc7UnormBlock);
        const double bc1_ratio = bc1 ? double(bc1) / double(blocks * 8) : 0.0;
        const double bc7_ratio = bc7 ? double(bc7) / double(blocks * 16) : 0.0;
        const bool supported = bc1 != 0 || bc7 != 0;
        const bool emulated = std::max(bc1_ratio, bc7_ratio) > EmulatedRatio;

        const bool on = want == Want::Low || (want == Want::Auto && emulated);
        low.store(on, std::memory_order_relaxed);
        mode_name = want == Want::Low ? "low" : want == Want::Full ? "full" : on ? "auto: low" : "auto: full";

        char probe[160];
        if (supported) {
            std::snprintf(probe, sizeof(probe),
                          "BC1 %ux%u takes %llu KiB for %llu KiB of blocks (%.1fx), BC7 %llu KiB for "
                          "%llu KiB (%.1fx): %s",
                          ProbeSide, ProbeSide, (unsigned long long)(bc1 >> 10),
                          (unsigned long long)(blocks * 8 >> 10), bc1_ratio,
                          (unsigned long long)(bc7 >> 10), (unsigned long long)(blocks * 16 >> 10),
                          bc7_ratio,
                          emulated ? "the driver stores BC textures decompressed" : "BC stored as is");
        } else {
            std::snprintf(probe, sizeof(probe), "no BC formats on this driver");
        }
        if (on) {
            std::printf("Texture memory: %s. B4S_TEX_MEM=%s: sampled BC textures of %u px and more are "
                        "kept without their top mip level (more levels down to %u px: B4S_TEX_MEM_MIN, "
                        "B4S_TEX_MEM_CAP)\n",
                        probe, mode_name, min_side, cap_side);
        } else {
            std::printf("Texture memory: %s. B4S_TEX_MEM=%s: every texture at full size\n", probe,
                        mode_name);
        }
    });
}

bool Low() {
    return low.load(std::memory_order_relaxed);
}

u32 SkipFor(const ImageInfo& info) {
    if (!Low() || !info.props.is_block || info.props.is_depth || info.props.is_volume ||
        info.type != AmdGpu::ImageType::Color2D || info.resources.layers != 1 ||
        info.num_samples != 1 || info.size.depth != 1 ||
        info.pixel_format == vk::Format::eUndefined) {
        return 0;
    }
    return SkipLevels(info.size.width, info.size.height, info.resources.levels, min_side, cap_side);
}

void NoteMade(u64 full_bytes, u64 bytes) {
    live_images.fetch_add(1, std::memory_order_relaxed);
    live_bytes.fetch_add(bytes, std::memory_order_relaxed);
    live_full_bytes.fetch_add(full_bytes, std::memory_order_relaxed);
    made.fetch_add(1, std::memory_order_relaxed);
}

void NoteFreed(u64 full_bytes, u64 bytes) {
    live_images.fetch_sub(1, std::memory_order_relaxed);
    live_bytes.fetch_sub(bytes, std::memory_order_relaxed);
    live_full_bytes.fetch_sub(full_bytes, std::memory_order_relaxed);
}

void NotePromoted(const ImageInfo& info, const char* why) {
    const u64 count = promoted.fetch_add(1, std::memory_order_relaxed);
    if (count < 20) {
        std::printf("Texture memory: %#llx %ux%u %s mips %u back to full size (%s)\n",
                    (unsigned long long)info.guest_address, info.size.width, info.size.height,
                    vk::to_string(info.pixel_format).c_str(), info.resources.levels, why);
    }
}

void Report(u64 second) {
    if (!Low() || second < last_report + 10) {
        return;
    }
    last_report = second;
    const u64 total = made.load(std::memory_order_relaxed);
    if (total == 0) {
        return;
    }
    const u64 bytes = live_bytes.load(std::memory_order_relaxed);
    const u64 full = live_full_bytes.load(std::memory_order_relaxed);
    std::printf("Texture memory (B4S_TEX_MEM=%s): %llu textures without their top mip levels now, "
                "%llu MiB (%llu MiB at full size: %llu MiB saved, driver sizes); %llu made, %llu back "
                "to full size since the start\n",
                mode_name, (unsigned long long)live_images.load(std::memory_order_relaxed),
                (unsigned long long)(bytes >> 20), (unsigned long long)(full >> 20),
                (unsigned long long)((full > bytes ? full - bytes : 0) >> 20),
                (unsigned long long)total,
                (unsigned long long)promoted.load(std::memory_order_relaxed));
}

} // namespace VideoCore::TexMem
