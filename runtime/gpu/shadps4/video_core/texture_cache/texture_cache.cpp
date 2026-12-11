// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <cstdlib>
#include <string_view>

#include <xxhash.h>

#include "bbport_toggles.h"
#include "bbport_free_check.h"
#include "bbport_clobber.h"
#include "common/assert.h"
#include "common/debug.h"
#include "common/div_ceil.h"
#include "common/hash.h"
#include "common/scope_exit.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/page_manager.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h" // B4S_STENCIL_CHECK
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/texture_cache/overlap_resolution.h" // B4S: Razz's overlap loop
#include "video_core/texture_cache/tex_mem.h"            // B4S B4S_TEX_MEM
#include "video_core/texture_cache/texture_cache.h"
#include "video_core/texture_cache/tile_manager.h"

namespace VideoCore {

// B4S: defined in image_view.cpp (no header declares it); the overlap loop's locate step.
bool IsViewTypeCompatible(AmdGpu::ImageType view_type, AmdGpu::ImageType image_type);

static constexpr u64 PageShift = 12;
static constexpr u64 NumFramesBeforeRemoval = 32;

TextureCache::TextureCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                           Vulkan::Runtime& runtime_, AmdGpu::Liverpool* liverpool_,
                           BufferCache& buffer_cache_, PageManager& tracker_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, liverpool{liverpool_},
      buffer_cache{buffer_cache_}, tracker{tracker_}, blit_helper{instance, scheduler},
      tile_manager{instance, scheduler, runtime, buffer_cache.GetStreamBuffer()},
      readback_linear_images{EmulatorSettings.IsReadbackLinearImagesEnabled()} {

    // Create this before any early return: texture lookups must always have a valid
    // 1x1 fallback even on devices that cannot report memory usage.
    CreateFallbackTexture();
    // B4S B4S_TEX_MEM: the driver probe and the low-memory texture mode, before any guest image.
    TexMem::Init(instance);
    // B4S, 2026-12-08 (docs/research/permanent-freeze-2026-12-08.md, B4S_TRANSCODE_ASYNC): the transcode shaders the
    // mode uses, made on threads of their own from now on (not on this thread at their first upload).
    tile_manager.StartTranscodePipelines();

    u32 max_samplers = instance.GetMaxSamplerAllocationCount();
    trigger_gc_samplers = max_samplers * 3 / 4;
    pressure_gc_samplers = max_samplers * 7 / 8;
    critical_gc_samplers = max_samplers * 15 / 16;

    // Set up garbage collection parameters.
    if (!instance.CanReportMemoryUsage()) {
        trigger_gc_memory = 0;
        pressure_gc_memory = DEFAULT_PRESSURE_GC_MEMORY;
        critical_gc_memory = DEFAULT_CRITICAL_GC_MEMORY;
        return;
    }

    const s64 device_local_memory = static_cast<s64>(instance.GetTotalMemoryBudget());
    const s64 min_spacing_expected = device_local_memory - 1_GB;
    const s64 min_spacing_critical = device_local_memory - 512_MB;
    const s64 mem_threshold = std::min<s64>(device_local_memory, TARGET_GC_THRESHOLD);
    const s64 min_vacancy_expected = (6 * mem_threshold) / 10;
    const s64 min_vacancy_critical = (2 * mem_threshold) / 10;
    pressure_gc_memory = static_cast<u64>(
        std::max<u64>(std::min(device_local_memory - min_vacancy_expected, min_spacing_expected),
                      DEFAULT_PRESSURE_GC_MEMORY));
    critical_gc_memory = static_cast<u64>(
        std::max<u64>(std::min(device_local_memory - min_vacancy_critical, min_spacing_critical),
                      DEFAULT_CRITICAL_GC_MEMORY));
    trigger_gc_memory = static_cast<u64>((device_local_memory - mem_threshold) / 2);
}

TextureCache::~TextureCache() = default;

void TextureCache::CreateFallbackTexture() {
    if (fallback_image && fallback_image->HasBacking() && fallback_view_id &&
        fallback_views.is_allocated(fallback_view_id) &&
        fallback_views[fallback_view_id].IsValid()) {
        return;
    }

    // If a previous attempt produced a view with a null Vulkan handle, discard it
    // before trying again. The image itself is kept when its backing is valid.
    if (fallback_view_id && fallback_views.is_allocated(fallback_view_id) &&
        !fallback_views[fallback_view_id].IsValid()) {
        fallback_views.erase(fallback_view_id);
        fallback_view_id = {};
    }
    if (fallback_image && !fallback_image->HasBacking()) {
        fallback_image.reset();
        fallback_view_id = {};
    }

    if (!fallback_image) {
        ImageInfo info{};
        info.guest_address = 0;
        info.guest_size = 4;
        info.size = {1, 1, 1};
        info.resources = {1, 1};
        info.pixel_format = vk::Format::eR8G8B8A8Unorm;
        info.type = AmdGpu::ImageType::Color2D;
        info.num_bits = 32;
        info.num_samples = 1;
        info.pitch = 4;
        info.tile_mode = AmdGpu::TileMode::DisplayLinearAligned;
        info.array_mode = AmdGpu::ArrayMode::ArrayLinearAligned;
        fallback_image = std::make_unique<Image>(instance, runtime, fallback_views, info);
    }
    if (!fallback_image->HasBacking()) {
        LOG_ERROR(Render_Vulkan, "Failed to create the 1x1 fallback texture");
        return;
    }

    if (!fallback_view_id || !fallback_views.is_allocated(fallback_view_id)) {
        ImageViewInfo view_info{};
        view_info.type = AmdGpu::ImageType::Color2D;
        view_info.format = vk::Format::eR8G8B8A8Unorm;
        view_info.range = {};
        fallback_view_id = fallback_views.insert(instance, view_info, *fallback_image);
    }
    if (!fallback_view_id || !fallback_views.is_allocated(fallback_view_id) ||
        !fallback_views[fallback_view_id].IsValid()) {
        LOG_ERROR(Render_Vulkan, "Failed to create the 1x1 fallback texture view");
    }
}

std::string TextureCache::DescribeImagesIn(VAddr addr, u64 size) {
    std::unique_lock lock{mutex, std::try_to_lock}; // the caller may hold it already
    if (!lock.owns_lock()) {
        return " [images: not looked up]";
    }
    std::string out;
    int shown = 0;
    ForEachImageInRegion(addr, size, [&](ImageId, Image& image) {
        if (shown++ < 3) {
            out += fmt::format(" [image {:#x}+{:#x} {}x{} fmt {} tile {}{}{}]", image.info.guest_address,
                               image.info.guest_size, image.info.size.width,
                               image.info.size.height, u32(image.info.pixel_format),
                               u32(image.info.tile_mode), image.usage.render_target ? " RT" : "",
                               True(image.flags & ImageFlagBits::GpuModified) ? " gpu" : "");
        }
    });
    if (shown > 3) {
        out += fmt::format(" +{} more", shown - 3);
    }
    return out;
}

void TextureCache::ProcessDownloadImages() {
    // engine: called for every fence (~450 a frame): the lock only when something is queued.
    if (!downloads_queued.load(std::memory_order_acquire)) {
        return;
    }
    std::unique_lock lk{download_images_mutex};
    downloads_queued.store(false, std::memory_order_relaxed);
    for (const ImageId image_id : download_images) {
        DownloadImageMemory(image_id, true);
    }
    download_images.clear();
}

void TextureCache::DownloadImageMemory(ImageId image_id, bool sync) {
    if (!image_id || !slot_images.is_allocated(image_id)) {
        LOG_ERROR(Render_Vulkan, "DownloadImageMemory: invalid image id {}", image_id.index);
        return;
    }
    Image& image = slot_images[image_id];
    if (!image.backing || image.is_fallback || False(image.flags & ImageFlagBits::GpuModified)) {
        return;
    }
    if (image.SampledOnly()) {
        // B4S B4S_TEX_MEM, B4S_BC_TRANSCODE (2026-12-08): never GPU-written (PromoteImage first), so nothing to
        // write back.
        LOG_ERROR(Render_Vulkan, "DownloadImageMemory: {:#x} has no top mip levels or is transcoded; not read back",
                  image.info.guest_address);
        return;
    }
    const u32 download_size = image.info.pitch * image.info.size.height * image.info.size.depth *
                              image.info.resources.layers * (image.info.num_bits / 8);
    ASSERT(download_size <= image.info.guest_size);
    vk::BufferImageCopy image_copy = {
        .bufferOffset = 0,
        .bufferRowLength = image.info.pitch,
        .bufferImageHeight = image.info.size.height,
        .imageSubresource =
            {
                .aspectMask = image.info.props.is_depth ? vk::ImageAspectFlagBits::eDepth
                                                        : vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {image.info.size.width, image.info.size.height, image.info.size.depth},
    };
    // engine BB_GUEST_IN_PLACE: the GPU copies the image into the game's memory itself, in stream
    // order: before the fences that follow, no wait here and no CPU copy afterwards.
    if (GuestInPlace() && image.info.guest_address != 0) {
        const auto [arena, offset] =
            buffer_cache.ObtainBuffer(image.info.guest_address, download_size, true);
        if (buffer_cache.IsInPlace(image.info.guest_address, download_size)) {
            image_copy.bufferOffset = offset;
            runtime.DownloadImage(&image, arena, std::span{&image_copy, 1});
            return;
        }
    }
    const auto download =
        runtime.GetStagingPool().Request(download_size, MemoryType::HostCached, 16, !sync);
    const vk::BufferImageCopy image_download = {
        .bufferOffset = download.offset,
        .bufferRowLength = image.info.pitch,
        .bufferImageHeight = image.info.size.height,
        .imageSubresource =
            {
                .aspectMask = image.info.props.is_depth ? vk::ImageAspectFlagBits::eDepth
                                                        : vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {image.info.size.width, image.info.size.height, image.info.size.depth},
    };
    runtime.DownloadImage(&image, download.buffer, std::span{&image_download, 1});
    if (sync) {
        scheduler.Finish();
        download.Invalidate();
        BbFreeCheck::Check(image.info.guest_address, download_size, download.mapped,
                           BbFreeCheck::ImageDownload);
        BbClobber::NoteWrite(image.info.guest_address, 0, u32(download_size),
                             BbClobber::ImageDownload);
        Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(image.info.guest_address),
                                                  download.mapped, download_size);
        if (!WriteTracking()) {
            buffer_cache.InvalidateMemory(image.info.guest_address, download_size);
        }
    } else {
        scheduler.DeferPriorityOperation(
            [this, device_addr = image.info.guest_address, download, download_size] {
                download.Invalidate();
                BbFreeCheck::Check(device_addr, download_size, download.mapped,
                                   BbFreeCheck::ImageDownload);
                BbClobber::NoteWrite(device_addr, 0, u32(download_size), BbClobber::ImageDownload);
                Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(device_addr),
                                                          download.mapped, download_size);
                if (!WriteTracking()) {
                    buffer_cache.InvalidateMemory(device_addr, download_size);
                }
                runtime.GetStagingPool().FreeDeferred(download);
            });
    }
}

void TextureCache::MarkAsMaybeDirty(ImageId image_id, Image& image) {
    if (image.hash == 0) {
        // Initialize hash
        const u8* addr = std::bit_cast<u8*>(image.info.guest_address);
        image.hash = XXH3_64bits(addr, image.info.guest_size);
    }
    image.flags |= ImageFlagBits::MaybeCpuDirty;
    UntrackImage(image_id);
}

void TextureCache::InvalidateMemory(VAddr addr, size_t size) {
    std::scoped_lock lock{mutex};
    const auto pages_start = PageManager::GetPageAddr(addr);
    const auto pages_end = PageManager::GetNextPageAddr(addr + size - 1);
    ForEachImageInRegion(pages_start, pages_end - pages_start, [&](ImageId image_id, Image& image) {
        const auto image_begin = image.info.guest_address;
        const auto image_end = image.info.guest_address + image.info.guest_size;
        if (image.Overlaps(addr, size)) {
            // Modified region overlaps image, so the image was definitely accessed by this fault.
            // Untrack the image, so that the range is unprotected and the guest can write freely.
            image.flags |= ImageFlagBits::CpuDirty;
            PageManager::NoteImageFault(image.info.guest_address, image.info.guest_size,
                                        image.info.size.width, image.info.size.height,
                                        u32(image.info.pixel_format), u32(image.info.tile_mode));
            UntrackImage(image_id);
        } else if (pages_end < image_end) {
            // This page access may or may not modify the image.
            // We should not mark it as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            // Remove tracking from this page only.
            UntrackImageHead(image_id);
        } else if (image_begin < pages_start) {
            // This page access does not modify the image but the page should be untracked.
            // We should not mark this image as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            UntrackImageTail(image_id);
        } else {
            // Image begins and ends on this page so it can not receive any more invalidations.
            // We will check it's hash later to see if it really was modified.
            MarkAsMaybeDirty(image_id, image);
        }
    });
}

// engine BB_IMAGE_WATCH=addr (diagnostics): how the image at that address is used (first 300).
void TextureCache::WatchImage(const Image& image, const char* what) {
    static const u64 watched = [] {
        const char* env = std::getenv("BB_IMAGE_WATCH");
        return env ? std::strtoull(env, nullptr, 0) : 0ull;
    }();
    if (!watched || image.info.guest_address != watched) {
        return;
    }
    static std::atomic<u32> printed{0};
    if (printed.fetch_add(1) < 300) {
        std::printf("Image watch %#llx: %s, flags %#x\n", (unsigned long long)watched, what,
                    u32(image.flags));
    }
}

void TextureCache::InvalidateMemoryFromGPU(VAddr address, size_t max_size) {
    std::scoped_lock lock{mutex};
    // engine: only an image starting at `address` is affected, so the images over its first byte
    // are all there is to look at (the whole range was walked for every GPU write binding).
    ForEachImageInRegion(address, 1, [&](ImageId image_id, Image& image) {
        static const bool log = std::getenv("BB_IMAGE_SYNC_LOG") != nullptr;
        if (log) {
            static std::atomic<u32> printed{0};
            if (printed.fetch_add(1) < 200) {
                std::printf("Image sync: GPU write %#llx+%#llx over image %#llx %ux%u fmt %u flags %#x%s\n",
                            (unsigned long long)address, (unsigned long long)max_size,
                            (unsigned long long)image.info.guest_address, image.info.size.width,
                            image.info.size.height, u32(image.info.pixel_format), u32(image.flags),
                            image.info.guest_address == address ? "" : " (not at its start: kept)");
            }
        }
        // Only consider images that match base address.
        // TODO: Maybe also consider subresources
        if (image.info.guest_address != address) {
            return;
        }
        // Ensure image is reuploaded when accessed again.
        WatchImage(image, "GPU write (marked for refresh)");
        image.flags |= ImageFlagBits::GpuDirty;
    });
}

void TextureCache::UnmapMemory(VAddr cpu_addr, size_t size) {
    std::scoped_lock lk{mutex};

    ImageIds deleted_images;
    ForEachImageInRegion(cpu_addr, size, [&](ImageId id, Image&) { deleted_images.push_back(id); });
    for (const ImageId id : deleted_images) {
        // TODO: Download image data back to host.
        FreeImage(id);
    }
}

ImageId TextureCache::ResolveDepthOverlap(const ImageInfo& requested_info, BindingType binding,
                                          ImageId cache_image_id) {
    auto& cache_image = slot_images[cache_image_id];

    if (!cache_image.info.props.is_depth && !requested_info.props.is_depth) {
        return {};
    }

    const bool stencil_match =
        requested_info.props.has_stencil == cache_image.info.props.has_stencil;
    const bool bpp_match = requested_info.num_bits == cache_image.info.num_bits;

    // If an image in the cache has less slices we need to expand it
    bool recreate = cache_image.info.resources < requested_info.resources;

    switch (binding) {
    case BindingType::Texture:
        // The guest requires a depth sampled texture, but cache can offer only Rxf. Need to
        // recreate the image.
        recreate |= requested_info.props.is_depth && !cache_image.info.props.is_depth;
        break;
    case BindingType::Storage:
        // If the guest is going to use previously created depth as storage, the image needs to be
        // recreated. (TODO: Probably a case with linear rgba8 aliasing is legit)
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::RenderTarget:
        // Render target can have only Rxf format. If the cache contains only Dx[S8] we need to
        // re-create the image.
        ASSERT(!requested_info.props.is_depth);
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::DepthTarget:
        // The guest has requested previously allocated texture to be bound as a depth target.
        // In this case we need to convert Rx float to a Dx[S8] as requested
        recreate |= !cache_image.info.props.is_depth;

        // The guest is trying to bind a depth target and cache has it. Need to be sure that aspects
        // and bpp match
        recreate |= cache_image.info.props.is_depth && !(stencil_match && bpp_match);
        break;
    default:
        break;
    }

    if (recreate) {
        auto new_info = requested_info;
        new_info.resources = std::max(requested_info.resources, cache_image.info.resources);
        new_info.UpdateSize();
        // B4S B4S_TEX_MEM: a reduced texture holds only what guest memory has (and not all of it):
        // the new image uploads that instead of a copy. B4S, 2026-12-08: a transcoded one too (B4S_BC_TRANSCODE).
        const bool reduced = cache_image.SampledOnly();
        const auto new_image_id = InsertImage(new_info, false);
        RegisterImage(new_image_id);

        // Inherit image usage
        auto& new_image = slot_images[new_image_id];
        auto& old_image = slot_images[cache_image_id]; // B4S: after the insert (the slots may move)
        new_image.usage = old_image.usage;
        if (!reduced) {
            new_image.flags &= ~ImageFlagBits::Dirty;
        }
        // When creating a depth buffer through overlap resolution don't clear it on first use.
        new_image.info.meta_info.htile_clear_mask = 0;
        if (!reduced) {
            runtime.CopyColorAndDepth(&old_image, &new_image);
        }

        // Free the cache image.
        FreeImage(cache_image_id);
        return new_image_id;
    }

    // Will be handled by view
    return cache_image_id;
}

std::tuple<ImageId, int, int> TextureCache::ResolveOverlap(const ImageInfo& image_info,
                                                           BindingType binding,
                                                           ImageId cache_image_id,
                                                           ImageId merged_image_id) {
    auto& cache_image = slot_images[cache_image_id];
    const bool safe_to_delete =
        scheduler.CurrentTick() - cache_image.tick_accessed_last > NumFramesBeforeRemoval;

    // Equal address
    if (image_info.guest_address == cache_image.info.guest_address) {
        const u32 lhs_block_size = image_info.num_bits * image_info.num_samples;
        const u32 rhs_block_size = cache_image.info.num_bits * cache_image.info.num_samples;
        if (image_info.BlockDim() != cache_image.info.BlockDim() ||
            lhs_block_size != rhs_block_size) {
            // Very likely this kind of overlap is caused by allocation from a pool.
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        if (const auto depth_image_id = ResolveDepthOverlap(image_info, binding, cache_image_id)) {
            return {depth_image_id, -1, -1};
        }

        // Compressed view of uncompressed image with same block size.
        if (image_info.props.is_block && !cache_image.info.props.is_block) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        if (image_info.guest_size == cache_image.info.guest_size &&
            (image_info.type == AmdGpu::ImageType::Color3D ||
             cache_image.info.type == AmdGpu::ImageType::Color3D)) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        // The same single-level, single-layer image whose guest size differs only in the
        // tiler's padding: a pow2 flag that differs, or (Engine) the same metadata sized once
        // by the tiler from a texture descriptor (1920x1080 RGBA8 -> 0x7f8000, rows aligned to 8)
        // and once from the colour buffer's slice register (0x870000, macro-tile alignment of 64
        // rows). The two differ only for heights such as 1080 that are not a multiple of 64;
        // the cached image is the same surface.
        const bool padding_only =
            image_info.tile_mode == cache_image.info.tile_mode &&
            image_info.size == cache_image.info.size &&
            image_info.pitch == cache_image.info.pitch && image_info.resources.levels == 1 &&
            cache_image.info.resources.levels == 1 && image_info.resources.layers == 1 &&
            cache_image.info.resources.layers == 1 &&
            (image_info.props.is_pow2 != cache_image.info.props.is_pow2 ||
             image_info.type == cache_image.info.type);

        // Size and resources are less than or equal, use image view.
        if (image_info.pixel_format != cache_image.info.pixel_format ||
            image_info.guest_size <= cache_image.info.guest_size || padding_only) {
            auto result_id = merged_image_id ? merged_image_id : cache_image_id;
            const auto& result_image = slot_images[result_id];
            const bool is_compatible =
                IsVulkanFormatCompatible(result_image.info.pixel_format, image_info.pixel_format);
            return {is_compatible ? result_id : ImageId{}, -1, -1};
        }

        // Size and resources are greater, expand the image.
        if (image_info.type == cache_image.info.type &&
            image_info.resources > cache_image.info.resources) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        // Size is greater but resources are not, because the tiling mode is different.
        // Likely the address is reused for a image with a different tiling mode.
        if (image_info.tile_mode != cache_image.info.tile_mode) {
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        // Enhanced debug logging for unreachable case
        // Calculate expected size based on format and dimensions
        u64 expected_size =
            (static_cast<u64>(image_info.size.width) * static_cast<u64>(image_info.size.height) *
             static_cast<u64>(image_info.size.depth) * static_cast<u64>(image_info.num_bits) / 8);
        LOG_ERROR(Render_Vulkan,
                  "Unresolvable image overlap with equal memory address:\n"
                  "=== OLD IMAGE (cached) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  Last accessed:  tick {}\n"
                  "  Safe to delete: {}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== NEW IMAGE (requested) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== COMPARISON ===\n"
                  "  Same format:           {}\n"
                  "  Same type:             {}\n"
                  "  Same tile mode:        {}\n"
                  "  Same block size:       {}\n"
                  "  Same BlockDim:         {}\n"
                  "  Same pitch:            {}\n"
                  "  Same pow2:             {}\n"
                  "  Same alt tile:         {}\n"
                  "  Old resources <= new:  {} (old: {}, new: {})\n"
                  "  Old size <= new size:  {}\n"
                  "  Expected size (calc):  {} bytes\n"
                  "  Size ratio (new/expected): {:.2f}x\n"
                  "  Size ratio (new/old):  {:.2f}x\n"
                  "  Old vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  New vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  Merged image ID:       {}\n"
                  "  Binding type:          {}\n"
                  "  Current tick:          {}\n"
                  "  Age (ticks since last access): {}",

                  // Old image details
                  cache_image.info.guest_address, cache_image.info.guest_size,
                  vk::to_string(cache_image.info.pixel_format),
                  static_cast<int>(cache_image.info.type), cache_image.info.size.width,
                  cache_image.info.size.height, cache_image.info.size.depth, cache_image.info.pitch,
                  cache_image.info.resources.levels, cache_image.info.resources.layers,
                  cache_image.info.num_samples, static_cast<u32>(cache_image.info.tile_mode),
                  cache_image.info.num_bits, +cache_image.info.props.is_block,
                  cache_image.info.guest_size, cache_image.tick_accessed_last, safe_to_delete,
                  bool(cache_image.info.props.is_pow2), cache_image.info.alt_tile,

                  // New image details
                  image_info.guest_address, image_info.guest_size,
                  vk::to_string(image_info.pixel_format), static_cast<int>(image_info.type),
                  image_info.size.width, image_info.size.height, image_info.size.depth,
                  image_info.pitch, image_info.resources.levels, image_info.resources.layers,
                  image_info.num_samples, static_cast<u32>(image_info.tile_mode),
                  image_info.num_bits, image_info.props.is_block, image_info.guest_size,
                  bool(image_info.props.is_pow2), image_info.alt_tile,

                  // Comparison
                  (image_info.pixel_format == cache_image.info.pixel_format),
                  (image_info.type == cache_image.info.type),
                  (image_info.tile_mode == cache_image.info.tile_mode),
                  (image_info.num_bits == cache_image.info.num_bits),
                  (image_info.BlockDim() == cache_image.info.BlockDim()),
                  (image_info.pitch == cache_image.info.pitch),
                  (image_info.props.is_pow2 == cache_image.info.props.is_pow2),
                  (image_info.alt_tile == cache_image.info.alt_tile),
                  (cache_image.info.resources <= image_info.resources),
                  cache_image.info.resources.levels, image_info.resources.levels,
                  (cache_image.info.guest_size <= image_info.guest_size), expected_size,

                  // Size ratios
                  static_cast<double>(image_info.guest_size) / expected_size,
                  static_cast<double>(image_info.guest_size) / cache_image.info.guest_size,

                  // Difference between actual and expected sizes with percentages
                  static_cast<s64>(cache_image.info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(cache_image.info.guest_size) / expected_size - 1.0) * 100.0,

                  static_cast<s64>(image_info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(image_info.guest_size) / expected_size - 1.0) * 100.0,

                  merged_image_id.index, static_cast<int>(binding), scheduler.CurrentTick(),
                  scheduler.CurrentTick() - cache_image.tick_accessed_last);

        UNREACHABLE_MSG("Encountered unresolvable image overlap with equal memory address.");
    }

    // Right overlap, the image requested is a possible subresource of the image from cache.
    if (image_info.guest_address > cache_image.info.guest_address) {
        if (auto mip = image_info.MipOf(cache_image.info); mip >= 0) {
            if (auto slice = image_info.SliceOf(cache_image.info, mip); slice >= 0) {
                return {cache_image_id, mip, slice};
            }
        }

        // Image isn't a subresource but a chance overlap.
        if (safe_to_delete) {
            FreeImage(cache_image_id);
        }

        return {{}, -1, -1};
    } else {
        // Left overlap, the image from cache is a possible subresource of the image requested
        if (auto mip = cache_image.info.MipOf(image_info); mip >= 0) {
            if (auto slice = cache_image.info.SliceOf(image_info, mip); slice >= 0) {
                // We have a larger image created and a separate one, representing a subres of it
                // bound as render target. In this case we need to rebind render target.
                if (cache_image.binding.is_target) {
                    cache_image.binding.needs_rebind = 1u;
                    if (merged_image_id) {
                        GetImage(merged_image_id).binding.is_target = 1u;
                    }

                    FreeImage(cache_image_id);
                    return {merged_image_id, -1, -1};
                }

                // We need to have a larger, already allocated image to copy this one into
                if (merged_image_id) {
                    // B4S B4S_TEX_MEM: a reduced image holds only what guest memory has, which the
                    // other one has or uploads too: no copy from one, nor into one unless the GPU
                    // wrote the data (then the merged image gets all its levels first).
                    // B4S, 2026-12-08: the same for a transcoded image (B4S_BC_TRANSCODE).
                    const bool src_reduced = cache_image.SampledOnly();
                    const bool src_gpu = True(cache_image.flags & ImageFlagBits::GpuModified);
                    if (slot_images[merged_image_id].SampledOnly() && src_gpu && !src_reduced) {
                        merged_image_id = PromoteImage(merged_image_id, "a GPU-written mip into it");
                    }
                    if (!src_reduced && !slot_images[merged_image_id].SampledOnly()) {
                        runtime.CopyMip(&slot_images[cache_image_id], &slot_images[merged_image_id],
                                        mip, slice);
                    }
                    FreeImage(cache_image_id);
                }
            }
        }
    }

    return {merged_image_id, -1, -1};
}

ImageId TextureCache::InsertImage(const ImageInfo& info, bool allow_eviction, u32 mip_skip,
                                  vk::Format transcode) {
    ImageId image_id = slot_images.insert(instance, runtime, slot_image_views, info, mip_skip, transcode);
    if (!slot_images[image_id].allocation_failed || !allow_eviction) {
        return image_id;
    }

    LOG_WARNING(Render_Vulkan,
                "Image allocation failed for {:#x}:{:#x} ({}x{}, format {}); evicting cached "
                "textures and retrying",
                info.guest_address, info.guest_size, info.size.width, info.size.height,
                vk::to_string(info.pixel_format));
    // The image was just constructed: it is neither registered nor tracked and has no views,
    // so it can be destroyed directly instead of going through the deferred FreeImage path.
    slot_images.erase(image_id);
    EvictImagesForAllocation();
    image_id = slot_images.insert(instance, runtime, slot_image_views, info, mip_skip, transcode);
    if (slot_images[image_id].allocation_failed) {
        LOG_ERROR(Render_Vulkan,
                  "Image allocation still failed for {:#x}:{:#x} after eviction; using the 1x1 "
                  "fallback",
                  info.guest_address, info.guest_size);
    }
    return image_id;
}

void TextureCache::EvictImagesForAllocation() {
    size_t freed = 0;
    lru_cache.ForEachItemBelow(gc_tick, [&](ImageId image_id) {
        if (freed >= 64) {
            return true;
        }
        Image& image = slot_images[image_id];
        // Never free what the current submission may still read or write, the display
        // surfaces, or GPU-written data that exists only in the image.
        if (image.lru_touched_tick == gc_tick || image.usage.vo_surface ||
            image.binding.is_bound || image.binding.is_target || image.SafeToDownload()) {
            return false;
        }
        FreeImage(image_id);
        ++freed;
        return false;
    });
    if (freed == 0) {
        return;
    }
    LOG_WARNING(Render_Vulkan, "Evicted {} cached textures after an image allocation failure",
                freed);
    // DeleteImage defers the actual VMA free until the GPU has passed the current tick. Wait
    // here so the retry can use the memory instead of failing again.
    scheduler.Finish();
}

ImageId TextureCache::ExpandImage(const ImageInfo& info, ImageId image_id) {
    const auto new_image_id = InsertImage(info, false);
    RegisterImage(new_image_id);

    auto& src_image = slot_images[image_id];
    auto& new_image = slot_images[new_image_id];
    // B4S, 2026-12-09 (B4S_XCLIPSE_BC): in a BC format the driver cannot sample, made again in EAC/ETC2 by the next
    // texture binding that finds it, unless the copy below brings GPU-written data (FindImage's `remake`).
    new_image.transcode_wanted = TexMem::MustTranscode(info.pixel_format) &&
                                 TexMem::TranscodeFor(info) != vk::Format::eUndefined;

    RefreshImage(new_image);
    // B4S B4S_TEX_MEM: a reduced image holds only guest memory's data, uploaded just above.
    // B4S, 2026-12-08: so does a transcoded one (B4S_BC_TRANSCODE), whose blocks are not the guest's format.
    if (!src_image.SampledOnly()) {
        runtime.CopyImage(&src_image, &new_image);
    }

    if (src_image.binding.is_bound || src_image.binding.is_target) {
        src_image.binding.needs_rebind = 1u;
    }

    FreeImage(image_id);
    TrackImage(new_image_id);
    return new_image_id;
}

ImageId TextureCache::PromoteImage(ImageId image_id, const char* why, vk::Format transcode) {
    // A copy: the insert may move the slots, and it describes the new image.
    const ImageInfo info = slot_images[image_id].info;
    if (slot_images[image_id].mip_skip != 0) {
        TexMem::NotePromoted(info, why);
    }
    if (slot_images[image_id].transcode != vk::Format::eUndefined && transcode == vk::Format::eUndefined) {
        TexMem::NoteTranscodePromoted(info, why); // B4S, 2026-12-08: B4S_BC_TRANSCODE
    }
    if (slot_images[image_id].transcode == vk::Format::eUndefined && transcode != vk::Format::eUndefined) {
        TexMem::NoteBcRemade(info); // B4S, 2026-12-09: B4S_XCLIPSE_BC
    }
    const ImageId new_image_id = InsertImage(info, false, 0, transcode);
    RegisterImage(new_image_id);

    auto& old_image = slot_images[image_id];
    auto& new_image = slot_images[new_image_id];
    // Left dirty (as made): its first use uploads every level from guest memory and tracks it.
    new_image.usage = old_image.usage;
    new_image.tick_accessed_last = old_image.tick_accessed_last;
    if (old_image.binding.is_bound || old_image.binding.is_target) {
        // A binding of this draw resolved to it already: BindTextures' second pass finds again.
        old_image.binding.needs_rebind = 1u;
    }
    FreeImage(image_id);
    return new_image_id;
}

ImageId TextureCache::FindImage(ImageDesc& desc, bool exact_fmt) {
    const auto& info = desc.info;
    ASSERT(info.guest_address != 0);

    std::scoped_lock lock{mutex};
    // B4S B4S_TEX_MEM (tex_mem.h): only a plain sampled binding may use an image without its top mip
    // levels; anything else gets a full one (PromoteImage).
    const bool sample_reduced = desc.type == BindingType::Texture && desc.reducible;
    // B4S, 2026-12-09 (B4S_XCLIPSE_BC, tex_mem.h): a BC format the driver cannot sample (Samsung's Xclipse driver:
    // BC4-BC7) is EAC/ETC2 for every texture binding in its own format, texel loads and size queries included (the
    // same size and levels; only B4S_TEX_MEM's reduced images need normalized coordinates). False on every driver
    // that samples BC.
    const bool sample_any = info.props.is_block && desc.type == BindingType::Texture &&
                            !desc.view_info.is_storage && desc.view_info.format == info.pixel_format &&
                            TexMem::MustTranscode(info.pixel_format);
    // B4S, 2026-12-08 (B4S_BC_TRANSCODE, tex_mem.h): an EAC/ETC2 image serves such a binding only in the guest
    // format it was made for (its views take the EAC/ETC2 format in place of that one).
    const auto serves = [&](const Image& image) {
        return !image.SampledOnly() ||
               (sample_reduced && (image.transcode == vk::Format::eUndefined ||
                                   desc.view_info.format == image.info.pixel_format)) ||
               (sample_any && image.mip_skip == 0 && image.info.pixel_format == info.pixel_format);
    };
    // B4S, 2026-12-09 (B4S_XCLIPSE_BC): such an image made in BC only because its transcode shader was still being
    // made (B4S_TRANSCODE_ASYNC: Image::transcode_wanted) is made again in EAC/ETC2 from guest memory once the shader
    // is there, unless the GPU wrote it meanwhile.
    const auto remake = [&](const Image& image) {
        return sample_any && image.transcode_wanted && image.transcode == vk::Format::eUndefined &&
               image.mip_skip == 0 && !image.is_fallback && False(image.flags & ImageFlagBits::GpuModified) &&
               image.info.pixel_format == info.pixel_format && image.info.guest_address == info.guest_address &&
               image.info.guest_size == info.guest_size && image.info.size == info.size &&
               image.info.resources == info.resources && tile_manager.TranscodeReady(info.pixel_format);
    };

    u64 key_hash = info.guest_address ^ info.guest_size << 17 ^ u64(info.pixel_format) << 40 ^
                   u64(info.size.width) << 24 ^ info.size.height ^ u64(desc.type) << 58 ^
                   u64(exact_fmt) << 63;
    key_hash = (key_hash ^ key_hash >> 33) * 0xFF51AFD7ED558CCDull;
    key_hash = (key_hash ^ key_hash >> 33) * 0xC4CEB9FE1A85EC53ull;
    key_hash ^= key_hash >> 33;
    auto& cached = find_image_cache[key_hash % find_image_cache.size()];
    // An exact match stays valid while that image is registered with the same description;
    // resolved overlaps (views into other images) only until any image registration changes.
    const auto still_exact = [&] {
        if (cached.view_mip >= 0 || cached.view_slice >= 0 || !cached.image_id) {
            return false;
        }
        const Image& image = slot_images[cached.image_id];
        return True(image.flags & ImageFlagBits::Registered) &&
               image.info.guest_address == info.guest_address &&
               image.info.guest_size == info.guest_size && image.info.size == info.size &&
               image.info.pixel_format == info.pixel_format;
    };
    if ((cached.generation == registry_generation.load(std::memory_order_relaxed) || still_exact()) &&
        cached.address == info.guest_address &&
        cached.size == info.guest_size && cached.extent == info.size &&
        cached.format == info.pixel_format && cached.type == info.type &&
        cached.exact_fmt == exact_fmt && cached.binding == desc.type &&
        cached.levels == info.resources.levels && cached.layers == info.resources.layers &&
        !BbToggle::Disabled(BbToggle::FindImageCache) && serves(slot_images[cached.image_id]) &&
        !remake(slot_images[cached.image_id])) {
        Image& image = slot_images[cached.image_id];
        image.tick_accessed_last = scheduler.CurrentTick();
        TouchImage(image);
        if (cached.view_mip > 0) {
            desc.view_info.range.base.level = cached.view_mip;
        }
        if (cached.view_slice > 0) {
            desc.view_info.range.base.layer = cached.view_slice;
        }
        return cached.image_id;
    }

    ImageIds image_ids;
    ForEachImageInRegion(info.guest_address, info.guest_size,
                         [&](ImageId image_id, Image& image) { image_ids.push_back(image_id); });

    ImageId image_id{};

    // Check for a perfect match first
    for (const auto& cache_id : image_ids) {
        auto& cache_image = slot_images[cache_id];
        if (cache_image.info.guest_address != info.guest_address) {
            continue;
        }
        if (cache_image.info.guest_size != info.guest_size) {
            continue;
        }
        if (cache_image.info.size != info.size) {
            continue;
        }
        if (!IsVulkanFormatCompatible(cache_image.info.pixel_format, info.pixel_format) ||
            (cache_image.info.type != info.type && info.size != Extent3D{1, 1, 1})) {
            continue;
        }
        if (exact_fmt && info.pixel_format != cache_image.info.pixel_format) {
            continue;
        }
        image_id = cache_id;
    }

    // Try to resolve overlaps (if any)
    int view_mip{-1};
    int view_slice{-1};
    if (!image_id) {
        // B4S, 2026-12-01: the overlap loop of razzconnect/basara4-native-pc (Razz), commit 2101b12
        // (its fix 3e2a466, "cutscene double picture"), GPL-2.0-or-later: overlap_resolution.h.
        // The old loop reset the view at every iteration, so a later iteration's -1 ("no new
        // location") turned a request at mip 1/2 of a chain into level 0 of it, depending on the
        // order of the overlapping images: a random double picture in cutscenes.
        const OverlapLoopResult overlap = RunOverlapLoop(
            std::span<const ImageId>{image_ids.data(), image_ids.size()},
            [&](ImageId cache_id, ImageId merged_id) {
                const auto& merged_info = merged_id ? slot_images[merged_id].info : info;
                return ResolveOverlap(merged_info, desc.type, cache_id, merged_id);
            },
            [&](ImageId candidate_id) -> std::pair<s32, s32> {
                // As ResolveOverlap's right overlap, for the request itself.
                const ImageInfo& candidate = slot_images[candidate_id].info;
                if (!IsViewTypeCompatible(info.type, candidate.type)) {
                    return {-1, -1};
                }
                const s32 mip = info.MipOf(candidate);
                return {mip, mip >= 0 ? info.SliceOf(candidate, mip) : -1};
            });
        image_id = overlap.image_id;
        view_mip = overlap.view_mip;
        view_slice = overlap.view_slice;
    }

    if (image_id) {
        Image& image_resolved = slot_images[image_id];
        if (exact_fmt && info.pixel_format != image_resolved.info.pixel_format) {
            // Cannot reuse this image as we need the exact requested format.
            image_id = {};
        } else if (image_resolved.info.resources < info.resources) {
            // The image was clearly picked up wrong.
            FreeImage(image_id);
            image_id = {};
            LOG_WARNING(Render_Vulkan, "Image overlap resolve failed");
        } else if (!serves(image_resolved)) {
            // B4S B4S_TEX_MEM: written, a target, read by texel or size, ...: every level, from guest
            // memory (the same description, so the view found above still holds).
            // B4S, 2026-12-08 (B4S_BC_TRANSCODE): also a transcoded image sampled in another format.
            // B4S, 2026-12-09 (B4S_XCLIPSE_BC): a reduced image of a format the driver cannot sample, wanted by a
            // texture binding in its own format, gets every level in EAC/ETC2 (once its shader is there).
            const vk::Format wanted = sample_any && image_resolved.info.pixel_format == info.pixel_format
                                          ? TexMem::TranscodeFor(image_resolved.info)
                                          : vk::Format::eUndefined;
            const bool ready = wanted != vk::Format::eUndefined && tile_manager.TranscodeReady(info.pixel_format);
            image_id = PromoteImage(image_id,
                                    desc.type != BindingType::Texture ? "bound other than as a texture"
                                    : !sample_reduced                 ? "texel loads, size queries or offsets"
                                                                      : "sampled in another format",
                                    ready ? wanted : vk::Format::eUndefined);
            slot_images[image_id].transcode_wanted = wanted != vk::Format::eUndefined && !ready;
        } else if (remake(image_resolved)) {
            // B4S, 2026-12-09 (B4S_XCLIPSE_BC): the same description, so the view found above still holds.
            image_id = PromoteImage(image_id, "its transcode shader is ready", TexMem::TranscodeFor(image_resolved.info));
        }
    }
    // Create and register a new image
    if (!image_id) {
        // B4S, 2026-12-08 (B4S_BC_TRANSCODE): in EAC/ETC2 when sampled in its own BC format, and (B4S_TRANSCODE_ASYNC,
        // docs/research/permanent-freeze-2026-12-08.md) once the driver has made that kind's shader: no compile here.
        // B4S, 2026-12-09 (B4S_XCLIPSE_BC): for any texture binding in its own format when the driver cannot sample
        // the BC format (sample_any).
        vk::Format transcode = (sample_reduced && desc.view_info.format == info.pixel_format) || sample_any
                                   ? TexMem::TranscodeFor(info)
                                   : vk::Format::eUndefined;
        bool transcode_wanted = false;
        if (transcode != vk::Format::eUndefined && !tile_manager.TranscodeReady(info.pixel_format)) {
            transcode = vk::Format::eUndefined;
            transcode_wanted = sample_any; // B4S_XCLIPSE_BC: made again once the shader is there
        }
        image_id = InsertImage(info, true, sample_reduced ? TexMem::SkipFor(info) : 0, transcode);
        slot_images[image_id].transcode_wanted = transcode_wanted;
        RegisterImage(image_id);
        // B4S: the new image is the request itself: no location from an overlap dropped above.
        view_mip = -1;
        view_slice = -1;
    }

    Image& image = slot_images[image_id];
    image.tick_accessed_last = scheduler.CurrentTick();
    TouchImage(image);

    // If the image requested is a subresource of the image from cache record its location.
    if (view_mip > 0) {
        desc.view_info.range.base.level = view_mip;
    }
    if (view_slice > 0) {
        desc.view_info.range.base.layer = view_slice;
    }

    cached = FindImageCacheEntry{
        .address = info.guest_address,
        .size = info.guest_size,
        .extent = info.size,
        .format = info.pixel_format,
        .type = info.type,
        .exact_fmt = exact_fmt,
        .binding = desc.type,
        .levels = info.resources.levels,
        .layers = info.resources.layers,
        .generation = registry_generation.load(std::memory_order_relaxed),
        .image_id = image_id,
        .view_mip = view_mip,
        .view_slice = view_slice,
    };
    return image_id;
}

ImageId TextureCache::FindImageFromRange(VAddr address, size_t size, bool ensure_valid) {
    ImageIds image_ids;
    ForEachImageInRegion(address, size, [&](ImageId image_id, Image& image) {
        if (image.info.guest_address != address) {
            return;
        }
        if (ensure_valid && !image.SafeToDownload()) {
            return;
        }
        // B4S B4S_TEX_MEM: never the source or target of the buffer-aliasing copies and clears (its
        // data is guest memory's, and it lacks levels): those take their usual path instead.
        // B4S, 2026-12-08: nor a transcoded one (B4S_BC_TRANSCODE: its blocks are not the guest's format).
        if (image.SampledOnly()) {
            return;
        }
        image_ids.push_back(image_id);
    });
    if (image_ids.size() == 1) {
        // Sometimes image size might not exactly match with requested buffer size
        // If we only found 1 candidate image use it without too many questions.
        return image_ids.back();
    }
    if (!image_ids.empty()) {
        for (s32 i = 0; i < image_ids.size(); ++i) {
            if (!image_ids[i] || !slot_images.is_allocated(image_ids[i])) {
                continue;
            }
            Image& image = slot_images[image_ids[i]];
            if (image.info.guest_size == size) {
                return image_ids[i];
            }
        }
        LOG_WARNING(Render_Vulkan,
                    "Failed to find exact image match for copy addr={:#x}, size={:#x}", address,
                    size);
    }
    return {};
}

ImageView& TextureCache::FindTexture(ImageId image_id, const ImageDesc& desc, ViewMemo* memo,
                                     bool refresh) {
    if (!image_id || !slot_images.is_allocated(image_id)) {
        LOG_ERROR(Render_Vulkan, "FindTexture: invalid image id {}", image_id.index);
        return GetFallbackView();
    }
    Image& image = slot_images[image_id];
    if (!image.backing) {
        LOG_ERROR(Render_Vulkan, "FindTexture: image {:#x}:{:#x} has no backing",
                  image.info.guest_address, image.info.guest_size);
        return GetFallbackView();
    }
    WatchImage(image, refresh ? "texture (refresh)" : "texture (no refresh)");
    if (desc.type == BindingType::Storage) {
        image.flags |= ImageFlagBits::GpuModified;
        image.gpu_write_tick = scheduler.CurrentTick();
        if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8) &&
            image.info.guest_address != 0) {
            std::unique_lock lk{download_images_mutex};
            download_images.emplace(image_id);
            downloads_queued.store(true, std::memory_order_release);
        }
    }
    if (refresh) {
        UpdateImage(image_id);
    }
    if (memo && !BbToggle::Disabled(BbToggle::TextureViewMemo)) {
        if (memo->image_id == image_id && memo->backing == image.backing && memo->view_id &&
            slot_image_views.is_allocated(memo->view_id) &&
            slot_image_views[memo->view_id].IsValid()) {
            return slot_image_views[memo->view_id];
        }
        ImageView& view = image.FindView(desc.view_info);
        if (!view.IsValid()) {
            LOG_ERROR(Render_Vulkan, "FindTexture: image {:#x}:{:#x} produced an invalid view",
                      image.info.guest_address, image.info.guest_size);
            return GetFallbackView();
        }
        const auto& ids = image.backing->image_view_ids;
        if (ids.empty()) {
            LOG_ERROR(Render_Vulkan, "FindTexture: image {:#x}:{:#x} has no view ids",
                      image.info.guest_address, image.info.guest_size);
            return GetFallbackView();
        }
        const u32 last = image.backing->last_view;
        const bool last_is_view =
            last < ids.size() && slot_image_views.is_allocated(ids[last]) &&
            &slot_image_views[ids[last]] == &view;
        const bool back_is_allocated = slot_image_views.is_allocated(ids.back());
        memo->image_id = image_id;
        memo->backing = image.backing;
        memo->view_id = last_is_view ? ids[last]
                                     : (back_is_allocated ? ids.back() : ImageViewId{});
        return view;
    }
    ImageView& view = image.FindView(desc.view_info);
    if (!view.IsValid()) {
        LOG_ERROR(Render_Vulkan, "FindTexture: image {:#x}:{:#x} produced an invalid view",
                  image.info.guest_address, image.info.guest_size);
        return GetFallbackView();
    }
    return view;
}

ImageView& TextureCache::FindRenderTarget(ImageId image_id, const ImageDesc& desc) {
    if (!image_id || !slot_images.is_allocated(image_id)) {
        LOG_ERROR(Render_Vulkan, "FindRenderTarget: invalid image id {}", image_id.index);
        return GetFallbackView();
    }
    Image& image = slot_images[image_id];
    if (!image.backing) {
        LOG_ERROR(Render_Vulkan, "FindRenderTarget: image {:#x}:{:#x} has no backing",
                  image.info.guest_address, image.info.guest_size);
        return GetFallbackView();
    }
    WatchImage(image, "render target");
    image.flags |= ImageFlagBits::GpuModified;
    image.gpu_write_tick = scheduler.CurrentTick();
    if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8)) {
        std::unique_lock lk{download_images_mutex};
        download_images.emplace(image_id);
        downloads_queued.store(true, std::memory_order_release);
    }
    image.usage.render_target = 1u;
    UpdateImage(image_id);

    // Register meta data for this color buffer
    if (desc.info.meta_info.cmask_addr) {
        surface_metas.emplace(desc.info.meta_info.cmask_addr,
                              MetaDataInfo{.type = MetaType::CMask});
        image.info.meta_info.cmask_addr = desc.info.meta_info.cmask_addr;
    }

    if (desc.info.meta_info.fmask_addr) {
        surface_metas.emplace(desc.info.meta_info.fmask_addr,
                              MetaDataInfo{.type = MetaType::FMask});
        image.info.meta_info.fmask_addr = desc.info.meta_info.fmask_addr;
    }

    ImageView& view = image.FindView(desc.view_info, false);
    if (!view.IsValid()) {
        LOG_ERROR(Render_Vulkan, "FindRenderTarget: image {:#x}:{:#x} produced an invalid view",
                  image.info.guest_address, image.info.guest_size);
        return GetFallbackView();
    }
    return view;
}

