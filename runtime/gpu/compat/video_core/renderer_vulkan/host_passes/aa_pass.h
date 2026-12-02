// SPDX-License-Identifier: GPL-2.0-or-later
// B4S-Android: stand-in for the PC port's compute FXAA / SMAA 1x pass (the presenter's
// "Anti-aliasing" setting), whose source is not in the published repository. Here it is
// always off: Render returns its input and Failed reports the mode as unavailable.
#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

VK_DEFINE_HANDLE(VmaAllocator)

namespace Vulkan::HostPasses {

class AaPass {
public:
    static constexpr int ModeOff = 0;
    static constexpr int ModeFxaa = 1;
    static constexpr int ModeSmaa = 2;

    void Create(vk::Device /*device*/, VmaAllocator /*allocator*/, u32 /*num_images*/) {}

    vk::ImageView Render(vk::CommandBuffer /*cmdbuf*/, vk::ImageView input,
                         vk::Extent2D /*size*/, int /*mode*/, bool /*linear*/) {
        return input;
    }

    bool Failed(int mode) const {
        return mode != ModeOff;
    }
};

} // namespace Vulkan::HostPasses
