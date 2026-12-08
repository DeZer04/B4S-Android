// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "bbport_toggles.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <ranges>
#include <vector>
#include "common/assert.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/blit_helper.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/tex_mem.h"

#include <vk_mem_alloc.h>

namespace VideoCore {

using namespace Vulkan;

Common::IncrementalIdProvider<u64> Image::global_image_uid{};

static vk::ImageUsageFlags ImageUsageFlags(const Vulkan::Instance& instance,
                                           const ImageInfo& info) {
    vk::ImageUsageFlags usage = vk::ImageUsageFlagBits::eTransferSrc |
                                vk::ImageUsageFlagBits::eTransferDst |
                                vk::ImageUsageFlagBits::eSampled;
    if (!info.props.is_block) {
        if (info.props.is_depth) {
            usage |= vk::ImageUsageFlagBits::eDepthStencilAttachment;
        } else {
            usage |= vk::ImageUsageFlagBits::eColorAttachment;
            if (instance.IsAttachmentFeedbackLoopLayoutSupported()) {
                usage |= vk::ImageUsageFlagBits::eAttachmentFeedbackLoopEXT;
            }
            // Always create images with storage flag to avoid needing re-creation in case of e.g
            // compute clears This sacrifices a bit of performance but is less work. ExtendedUsage
            // flag is also used.
            usage |= vk::ImageUsageFlagBits::eStorage;
        }
    } else {
        // Similarly to above, we specify storage usage. This is typically not supported by
        // compressed formats, but may be used for uncompressed views. In order to satisfy this,
        // we will also specify the extended usage bit.
        usage |= vk::ImageUsageFlagBits::eStorage;
    }

    return usage;
}

static vk::ImageType ConvertImageType(AmdGpu::ImageType type) noexcept {
    switch (type) {
    case AmdGpu::ImageType::Color1D:
    case AmdGpu::ImageType::Color1DArray: // engine: lowered to 2D, height 1
    case AmdGpu::ImageType::Color2D:
    case AmdGpu::ImageType::Color2DMsaa:
    case AmdGpu::ImageType::Color2DArray:
        return vk::ImageType::e2D;
    case AmdGpu::ImageType::Color3D:
        return vk::ImageType::e3D;
    default:
        UNREACHABLE();
    }
}

static vk::FormatFeatureFlags2 FormatFeatureFlags(const vk::ImageUsageFlags usage_flags) {
    vk::FormatFeatureFlags2 feature_flags{};
    if (usage_flags & vk::ImageUsageFlagBits::eTransferSrc) {
        feature_flags |= vk::FormatFeatureFlagBits2::eTransferSrc;
    }
    if (usage_flags & vk::ImageUsageFlagBits::eTransferDst) {
        feature_flags |= vk::FormatFeatureFlagBits2::eTransferDst;
    }
    if (usage_flags & vk::ImageUsageFlagBits::eSampled) {
        feature_flags |= vk::FormatFeatureFlagBits2::eSampledImage;
    }
    if (usage_flags & vk::ImageUsageFlagBits::eColorAttachment) {
        feature_flags |= vk::FormatFeatureFlagBits2::eColorAttachment;
    }
    if (usage_flags & vk::ImageUsageFlagBits::eDepthStencilAttachment) {
        feature_flags |= vk::FormatFeatureFlagBits2::eDepthStencilAttachment;
    }
    // Note: StorageImage is intentionally ignored for now since it is always set, and can mess up
    // compatibility checks.
    return feature_flags;
}

namespace {
// B4S BB_IMAGE_REUSE_MB=<MB> (default 0: off), BB_IMAGE_REUSE_S=<seconds> (default 20): the memory of
// an image with memory of its own (BB_VMA_DEDICATED_MB, 4 MB and up) is not given back to the driver
// when the image is freed, but parked for up to that long (at most that many MB in all), and a new
// image of the same memory type and the same size or up to a quarter smaller is bound to it. On the
// X6 (KGSL) new memory is allocated, zeroed and mapped by the kernel: images made at a battle start
// cost the GPU thread ~54 ms of kernel time for 57 ms of image creation (dev8 frame gap,
// 2026-12-03). The images are made unbound (vkCreateImage) and their memory taken without the
// dedicated-allocation link to one image (vmaAllocateMemory), so it can be bound to another later;
// an image whose driver requires a dedicated allocation takes the usual path. Parked memory is only
// freed or reused after the image is destroyed, which already happens once the GPU is done with it.
class ImageMemoryReuse {
public:
    static ImageMemoryReuse& Get() {
        static ImageMemoryReuse reuse;
        return reuse;
    }

    bool Enabled() const {
        return cap_bytes != 0;
    }

    /// Parked memory for an image of `size` whose memory types are `type_bits`, or null.
    VmaAllocation Take(u32 type_bits, VkDeviceSize size, u32& type, VkDeviceSize& taken_size) {
        std::scoped_lock lk{mutex};
        const auto now = Clock::now();
        ExpireLocked(now);
        size_t best = entries.size();
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            if (!((type_bits >> e.type) & 1) || e.size < size || e.size > size + size / 4) {
                continue;
            }
            if (best == entries.size() || e.size < entries[best].size) {
                best = i;
            }
        }
        if (best == entries.size()) {
            ++missed;
            missed_bytes += size;
            ReportLocked(now);
            return nullptr;
        }
        const Entry entry = entries[best];
        entries.erase(entries.begin() + best);
        parked_bytes -= entry.size;
        parked_count.store(entries.size(), std::memory_order_relaxed);
        ++reused;
        reused_bytes += entry.size;
        type = entry.type;
        taken_size = entry.size;
        ReportLocked(now);
        return entry.allocation;
    }

    /// Memory of a destroyed image: parked, or freed when it does not fit.
    void Park(VmaAllocator allocator, VmaAllocation allocation, VkDeviceSize size, u32 type) {
        std::scoped_lock lk{mutex};
        const auto now = Clock::now();
        ExpireLocked(now);
        if (size > cap_bytes) {
            vmaFreeMemory(allocator, allocation);
            ++freed;
            freed_bytes += size;
            return;
        }
        while (!entries.empty() && parked_bytes + size > cap_bytes) {
            FreeLocked(0, evicted, evicted_bytes);
        }
        entries.push_back({allocator, allocation, size, type, now});
        parked_bytes += size;
        parked_count.store(entries.size(), std::memory_order_relaxed);
        ReportLocked(now);
    }