ImageView& TextureCache::FindDepthTarget(ImageId image_id, const ImageDesc& desc) {
    if (!image_id || !slot_images.is_allocated(image_id)) {
        LOG_ERROR(Render_Vulkan, "FindDepthTarget: invalid image id {}", image_id.index);
        return GetFallbackView();
    }
    Image& image = slot_images[image_id];
    if (!image.backing) {
        LOG_ERROR(Render_Vulkan, "FindDepthTarget: image {:#x}:{:#x} has no backing",
                  image.info.guest_address, image.info.guest_size);
        return GetFallbackView();
    }
    WatchImage(image, "depth target");
    image.flags |= ImageFlagBits::GpuModified;
    image.gpu_write_tick = scheduler.CurrentTick();
    image.usage.depth_target = 1u;
    UpdateImage(image_id);

    // Register meta data for this depth buffer
    if (desc.info.meta_info.htile_addr) {
        surface_metas.emplace(desc.info.meta_info.htile_addr,
                              MetaDataInfo{.type = MetaType::HTile,
                                           .clear_mask = image.info.meta_info.htile_clear_mask});
        image.info.meta_info.htile_addr = desc.info.meta_info.htile_addr;
    }

    // If there is a stencil attachment, link depth and stencil.
    if (desc.info.stencil_addr != 0) {
        ImageId stencil_id{};
        ForEachImageInRegion(desc.info.stencil_addr, desc.info.stencil_size,
                             [&](ImageId image_id, Image& image) {
                                 if (image.info.guest_address == desc.info.stencil_addr) {
                                     stencil_id = image_id;
                                 }
                             });
        if (!stencil_id) {
            ImageInfo info{};
            info.guest_address = desc.info.stencil_addr;
            info.guest_size = desc.info.stencil_size;
            info.size = desc.info.size;
            stencil_id = slot_images.insert(instance, runtime, slot_image_views, info);
            RegisterImage(stencil_id);
        }
        Image& stencil_image = slot_images[stencil_id];
        TouchImage(stencil_image);
        stencil_image.AssociateDepth(image_id, image.image_uid);
    }

    ImageView& view = image.FindView(desc.view_info, false);
    if (!view.IsValid()) {
        LOG_ERROR(Render_Vulkan, "FindDepthTarget: image {:#x}:{:#x} produced an invalid view",
                  image.info.guest_address, image.info.guest_size);
        return GetFallbackView();
    }
    return view;
}

