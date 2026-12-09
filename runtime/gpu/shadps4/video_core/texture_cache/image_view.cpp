// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include "common/logging/log.h"
#include "shader_recompiler/resource.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/tex_mem.h"

#include <magic_enum/magic_enum.hpp>
#include "bbport_desc_cache.h" // B4S M2: view serials

namespace VideoCore {

vk::ImageViewType ConvertImageViewType(AmdGpu::ImageType type) {
    switch (type) {
    // engine: 1D images are lowered to 2D with height 1 (shader side in spirv_emit_context).
    case AmdGpu::ImageType::Color1D:
    case AmdGpu::ImageType::Color2D:
    case AmdGpu::ImageType::Color2DMsaa:
        return vk::ImageViewType::e2D;
    case AmdGpu::ImageType::Color1DArray:
    case AmdGpu::ImageType::Color2DArray:
        return vk::ImageViewType::e2DArray;
    case AmdGpu::ImageType::Color3D:
        return vk::ImageViewType::e3D;
    default:
        UNREACHABLE();
    }
}

bool IsViewTypeCompatible(AmdGpu::ImageType view_type, AmdGpu::ImageType image_type) {
    switch (view_type) {
    case AmdGpu::ImageType::Color1D:
    case AmdGpu::ImageType::Color1DArray:
    case AmdGpu::ImageType::Color2D:
    case AmdGpu::ImageType::Color2DArray:
    case AmdGpu::ImageType::Color2DMsaa:
    case AmdGpu::ImageType::Color2DMsaaArray:
        return image_type == AmdGpu::ImageType::Color1D || image_type == AmdGpu::ImageType::Color2D ||
               image_type == AmdGpu::ImageType::Color3D;
    case AmdGpu::ImageType::Color3D:
        return image_type == AmdGpu::ImageType::Color3D;
    default:
        UNREACHABLE();
    }
}

ImageViewInfo::ImageViewInfo(const AmdGpu::Image& image, const Shader::ImageResource& desc) noexcept
    : is_storage{desc.is_written} {
    const auto dfmt = image.GetDataFmt();
    auto nfmt = image.GetNumberFmt();
    if (is_storage && nfmt == AmdGpu::NumberFormat::Srgb) {
        nfmt = AmdGpu::NumberFormat::Unorm;
    }
    format = Vulkan::LiverpoolToVK::SurfaceFormat(dfmt, nfmt);
    if (desc.is_depth) {
        format = Vulkan::LiverpoolToVK::PromoteFormatToDepth(format);
    }

    range.base.level = image.base_level;
    range.base.layer = std::min<u32>(image.base_array, image.NumLayers() - 1);
    range.extent.levels = image.NumViewLevels(desc.is_array);
    range.extent.layers = image.NumViewLayers(desc.is_array);
    type = image.GetViewType(desc.is_array);
    min_lod = static_cast<u32>(image.min_lod);

    if (!is_storage) {
        mapping = Vulkan::LiverpoolToVK::ComponentMapping(image.DstSelect());
    }
}

ImageViewInfo::ImageViewInfo(const AmdGpu::ColorBuffer& col_buffer) noexcept {
    is_attachment = true;
    range.base.layer = col_buffer.BaseSlice();
    range.extent.layers = col_buffer.NumSlices() - range.base.layer;
    type = range.extent.layers > 1 ? AmdGpu::ImageType::Color2DArray : AmdGpu::ImageType::Color2D;
    format =
        Vulkan::LiverpoolToVK::SurfaceFormat(col_buffer.GetDataFmt(), col_buffer.GetNumberFmt());
}

ImageViewInfo::ImageViewInfo(const AmdGpu::DepthBuffer& depth_buffer, AmdGpu::DepthView view,
                             AmdGpu::DepthControl ctl) {
    is_attachment = true;
    format = Vulkan::LiverpoolToVK::DepthFormat(depth_buffer.z_info.format,
                                                depth_buffer.stencil_info.format);
    is_storage = ctl.depth_write_enable;
    range.base.layer = view.slice_start;
    range.extent.layers = view.NumSlices() - range.base.layer;
    type = range.extent.layers > 1 ? AmdGpu::ImageType::Color2DArray : AmdGpu::ImageType::Color2D;
}

ImageView::ImageView(const Vulkan::Instance& instance, const ImageViewInfo& info_,
                     const Image& image)
    : info{info_} {
    // A malformed system/font texture can reach here with a null Vulkan image. Leave
    // the view invalid (IsValid() == false) instead of asserting or dereferencing the
    // null handle in SetObjectName.
    if (!image.GetImage()) {
        LOG_ERROR(Render_Vulkan, "ImageView: image {:#x}:{:#x} has no Vulkan handle",
                  image.info.guest_address, image.info.guest_size);
        return;
    }

    if (image.is_fallback) {
        // The guest descriptor may have an unsupported format, zero layers or a bogus
        // view range. The fallback backing is always a full 1x1 RGBA8 color image.
        info.type = AmdGpu::ImageType::Color2D;
        info.format = vk::Format::eR8G8B8A8Unorm;
        info.range = {};
        info.mapping = {};
        info.min_lod = 0;
        info.is_storage = false;
        info.is_attachment = false;
    }

    vk::ImageViewUsageCreateInfo usage_ci{.usage = image.usage_flags};
    if (!info.is_storage) {
        usage_ci.usage &= ~vk::ImageUsageFlagBits::eStorage;
    }
    // B4S B4S_TEX_MEM (tex_mem.h): an image without its top mip_skip levels gets the view's guest levels
    // moved onto its own (`info` keeps the guest's, which FindView compares), its minimum LOD too.
    u32 base_level = info.range.base.level;
    u32 level_count = info.range.extent.levels;
    float min_lod = static_cast<float>(info.min_lod) / 256.f;
    if (image.mip_skip != 0) {
        const auto host = TexMem::HostLevelRange(base_level, level_count, image.mip_skip,
                                                 image.HostLevels());
        base_level = host.base;
        level_count = host.count;
        min_lod = TexMem::HostMinLod(min_lod, image.mip_skip);
    }
    // B4S, 2026-12-09 (docs/research/xclipse-bc-2026-12-09.md): a view asking for more levels than the image has (a
    // 3-level view of a 1-level 1920x1080 D32S8 depth image at Galaxy S26 cutscenes) is clamped to the image, as the
    // barrier already is (Image::Transit). On RADV such a view reads past the image: the GPU took 0.6-0.8 s a frame and
    // the screen went black until the cutscene ended. Other drivers tolerated it; a valid view changes nothing there.
    if (!image.is_fallback && image.HostLevels() > 0) {
        const u32 host_levels = image.HostLevels();
        const u32 asked_base = base_level, asked_count = level_count;
        base_level = std::min(base_level, host_levels - 1);
        level_count = std::max(1u, std::min(level_count, host_levels - base_level));
        if (base_level != asked_base || level_count != asked_count) {
            static std::atomic<u32> clamped{0};
            if (clamped.fetch_add(1, std::memory_order_relaxed) < 8) {
                LOG_WARNING(Render_Vulkan, "ImageView: {:#x} ({}, {} levels) asked for levels {}+{}; viewed as {}+{}",
                            image.info.guest_address, vk::to_string(image.info.pixel_format), host_levels,
                            asked_base, asked_count, base_level, level_count);
            }
        }
    }
    vk::ImageViewMinLodCreateInfoEXT min_lod_ci{};
    if (min_lod != 0.f && instance.IsImageViewMinLodSupported()) {
        const float last_level = static_cast<float>(base_level + level_count - 1);
        min_lod_ci.minLod = std::min(min_lod, last_level);
        usage_ci.pNext = &min_lod_ci;
    }
    // When sampling D32/D16 texture from shader, the T# specifies R32/R16 format so adjust it.
    vk::Format format = info.format;
    vk::ImageAspectFlags aspect = image.aspect_mask;
    if (image.aspect_mask & vk::ImageAspectFlagBits::eDepth &&
        Vulkan::LiverpoolToVK::IsFormatDepthCompatible(format)) {
        format = image.info.pixel_format;
        aspect = vk::ImageAspectFlagBits::eDepth;
    }
    if (image.aspect_mask & vk::ImageAspectFlagBits::eStencil &&
        Vulkan::LiverpoolToVK::IsFormatStencilCompatible(format)) {
        format = image.info.pixel_format;
        aspect = vk::ImageAspectFlagBits::eStencil;
    }
    // B4S, 2026-12-08 (B4S_BC_TRANSCODE, tex_mem.h): an EAC/ETC2 image made in place of a BC one is viewed in its
    // own format. FindImage hands it only to bindings that sample it in the guest's BC format (any other use gets
    // a BC image first, TextureCache::PromoteImage), so another format here is a missed promotion: logged, and the
    // view still made in the image's format (a view of another class would be invalid).
    if (image.transcode != vk::Format::eUndefined) {
        if (format != image.info.pixel_format) {
            static std::atomic<u32> logged{0};
            if (logged.fetch_add(1, std::memory_order_relaxed) < 8) {
                LOG_ERROR(Render_Vulkan, "ImageView: {:#x} ({} made as {}) asked for as {}; viewed as {}",
                          image.info.guest_address, vk::to_string(image.info.pixel_format),
                          vk::to_string(image.transcode), vk::to_string(format),
                          vk::to_string(image.transcode));
            }
        }
        format = image.transcode;
    }
    // B4S, 2026-12-09 (B4S_XCLIPSE_BC, bc_create.h): a BC image made with fewer flags than usual (Image::bc_plain) is
    // viewed only in formats they allow: its own; one of its compatibility class with mutable format; one of the same
    // block size with block texel views. Never as a storage image (it has no storage usage). B4S asks for no other
    // view of a BC texture (none in the Mali transcode logs, where one would show as a promotion), so anything else
    // here is logged and the view made in the image's own format (a view the flags do not allow is invalid).
    if (image.bc_plain) {
        const vk::ImageCreateFlags created = image.backing->image.image_ci.flags;
        const vk::Format own = image.info.pixel_format;
        const bool allowed =
            format == own ||
            ((created & vk::ImageCreateFlagBits::eMutableFormat) && IsVulkanFormatCompatible(own, format) &&
             IsVulkanFormatCompatible(format, own)) ||
            ((created & vk::ImageCreateFlagBits::eBlockTexelViewCompatible) && IsVulkanFormatCompatible(own, format));
        if (!allowed || info.is_storage) {
            static std::atomic<u32> logged{0};
            if (logged.fetch_add(1, std::memory_order_relaxed) < 8) {
                LOG_ERROR(Render_Vulkan,
                          "ImageView: {:#x} ({} made with flags {}, usage {}) asked for as {}{}; viewed as {}",
                          image.info.guest_address, vk::to_string(own), vk::to_string(created),
                          vk::to_string(image.usage_flags), vk::to_string(format),
                          info.is_storage ? " (storage)" : "", vk::to_string(own));
            }
            format = own;
        }
    }

    // engine: storage writes never convert to sRGB and sRGB formats cannot be storage images
    // (AMD's driver loses the device on such a view; NVIDIA tolerates it): write through the
    // UNORM format, which stores the same bytes.
    if (info.is_storage) {
        switch (format) {
        case vk::Format::eR8G8B8A8Srgb:
            format = vk::Format::eR8G8B8A8Unorm;
            break;
        case vk::Format::eB8G8R8A8Srgb:
            format = vk::Format::eB8G8R8A8Unorm;
            break;
        case vk::Format::eA8B8G8R8SrgbPack32:
            format = vk::Format::eA8B8G8R8UnormPack32;
            break;
        case vk::Format::eR8Srgb:
            format = vk::Format::eR8Unorm;
            break;
        case vk::Format::eR8G8Srgb:
            format = vk::Format::eR8G8Unorm;
            break;
        default:
            break;
        }
    }

    vk::ComponentMapping components = info.mapping;
    if (info.is_attachment) {
        // Attachment image views (render and depth targets) MUST have identity swizzle in Vulkan.
        components = {
            .r = vk::ComponentSwizzle::eIdentity,
            .g = vk::ComponentSwizzle::eIdentity,
            .b = vk::ComponentSwizzle::eIdentity,
            .a = vk::ComponentSwizzle::eIdentity,
        };
    } else if (aspect & vk::ImageAspectFlagBits::eDepth) {
        // Sampling depth aspect as a texture from shader: replicate R into G and B (and 1 into A)
        // when swizzle is identity, matching PS4 GCN hardware behavior where depth textures
        // sample the depth value across color channels.
        if (components.r == vk::ComponentSwizzle::eIdentity || components.r == vk::ComponentSwizzle::eR) {
            if (components.g == vk::ComponentSwizzle::eIdentity || components.g == vk::ComponentSwizzle::eG) {
                components.g = vk::ComponentSwizzle::eR;
            }
            if (components.b == vk::ComponentSwizzle::eIdentity || components.b == vk::ComponentSwizzle::eB) {
                components.b = vk::ComponentSwizzle::eR;
            }
            if (components.a == vk::ComponentSwizzle::eIdentity || components.a == vk::ComponentSwizzle::eA) {
                components.a = vk::ComponentSwizzle::eOne;
            }
        }
    }

    const vk::ImageViewCreateInfo image_view_ci = {
        .pNext = &usage_ci,
        .image = image.GetImage(),
        .viewType = ConvertImageViewType(info.type),
        .format = instance.GetSupportedFormat(format, image.format_features),
        .components = components,
        .subresourceRange{
            .aspectMask = aspect,
            .baseMipLevel = base_level,
            .levelCount = level_count,
            .baseArrayLayer = info.range.base.layer,
            .layerCount = info.range.extent.layers,
        },
    };
    if (!IsViewTypeCompatible(info.type, image.info.type)) {
        LOG_ERROR(Render_Vulkan, "image view type {} is incompatible with image type {}",
                  magic_enum::enum_name(info.type), magic_enum::enum_name(image.info.type));
    }

    auto [view_result, view] = instance.GetDevice().createImageViewUnique(image_view_ci);
    if (view_result != vk::Result::eSuccess || !view) {
        LOG_ERROR(Render_Vulkan,
                  "Failed to create image view for {:#x}:{:#x} ({}x{} {}, {}): {}",
                  image.info.guest_address, image.info.guest_size, image.info.size.width,
                  image.info.size.height, vk::to_string(image.info.pixel_format),
                  vk::to_string(image_view_ci.format), vk::to_string(view_result));
        return;
    }
    image_view = std::move(view);
    serial = BbDescCache::NextSerial(); // B4S M2: the descriptor-set cache's key for this view

    const auto view_aspect = aspect & vk::ImageAspectFlagBits::eDepth     ? "Depth"
                             : aspect & vk::ImageAspectFlagBits::eStencil ? "Stencil"
                                                                          : "Color";
    Vulkan::SetObjectName(
        instance.GetDevice(), *image_view, "ImageView {}x{}x{} {:#x}:{:#x} {}:{} {}:{} ({})",
        image.info.size.width, image.info.size.height, image.info.size.depth,
        image.info.guest_address, image.info.guest_size, info.range.base.level,
        info.range.base.level + info.range.extent.levels - 1, info.range.base.layer,
        info.range.base.layer + info.range.extent.layers - 1, view_aspect);
}

ImageView::~ImageView() = default;

} // namespace VideoCore
