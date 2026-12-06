// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-06: Snapdragon GSR 1 as the presenter's last step (gsr_pass.h; docs/research/present-gsr2-pacing.md).
// The fragment shader is Qualcomm's (BSD-3-Clause, NOTICE.md), built from the upstream file by
// compat/sgsr_vulkan.cmake; the pipeline mirrors pp_pass.cpp (dynamic rendering, push descriptor).

#include "video_core/renderer_vulkan/host_passes/gsr_pass.h"

#include <array>
#include <cstdio>
#include <span>

#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

#ifdef B4S_HAVE_SGSR
#include "video_core/host_shaders/sgsr1_edge_frag.h"
#include "video_core/host_shaders/sgsr1_frag.h"
#include "video_core/host_shaders/sgsr1_vert.h"
#endif

namespace Vulkan::HostPasses {

namespace {
/// The shader's uniform block, a push constant block here (compat/sgsr_vulkan.cmake): ViewportInfo[0] =
/// (1 / input width, 1 / input height, input width, input height).
struct PushConstants {
    float viewport_info[4];
};
} // namespace

bool GsrPass::BuiltIn() {
#ifdef B4S_HAVE_SGSR
    return true;
#else
    return false;
#endif
}

bool GsrPass::Create(vk::Device device, vk::Format color_format, Variant variant) {
    pipeline.reset();
    format = color_format;
#ifndef B4S_HAVE_SGSR
    (void)device;
    (void)variant;
    return false;
#else
    // Upstream's sampler is binding 1 of set 0 (its uniform block was binding 0, now push constants).
    const vk::DescriptorSetLayoutBinding binding{
        .binding = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment,
    };
    auto [layout_result, set_layout] = device.createDescriptorSetLayoutUnique(vk::DescriptorSetLayoutCreateInfo{
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = 1,
        .pBindings = &binding,
    });
    if (layout_result != vk::Result::eSuccess) {
        std::printf("GSR: descriptor set layout failed: %s\n", vk::to_string(layout_result).c_str());
        return false;
    }
    desc_set_layout = std::move(set_layout);

    const vk::PushConstantRange push_range{
        .stageFlags = vk::ShaderStageFlagBits::eFragment,
        .offset = 0,
        .size = sizeof(PushConstants),
    };
    auto [pl_result, layout] = device.createPipelineLayoutUnique(vk::PipelineLayoutCreateInfo{
        .setLayoutCount = 1,
        .pSetLayouts = &*desc_set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push_range,
    });
    if (pl_result != vk::Result::eSuccess) {
        std::printf("GSR: pipeline layout failed: %s\n", vk::to_string(pl_result).c_str());
        return false;
    }
    pipeline_layout = std::move(layout);

    const vk::ShaderModule vs = CompileSPV(SGSR1_VERT, device);
    const vk::ShaderModule fs =
        CompileSPV(variant == Variant::EdgeDirection ? std::span<const u32>(SGSR1_EDGE_FRAG)
                                                     : std::span<const u32>(SGSR1_FRAG),
                   device);
    SetObjectName(device, vs, "sgsr1.vert");
    SetObjectName(device, fs, variant == Variant::EdgeDirection ? "sgsr1 (edge direction)" : "sgsr1");
    const std::array stages{
        vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eVertex, .module = vs, .pName = "main"},
        vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eFragment, .module = fs, .pName = "main"},
    };
    const vk::PipelineRenderingCreateInfo rendering{
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &format,
    };
    const vk::PipelineVertexInputStateCreateInfo vertex_input{};
    const vk::PipelineInputAssemblyStateCreateInfo input_assembly{
        .topology = vk::PrimitiveTopology::eTriangleList,
    };
    const vk::PipelineViewportStateCreateInfo viewport_state{
        .viewportCount = 1,
        .scissorCount = 1,
    };
    const vk::PipelineRasterizationStateCreateInfo raster{
        .polygonMode = vk::PolygonMode::eFill,
        .cullMode = vk::CullModeFlagBits::eNone,
        .frontFace = vk::FrontFace::eClockwise,
        .lineWidth = 1.0f,
    };
    const vk::PipelineMultisampleStateCreateInfo multisample{
        .rasterizationSamples = vk::SampleCountFlagBits::e1,
    };
    const vk::PipelineColorBlendAttachmentState blend_attachment{
        .blendEnable = false,
        .colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                          vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA,
    };
    const vk::PipelineColorBlendStateCreateInfo blend{
        .attachmentCount = 1,
        .pAttachments = &blend_attachment,
    };
    const std::array dynamic_states{vk::DynamicState::eViewport, vk::DynamicState::eScissor};
    const vk::PipelineDynamicStateCreateInfo dynamic{
        .dynamicStateCount = u32(dynamic_states.size()),
        .pDynamicStates = dynamic_states.data(),
    };
    auto [pipe_result, pipe] = device.createGraphicsPipelineUnique(
        {}, vk::GraphicsPipelineCreateInfo{
                .pNext = &rendering,
                .stageCount = u32(stages.size()),
                .pStages = stages.data(),
                .pVertexInputState = &vertex_input,
                .pInputAssemblyState = &input_assembly,
                .pViewportState = &viewport_state,
                .pRasterizationState = &raster,
                .pMultisampleState = &multisample,
                .pColorBlendState = &blend,
                .pDynamicState = &dynamic,
                .layout = *pipeline_layout,
            });
    device.destroyShaderModule(vs);
    device.destroyShaderModule(fs);
    if (pipe_result != vk::Result::eSuccess) {
        std::printf("GSR: pipeline failed: %s\n", vk::to_string(pipe_result).c_str());
        return false;
    }
    pipeline = std::move(pipe);

    // Linear: the shader's centre tap is a bilinear fetch; textureGather ignores the filter.
    auto [sampler_result, smp] = device.createSamplerUnique(vk::SamplerCreateInfo{
        .magFilter = vk::Filter::eLinear,
        .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eNearest,
        .addressModeU = vk::SamplerAddressMode::eClampToEdge,
        .addressModeV = vk::SamplerAddressMode::eClampToEdge,
        .addressModeW = vk::SamplerAddressMode::eClampToEdge,
        .maxLod = 0.0f,
    });
    if (sampler_result != vk::Result::eSuccess) {
        pipeline.reset();
        std::printf("GSR: sampler failed: %s\n", vk::to_string(sampler_result).c_str());
        return false;
    }
    sampler = std::move(smp);
    return true;