// B4S, 2026-12-11 (B4S_STENCIL_CHECK, docs/research/xclipse-depth-mips-2026-12-11.md). FindDepthTarget links the image
// that starts at a depth target's stencil address to that target, and BindTextures then gives every texture binding
// of that image the depth-stencil image with the binding's own view (upstream: a stencil read). A texture of the game
// that only shares the address was sampled as the depth target: a 10-level (battle, Yukimura and Naotora) or 3-level
// (cutscenes) view of a 1-level 1920x1080 D32S8 image, also in a format of another texel size, since this path skips
// FindImage's texel-size check. On radv-xclipse (Galaxy S26) the GPU then took ~780 ms a frame; Adreno and Mali logs
// with the same views kept their frame rate. A binding that cannot be a stencil read keeps its own image.
//   strict (default): the view's levels and layers are the depth-stencil image's, and its format is one a view of it
//                     takes (its own, or depth/stencil-compatible for an image with that aspect);
//   levels:           only the levels and layers;
//   0 / off:          every binding is redirected, as before.
ImageId TextureCache::AssociatedDepthFor(Image& image, const ImageViewInfo& view) {
    const ImageId depth_id = GetAssociatedDepth(image);
    if (!depth_id) {
        return {};
    }
    static const int mode = [] {
        const char* env = std::getenv("B4S_STENCIL_CHECK");
        const std::string_view v = env ? env : "";
        return (v == "0" || v == "off") ? 0 : v == "levels" ? 1 : 2;
    }();
    if (mode == 0) {
        return depth_id;
    }
    const Image& depth = slot_images[depth_id];
    const u32 levels = depth.HostLevels();
    const u32 layers = depth.info.resources.layers;
    const bool fits = view.range.base.level + view.range.extent.levels <= levels &&
                      view.range.base.layer + view.range.extent.layers <= layers;
    const bool has_depth = static_cast<bool>(depth.aspect_mask & vk::ImageAspectFlagBits::eDepth);
    const bool has_stencil = static_cast<bool>(depth.aspect_mask & vk::ImageAspectFlagBits::eStencil);
    const bool format_ok =
        mode == 1 || view.format == depth.info.pixel_format ||
        (has_depth && Vulkan::LiverpoolToVK::IsFormatDepthCompatible(view.format)) ||
        (has_stencil && Vulkan::LiverpoolToVK::IsFormatStencilCompatible(view.format));
    if (fits && format_ok) {
        return depth_id;
    }
    // One line per texture/depth pair in a row, at most 8; `n` counts every refused binding.
    static std::atomic<u32> refused{0};
    static std::atomic<u32> logged{0};
    static std::atomic<u64> last_pair{0};
    const u32 n = refused.fetch_add(1, std::memory_order_relaxed) + 1;
    const u64 pair = image.info.guest_address ^ (depth.info.guest_address << 1);
    if (last_pair.exchange(pair, std::memory_order_relaxed) != pair &&
        logged.fetch_add(1, std::memory_order_relaxed) < 8) {
        const char* why = !fits && !format_ok ? "levels/layers and format" : !fits ? "levels/layers" : "format";
        LOG_WARNING(Render_Vulkan,
                    "Stencil read refused (B4S_STENCIL_CHECK={}, {}): texture {:#x} ({}, {}x{}, {} levels) "
                    "viewed as {} levels {}+{} layers {}+{} is at the stencil address of depth target {:#x} "
                    "({}, {}x{}, {} levels); sampled as itself (binding {})",
                    mode == 2 ? "strict" : "levels", why, image.info.guest_address,
                    vk::to_string(image.info.pixel_format), image.info.size.width, image.info.size.height,
                    image.info.resources.levels, vk::to_string(view.format), view.range.base.level,
                    view.range.extent.levels, view.range.base.layer, view.range.extent.layers,
                    depth.info.guest_address, vk::to_string(depth.info.pixel_format), depth.info.size.width,
                    depth.info.size.height, levels, n);
    }
    return {};
}

