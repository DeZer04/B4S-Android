// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/enum.h"
#include "common/incremental_id.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/image_view.h"

#include <deque>
#include <optional>
#include <boost/container/small_vector.hpp>
#include <boost/container/static_vector.hpp>

namespace Vulkan {
class Instance;
class Runtime;
} // namespace Vulkan

VK_DEFINE_HANDLE(VmaAllocation)
VK_DEFINE_HANDLE(VmaAllocator)

namespace VideoCore {

enum ImageFlagBits : u32 {
    Empty = 0,
    MaybeCpuDirty = 1 << 0, ///< The page this image is in was touched before the image address
    CpuDirty = 1 << 1,      ///< Contents have been modified from the CPU
    GpuDirty = 1 << 2, ///< Contents have been modified from the GPU (valid data in buffer cache)
    Dirty = MaybeCpuDirty | CpuDirty | GpuDirty,
    GpuModified = 1 << 3, ///< Contents have been modified from the GPU
    Registered = 1 << 6,  ///< True when the image is registered
    Picked = 1 << 7,      ///< Temporary flag to mark the image as picked
};
DECLARE_ENUM_FLAG_OPERATORS(ImageFlagBits)

struct UniqueImage {
    explicit UniqueImage() = default;
    explicit UniqueImage(vk::Device device, VmaAllocator allocator)
        : device{device}, allocator{allocator} {}
    ~UniqueImage();

    UniqueImage(const UniqueImage&) = delete;
    UniqueImage& operator=(const UniqueImage&) = delete;

    UniqueImage(UniqueImage&& other)
        : device{other.device}, allocator{std::exchange(other.allocator, VK_NULL_HANDLE)},
          allocation{std::exchange(other.allocation, VK_NULL_HANDLE)},
          image{std::exchange(other.image, VK_NULL_HANDLE)}, image_ci{std::move(other.image_ci)},
          size_bytes{std::exchange(other.size_bytes, 0)},
          reusable{std::exchange(other.reusable, false)}, memory_type{other.memory_type},
          full_bytes{std::exchange(other.full_bytes, 0)}, bc_bytes{std::exchange(other.bc_bytes, 0)},
          transcoded{std::exchange(other.transcoded, false)} {}
    UniqueImage& operator=(UniqueImage&& other) {
        if (this == &other) return *this;
        Destroy();
        device = other.device;
        image = std::exchange(other.image, VK_NULL_HANDLE);
        allocator = std::exchange(other.allocator, VK_NULL_HANDLE);
        allocation = std::exchange(other.allocation, VK_NULL_HANDLE);
        image_ci = std::move(other.image_ci);
        size_bytes = std::exchange(other.size_bytes, 0);
        reusable = std::exchange(other.reusable, false);
        memory_type = other.memory_type;
        full_bytes = std::exchange(other.full_bytes, 0);
        bc_bytes = std::exchange(other.bc_bytes, 0);
        transcoded = std::exchange(other.transcoded, false);
        return *this;
    }

    /// engine: allow_failure is set only for guest texture images, which can fall back to the
    /// 1x1 dummy. Host passes keep the original fatal assert on allocation failure.
    bool Create(const vk::ImageCreateInfo& image_ci, bool allow_failure = false);

    void Destroy();

    /// B4S BB_IMAGE_REUSE_MB: frees the image; its memory goes back to the reuse pool or the driver.
    void Release();
    /// B4S BB_IMAGE_REUSE_MB: an image with memory of its own made from the reuse pool's memory
    /// (or new memory that can go back to it). False: nothing made, the usual path follows.
    bool CreateReusable(const vk::ImageCreateInfo& image_ci);

    operator vk::Image() const {
        return image;
    }

