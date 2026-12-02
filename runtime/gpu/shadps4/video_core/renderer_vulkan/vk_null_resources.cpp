// SPDX-FileCopyrightText: Copyright 2026 B4S-Android
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/assert.h"
#include "shader_recompiler/resource.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_null_resources.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

NullResources::NullResources(const Instance& instance_, Scheduler& scheduler)
    : instance{instance_} {
    if (!instance.IsNullDescriptorSupported()) {
        Create(scheduler);
    }
}

NullResources::~NullResources() {
    const vk::Device device = instance.GetDevice();
    for (auto& sample_views : views) {
        for (const vk::ImageView view : sample_views) {
            if (view) {
                device.destroyImageView(view);
            }
        }
    }
    for (auto& sample_images : images) {
        for (const Image& image : sample_images) {
            if (image.image) {
                vmaDestroyImage(instance.GetAllocator(), image.image, image.memory);
            }
        }
    }
    if (buffer) {
        vmaDestroyBuffer(instance.GetAllocator(), buffer, buffer_memory);
    }
}

void NullResources::Create(Scheduler& scheduler) {
    const VmaAllocator allocator = instance.GetAllocator();
    const VmaAllocationCreateInfo alloc_ci = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    const VkBufferCreateInfo buffer_ci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = BufferSize,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                 VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VkResult result = vmaCreateBuffer(allocator, &buffer_ci, &alloc_ci, &buffer, &buffer_memory,
                                      nullptr);
    ASSERT_MSG(result == VK_SUCCESS, "Null buffer: {}", vk::to_string(vk::Result(result)));

    static constexpr std::array<vk::Format, NumSamples> formats = {
        vk::Format::eR8G8B8A8Unorm, vk::Format::eR32Uint, vk::Format::eR32Sint};
    const vk::Device device = instance.GetDevice();
    std::vector<VkImage> created;
    for (u32 sample = 0; sample < NumSamples; ++sample) {
        const VkFormat format = static_cast<VkFormat>(formats[sample]);
        // 2D (also viewed as a 2D array), 3D, multisampled (sampled only).
        for (u32 kind = 0; kind < 3; ++kind) {
            const VkImageCreateInfo image_ci = {
                .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                .imageType = kind == 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
                .format = format,
                .extent = {1, 1, 1},
                .mipLevels = 1,
                .arrayLayers = 1,
                .samples = kind == 2 ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT,
                .tiling = VK_IMAGE_TILING_OPTIMAL,
                .usage = static_cast<VkImageUsageFlags>(
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                    (kind == 2 ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_STORAGE_BIT)),
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
            Image& image = images[sample][kind];
            result = vmaCreateImage(allocator, &image_ci, &alloc_ci, &image.image, &image.memory,
                                    nullptr);
            if (result != VK_SUCCESS) {
                LOG_WARNING(Render_Vulkan, "Null image {} {}: {}", sample, kind,
                            vk::to_string(vk::Result(result)));
                image = {};
                continue;
            }
            created.push_back(image.image);
        }
        const auto make_view = [&](u32 kind, vk::ImageViewType type) -> vk::ImageView {
            if (!images[sample][kind].image) {
                return {};
            }
            auto [view_result, view] = device.createImageView(vk::ImageViewCreateInfo{
                .image = images[sample][kind].image,
                .viewType = type,
                .format = formats[sample],
                .subresourceRange = {.aspectMask = vk::ImageAspectFlagBits::eColor,
                                     .levelCount = 1,
                                     .layerCount = 1},
            });
            ASSERT_MSG(view_result == vk::Result::eSuccess, "Null image view: {}",
                       vk::to_string(view_result));
            return view;
        };
        views[sample][Dim2D] = make_view(0, vk::ImageViewType::e2D);
        views[sample][Dim2DArray] = make_view(0, vk::ImageViewType::e2DArray);
        views[sample][Dim3D] = make_view(1, vk::ImageViewType::e3D);
        views[sample][Dim2DMsaa] = make_view(2, vk::ImageViewType::e2D);
    }

    // Zeroed, and in the layout image descriptors name for them.
    scheduler.EndRendering();
    scheduler.Record([buffer = vk::Buffer{buffer}, created](vk::CommandBuffer cmdbuf) {
        cmdbuf.fillBuffer(buffer, 0, VK_WHOLE_SIZE, 0);
        std::vector<vk::ImageMemoryBarrier2> to_general;
        for (const VkImage image : created) {
            to_general.push_back(vk::ImageMemoryBarrier2{
                .srcStageMask = vk::PipelineStageFlagBits2::eNone,
                .dstStageMask = vk::PipelineStageFlagBits2::eClear,
                .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eGeneral,
                .image = image,
                .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
            });
        }
        cmdbuf.pipelineBarrier2(vk::DependencyInfo{
            .imageMemoryBarrierCount = static_cast<u32>(to_general.size()),
            .pImageMemoryBarriers = to_general.data(),
        });
        const vk::ClearColorValue zero{std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f}}; // all bits 0
        const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
        for (const VkImage image : created) {
            cmdbuf.clearColorImage(image, vk::ImageLayout::eGeneral, zero, range);
        }
        const vk::MemoryBarrier2 done{
            .srcStageMask = vk::PipelineStageFlagBits2::eClear | vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
        };
        cmdbuf.pipelineBarrier2(vk::DependencyInfo{
            .memoryBarrierCount = 1,
            .pMemoryBarriers = &done,
        });
    });
    LOG_WARNING(Render_Vulkan, "No null descriptors: unbound slots get zeroed stand-ins");
}

vk::ImageView NullResources::ImageView(const Shader::ImageResource& desc,
                                       const AmdGpu::Image& sharp) const {
    if (!Active()) {
        return {};
    }
    // As the shader declared it (spirv_emit_context.cpp, ImageType and GetAttributeType).
    u32 sample = Float;
    switch (AmdGpu::GetNumberClass(sharp.GetNumberFmt())) {
    case AmdGpu::NumberClass::Uint:
        sample = Uint;
        break;
    case AmdGpu::NumberClass::Sint:
        sample = Sint;
        break;
    default:
        break;
    }
    u32 dim = Dim2D;
    switch (sharp.GetViewType(desc.is_array)) {
    case AmdGpu::ImageType::Color1DArray:
    case AmdGpu::ImageType::Color2DArray:
        dim = Dim2DArray;
        break;
    case AmdGpu::ImageType::Color3D:
        dim = Dim3D;
        break;
    case AmdGpu::ImageType::Color2DMsaa:
        dim = desc.is_written ? Dim2D : Dim2DMsaa;
        break;
    default:
        break;
    }
    const vk::ImageView view = views[sample][dim];
    return view ? view : views[Float][Dim2D];
}

} // namespace Vulkan