void TextureCache::RefreshImage(Image& image) {
    WatchImage(image, "refresh entered");
    if (image.is_fallback || !image.backing) {
        // The fallback 1x1 has no guest data to upload; reading the guest range would
        // just re-enter the invalid texture path.
        image.flags &= ~ImageFlagBits::Dirty;
        return;
    }
    if (False(image.flags & ImageFlagBits::Dirty) || image.info.num_samples > 1) {
        return;
    }
    BbStats::SysTimer timer{BbStats::t_refresh, BbStats::k_refresh_us};

    RENDERER_TRACE;
    TRACE_HINT(fmt::format("{:x}:{:x}", image.info.guest_address, image.info.guest_size));

    if (True(image.flags & ImageFlagBits::MaybeCpuDirty) &&
        False(image.flags & ImageFlagBits::CpuDirty)) {
        // The image size should be less than page size to be considered MaybeCpuDirty
        // So this calculation should be very uncommon and reasonably fast
        // For now we'll just check up to 64 first pixels
        const auto addr = std::bit_cast<u8*>(image.info.guest_address);
        const u32 w = std::min(image.info.size.width, u32(8));
        const u32 h = std::min(image.info.size.height, u32(8));

        const u32 s_w = image.info.props.is_block ? Common::DivCeil(w, 4u) : w;
        const u32 s_h = image.info.props.is_block ? Common::DivCeil(h, 4u) : h;
        const u32 size = s_w * s_h * (image.info.num_bits / 8);
        const u64 hash = XXH3_64bits(addr, size);
        if (image.hash == hash) {
            image.flags &= ~ImageFlagBits::MaybeCpuDirty;
            return;
        }
        image.hash = hash;
    }

    const u32 num_layers = image.info.resources.layers;
    const u32 num_mips = image.info.resources.levels;
    const bool is_gpu_modified = True(image.flags & ImageFlagBits::GpuModified);
    const bool is_gpu_dirty = True(image.flags & ImageFlagBits::GpuDirty);
    static const bool sync_log = std::getenv("BB_IMAGE_SYNC_LOG") != nullptr;
    if (sync_log && is_gpu_dirty) {
        static std::atomic<u32> printed{0};
        if (printed.fetch_add(1) < 100) {
            std::printf("Image sync: refresh of %#llx (%ux%u) from memory the GPU wrote, flags %#x\n",
                        (unsigned long long)image.info.guest_address, image.info.size.width,
                        image.info.size.height, u32(image.flags));
        }
    }

    if (sync_log) {
        // BB_IMAGE_SYNC_LOG: the images refreshed most per 5 s (any reason), with their flags.
        struct Refreshes {
            u64 count = 0, bytes = 0;
            u32 width = 0, height = 0, format = 0, tiling = 0, flags = 0;
        };
        static std::mutex refresh_mutex;
        static std::unordered_map<VAddr, Refreshes> refreshes;
        static auto window_start = std::chrono::steady_clock::now();
        std::scoped_lock lk{refresh_mutex};
        auto& r = refreshes[image.info.guest_address];
        r = {r.count + 1,
             r.bytes + image.info.guest_size,
             image.info.size.width,
             image.info.size.height,
             u32(image.info.pixel_format),
             u32(image.info.tile_mode),
             r.flags | u32(image.flags)};
        if (const auto now = std::chrono::steady_clock::now();
            now - window_start >= std::chrono::seconds(5)) {
            std::vector<std::pair<VAddr, Refreshes>> top(refreshes.begin(), refreshes.end());
            std::ranges::sort(top, std::greater{}, [](const auto& e) { return e.second.bytes; });
            std::string text;
            for (size_t i = 0; i < std::min<size_t>(top.size(), 5); ++i) {
                const auto& [address, e] = top[i];
                text += fmt::format(" {:#x} {}x{} fmt {} tile {}: {}x {:.0f} MB flags {:#x};",
                                    address, e.width, e.height, e.format, e.tiling, e.count,
                                    e.bytes / 1e6, e.flags);
            }
            std::printf("Image refreshes (5 s, %zu images):%s\n", refreshes.size(), text.c_str());
            refreshes.clear();
            window_start = now;
        }
    }
    BbStats::image_upload_bytes.fetch_add(image.info.guest_size, std::memory_order_relaxed);
    boost::container::small_vector<vk::BufferImageCopy, 14> image_copies;
    // B4S B4S_TEX_MEM: an image without its top mip_skip levels takes the guest's levels from
    // mip_skip on, into its levels from 0 (the same sizes); the top ones stay in guest memory only.
    for (u32 m = image.mip_skip; m < num_mips; m++) {
        const u32 width = std::max(image.info.size.width >> m, 1u);
        const u32 height = std::max(image.info.size.height >> m, 1u);
        const u32 depth =
            image.info.props.is_volume ? std::max(image.info.size.depth >> m, 1u) : 1u;
        const auto [mip_size, mip_pitch, mip_height, mip_offset] = image.info.mips_layout[m];

        // Protect GPU modified resources from accidental CPU reuploads.
        if (is_gpu_modified && !is_gpu_dirty) {
            const u8* addr = std::bit_cast<u8*>(image.info.guest_address);
            const u64 hash = XXH3_64bits(addr + mip_offset, mip_size);
            if (image.mip_hashes[m] == hash) {
                continue;
            }
            image.mip_hashes[m] = hash;
        }

        const u32 extent_width = mip_pitch ? std::min(mip_pitch, width) : width;
        const u32 extent_height = mip_height ? std::min(mip_height, height) : height;
        image_copies.push_back({
            .bufferOffset = mip_offset,
            .bufferRowLength = mip_pitch,
            .bufferImageHeight = mip_height,
            .imageSubresource{
                .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                .mipLevel = m - image.mip_skip,
                .baseArrayLayer = 0,
                .layerCount = num_layers,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {extent_width, extent_height, depth},
        });
    }

    WatchImage(image, image_copies.empty() ? "refresh: nothing to copy" : "refresh: uploading");
    if (image_copies.empty()) {
        image.flags &= ~ImageFlagBits::Dirty;
        return;
    }

    // B4S (BB_TBR_STATS): the "other" end at libmain+0xb67088 in the 2026-12-02 Osaka run was most
    // likely this one (inferred: once a frame, like the one CPU-written texture uploaded a frame).
    scheduler.EndRendering(Vulkan::Tbr::PassEnd::ImageUpload);

    const auto [in_buffer, in_offset] =
        buffer_cache.ObtainBufferForImage(image.info.guest_address, image.info.guest_size);
    auto detiled = tile_manager.DetileImage(in_buffer, in_offset, image.info);
    if (image.transcode != vk::Format::eUndefined) {
        // B4S, 2026-12-08 (B4S_BC_TRANSCODE, tex_mem.h): the detiled BC blocks become EAC/ETC2 blocks in a buffer of
        // the same size and layout, so the copies stay as they are; the top mips a reduced image leaves out are
        // not converted.
        detiled = tile_manager.TranscodeImage(
            detiled.first, detiled.second, image.info,
            image.mip_skip != 0 ? image.info.mips_layout[image.mip_skip].offset : 0);
    }
    const auto [buffer, offset] = detiled;
    for (auto& copy : image_copies) {
        copy.bufferOffset += offset;
    }

    runtime.UploadImage(&image, buffer, image_copies);
}

vk::Sampler TextureCache::GetSampler(const AmdGpu::Sampler& sampler,
                                     AmdGpu::BorderColorBuffer border_color_base,
                                     const bool is_depth, float extra_lod_bias, u64* serial) {
    // Compare and plain uses of one S# need separate samplers; so do extra LOD biases.
    const u64 hash = HashCombine(HashCombine(XXH3_64bits(&sampler, sizeof(sampler)), is_depth),
                                 u64(std::bit_cast<u32>(extra_lod_bias)));

    std::scoped_lock lock{samplers_mutex};
    const auto [it, new_sampler] = samplers.try_emplace(hash, instance, sampler, border_color_base,
                                                        is_depth, extra_lod_bias);
    if (new_sampler) {
        samplers.at(hash).lru_id = sampler_lru_cache.Insert(hash, gc_tick);
    } else {
        sampler_lru_cache.Touch(it->second.lru_id, gc_tick);
    }
    if (serial) {
        *serial = it->second.Serial();
    }
    return it->second.Handle();
}

void TextureCache::RegisterImage(ImageId image_id) {
    BbStats::images_registered.fetch_add(1, std::memory_order_relaxed);
    Image& image = slot_images[image_id];
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered),
               "Trying to register an already registered image");
    image.flags |= ImageFlagBits::Registered;
    ++registry_generation;
    total_used_memory += Common::AlignUp(image.info.guest_size, 1024);
    BbStats::live_image_bytes.fetch_add(Common::AlignUp(image.info.guest_size, 1024),
                                        std::memory_order_relaxed);
    BbStats::live_images.fetch_add(1, std::memory_order_relaxed);
    image.lru_id = lru_cache.Insert(image_id, gc_tick);
    image.lru_touched_tick = gc_tick;
    ForEachPage(image.info.guest_address, image.info.guest_size,
                [this, image_id](u64 page) { page_table[page].push_back(image_id); });
}