    /// New memory made for a reusable image (it will be parked when the image goes).
    void NoteNew(VkDeviceSize size) {
        std::scoped_lock lk{mutex};
        ++created;
        created_bytes += size;
    }

    void Expire() {
        if (parked_count.load(std::memory_order_relaxed) == 0) {
            return;
        }
        std::scoped_lock lk{mutex};
        const auto now = Clock::now();
        ExpireLocked(now);
        ReportLocked(now);
    }

private:
    using Clock = std::chrono::steady_clock;
    struct Entry {
        VmaAllocator allocator;
        VmaAllocation allocation;
        VkDeviceSize size;
        u32 type;
        Clock::time_point parked;
    };

    ImageMemoryReuse() {
        const char* mb = std::getenv("BB_IMAGE_REUSE_MB");
        cap_bytes = VkDeviceSize(mb && mb[0] ? std::strtoull(mb, nullptr, 10) : 0) << 20;
        const char* seconds = std::getenv("BB_IMAGE_REUSE_S");
        keep = std::chrono::seconds(seconds && seconds[0] ? std::strtoul(seconds, nullptr, 10) : 20);
        if (cap_bytes) {
            std::printf("GPU: BB_IMAGE_REUSE_MB=%llu: the memory of freed images with memory of "
                        "their own is kept up to %lld s for new images (BB_IMAGE_REUSE_S)\n",
                        static_cast<unsigned long long>(cap_bytes >> 20),
                        static_cast<long long>(keep.count()));
        }
    }

    void FreeLocked(size_t i, u64& count, u64& bytes) {
        const Entry e = entries[i];
        entries.erase(entries.begin() + i);
        parked_bytes -= e.size;
        parked_count.store(entries.size(), std::memory_order_relaxed);
        vmaFreeMemory(e.allocator, e.allocation);
        ++count;
        bytes += e.size;
    }

    void ExpireLocked(Clock::time_point now) {
        while (!entries.empty() && now - entries.front().parked > keep) {
            FreeLocked(0, expired, expired_bytes);
        }
    }

    /// Every 5 s with BB_FRAME_STATS: "Image memory reuse:" (the reuse rate).
    void ReportLocked(Clock::time_point now) {
        if (!BbStats::enabled || now - since < std::chrono::seconds(5)) {
            return;
        }
        since = now;
        const u64 device_alloc = BbStats::device_alloc_bytes.load(std::memory_order_relaxed);
        const double mb = 1.0 / (1 << 20);
        const u64 asked = reused + missed;
        std::printf("Image memory reuse (BB_IMAGE_REUSE_MB): %llu of %llu images with memory of their "
                    "own took parked memory (%.1f MB; %.0f%%), %llu got new (%.1f MB); parked now "
                    "%zu (%.1f MB); freed after %lld s %llu (%.1f MB), for room %llu (%.1f MB), "
                    "too big %llu; all new device memory in the window %.1f MB\n",
                    static_cast<unsigned long long>(reused), static_cast<unsigned long long>(asked),
                    reused_bytes * mb, asked ? 100.0 * double(reused) / double(asked) : 0.0,
                    static_cast<unsigned long long>(created), created_bytes * mb, entries.size(),
                    parked_bytes * mb, static_cast<long long>(keep.count()),
                    static_cast<unsigned long long>(expired), expired_bytes * mb,
                    static_cast<unsigned long long>(evicted), evicted_bytes * mb,
                    static_cast<unsigned long long>(freed), (device_alloc - last_device_alloc) * mb);
        last_device_alloc = device_alloc;
        reused = reused_bytes = missed = missed_bytes = created = created_bytes = 0;
        expired = expired_bytes = evicted = evicted_bytes = freed = freed_bytes = 0;
    }

    std::mutex mutex;
    std::vector<Entry> entries; ///< oldest first
    VkDeviceSize parked_bytes = 0;
    std::atomic<size_t> parked_count{0};
    VkDeviceSize cap_bytes = 0;
    std::chrono::seconds keep{20};
    Clock::time_point since = Clock::now();
    u64 last_device_alloc = 0;
    u64 reused = 0, reused_bytes = 0, missed = 0, missed_bytes = 0, created = 0, created_bytes = 0;
    u64 expired = 0, expired_bytes = 0, evicted = 0, evicted_bytes = 0, freed = 0, freed_bytes = 0;
};
} // namespace

void ExpireParkedImageMemory() {
    auto& reuse = ImageMemoryReuse::Get();
    if (reuse.Enabled()) {
        reuse.Expire();
    }
}

void UniqueImage::Release() {
    if (!image) {
        return;
    }
    BbStats::vk_image_bytes.fetch_sub(size_bytes, std::memory_order_relaxed);
    if (full_bytes) {
        TexMem::NoteFreed(full_bytes, size_bytes); // B4S B4S_TEX_MEM
        full_bytes = 0;
    }
    if (transcoded) {
        TexMem::NoteTranscodeFreed(bc_bytes, size_bytes); // B4S, 2026-12-08: B4S_BC_TRANSCODE
        bc_bytes = 0;
        transcoded = false;
    }
    if (reusable) {
        device.destroyImage(image);
        ImageMemoryReuse::Get().Park(allocator, allocation, size_bytes, memory_type);
    } else {
        vmaDestroyImage(allocator, image, allocation);
    }
    image = vk::Image{};
    allocation = {};
    reusable = false;
}

UniqueImage::~UniqueImage() {
    Release();
}

void UniqueImage::Destroy() {
    Release();
}

