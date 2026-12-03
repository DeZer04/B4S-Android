// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "video_core/amdgpu/regs_texture.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {
class Instance;
}

namespace VideoCore {

class Sampler {
public:
    explicit Sampler(const Vulkan::Instance& instance, const AmdGpu::Sampler& sampler,
                     const AmdGpu::BorderColorBuffer border_color_base, bool is_depth,
                     float extra_lod_bias = 0.0f);
    ~Sampler();

    Sampler(const Sampler&) = delete;
    Sampler& operator=(const Sampler&) = delete;

    Sampler(Sampler&&) = default;
    Sampler& operator=(Sampler&&) = default;

    vk::Sampler Handle() const noexcept {
        return *handle;
    }

    /// B4S M2 (bbport_desc_cache.h): the creation serial, BbDescCache::NextSerial(). Samplers are
    /// garbage-collected (TextureCache), so a freed sampler's handle value can come back for another:
    /// the descriptor-set cache keys on this, not on the handle.
    u64 Serial() const noexcept {
        return serial;
    }

    size_t lru_id{};

private:
    vk::UniqueSampler handle;
    u64 serial{};
};

} // namespace VideoCore