void TextureCache::UnregisterImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    ASSERT_MSG(True(image.flags & ImageFlagBits::Registered),
               "Trying to unregister an already unregistered image");
    image.flags &= ~ImageFlagBits::Registered;
    ++registry_generation;
    lru_cache.Free(image.lru_id);
    total_used_memory -= Common::AlignUp(image.info.guest_size, 1024);
    BbStats::live_image_bytes.fetch_sub(Common::AlignUp(image.info.guest_size, 1024),
                                        std::memory_order_relaxed);
    BbStats::live_images.fetch_sub(1, std::memory_order_relaxed);
    ForEachPage(image.info.guest_address, image.info.guest_size, [this, image_id](u64 page) {
        const auto page_it = page_table.find(page);
        if (page_it == nullptr) {
            UNREACHABLE_MSG("Unregistering unregistered page=0x{:x}", page << PageShift);
            return;
        }
        auto& image_ids = *page_it;
        const auto vector_it = std::ranges::find(image_ids, image_id);
        if (vector_it == image_ids.end()) {
            ASSERT_MSG(false, "Unregistering unregistered image in page=0x{:x}", page << PageShift);
            return;
        }
        image_ids.erase(vector_it);
    });
}

void TextureCache::TrackImage(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_begin == image.track_addr && image_end == image.track_addr_end) {
        return;
    }

    if (!image.IsTracked()) {
        // Re-track the whole image
        image.track_addr = image_begin;
        image.track_addr_end = image_end;
        tracker.UpdatePageWatchers<1>(image_begin, image.info.guest_size);
    } else {
        if (image_begin < image.track_addr) {
            TrackImageHead(image_id);
        }
        if (image.track_addr_end < image_end) {
            TrackImageTail(image_id);
        }
    }
}