bool UniqueImage::CreateReusable(const vk::ImageCreateInfo& ci) {
    auto& reuse = ImageMemoryReuse::Get();
    vk::Image new_image{};
    if (device.createImage(&ci, nullptr, &new_image) != vk::Result::eSuccess) {
        return false;
    }
    const VkImage raw_image = static_cast<VkImage>(new_image);
    const vk::ImageMemoryRequirementsInfo2 info{.image = new_image};
    const auto chain =
        device.getImageMemoryRequirements2<vk::MemoryRequirements2, vk::MemoryDedicatedRequirements>(
            info);
    const auto& requirements = chain.get<vk::MemoryRequirements2>().memoryRequirements;
    if (chain.get<vk::MemoryDedicatedRequirements>().requiresDedicatedAllocation) {
        device.destroyImage(new_image);
        return false;
    }
    u32 type = 0;
    VkDeviceSize size = 0;
    VmaAllocation memory = reuse.Take(requirements.memoryTypeBits, requirements.size, type, size);
    const bool reused = memory != nullptr;
    if (!memory) {
        const VkMemoryRequirements raw_requirements = static_cast<VkMemoryRequirements>(requirements);
        const VmaAllocationCreateInfo alloc_ci = {
            .flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT,
            .usage = VMA_MEMORY_USAGE_UNKNOWN,
            .requiredFlags = 0,
            .preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
        };
        VmaAllocationInfo alloc_info{};
        if (vmaAllocateMemory(allocator, &raw_requirements, &alloc_ci, &memory, &alloc_info) !=
            VK_SUCCESS) {
            device.destroyImage(new_image);
            return false;
        }
        type = alloc_info.memoryType;
        size = alloc_info.size;
    }
    if (vmaBindImageMemory(allocator, memory, raw_image) != VK_SUCCESS) {
        device.destroyImage(new_image);
        reuse.Park(allocator, memory, size, type);
        return false;
    }
    if (!reused) {
        reuse.NoteNew(size);
    }
    image = new_image;
    allocation = memory;
    size_bytes = size;
    memory_type = type;
    reusable = true;
    BbStats::vk_image_bytes.fetch_add(size_bytes, std::memory_order_relaxed);
    return true;
}

bool UniqueImage::Create(const vk::ImageCreateInfo& image_ci, bool allow_failure) {
    this->image_ci = image_ci;
    ASSERT(!image);
    // engine: images of BB_VMA_DEDICATED_MB (4) or more get memory of their own, given back to
    // the driver when they are freed. In shared VMA blocks the texture collector's evictions left
    // holes (~0.9 GB on an RX 7800 XT) that a block only returns once wholly empty.
    static const vk::DeviceSize dedicated_from = [] {
        const char* env = std::getenv("BB_VMA_DEDICATED_MB");
        return vk::DeviceSize(env ? std::strtoull(env, nullptr, 10) : 4) << 20;
    }();
    VmaAllocationCreateFlags dedicated = 0;
    vk::DeviceSize memory_size = 0;
    if (device) {
        const vk::DeviceImageMemoryRequirements query{.pCreateInfo = &image_ci};
        memory_size = device.getImageMemoryRequirements(query).memoryRequirements.size;
        if (dedicated_from != 0 && memory_size >= dedicated_from) {
            dedicated = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
        }
    }
    // B4S BB_IMAGE_REUSE_MB: memory of its own from the reuse pool (or new, kept for it later).
    if (dedicated && device && ImageMemoryReuse::Get().Enabled() && CreateReusable(image_ci)) {
        return true;
    }

    const VkImageCreateInfo image_ci_unsafe = static_cast<VkImageCreateInfo>(image_ci);
    VkImage unsafe_image{};
    VmaAllocationInfo alloc_info{};
    VkResult result = VK_SUCCESS;
    VkResult last_failure = VK_SUCCESS;

    // engine: VMA's budget check, dedicated memory and the driver's allocation can each fail
    // transiently (Windows commit pressure, another process holding VRAM). Retry with fewer
    // constraints before giving up; a fatal assert here took down the whole GPU process on a
    // 1920x1080 video-out image even though 11 GiB of VRAM were free.
    const std::array<VmaAllocationCreateFlags, 3> attempts = {
        VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT | dedicated,
        dedicated,
        0,
    };
    for (size_t attempt = 0; attempt < attempts.size(); ++attempt) {
        const VmaAllocationCreateFlags flags = attempts[attempt];
        if (attempt != 0 && flags == attempts[attempt - 1]) {
            continue;
        }
        const VmaAllocationCreateInfo alloc_ci = {
            .flags = flags,
            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
            .requiredFlags = 0,
            .preferredFlags = 0,
            .pool = VK_NULL_HANDLE,
            .pUserData = nullptr,
        };
        unsafe_image = VK_NULL_HANDLE;
        allocation = VK_NULL_HANDLE;
        alloc_info = {};
        result = vmaCreateImage(allocator, &image_ci_unsafe, &alloc_ci, &unsafe_image,
                                &allocation, &alloc_info);
        if (result == VK_SUCCESS) {
            if (attempt != 0) {
                LOG_WARNING(Render_Vulkan,
                            "Image allocation succeeded on attempt {} (flags {:#x}) after {}",
                            attempt + 1, static_cast<u32>(flags),
                            vk::to_string(vk::Result{last_failure}));
            }
            image = vk::Image{unsafe_image};
            size_bytes = alloc_info.size;
            BbStats::vk_image_bytes.fetch_add(size_bytes, std::memory_order_relaxed);
            return true;
        }
        last_failure = result;
        LOG_WARNING(Render_Vulkan,
                    "Image allocation attempt {} failed ({}): {}x{}x{}, mips {}, layers {}, "
                    "format {}, usage {:#x}, flags {:#x}, dedicated {}, requested {} MiB",
                    attempt + 1, vk::to_string(vk::Result{result}), image_ci.extent.width,
                    image_ci.extent.height, image_ci.extent.depth, image_ci.mipLevels,
                    image_ci.arrayLayers, vk::to_string(image_ci.format),
                    static_cast<u32>(image_ci.usage), static_cast<u32>(flags),
                    static_cast<bool>(flags & VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT),
                    static_cast<unsigned long long>(memory_size >> 20));
    }

    // Keep the diagnostics that matter when every attempt failed. VMA's heap budgets include
    // the driver's current pressure; the requested size distinguishes a bad extent from OOM.
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
    vmaGetHeapBudgets(allocator, budgets.data());
    for (u32 heap = 0; heap < VK_MAX_MEMORY_HEAPS; ++heap) {
        if (budgets[heap].budget == 0 && budgets[heap].usage == 0) {
            continue;
        }
        LOG_ERROR(Render_Vulkan, "VMA heap {}: usage {} MiB, budget {} MiB", heap,
                  static_cast<unsigned long long>(budgets[heap].usage >> 20),
                  static_cast<unsigned long long>(budgets[heap].budget >> 20));
    }
    LOG_ERROR(Render_Vulkan,
              "Failed allocating image after {} attempts: {}x{}x{}, mips {}, layers {}, format "
              "{}, usage {:#x}, dedicated {}, requested {} MiB; using the 1x1 fallback",
              attempts.size(), image_ci.extent.width, image_ci.extent.height,
              image_ci.extent.depth, image_ci.mipLevels, image_ci.arrayLayers,
              vk::to_string(image_ci.format), static_cast<u32>(image_ci.usage),
              static_cast<bool>(dedicated), static_cast<unsigned long long>(memory_size >> 20));
    if (!allow_failure) {
        ASSERT_MSG(false, "Failed allocating image with error {}",
                   vk::to_string(vk::Result{result}));
    }
    image = vk::Image{};
    allocation = VK_NULL_HANDLE;
    size_bytes = 0;
    return false;
}

