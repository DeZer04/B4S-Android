// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-06 (docs/research/present-gsr2-pacing.md): Snapdragon Game Super Resolution 1 (Qualcomm,
// BSD-3-Clause; the shader is upstream's, fetched by tools/deps/fetch_deps.sh) as the presenter's last step:
// the game frame drawn into the swapchain image through GSR's 12-tap edge-adaptive filter instead of the
// linear blit. Larger target: upscale and sharpen; same size: sharpen only. One fragment pass.

#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan::HostPasses {

class GsrPass {
public:
    /// The shader variants (both built from upstream's edge direction file).
    enum class Variant : u32 {
        EdgeDirection, ///< UseEdgeDirection: weights along the edge (upstream: "minimal cost increase")
        Plain,         ///< without it
    };

    /// Whether this build has the shaders (third_party/deps/snapdragon-gsr was there at build time).
    static bool BuiltIn();

    /// The pipeline for `color_format` (the swapchain's). False when not built in or it failed.
    bool Create(vk::Device device, vk::Format color_format, Variant variant);

    [[nodiscard]] bool Ready() const {
        return bool(pipeline);
    }
    [[nodiscard]] vk::Format Format() const {
        return format;
    }

    /// Draws `input` (input_size, sampled in `input_layout`) into `target` (a color attachment of
    /// `target_extent`, in ColorAttachmentOptimal) at `dst`. The area outside `dst` is cleared to black
    /// when `clear`, else left undefined (dst covers the target). Outside a render pass; barriers are
    /// the caller's.
    void Render(vk::CommandBuffer cmdbuf, vk::ImageView input, vk::ImageLayout input_layout,
                vk::Extent2D input_size, vk::ImageView target, vk::Extent2D target_extent,
                vk::Rect2D dst, bool clear);

private:
    vk::Format format{};
    vk::UniquePipeline pipeline{};
    vk::UniquePipelineLayout pipeline_layout{};
    vk::UniqueDescriptorSetLayout desc_set_layout{};
    vk::UniqueSampler sampler{};
};

} // namespace Vulkan::HostPasses