void TextureCache::TrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    if (image_begin == image.track_addr) {
        return;
    }
    ASSERT(image.track_addr != 0 && image_begin < image.track_addr);
    const auto size = image.track_addr - image_begin;
    image.track_addr = image_begin;
    tracker.UpdatePageWatchers<1>(image_begin, size);
}

void TextureCache::TrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_end == image.track_addr_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0 && image.track_addr_end < image_end);
    const auto addr = image.track_addr_end;
    const auto size = image_end - image.track_addr_end;
    image.track_addr_end = image_end;
    tracker.UpdatePageWatchers<1>(addr, size);
}

void TextureCache::UntrackImage(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!image.IsTracked()) {
        return;
    }
    const auto addr = image.track_addr;
    const auto size = image.track_addr_end - image.track_addr;
    image.track_addr = 0;
    image.track_addr_end = 0;
    if (size != 0) {
        tracker.UpdatePageWatchers<false>(addr, size);
    }
}

void TextureCache::UntrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    const auto image_begin = image.info.guest_address;
    if (!image.IsTracked() || image_begin < image.track_addr) {
        return;
    }
    const auto addr = tracker.GetNextPageAddr(image_begin);
    const auto size = addr - image_begin;
    image.track_addr = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers<false>(image_begin, size);
}

