// SPDX-FileCopyrightText: Copyright 2026 B4S-Android
// SPDX-License-Identifier: GPL-2.0-or-later

// B4S: stand-ins for null descriptors on drivers without VK_EXT_robustness2's nullDescriptor
// (Mali's stock drivers). The renderer binds VK_NULL_HANDLE where the game has no buffer or
// texture (a zero V#/T#, a format with no Vulkan equivalent); there a zeroed buffer or a 1x1
// zeroed image of the type the shader declares is bound instead. With null descriptors every
// getter returns VK_NULL_HANDLE, as before.

#pragma once

#include <array>
#include <vk_mem_alloc.h>

#include "common/types.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Shader {
struct ImageResource;
}

namespace Vulkan {

class Instance;
class Scheduler;

class NullResources {
public:
    /// Size of the zeroed buffer.
    static constexpr vk::DeviceSize BufferSize = 64 * 1024;

    NullResources(const Instance& instance, Scheduler& scheduler);
    ~NullResources();
    NullResources(const NullResources&) = delete;
    NullResources& operator=(const NullResources&) = delete;

    /// Whether stand-ins are bound (the driver has no null descriptors).
    [[nodiscard]] bool Active() const noexcept {
        return buffer != VK_NULL_HANDLE;
    }

    /// The buffer for an unbound buffer binding (VK_NULL_HANDLE with null descriptors).
    [[nodiscard]] vk::Buffer Buffer() const noexcept {
        return buffer;
    }

    /// The image view for an unbound image binding of the shader's image `desc`, whose T# at
    /// draw time is `sharp` (what the shader's image type was compiled from).
    [[nodiscard]] vk::ImageView ImageView(const Shader::ImageResource& desc,
                                          const AmdGpu::Image& sharp) const;

private:
    enum Sample : u32 { Float, Uint, Sint, NumSamples };
    enum Dim : u32 { Dim2D, Dim2DArray, Dim3D, Dim2DMsaa, NumDims };

    void Create(Scheduler& scheduler);

    const Instance& instance;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation buffer_memory = VK_NULL_HANDLE;
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation memory = VK_NULL_HANDLE;
    };
    /// Per sample type: a 2D image (2D and 2D array views), a 3D one and a multisampled one.
    std::array<std::array<Image, 3>, NumSamples> images{};
    std::array<std::array<vk::ImageView, NumDims>, NumSamples> views{};
};

} // namespace Vulkan