Image::Image(const Vulkan::Instance& instance, Vulkan::Runtime& runtime_,
             Common::SlotVector<ImageView>& slot_image_views_, const ImageInfo& info_,
             u32 mip_skip_, vk::Format transcode_)
    : guest_begin{info_.guest_address}, guest_end{info_.guest_address + info_.guest_size},
      info{info_}, runtime{&runtime_}, slot_image_views{&slot_image_views_} {
    BbStats::SysTimer timer{BbStats::t_image_create, BbStats::k_image_create_us};
    // An unsupported/unknown guest format (notably some system/font textures) used to
    // return here with `backing == nullptr`. FindView() then read backing->num_samples
    // and faulted at address 0. Give such images a real 1x1 RGBA8 backing instead.
    if (info.pixel_format == vk::Format::eUndefined || info.size.width == 0 ||
        info.size.height == 0 || info.resources.levels == 0 || info.resources.layers == 0) {
        LOG_WARNING(Render_Vulkan,
                    "Guest image {:#x}:{:#x} has no usable Vulkan format/size (format {}, {}x{}x{}, "
                    "L:{} A:{}), using the 1x1 fallback texture",
                    info.guest_address, info.guest_size, vk::to_string(info.pixel_format),
                    info.size.width, info.size.height, info.size.depth, info.resources.levels,
                    info.resources.layers);
        CreateFallback(instance);
        return;
    }

    image_uid = global_image_uid.Next();
    mip_hashes.resize(info.resources.levels);
    vk::ImageCreateFlags flags{vk::ImageCreateFlagBits::eMutableFormat |
                               vk::ImageCreateFlagBits::eExtendedUsage};
    if (info.props.is_volume) {
        flags |= vk::ImageCreateFlagBits::e2DArrayCompatible;
        if (instance.Is2dViewOf3dSupported()) {
            flags |= vk::ImageCreateFlagBits::e2DViewCompatibleEXT;
        }
    }
    if (info.props.is_block && instance.IsBlockTexelViewSupported()) {
        flags |= vk::ImageCreateFlagBits::eBlockTexelViewCompatible;
    }

    usage_flags = ImageUsageFlags(instance, info);
    format_features = FormatFeatureFlags(usage_flags);
    if (info.props.is_depth) {
        aspect_mask = vk::ImageAspectFlagBits::eDepth;
        if (info.props.has_stencil) {
            aspect_mask |= vk::ImageAspectFlagBits::eStencil;
        }
    }

    constexpr auto tiling = vk::ImageTiling::eOptimal;
    const auto supported_format = instance.GetSupportedFormat(info.pixel_format, format_features);
    if (supported_format == vk::Format::eUndefined) {
        LOG_WARNING(Render_Vulkan,
                    "Image {:#x}:{:#x} format {} is not supported by the device, using the 1x1 "
                    "fallback texture",
                    info.guest_address, info.guest_size, vk::to_string(info.pixel_format));
        CreateFallback(instance);
        return;
    }
    vk::PhysicalDeviceImageFormatInfo2 format_info{
        .format = supported_format,
        .type = ConvertImageType(info.type),
        .tiling = tiling,
        .usage = usage_flags,
        .flags = flags,
    };
    // engine: storage usage is speculative (see ImageUsageFlags). Drivers that refuse it for a
    // format (AMD's Windows driver for BC6H) get the image without it: creating the unsupported
    // combination anyway loses the device a few frames later.
    // B4S, 2026-12-09 (B4S_XCLIPSE_BC, bc_create.h): a BC format refused even so gets fewer flags the driver takes
    // (radv-xclipse refuses block texel views of the BC4-BC7 it decodes itself). The same queries as before
    // otherwise: BcCreate::Choose asks for the flags, then without storage, and only then for fewer flags.
    vk::Result format_result = vk::Result::eErrorFormatNotSupported;
    vk::SampleCountFlags format_samples = vk::SampleCountFlagBits::e1;
    const vk::ImageCreateFlags asked_flags = flags;
    const vk::ImageUsageFlags asked_usage = usage_flags;
    const BcCreate::Choice create = BcCreate::Choose(
        flags, usage_flags, info.props.is_block, TexMem::XclipseBcOn(),
        [&](vk::ImageCreateFlags try_flags, vk::ImageUsageFlags try_usage) {
            format_info.flags = try_flags;
            format_info.usage = try_usage;
            const auto properties = instance.GetPhysicalDevice().getImageFormatProperties2(format_info);
            format_result = properties.result;
            format_samples = properties.value.imageFormatProperties.sampleCounts;
            return format_result;
        });
    flags = create.flags;
    usage_flags = create.usage;
    format_info.flags = flags;
    format_info.usage = usage_flags;
    if (create.mode != BcCreate::Mode::Usual) {
        format_features = FormatFeatureFlags(usage_flags);
    }
    // B4S_XCLIPSE_BC: a BC format refused with every flag set is noted once the transcode below is decided.
    const bool bc_refused = create.mode == BcCreate::Mode::Refused && info.props.is_block && TexMem::XclipseBcOn();
    if (create.mode == BcCreate::Mode::Plain || bc_refused) {
        TexMem::NoteBcCreate(supported_format, format_info.type, asked_flags, asked_usage, create,
                             instance.IsFormatSupported(supported_format,
                                                        vk::FormatFeatureFlagBits2::eSampledImage));
    } else if (create.mode == BcCreate::Mode::Refused) {
        LOG_ERROR(Render_Vulkan, "image format {} type {} is not supported (flags {}, usage {})",
                  vk::to_string(supported_format), vk::to_string(format_info.type),
                  vk::to_string(format_info.flags), vk::to_string(format_info.usage));
    }
    supported_samples = format_result == vk::Result::eSuccess ? format_samples : vk::SampleCountFlagBits::e1;

    // B4S B4S_TEX_MEM (tex_mem.h): without the top mip_skip levels, the image's level 0 is the guest's
    // level mip_skip (the same size as the guest's at every level kept: (w >> s) >> l == w >> (s + l)).
    if (mip_skip_ >= info.resources.levels || info.props.is_volume) {
        mip_skip_ = 0;
    }
    mip_skip = static_cast<u8>(mip_skip_);
    // B4S, 2026-12-08 (B4S_BC_TRANSCODE, tex_mem.h): an EAC/ETC2 image in place of the BC one: only sampled and
    // filled by copies in that format, so no mutable format, no block texel views, no storage. The BC image's
    // flags, usage and format stay for the size the saving is counted against.
    const vk::ImageCreateFlags bc_flags = flags;
    const vk::ImageUsageFlags bc_usage = usage_flags;
    if (transcode_ != vk::Format::eUndefined) {
        constexpr vk::ImageUsageFlags transcode_usage = vk::ImageUsageFlagBits::eTransferSrc |
                                                        vk::ImageUsageFlagBits::eTransferDst |
                                                        vk::ImageUsageFlagBits::eSampled;
        const vk::PhysicalDeviceImageFormatInfo2 transcode_info{
            .format = transcode_,
            .type = ConvertImageType(info.type),
            .tiling = tiling,
            .usage = transcode_usage,
        };
        const auto transcode_props = instance.GetPhysicalDevice().getImageFormatProperties2(transcode_info);
        if (transcode_props.result == vk::Result::eSuccess &&
            info.resources.layers <= transcode_props.value.imageFormatProperties.maxArrayLayers &&
            info.size.width <= transcode_props.value.imageFormatProperties.maxExtent.width &&
            info.size.height <= transcode_props.value.imageFormatProperties.maxExtent.height) {
            transcode = transcode_;
            flags = {};
            usage_flags = transcode_usage;
            format_features = FormatFeatureFlags(usage_flags);
            supported_samples = vk::SampleCountFlagBits::e1;
        }
    }
    // B4S, 2026-12-09 (B4S_XCLIPSE_BC): a BC image with fewer flags (ImageView keeps its views to what they allow),
    // or one in a format the driver refuses outright (counted: no picture where it is sampled).
    bc_plain = create.mode == BcCreate::Mode::Plain && transcode == vk::Format::eUndefined;
    if (bc_refused && transcode == vk::Format::eUndefined) {
        TexMem::NoteBcRefusedImage(info);
    }
    const vk::ImageCreateInfo image_ci = {
        .flags = flags,
        .imageType = ConvertImageType(info.type),
        .format = transcode != vk::Format::eUndefined ? transcode : supported_format,
        .extent{
            .width = std::max(info.size.width >> mip_skip, 1u),
            .height = std::max(info.size.height >> mip_skip, 1u),
            .depth = info.size.depth,
        },
        .mipLevels = static_cast<u32>(info.resources.levels) - mip_skip,
        .arrayLayers = static_cast<u32>(info.resources.layers),
        .samples = LiverpoolToVK::NumSamples(info.num_samples, supported_samples),
        .tiling = tiling,
        .usage = usage_flags,
        .initialLayout = vk::ImageLayout::eUndefined,
    };

    backing = &backing_images.emplace_back();
    backing->num_samples = info.num_samples;
    backing->image = UniqueImage{instance.GetDevice(), instance.GetAllocator()};
    if (!backing->image.Create(image_ci, true)) {
        allocation_failed = true;
        LOG_ERROR(Render_Vulkan,
                  "Image {:#x}:{:#x} ({}x{}x{}, format {}) could not be allocated; using the "
                  "1x1 fallback",
                  info.guest_address, info.guest_size, info.size.width, info.size.height,
                  info.size.depth, vk::to_string(info.pixel_format));
        CreateFallback(instance);
        return;
    }
    if (mip_skip != 0) {
        // B4S B4S_TEX_MEM: the driver's size with every level, for the saving TexMem reports.
        vk::ImageCreateInfo full_ci = image_ci;
        full_ci.extent.width = info.size.width;
        full_ci.extent.height = info.size.height;
        full_ci.mipLevels = info.resources.levels;
        const vk::DeviceImageMemoryRequirements query{.pCreateInfo = &full_ci};
        const vk::DeviceSize full_size =
            instance.GetDevice().getImageMemoryRequirements(query).memoryRequirements.size;
        backing->image.full_bytes = std::max(full_size, backing->image.size_bytes);
        TexMem::NoteMade(backing->image.full_bytes, backing->image.size_bytes);
    }
    if (transcode != vk::Format::eUndefined) {
        // B4S, 2026-12-08 (B4S_BC_TRANSCODE): the driver's size of the same image in its BC format (as made
        // without the transcode), for the saving TexMem reports.
        vk::DeviceSize bc_size = 0;
        if (instance.IsFormatSupported(supported_format, vk::FormatFeatureFlagBits2::eSampledImage)) {
            vk::ImageCreateInfo bc_ci = image_ci;
            bc_ci.flags = bc_flags;
            bc_ci.usage = bc_usage;
            bc_ci.format = supported_format;
            const vk::DeviceImageMemoryRequirements query{.pCreateInfo = &bc_ci};
            bc_size = instance.GetDevice().getImageMemoryRequirements(query).memoryRequirements.size;
        }
        backing->image.bc_bytes = bc_size;
        backing->image.transcoded = true;
        TexMem::NoteTranscodeMade(bc_size, backing->image.size_bytes);
    }

    Vulkan::SetObjectName(instance.GetDevice(), GetImage(),
                          "Image {}x{}x{} {} {} {:#x}:{:#x} L:{} M:{} S:{} skip:{}{}{}", info.size.width,
                          info.size.height, info.size.depth, AmdGpu::NameOf(info.tile_mode),
                          vk::to_string(info.pixel_format), info.guest_address, info.guest_size,
                          info.resources.layers, info.resources.levels, info.num_samples,
                          mip_skip, transcode != vk::Format::eUndefined ? " as " : "",
                          transcode != vk::Format::eUndefined ? vk::to_string(transcode) : "");
}