void TextureCache::UntrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (!image.IsTracked() || image.track_addr_end < image_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0);
    const auto addr = tracker.GetPageAddr(image_end);
    const auto size = image_end - addr;
    image.track_addr_end = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers<false>(addr, size);
}

namespace {
/// B4S: IdleImageStats, written by the collector every 5 s.
std::atomic<u64> idle_clean_bytes{0}, idle_gpu_bytes{0}, idle_images{0};
} // Anonymous namespace

void IdleImageStats(u64& clean_bytes, u64& gpu_bytes, u64& images) {
    clean_bytes = idle_clean_bytes.load(std::memory_order_relaxed);
    gpu_bytes = idle_gpu_bytes.load(std::memory_order_relaxed);
    images = idle_images.load(std::memory_order_relaxed);
}

void TextureCache::GarbageCollectImages() {
    if (instance.CanReportMemoryUsage()) {
        total_used_memory = instance.GetDeviceMemoryUsage();
        // engine: on integrated GPUs (Steam Deck) the usage covers system-memory heaps holding
        // much more than images (buffers backing guest memory), and the startup budget left
        // ~1 GB after its 8 GB system reserve: usage stayed above the critical mark, so the
        // collector evicted images used two or three frames ago on every submission and wrote
        // GPU-written ones back. Compare with the driver's current budget instead.
        // BB_GC_BUDGET_MB=N: this rule with a fixed budget on any GPU (tests on a desktop).
        static const u64 forced_budget = [] {
            const char* env = std::getenv("BB_GC_BUDGET_MB");
            return env ? std::strtoull(env, nullptr, 10) << 20 : 0;
        }();
        if (instance.IsIntegrated() || forced_budget) {
            const u64 budget = forced_budget ? forced_budget : instance.GetDeviceMemoryBudgetNow();
            if (budget != 0) {
                trigger_gc_memory = budget / 10 * 7;
                pressure_gc_memory = budget / 100 * 85;
                critical_gc_memory = budget / 100 * 95;
                MemGovern::driver_budget.store(budget, std::memory_order_relaxed); // B4S B4S_MEM_ADAPT
            }
        }
    }
    BbStats::gc_used_bytes.store(total_used_memory, std::memory_order_relaxed);
    BbStats::gc_trigger_bytes.store(trigger_gc_memory, std::memory_order_relaxed);
    BbStats::gc_critical_bytes.store(critical_gc_memory, std::memory_order_relaxed);
    // engine: gc_tick (one per guest submission, hundreds a second) at each of the last 64
    // seconds, for ages in seconds. The usage compared is all of our VRAM, not only images: on a
    // discrete GPU it stays over the trigger, where an age of 16 ticks (~3 frames) evicted every
    // texture briefly off screen and uploaded it again. Below the pressure mark an image goes
    // once unused for BB_GC_IDLE_SECONDS (20): the textures of an area left behind.
    const u64 second = u64(std::chrono::duration_cast<std::chrono::seconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count());
    if (second != gc_second) {
        gc_second = second;
        // engine: the driver's budget for our process, once a second: near it the collector evicts
        // by submissions (as before 0.5) rather than keeping textures for seconds (NoteVramShort).
        if (instance.CanReportMemoryUsage() && !instance.IsIntegrated()) {
            const u64 budget = instance.GetDeviceMemoryBudgetNow();
            if (budget != 0 && total_used_memory >= budget / 100 * 92 &&
                vram_short_until.load(std::memory_order_relaxed) < second + 2) {
                vram_short_until.store(second + 2, std::memory_order_relaxed);
            }
        }
        BbStats::coarse_second.store(u32(second), std::memory_order_relaxed);
        gc_tick_at_second[second % gc_tick_at_second.size()] = gc_tick;
        TexMem::Report(second); // B4S B4S_TEX_MEM: every 10 s in the low mode
    }
    static const u64 idle_seconds = [] {
        const char* env = std::getenv("BB_GC_IDLE_SECONDS");
        return std::clamp<u64>(env ? std::strtoull(env, nullptr, 10) : 20, 1, 63);
    }();
    // B4S B4S_MEM_ADAPT (docs/research/memory-adaptive.md): the memory governor's shorter idle time while the system
    // is short (2 s at the least: an image drawn this frame or the last ones is never this old).
    const u64 governed_idle = MemGovern::idle_seconds.load(std::memory_order_relaxed);
    const u64 idle_now = governed_idle ? std::min(idle_seconds, std::max<u64>(governed_idle, 2)) : idle_seconds;
    // B4S (docs/research/memory-footprint.md): every 5 s, the images unused for that long ("Memory split":
    // what the idle rule could free, and the GPU-written ones it keeps).
    if (second != idle_count_second && second % 5 == 0) {
        idle_count_second = second;
        const u64 tick = gc_tick_at_second[(second - idle_seconds) % gc_tick_at_second.size()];
        u64 clean = 0, gpu = 0, count = 0;
        std::scoped_lock lock{mutex};
        lru_cache.ForEachItemBelow(tick, [&](ImageId image_id) {
            const auto& image = slot_images[image_id];
            (image.SafeToDownload() ? gpu : clean) += image.GetHostImageSize();
            ++count;
            return false;
        });
        idle_clean_bytes.store(clean, std::memory_order_relaxed);
        idle_gpu_bytes.store(gpu, std::memory_order_relaxed);
        idle_images.store(count, std::memory_order_relaxed);
    }
    // B4S B4S_GC_IDLE_MB=<MiB> (default 0: off): the idle rule (images unused for BB_GC_IDLE_SECONDS, not
    // GPU-written) from that much device memory in use on. On a phone the driver's budget put the trigger
    // at ~3.4 GB, above everything the game uses (~1.3 GB), so nothing was ever collected; the pressure and
    // critical marks stay the driver's.
    static const u64 idle_trigger = [] {
        const char* env = std::getenv("B4S_GC_IDLE_MB");
        const u64 mb = env ? std::strtoull(env, nullptr, 10) : 0;
        if (mb) {
            std::printf("Texture cache: images unused for the idle time are freed from %llu MiB of device "
                        "memory on (B4S_GC_IDLE_MB)\n",
                        static_cast<unsigned long long>(mb));
        }
        return mb << 20;
    }();
    if (idle_trigger && idle_trigger < trigger_gc_memory) {
        trigger_gc_memory = idle_trigger;
        BbStats::gc_trigger_bytes.store(trigger_gc_memory, std::memory_order_relaxed);
    }
    // B4S B4S_MEM_ADAPT: the governor's budget moves the idle rule's start down (70 % of it), for this call only. The
    // budget is never taken below the usage / 0.8: its pressure mark (85 %) stays above the usage, so the governor
    // alone never makes the collector write GPU-written images back or evict by submissions.
    u64 trigger_now = trigger_gc_memory;
    if (const u64 governed = MemGovern::texture_budget.load(std::memory_order_relaxed)) {
        const u64 budget = std::max(governed, total_used_memory / 4 * 5);
        if (budget / 10 * 7 < trigger_now) {
            trigger_now = budget / 10 * 7;
            BbStats::gc_trigger_bytes.store(trigger_now, std::memory_order_relaxed);
        }
    }
    if (BbToggle::Disabled(BbToggle::TextureCollector)) {
        return;
    }
    if (total_used_memory < trigger_now) {
        return;
    }
    // Under pressure an image goes once unused for BB_GC_PRESSURE_IDLE_SECONDS (5), over the
    // critical mark for 1 s first, and only then by submissions as before (80/160 ticks, a
    // fraction of a second). On cards up to 8 GB the pressure mark is 40 % of the budget: the
    // usage stayed over it, so textures off screen for a moment were evicted and uploaded again
    // when the camera turned back (9000 a minute with a 4.5 GB budget), read over the bus each
    // time: NVIDIA testers saw the frame rate fall the longer they played.
    static const u64 pressure_idle_seconds = [] {
        const char* env = std::getenv("BB_GC_PRESSURE_IDLE_SECONDS");
        return std::clamp<u64>(env ? std::strtoull(env, nullptr, 10) : 5, 0, 63);
    }();
    // The tick at the start of that second (an older one where no submission came then).
    const auto tick_seconds_ago = [&](u64 seconds) {
        return gc_tick_at_second[(second - seconds) % gc_tick_at_second.size()];
    };
    const u64 idle_tick = tick_seconds_ago(idle_now); // B4S B4S_MEM_ADAPT: the governor's, when it set one
    std::scoped_lock lock{mutex};
    bool pressured = false;
    bool aggresive = false;
    u64 below_tick = 0;
    size_t num_deletions = 0;
    u32 visited = 0;

    // emergency: over the critical mark after evicting what was unused for a second.
    const auto configure = [&](bool allow_aggressive, bool emergency = false) {
        pressured = total_used_memory >= pressure_gc_memory;
        aggresive = allow_aggressive && total_used_memory >= critical_gc_memory;
        const u64 ticks_to_destroy = std::min<u64>(aggresive ? 160 : pressured ? 80 : 16, gc_tick);
        below_tick = gc_tick - ticks_to_destroy;
        if (!pressured && !aggresive) {
            below_tick = std::min(below_tick, idle_tick);
        } else if (!emergency && second >= vram_short_until.load(std::memory_order_relaxed)) {
            const u64 seconds = aggresive ? 1 : pressure_idle_seconds;
            below_tick = std::min(below_tick, tick_seconds_ago(seconds));
        }
        num_deletions = aggresive ? 40 : pressured ? 20 : 10;
        visited = 0;
    };
    const auto clean_up = [&](ImageId image_id) {
        if (num_deletions == 0 || ++visited > 256) {
            return true;
        }
        auto& image = slot_images[image_id];
        const bool download = image.SafeToDownload();
        const bool tiled = image.info.IsTiled();
        // engine: images that cannot go now (GPU-written: their contents exist only here, and
        // tiled ones cannot be written back at all) neither use up the deletions nor stay first
        // in line. The oldest ten being such render targets stopped the collector for good, and
        // VRAM grew with every area visited up to the pressure mark (~10 GB on 16 GB).
        if ((tiled && download) || (download && !pressured)) {
            lru_cache.Touch(image.lru_id, gc_tick);
            BbStats::gc_kept_images.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        --num_deletions;
        if (download) {
            // engine: synchronously, while the image still protects its pages. A deferred
            // write-back landed after FreeImage had unprotected them, over whatever the game
            // had meanwhile stored there (e.g. its heap after unloading an area).
            DownloadImageMemory(image_id, true);
            ++gc_downloads;
        }
        ++gc_evictions;
        BbStats::gc_freed_images.fetch_add(1, std::memory_order_relaxed);
        MemGovern::images_evicted.fetch_add(1, std::memory_order_relaxed); // B4S B4S_MEM_ADAPT
        FreeImage(image_id);
        if (total_used_memory < critical_gc_memory) {
            if (aggresive) {
                num_deletions >>= 2;
                aggresive = false;
                return false;
            }
            if (pressured && total_used_memory < pressure_gc_memory) {
                num_deletions >>= 1;
                pressured = false;
            }
        }
        return false;
    };

    // Try to remove anything old enough and not high priority.
    configure(false);
    lru_cache.ForEachItemBelow(below_tick, clean_up);

    if (total_used_memory >= critical_gc_memory) {
        // If we are still over the critical limit, run an aggressive GC
        configure(true);
        lru_cache.ForEachItemBelow(below_tick, clean_up);
    }
    if (total_used_memory >= critical_gc_memory) {
        // Still over it: what was used a moment ago goes too (out of memory otherwise).
        configure(true, true);
        lru_cache.ForEachItemBelow(below_tick, clean_up);
    }
    // engine: evictions under memory pressure, at most every 5 s (BB_FRAME_STATS or not).
    if (pressured || gc_downloads != 0) {
        const auto now = std::chrono::steady_clock::now();
        if (now - gc_report_time >= std::chrono::seconds(5)) {
            std::printf("Texture cache: memory pressure, %llu of %llu MiB (critical %llu): "
                        "%llu images evicted, %llu written back since the last report\n",
                        (unsigned long long)(total_used_memory >> 20),
                        (unsigned long long)(pressure_gc_memory >> 20),
                        (unsigned long long)(critical_gc_memory >> 20),
                        (unsigned long long)gc_evictions, (unsigned long long)gc_downloads);
            gc_report_time = now;
            gc_evictions = gc_downloads = 0;
        }
    }
}

void TextureCache::GarbageCollectSamplers() {
    total_used_samplers = samplers.size();
    if (total_used_samplers < trigger_gc_samplers) {
        return;
    }
    std::scoped_lock lock{samplers_mutex};
    bool pressured = false;
    bool aggresive = false;
    u64 ticks_to_destroy = 0;
    size_t num_deletions = 0;

    const auto configure = [&](bool allow_aggressive) {
        pressured = total_used_samplers >= pressure_gc_samplers;
        aggresive = allow_aggressive && total_used_samplers >= critical_gc_samplers;
        ticks_to_destroy = aggresive ? 160 : pressured ? 80 : 16;
        ticks_to_destroy = std::min(ticks_to_destroy, gc_tick);
        num_deletions = aggresive ? 40 : pressured ? 20 : 10;
    };
    const auto clean_up = [&](u64 hash) {
        if (num_deletions == 0) {
            return true;
        }
        --num_deletions;
        const size_t lru_id = samplers.at(hash).lru_id;
        samplers.erase(hash);
        sampler_lru_cache.Free(lru_id);
        return false;
    };

    // Try to remove anything old enough and not high priority.
    configure(false);
    sampler_lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);

    if (total_used_samplers >= critical_gc_samplers) {
        // If we are still over the critical limit, run an aggressive GC
        configure(true);
        sampler_lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);
    }
}