#endif
}

void GsrPass::Render(vk::CommandBuffer cmdbuf, vk::ImageView input, vk::ImageLayout input_layout,
                     vk::Extent2D input_size, vk::ImageView target, vk::Extent2D target_extent,
                     vk::Rect2D dst, bool clear) {
    const vk::RenderingAttachmentInfo attachment{
        .imageView = target,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eDontCare,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearValue{vk::ClearColorValue{std::array{0.0f, 0.0f, 0.0f, 1.0f}}},
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = {.extent = target_extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    });
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, *pipeline);
    cmdbuf.setViewport(0, vk::Viewport{
                              .x = float(dst.offset.x),
                              .y = float(dst.offset.y),
                              .width = float(dst.extent.width),
                              .height = float(dst.extent.height),
                              .minDepth = 0.0f,
                              .maxDepth = 1.0f,
                          });
    cmdbuf.setScissor(0, dst);
    const vk::DescriptorImageInfo image_info{
        .sampler = *sampler,
        .imageView = input,
        .imageLayout = input_layout,
    };
    const vk::WriteDescriptorSet write{
        .dstBinding = 1,
        .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .pImageInfo = &image_info,
    };
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, *pipeline_layout, 0, write);
    const PushConstants push{{1.0f / float(input_size.width), 1.0f / float(input_size.height),
                              float(input_size.width), float(input_size.height)}};
    cmdbuf.pushConstants(*pipeline_layout, vk::ShaderStageFlagBits::eFragment, 0, sizeof(push), &push);
    cmdbuf.draw(3, 1, 0, 0);
    cmdbuf.endRendering();
}

} // namespace Vulkan::HostPasses
