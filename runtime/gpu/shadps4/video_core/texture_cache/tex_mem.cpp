// SPDX-FileCopyrightText: Copyright 2026 B4S-Android
// SPDX-License-Identifier: GPL-2.0-or-later
//
// B4S B4S_TEX_MEM (tex_mem.h, docs/research/mali-texture-memory.md): the driver probe, the mode and the
// accounting of the low-memory texture mode.
// B4S, 2026-12-08: B4S_BC_TRANSCODE (tex_mem.h, docs/research/mali-bc-transcode-2026-12-08.md): the EAC/ETC2 probe,
// the transcode's formats and its accounting.

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>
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

// B4S, 2026-12-08: B4S_BC_TRANSCODE. One bit per guest BC format (1 << n for BCn).
constexpr u32 Bc1 = 1u << 1, Bc2 = 1u << 2, Bc3 = 1u << 3, Bc4 = 1u << 4, Bc5 = 1u << 5, Bc7 = 1u << 7;
constexpr u32 AllBc = Bc1 | Bc2 | Bc3 | Bc4 | Bc5 | Bc7;
std::atomic<u32> transcode_mask{0};
const char* transcode_name = "auto";
// The EAC/ETC2 formats the transcode can make (Init: sampled, copied into, and stored as blocks in auto mode).
struct Target {
    vk::Format format;
    u32 block_bytes;
    const char* name;
};
constexpr std::array<Target, 8> kTargets = {{
    {vk::Format::eEacR11UnormBlock, 8, "EAC R11"},
    {vk::Format::eEacR11SnormBlock, 8, "EAC R11 SNORM"},
    {vk::Format::eEacR11G11UnormBlock, 16, "EAC RG11"},
    {vk::Format::eEacR11G11SnormBlock, 16, "EAC RG11 SNORM"},
    {vk::Format::eEtc2R8G8B8A1UnormBlock, 8, "ETC2 RGB8A1"},
    {vk::Format::eEtc2R8G8B8A1SrgbBlock, 8, "ETC2 RGB8A1 sRGB"},
    {vk::Format::eEtc2R8G8B8A8UnormBlock, 16, "ETC2 RGBA8"},
    {vk::Format::eEtc2R8G8B8A8SrgbBlock, 16, "ETC2 RGBA8 sRGB"},
}};
std::atomic<u32> targets_ok{0}; ///< bit i: kTargets[i] can be made
std::atomic<u64> tc_live_images{0}, tc_live_bytes{0}, tc_live_bc_bytes{0};
std::atomic<u64> tc_made{0}, tc_promoted{0}, tc_uploads{0}, tc_blocks{0};

/// The guest BC format's bit and its kTargets index (bit 0: not transcoded).
struct Mapping {
    u32 bit;
    u32 target;
};
Mapping MapBc(vk::Format format) {
    switch (format) {
    case vk::Format::eBc1RgbaUnormBlock:
        return {Bc1, 4};
    case vk::Format::eBc1RgbaSrgbBlock:
        return {Bc1, 5};
    case vk::Format::eBc2UnormBlock:
        return {Bc2, 6};
    case vk::Format::eBc2SrgbBlock:
        return {Bc2, 7};
    case vk::Format::eBc3UnormBlock:
        return {Bc3, 6};
    case vk::Format::eBc3SrgbBlock:
        return {Bc3, 7};
    case vk::Format::eBc4UnormBlock:
        return {Bc4, 0};
    case vk::Format::eBc4SnormBlock:
        return {Bc4, 1};
    case vk::Format::eBc5UnormBlock:
        return {Bc5, 2};
    case vk::Format::eBc5SnormBlock:
        return {Bc5, 3};
    case vk::Format::eBc7UnormBlock:
        return {Bc7, 6};
    case vk::Format::eBc7SrgbBlock:
        return {Bc7, 7};
    default:
        return {0, 0};
    }
}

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