Image::~Image() = default;

void Image::CreateFallback(const Vulkan::Instance& instance) {
    is_fallback = true;
    mip_skip = 0; // B4S B4S_TEX_MEM: the 1x1 has its one level
    transcode = vk::Format::eUndefined; // B4S, 2026-12-08: B4S_BC_TRANSCODE: the 1x1 is RGBA8
    bc_plain = false;                   // B4S, 2026-12-09: B4S_XCLIPSE_BC: nor a BC image
    transcode_wanted = false;

    // Keep the guest range so cache lookups still see the image where the guest asked
    // for it, but make every Vulkan-facing field describe a valid 1x1 RGBA8 texture.
    info.pixel_format = vk::Format::eR8G8B8A8Unorm;
    info.type = AmdGpu::ImageType::Color2D;
    info.size = {1, 1, 1};
    info.resources = {1, 1};
    info.num_bits = 32;
    info.num_samples = 1;
    info.pitch = 4;
    info.tile_mode = AmdGpu::TileMode::DisplayLinearAligned;
    info.array_mode = AmdGpu::ArrayMode::ArrayLinearAligned;
    info.props = {};
    info.meta_info = {};
    if (info.guest_size == 0) {
        info.guest_size = 4;
        guest_end = guest_begin + info.guest_size;
    }

    image_uid = global_image_uid.Next();
    mip_hashes.clear();
    mip_hashes.resize(1);
    usage_flags = vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst |
                  vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage |
                  vk::ImageUsageFlagBits::eColorAttachment;
    format_features = FormatFeatureFlags(usage_flags);
    aspect_mask = vk::ImageAspectFlagBits::eColor;
    supported_samples = vk::SampleCountFlagBits::e1;

    if (!backing) {
        backing = &backing_images.emplace_back();
    } else {
        backing->image.Destroy();
        backing->state = {};
        backing->subresource_states.clear();
        backing->image_view_infos.clear();
        backing->image_view_ids.clear();
        backing->last_view = 0;
    }
    backing->num_samples = 1;
    backing->image = UniqueImage{instance.GetDevice(), instance.GetAllocator()};
    const vk::ImageCreateInfo fallback_ci = {
        .imageType = vk::ImageType::e2D,
        .format = vk::Format::eR8G8B8A8Unorm,
        .extent = {.width = 1, .height = 1, .depth = 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = usage_flags,
        .initialLayout = vk::ImageLayout::eUndefined,
    };
    const bool created = backing->image.Create(fallback_ci, true);
    if (!created || !backing->image) {
        LOG_ERROR(Render_Vulkan, "Failed to create the 1x1 fallback texture for {:#x}:{:#x}",
                  info.guest_address, info.guest_size);
        return;
    }
    Vulkan::SetObjectName(instance.GetDevice(), backing->image.image,
                          "Fallback 1x1 RGBA8 {:#x}:{:#x}", info.guest_address, info.guest_size);
}

ImageView& Image::FindView(const ImageViewInfo& view_info, bool ensure_guest_samples) {
    // Defensive: older paths could construct an Image without a backing. Repair it
    // here instead of dereferencing 0x0 in the sample-count check below.
    if (!backing) {
        LOG_ERROR(Render_Vulkan, "Image {:#x}:{:#x} has no backing; creating the fallback",
                  info.guest_address, info.guest_size);
        CreateFallback(runtime->GetInstance());
    }
    if (!backing || !backing->image) {
        // The fallback allocation can fail too (host commit exhausted). Returning an invalid
        // view lets callers skip this texture instead of dereferencing a null Vulkan image.
        LOG_ERROR(Render_Vulkan, "Image {:#x}:{:#x} has no Vulkan image", info.guest_address,
                  info.guest_size);
        static ImageView invalid_view{};
        return invalid_view;
    }

    if (is_fallback) {
        // Invalid guest formats can also carry invalid view ranges/formats. Always use
        // the full 1x1 color view for the fallback image.
        if (backing->image_view_ids.empty() ||
            !slot_image_views->is_allocated(backing->image_view_ids.front())) {
            backing->image_view_infos.clear();
            backing->image_view_ids.clear();
            const ImageViewInfo fallback_info{};
            const auto view_id =
                slot_image_views->insert(runtime->GetInstance(), fallback_info, *this);
            backing->image_view_infos.emplace_back(fallback_info);
            backing->image_view_ids.emplace_back(view_id);
            backing->last_view = 0;
        }
        return (*slot_image_views)[backing->image_view_ids.front()];
    }

    if (ensure_guest_samples && backing->num_samples > 1 != info.num_samples > 1) {
        runtime->SetBackingSamples(this, info.num_samples);
    }
    const auto& view_infos = backing->image_view_infos;
    if (backing->last_view < view_infos.size() &&
        backing->last_view < backing->image_view_ids.size() &&
        slot_image_views->is_allocated(backing->image_view_ids[backing->last_view]) &&
        view_infos[backing->last_view] == view_info) {
        return (*slot_image_views)[backing->image_view_ids[backing->last_view]];
    }
    const auto it = std::ranges::find(view_infos, view_info);
    if (it != view_infos.end()) {
        backing->last_view = static_cast<u32>(std::distance(view_infos.begin(), it));
        if (backing->last_view >= backing->image_view_ids.size() ||
            !slot_image_views->is_allocated(backing->image_view_ids[backing->last_view])) {
            LOG_ERROR(Render_Vulkan, "Image {:#x}:{:#x} has an orphaned view info",
                      info.guest_address, info.guest_size);
            const auto view_id =
                slot_image_views->insert(runtime->GetInstance(), view_info, *this);
            // Replace the missing index rather than appending: view_infos and
            // image_view_ids are parallel arrays and must stay in lockstep.
            if (backing->last_view >= backing->image_view_ids.size()) {
                backing->image_view_ids.resize(backing->last_view + 1);
            }
            backing->image_view_ids[backing->last_view] = view_id;
            return (*slot_image_views)[view_id];
        }
        return (*slot_image_views)[backing->image_view_ids[backing->last_view]];
    }
    const auto view_id = slot_image_views->insert(runtime->GetInstance(), view_info, *this);
    backing->image_view_infos.emplace_back(view_info);
    backing->image_view_ids.emplace_back(view_id);
    return (*slot_image_views)[view_id];
}

namespace {
// B4S (BB_TBR_BARRIER): whether an access writes the image. The rasterizer passes a depth
// attachment's full access mask with a read-only layout too: no draw writes depth there (a
// writing draw gets a writable layout), so attachment writes in read-only layouts do not count.
bool WritesImage(vk::AccessFlags2 access, vk::ImageLayout layout) {
    using A = vk::AccessFlagBits2;
    if (layout == vk::ImageLayout::eDepthStencilReadOnlyOptimal ||
        layout == vk::ImageLayout::eDepthReadOnlyOptimal ||
        layout == vk::ImageLayout::eShaderReadOnlyOptimal) {
        access &= ~(A::eDepthStencilAttachmentWrite | A::eColorAttachmentWrite);
    }
    constexpr vk::AccessFlags2 writes = A::eTransferWrite | A::eShaderWrite |
                                        A::eShaderStorageWrite | A::eColorAttachmentWrite |
                                        A::eDepthStencilAttachmentWrite | A::eMemoryWrite |
                                        A::eHostWrite;
    return static_cast<bool>(access & writes);
}

// Whether reads at `stage` of types `access` are in what an earlier barrier made visible
// (`have`): eAllCommands holds every stage, eAllGraphics the graphics ones, eMemoryRead and
// eShaderRead their parts.
bool ReadsCovered(const Image::State& have, vk::PipelineStageFlags2 stage,
                  vk::AccessFlags2 access) {
    using S = vk::PipelineStageFlagBits2;
    using A = vk::AccessFlagBits2;
    if (!(have.pl_stage & S::eAllCommands)) {
        if (have.pl_stage & S::eAllGraphics) {
            stage &= ~(S::eAllGraphics | S::eDrawIndirect | S::eIndexInput |
                       S::eVertexAttributeInput | S::eVertexInput | S::eVertexShader |
                       S::eGeometryShader | S::eFragmentShader | S::eEarlyFragmentTests |
                       S::eLateFragmentTests | S::eColorAttachmentOutput);
        }
        if (stage & ~have.pl_stage) {
            return false;
        }
    }
    // Only reads: the writes left in `access` are nominal (WritesImage).
    access &= ~(A::eDepthStencilAttachmentWrite | A::eColorAttachmentWrite);
    if (have.access_mask & A::eMemoryRead) {
        return true;
    }
    if (have.access_mask & A::eShaderRead) {
        access &= ~(A::eShaderSampledRead | A::eShaderStorageRead);
    }
    return !(access & ~have.access_mask);
}
} // namespace

void Image::GetBarriers(Barriers& barriers, vk::ImageLayout dst_layout, vk::AccessFlags2 dst_mask,
                        vk::PipelineStageFlags2 dst_stage,
                        std::optional<SubresourceRange> subres_range) {
    auto& last_state = backing->state;
    auto& subresource_states = backing->subresource_states;
    // B4S B4S_TEX_MEM: the Vulkan image's levels; a range the caller gives in guest levels (a texture
    // view's) is moved onto them.
    const SubresourceExtent resources{HostLevels(), info.resources.layers};
    if (subres_range && mip_skip != 0) {
        const auto host = TexMem::HostLevelRange(subres_range->base.level, subres_range->extent.levels,
                                                 mip_skip, resources.levels);
        subres_range->base.level = host.base;
        subres_range->extent.levels = host.count;
    }

    // B4S (BB_TBR_BARRIER): a read after reads in the same layout. Once a barrier after the last
    // write made the data visible to its stages and access types, it needs no barrier (it is no
    // hazard). A barrier that is needed covers the earlier reads too (nothing wrote in between),
    // and the state keeps their stages for the next barrier's source: a read-only depth attachment
    // the same draws sample gets one barrier, not two per draw (each ending the render pass).
    // Returns true when `state` needed no barrier or got the widened one.
    const bool elide = Vulkan::Tbr::ElideBarriers();
    const auto read_after_read = [&](State& state, const vk::ImageSubresourceRange& range) {
        if (!elide || state.layout != dst_layout || WritesImage(state.access_mask, state.layout) ||
            WritesImage(dst_mask, dst_layout)) {
            return false;
        }
        if (ReadsCovered(state, dst_stage, dst_mask)) {
            Vulkan::Tbr::Count(Vulkan::Tbr::elided_barriers);
            return true;
        }
        barriers.emplace_back(vk::ImageMemoryBarrier2{
            .srcStageMask = state.pl_stage,
            .srcAccessMask = state.access_mask,
            .dstStageMask = dst_stage | state.pl_stage,
            .dstAccessMask = dst_mask | state.access_mask,
            .oldLayout = state.layout,
            .newLayout = dst_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = GetImage(),
            .subresourceRange = range,
        });
        state.access_mask |= dst_mask;
        state.pl_stage |= dst_stage;
        Vulkan::Tbr::Count(Vulkan::Tbr::widened_barriers);
        return true;
    };

    const bool needs_partial_transition =
        subres_range &&
        (subres_range->base != SubresourceBase{} || subres_range->extent != resources);
    const bool partially_transited = !subresource_states.empty();

    if (needs_partial_transition || partially_transited) {
        if (!partially_transited) {
            subresource_states.resize(resources.levels * resources.layers);
            std::fill(subresource_states.begin(), subresource_states.end(), last_state);
        }

        // In case of partial transition, we need to change the specified subresources only.
        // Otherwise all subresources need to be set to the same state so we can use a full
        // resource transition for the next time.
        // B4S, 2026-12-08: a range past the image is clamped to it, not left to the assert below. A POCO F4
        // (Adreno 650, bundled Turnip, 720p) stopped on "barrier for mip 1" of a one-mip D32S8 image 30 minutes
        // into play (tester log 20261208-095245), as on dev38 after 6.8 minutes.
        u32 mip_begin = 0, mip_end = resources.levels, layer_begin = 0, layer_end = resources.layers;
        if (needs_partial_transition) {
            mip_begin = std::min(subres_range->base.level, resources.levels);
            mip_end = std::min(subres_range->base.level + subres_range->extent.levels, resources.levels);
            layer_begin = std::min(subres_range->base.layer, resources.layers);
            layer_end = std::min(subres_range->base.layer + subres_range->extent.layers, resources.layers);
            if (mip_end - mip_begin != subres_range->extent.levels ||
                layer_end - layer_begin != subres_range->extent.layers) {
                static std::atomic<u32> clamped{0};
                if (clamped.fetch_add(1, std::memory_order_relaxed) < 8) {
                    LOG_WARNING(Render_Vulkan,
                                "Image {:#x} ({}, {} mips, {} layers): barrier for mips {}+{}, layers {}+{} "
                                "clamped to the image",
                                info.guest_address, vk::to_string(info.pixel_format), resources.levels,
                                resources.layers, subres_range->base.level, subres_range->extent.levels,
                                subres_range->base.layer, subres_range->extent.layers);
                }
            }
        }
        const auto mips = std::views::iota(mip_begin, mip_end);
        const auto layers = std::views::iota(layer_begin, layer_end);

        for (u32 mip : mips) {
            for (u32 layer : layers) {
                // NOTE: these loops may produce a lot of small barriers.
                // If this becomes a problem, we can optimize it by merging adjacent barriers.
                const auto subres_idx = mip * resources.layers + layer;
                // B4S, 2026-12-07: names the image (an SD 870 stopped here at 720p, ~6.7 minutes into a battle).
                ASSERT_MSG(subres_idx < subresource_states.size(),
                           "Image {:#x} ({}, {} mips, {} layers): barrier for mip {} layer {}",
                           info.guest_address, vk::to_string(info.pixel_format), resources.levels,
                           resources.layers, mip, layer);
                auto& state = subresource_states[subres_idx];

                constexpr auto write_flags = vk::AccessFlagBits2::eTransferWrite |
                                             vk::AccessFlagBits2::eShaderWrite |
                                             vk::AccessFlagBits2::eMemoryWrite;
                const bool is_write = static_cast<bool>(state.access_mask & write_flags);
                if (state.layout != dst_layout || state.access_mask != dst_mask || is_write) {
                    barriers.emplace_back(vk::ImageMemoryBarrier2{
                        .srcStageMask = state.pl_stage,
                        .srcAccessMask = state.access_mask,
                        .dstStageMask = dst_stage,
                        .dstAccessMask = dst_mask,
                        .oldLayout = state.layout,
                        .newLayout = dst_layout,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .image = GetImage(),
                        .subresourceRange{
                            .aspectMask = aspect_mask,
                            .baseMipLevel = mip,
                            .levelCount = 1,
                            .baseArrayLayer = layer,
                            .layerCount = 1,
                        },
                    });
                    state.layout = dst_layout;
                    state.access_mask = dst_mask;
                    state.pl_stage = dst_stage;
                }
            }
        }

        if (!needs_partial_transition) {
            subresource_states.clear();
        }
    } else { // Full resource transition
        constexpr auto write_flags = vk::AccessFlagBits2::eTransferWrite |
                                     vk::AccessFlagBits2::eShaderWrite |
                                     vk::AccessFlagBits2::eMemoryWrite;
        const bool is_write = static_cast<bool>(last_state.access_mask & write_flags);
        if (last_state.layout == dst_layout && last_state.access_mask == dst_mask && !is_write) {
            return;
        }
        // (Partial transitions keep the barriers they had: only whole images are tracked here.)
        if (read_after_read(last_state, vk::ImageSubresourceRange{
                                            .aspectMask = aspect_mask,
                                            .baseMipLevel = 0,
                                            .levelCount = VK_REMAINING_MIP_LEVELS,
                                            .baseArrayLayer = 0,
                                            .layerCount = VK_REMAINING_ARRAY_LAYERS,
                                        })) {
            return;
        }

        barriers.emplace_back(vk::ImageMemoryBarrier2{
            .srcStageMask = last_state.pl_stage,
            .srcAccessMask = last_state.access_mask,
            .dstStageMask = dst_stage,
            .dstAccessMask = dst_mask,
            .oldLayout = last_state.layout,
            .newLayout = dst_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = GetImage(),
            .subresourceRange{
                .aspectMask = aspect_mask,
                .baseMipLevel = 0,
                .levelCount = VK_REMAINING_MIP_LEVELS,
                .baseArrayLayer = 0,
                .layerCount = VK_REMAINING_ARRAY_LAYERS,
            },
        });
    }

    last_state.layout = dst_layout;
    last_state.access_mask = dst_mask;
    last_state.pl_stage = dst_stage;
}

} // namespace VideoCore