    operator bool() const {
        return image;
    }

public:
    vk::Device device{};
    VmaAllocator allocator{};
    VmaAllocation allocation{};
    vk::Image image{};
    vk::ImageCreateInfo image_ci{};
    vk::DeviceSize size_bytes{};
    bool reusable = false; ///< B4S: memory bound by CreateReusable (not vmaCreateImage's)
    u32 memory_type = 0;   ///< B4S: its memory type (CreateReusable)
    /// B4S B4S_TEX_MEM (tex_mem.h): the driver's size of this image with all the guest's levels when it
    /// was made without its top ones (0: not reduced); counted out of TexMem's totals when it goes.
    vk::DeviceSize full_bytes = 0;
    /// B4S, 2026-12-08 (B4S_BC_TRANSCODE, tex_mem.h): an EAC/ETC2 image made in place of a BC one counts here the
    /// driver's size of the same image in its BC format (0: not transcoded, or no BC on the driver); counted out of
    /// TexMem's transcode totals when it goes.
    vk::DeviceSize bc_bytes = 0;
    bool transcoded = false; ///< B4S, 2026-12-08: an EAC/ETC2 image in place of a BC one (bc_bytes may be 0)
};

/// B4S BB_IMAGE_REUSE_MB: frees reuse-pool memory parked longer than BB_IMAGE_REUSE_S (called once a
/// frame by the texture collector; cheap when nothing is parked).
void ExpireParkedImageMemory();

struct Image {
    /// B4S B4S_TEX_MEM: `mip_skip` top levels of the guest's are left out of the Vulkan image
    /// (TexMem::SkipFor; only for images that are only ever sampled).
    /// B4S, 2026-12-08 (B4S_BC_TRANSCODE): `transcode`, an EAC/ETC2 format the BC image is made in instead
    /// (TexMem::TranscodeFor; only for images that are only ever sampled in their guest format).
    explicit Image(const Vulkan::Instance& instance, Vulkan::Runtime& runtime,
                   Common::SlotVector<ImageView>& slot_image_views, const ImageInfo& info,
                   u32 mip_skip = 0, vk::Format transcode = vk::Format::eUndefined);
    ~Image();

    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;

    Image(Image&&) = default;
    Image& operator=(Image&&) = default;

    bool Overlaps(VAddr overlap_cpu_addr, size_t overlap_size) const noexcept {
        const VAddr overlap_end = overlap_cpu_addr + overlap_size;
        const auto image_addr = info.guest_address;
        const auto image_end = info.guest_address + info.guest_size;
        return image_addr < overlap_end && overlap_cpu_addr < image_end;
    }

    vk::Image GetImage() const {
        // A failed/unsupported image used to leave `backing` null; every caller of
        // GetImage() then dereferenced address 0. Keep this accessor total so a
        // malformed texture can only produce a null Vulkan handle, never a host crash.
        return backing ? backing->image.image : vk::Image{};
    }

    vk::DeviceSize GetHostImageSize() const {
        return backing ? backing->image.size_bytes : 0;
    }

    bool HasBacking() const noexcept {
        return backing != nullptr && static_cast<bool>(backing->image);
    }

    /// B4S B4S_TEX_MEM: the Vulkan image's level count (info.resources.levels less mip_skip).
    u32 HostLevels() const noexcept {
        return info.resources.levels - mip_skip;
    }

    /// B4S, 2026-12-08: made without its top levels (B4S_TEX_MEM) or in EAC/ETC2 (B4S_BC_TRANSCODE): its contents
    /// are exactly guest memory's, and it is only ever sampled (TextureCache::PromoteImage for anything else).
    bool SampledOnly() const noexcept {
        return mip_skip != 0 || transcode != vk::Format::eUndefined;
    }

    bool IsTracked() {
        return track_addr != 0 && track_addr_end != 0;
    }

    bool SafeToDownload() const {
        return True(flags & ImageFlagBits::GpuModified) && False(flags & (ImageFlagBits::Dirty));
    }

    void AssociateDepth(ImageId depth_image_id, u64 depth_image_uid) {
        depth_id = depth_image_id;
        depth_uid = depth_image_uid;
    }

    void DisassociateDepth() {
        depth_id = {};
        depth_uid = {};
    }

    ImageView& FindView(const ImageViewInfo& view_info, bool ensure_guest_samples = true);