/// B4S, 2026-12-08: the driver's size for a 256x256 single-level image of an EAC/ETC2 `format`, made as a
/// transcoded image is (Image::Image: no flags, transfer and sampled usage); 0: not supported.
u64 ProbeTarget(const Vulkan::Instance& instance, vk::Format format) {
    constexpr vk::FormatFeatureFlags2 features = vk::FormatFeatureFlagBits2::eTransferSrc |
                                                 vk::FormatFeatureFlagBits2::eTransferDst |
                                                 vk::FormatFeatureFlagBits2::eSampledImage;
    if (!instance.IsFormatSupported(format, features)) {
        return 0;
    }
    constexpr vk::ImageUsageFlags usage = vk::ImageUsageFlagBits::eTransferSrc |
                                          vk::ImageUsageFlagBits::eTransferDst |
                                          vk::ImageUsageFlagBits::eSampled;
    const vk::PhysicalDeviceImageFormatInfo2 format_info{
        .format = format,
        .type = vk::ImageType::e2D,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = usage,
    };
    if (instance.GetPhysicalDevice().getImageFormatProperties2(format_info).result != vk::Result::eSuccess) {
        return 0;
    }
    const vk::ImageCreateInfo image_ci = {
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

/// B4S, 2026-12-08: B4S_BC_TRANSCODE=auto (default; also otomatis) | off (0, no, mati) | all (on, 1, yes) | eac
/// (BC4, BC5) | etc2 (BC1, BC2, BC3, BC7) | a list such as bc1,bc5. auto: every format where the driver stores BC
/// decompressed or has no BC, and only into EAC/ETC2 formats it stores as blocks; the others force the listed
/// formats on any driver that samples their EAC/ETC2 format (the Adreno check).
void InitTranscode(const Vulkan::Instance& instance, bool bc_emulated, bool bc_supported) {
    const char* env = std::getenv("B4S_BC_TRANSCODE");
    bool automatic = false;
    u32 want = 0;
    if (!env || !env[0] || Is(env, {"auto", "otomatis"})) {
        automatic = true;
        want = AllBc;
    } else if (Is(env, {"off", "0", "no", "mati"})) {
        want = 0;
    } else if (Is(env, {"all", "on", "1", "yes"})) {
        want = AllBc;
    } else if (Is(env, {"eac"})) {
        want = Bc4 | Bc5;
    } else if (Is(env, {"etc2"})) {
        want = Bc1 | Bc2 | Bc3 | Bc7;
    } else {
        const std::string list = env;
        size_t at = 0;
        while (at <= list.size()) {
            const size_t end = std::min(list.find(',', at), list.size());
            const std::string item = list.substr(at, end - at);
            const u32 bit = item == "bc1"   ? Bc1
                            : item == "bc2" ? Bc2
                            : item == "bc3" ? Bc3
                            : item == "bc4" ? Bc4
                            : item == "bc5" ? Bc5
                            : item == "bc7" ? Bc7
                                            : 0u;
            if (bit == 0 && !item.empty()) {
                std::printf("Texture transcode: B4S_BC_TRANSCODE: unknown entry '%s' (auto, off, all, eac, etc2 "
                            "or a list of bc1, bc2, bc3, bc4, bc5, bc7)\n",
                            item.c_str());
            }
            want |= bit;
            at = end + 1;
        }
    }
    transcode_name = env && env[0] ? env : "auto";

    // Which EAC/ETC2 formats can be made, and whether the driver keeps them as blocks.
    constexpr u64 blocks = u64(ProbeSide / 4) * (ProbeSide / 4);
    u32 ok = 0;
    std::string sizes;
    for (u32 i = 0; i < kTargets.size(); ++i) {
        const Target& t = kTargets[i];
        const u64 size = ProbeTarget(instance, t.format);
        const double ratio = size ? double(size) / double(blocks * t.block_bytes) : 0.0;
        if (size && (!automatic || ratio <= EmulatedRatio)) {
            ok |= 1u << i;
        }
        // The log names two of them (the others follow these on every known driver) and any that are missing.
        if (i == 0 || i == 6 || size == 0) {
            char item[96];
            std::snprintf(item, sizeof(item), "%s%s %s", sizes.empty() ? "" : ", ", t.name,
                          size ? "" : "not supported");
            sizes += item;
            if (size) {
                std::snprintf(item, sizeof(item), "%llu KiB for %llu KiB of blocks (%.1fx)",
                              (unsigned long long)(size >> 10),
                              (unsigned long long)(blocks * t.block_bytes >> 10), ratio);
                sizes += item;
            }
        }
    }
    targets_ok.store(ok, std::memory_order_relaxed);

    const char* why = "";
    if (automatic) {
        if (bc_emulated || !bc_supported) {
            why = bc_supported ? "on, the driver stores BC textures decompressed" : "on, no BC formats";
        } else {
            want = 0;
            why = "off, BC stored as is";
        }
    } else {
        why = want ? "forced on" : "off";
    }
    // A format is on when wanted and its EAC/ETC2 format can be made (the sRGB/SNORM one is checked per image).
    const auto can = [ok](u32 index) { return (ok >> index & 1u) != 0; };
    u32 on = 0;
    on |= (want & Bc1) && (can(4) || can(5)) ? Bc1 : 0u;
    on |= (want & Bc2) && (can(6) || can(7)) ? Bc2 : 0u;
    on |= (want & Bc3) && (can(6) || can(7)) ? Bc3 : 0u;
    on |= (want & Bc4) && (can(0) || can(1)) ? Bc4 : 0u;
    on |= (want & Bc5) && (can(2) || can(3)) ? Bc5 : 0u;
    on |= (want & Bc7) && (can(6) || can(7)) ? Bc7 : 0u;
    transcode_mask.store(on, std::memory_order_relaxed);

    std::string formats;
    const auto add = [&](u32 bit, const char* text) {
        if (on & bit) {
            formats += formats.empty() ? "" : ", ";
            formats += text;
        }
    };
    add(Bc1, "BC1 -> ETC2 RGB8A1");
    add(Bc2, "BC2 -> ETC2 RGBA8");
    add(Bc3, "BC3 -> ETC2 RGBA8");
    add(Bc4, "BC4 -> EAC R11");
    add(Bc5, "BC5 -> EAC RG11");
    add(Bc7, "BC7 -> ETC2 RGBA8");
    std::printf("Texture transcode: %s. B4S_BC_TRANSCODE=%s: %s%s%s\n", sizes.c_str(), transcode_name, why,
                on ? ": sampled textures " : (want ? " but no EAC/ETC2 format to use" : ""), formats.c_str());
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
        // B4S, 2026-12-08: B4S_BC_TRANSCODE, on the same probe.
        InitTranscode(instance, emulated, supported);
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

vk::Format TranscodeFor(const ImageInfo& info) {
    const u32 mask = transcode_mask.load(std::memory_order_relaxed);
    if (mask == 0 || !info.props.is_block || info.props.is_depth || info.props.is_volume ||
        info.type == AmdGpu::ImageType::Color3D || info.num_samples != 1 || info.size.depth != 1) {
        return vk::Format::eUndefined;
    }
    const Mapping m = MapBc(info.pixel_format);
    if ((mask & m.bit) == 0 || (targets_ok.load(std::memory_order_relaxed) >> m.target & 1u) == 0) {
        return vk::Format::eUndefined;
    }
    return kTargets[m.target].format;
}

bool TranscodeOn() {
    return transcode_mask.load(std::memory_order_relaxed) != 0;
}

bool TranscodesFormat(vk::Format format) {
    const Mapping m = MapBc(format);
    return (transcode_mask.load(std::memory_order_relaxed) & m.bit) != 0 &&
           (targets_ok.load(std::memory_order_relaxed) >> m.target & 1u) != 0;
}

void NoteTranscodeMade(u64 bc_bytes, u64 bytes) {
    tc_live_images.fetch_add(1, std::memory_order_relaxed);
    tc_live_bytes.fetch_add(bytes, std::memory_order_relaxed);
    tc_live_bc_bytes.fetch_add(bc_bytes, std::memory_order_relaxed);
    tc_made.fetch_add(1, std::memory_order_relaxed);
}

void NoteTranscodeFreed(u64 bc_bytes, u64 bytes) {
    tc_live_images.fetch_sub(1, std::memory_order_relaxed);
    tc_live_bytes.fetch_sub(bytes, std::memory_order_relaxed);
    tc_live_bc_bytes.fetch_sub(bc_bytes, std::memory_order_relaxed);
}

void NoteTranscodePromoted(const ImageInfo& info, const char* why) {
    const u64 count = tc_promoted.fetch_add(1, std::memory_order_relaxed);
    if (count < 20) {
        std::printf("Texture transcode: %#llx %ux%u %s mips %u back to its BC format (%s)\n",
                    (unsigned long long)info.guest_address, info.size.width, info.size.height,
                    vk::to_string(info.pixel_format).c_str(), info.resources.levels, why);
    }
}

void NoteTranscodeUpload(u64 blocks) {
    tc_uploads.fetch_add(1, std::memory_order_relaxed);
    tc_blocks.fetch_add(blocks, std::memory_order_relaxed);
}

void Report(u64 second) {
    if ((!Low() && !TranscodeOn()) || second < last_report + 10) {
        return;
    }
    last_report = second;
    if (TranscodeOn() && tc_made.load(std::memory_order_relaxed) != 0) {
        // B4S, 2026-12-08: B4S_BC_TRANSCODE.
        const u64 bytes = tc_live_bytes.load(std::memory_order_relaxed);
        const u64 bc = tc_live_bc_bytes.load(std::memory_order_relaxed);
        std::printf("Texture transcode (B4S_BC_TRANSCODE=%s): %llu textures in EAC/ETC2 now, %llu MiB (%llu MiB in "
                    "their BC formats on this driver: %llu MiB saved); %llu made, %llu back to BC, %llu uploads "
                    "(%.1f M blocks) since the start\n",
                    transcode_name, (unsigned long long)tc_live_images.load(std::memory_order_relaxed),
                    (unsigned long long)(bytes >> 20), (unsigned long long)(bc >> 20),
                    (unsigned long long)((bc > bytes ? bc - bytes : 0) >> 20),
                    (unsigned long long)tc_made.load(std::memory_order_relaxed),
                    (unsigned long long)tc_promoted.load(std::memory_order_relaxed),
                    (unsigned long long)tc_uploads.load(std::memory_order_relaxed),
                    double(tc_blocks.load(std::memory_order_relaxed)) / 1e6);
    }
    const u64 total = made.load(std::memory_order_relaxed);
    if (!Low() || total == 0) {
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