void TextureCache::NoteVramShort() {
    const u64 now = u64(std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count());
    vram_short_until.store(now + 30, std::memory_order_relaxed);
}

void TextureCache::RunGarbageCollector() {
    ExpireParkedImageMemory(); // B4S BB_IMAGE_REUSE_MB
    SCOPE_EXIT {
        ++gc_tick;
    };

    GarbageCollectImages();
    GarbageCollectSamplers();
}

void TextureCache::TouchImage(const Image& image) {
    if (image.lru_touched_tick == gc_tick) {
        return;
    }
    image.lru_touched_tick = gc_tick;
    lru_cache.Touch(image.lru_id, gc_tick);
}

void TextureCache::DeleteImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    ASSERT_MSG(!image.IsTracked(), "Image was not untracked");
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered), "Image was not unregistered");

    // Remove any registered meta areas.
    const auto& meta_info = image.info.meta_info;
    if (meta_info.cmask_addr) {
        surface_metas.erase(meta_info.cmask_addr);
    }
    if (meta_info.fmask_addr) {
        surface_metas.erase(meta_info.fmask_addr);
    }
    if (meta_info.htile_addr) {
        surface_metas.erase(meta_info.htile_addr);
    }

    {
        std::unique_lock lk{download_images_mutex};
        if (download_images.contains(image_id)) {
            download_images.erase(image_id);
        }
    }

    // Reclaim image and any image views it references.
    scheduler.DeferOperation([this, image_id] {
        Image& image = slot_images[image_id];
        for (auto& backing : image.backing_images) {
            for (const ImageViewId image_view_id : backing.image_view_ids) {
                slot_image_views.erase(image_view_id);
            }
        }
        slot_images.erase(image_id);
    });
}

} // namespace VideoCore