    using Barriers = boost::container::small_vector<vk::ImageMemoryBarrier2, 32>;
    void GetBarriers(Barriers& out_barriers, vk::ImageLayout dst_layout, vk::AccessFlags2 dst_mask,
                     vk::PipelineStageFlags2 dst_stage,
                     std::optional<SubresourceRange> subres_range = {});

public:
    struct BackingImage;
    // engine: fields every binding of the image reads, together ahead of the large ImageInfo
    // (they were spread over several cache lines: one miss each per texture per draw).
    ImageFlagBits flags = ImageFlagBits::Dirty;
    struct {
        u32 is_bound : 1;
        u32 is_target : 1;
        u32 needs_rebind : 1;
        u32 force_general : 1;
    } binding{};
    struct {
        u32 texture : 1;
        u32 storage : 1;
        u32 render_target : 1;
        u32 depth_target : 1;
        u32 vo_surface : 1;
    } usage{};
    bool scene_proxy = false; ///< bbport: SceneTargets holds a reduced-size proxy of it
    bool is_fallback = false; ///< bbport: invalid guest texture backed by a 1x1 RGBA8 dummy
    bool allocation_failed = false; ///< bbport: the requested image hit VMA OOM; retry/evict
    /// B4S B4S_TEX_MEM (tex_mem.h): guest levels not in the Vulkan image, whose level 0 is the guest's
    /// level mip_skip (0: every level). `info` keeps the guest's description; the image's own extent and
    /// level count are HostLevels() and info.size >> mip_skip. Such an image is only ever sampled: it is
    /// never GPU-written, copied, read back or bound as a target (TextureCache::PromoteImage first).
    u8 mip_skip = 0;
    /// B4S, 2026-12-08 (B4S_BC_TRANSCODE, tex_mem.h): the EAC/ETC2 format of the Vulkan image, made in place of the
    /// guest's BC format `info.pixel_format` (eUndefined: none). Its blocks are transcoded from the guest's on each
    /// upload (TileManager::TranscodeImage); a view in the guest format uses this one (ImageView). Such an image is
    /// only ever sampled in that format: anything else gets a BC image first (TextureCache::PromoteImage).
    vk::Format transcode = vk::Format::eUndefined;
    /// B4S, 2026-12-09 (B4S_XCLIPSE_BC, bc_create.h): a BC image the driver refused with the usual flags, made with
    /// fewer it takes (no storage, no extended usage, maybe no block texel views or mutable format: its create info
    /// says). Viewed only in formats those flags allow (ImageView), filled by buffer copies, never shader-written.
    bool bc_plain = false;
    /// B4S, 2026-12-09 (B4S_XCLIPSE_BC): made in BC only because its transcode shader was not ready yet, for a format
    /// the driver cannot sample: TextureCache::FindImage makes it again in EAC/ETC2 once the shader is there (once:
    /// an image promoted to BC for another use never has this set, so a promotion is never undone).
    bool transcode_wanted = false;
    VAddr track_addr = 0;
    VAddr track_addr_end = 0;
    VAddr guest_begin = 0; ///< info.guest_address
    VAddr guest_end = 0;   ///< info.guest_address + info.guest_size
    BackingImage* backing{};
    /// engine: gc tick of the last LRU touch; skips the LRU list (a cache miss) when current.
    mutable u64 lru_touched_tick = ~0ULL;
    u64 tick_accessed_last{};
    /// engine: scheduler tick of the last binding that lets the GPU write it (render or depth target,
    /// storage image); 0 never.
    u64 gpu_write_tick{};
    ImageId depth_id{};
    u64 depth_uid{};
    u64 image_uid{};

    ImageInfo info;
    Vulkan::Runtime* runtime;
    Common::SlotVector<ImageView>* slot_image_views;
    vk::ImageAspectFlags aspect_mask = vk::ImageAspectFlagBits::eColor;
    vk::SampleCountFlags supported_samples = vk::SampleCountFlagBits::e1;

    vk::ImageUsageFlags usage_flags;
    vk::FormatFeatureFlags2 format_features;
    struct State {
        vk::PipelineStageFlags2 pl_stage = vk::PipelineStageFlagBits2::eAllCommands;
        vk::AccessFlags2 access_mask = vk::AccessFlagBits2::eNone;
        vk::ImageLayout layout = vk::ImageLayout::eUndefined;
    };
    struct BackingImage {
        UniqueImage image;
        State state;
        std::vector<State> subresource_states;
        boost::container::small_vector<ImageViewInfo, 4> image_view_infos;
        boost::container::small_vector<ImageViewId, 4> image_view_ids;
        u32 last_view = 0; ///< bbport: index of the view FindView returned last
        u32 num_samples;
    };
    std::deque<BackingImage> backing_images;
    boost::container::static_vector<u64, 16> mip_hashes{};
    u64 lru_id{};
    u64 hash{};

private:
    /// engine: replace an unparseable/unsupported image with a valid 1x1 RGBA8 texture.
    /// Keeping a real backing means FindView/GetImage/GetBarriers cannot dereference null.
    void CreateFallback(const Vulkan::Instance& instance);

    static Common::IncrementalIdProvider<u64> global_image_uid;
};

} // namespace VideoCore
