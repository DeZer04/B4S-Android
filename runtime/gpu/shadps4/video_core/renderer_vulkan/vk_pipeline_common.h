// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/renderer_vulkan/vk_common.h"

#include <boost/container/small_vector.hpp>

namespace Shader {
struct Info;
struct PushData;
} // namespace Shader

namespace Vulkan {

static constexpr auto AllGraphicsStageBits =
    vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eTessellationControl |
    vk::ShaderStageFlagBits::eTessellationEvaluation | vk::ShaderStageFlagBits::eGeometry |
    vk::ShaderStageFlagBits::eFragment;

class Instance;
class Scheduler;
class DescriptorHeap;

class Pipeline {
public:
    Pipeline(const Instance& instance, Scheduler& scheduler, DescriptorHeap& desc_heap,
             const Shader::Profile& profile, vk::PipelineCache pipeline_cache,
             bool is_compute = false);
    virtual ~Pipeline();

    vk::Pipeline Handle() const noexcept {
        return *pipeline;
    }

    /// B4S, 2026-12-08: the driver's answer when it did not create the pipeline (no Handle), else eSuccess. A
    /// pipeline asked for in the slot layout whose stages do not fit it has no Handle either, with eSuccess here.
    vk::Result CreateResult() const noexcept {
        return create_result;
    }
    /// B4S, 2026-12-08: its stages' programs, as "fs_0x...,vs_0x..." (for the log).
    std::string DebugName() const {
        return GetDebugString();
    }

    vk::PipelineLayout GetLayout() const noexcept {
        return *pipeline_layout;
    }

    auto GetStages() const {
        static_assert(static_cast<u32>(Shader::SwStage::Compute) == Shader::MaxStageTypes - 1);
        if (is_compute) {
            return std::span{stages.cend() - 1, stages.cend()};
        } else {
            return std::span{stages.cbegin(), stages.cend() - 1};
        }
    }

    const Shader::Info& GetStage(Shader::SwStage stage) const noexcept {
        return *stages[u32(stage)];
    }

    bool IsCompute() const {
        return is_compute;
    }

    using DescriptorWrites = std::vector<vk::WriteDescriptorSet>;
    /// `image_infos` and `buffer_infos`: the arrays the writes point into, if known (their
    /// descriptors are then copied for the recording thread in one piece each).
    /// B4S M2: in the slot layout `set_writes` are set 1's and `set0` is bound as set 0 (none: no set 0).
    void BindResources(DescriptorWrites& set_writes, const Shader::PushData& push_data,
                       std::span<const vk::DescriptorImageInfo> image_infos = {},
                       std::span<const vk::DescriptorBufferInfo> buffer_infos = {},
                       vk::DescriptorSet set0 = {}) const;

    /// B4S M2 (nDraw native, B4S_NDRAW_NATIVE=m2; GraphicsPipeline::BuildDescSetLayout): the pipeline is in
    /// LIFT's API-slot layout (shader_recompiler/slot_layout.h). Set 0 (Set0Layout) holds the sampled images
    /// and samplers, bound from the descriptor-set cache; set 1 (desc_layout) the buffers and storage images,
    /// pushed (uses_push_descriptors) or else from the descriptor heap.
    bool SlotLayout() const noexcept {
        return slot_layout;
    }
    /// The binding table of the stage at `index` (SwStage) the layout was built from.
    std::span<const Shader::SlotBinding> SlotBindings(u32 index) const noexcept {
        return slot_tables[index];
    }
    vk::DescriptorSetLayout Set0Layout() const noexcept {
        return *set0_layout;
    }
    /// Set 0's descriptors: sampled images, samplers.
    u32 Set0Images() const noexcept {
        return set0_images;
    }
    u32 Set0Samplers() const noexcept {
        return set0_samplers;
    }
    /// A set 0 from the descriptor heap (the cache could not allocate one), for the caller to write.
    vk::DescriptorSet CommitSet0() const;

protected:
    [[nodiscard]] std::string GetDebugString() const;
    /// Records the push of `writes` into set `set` (the copies for a deferred recording thread).
    void PushWrites(DescriptorWrites& set_writes, std::span<const vk::DescriptorImageInfo> image_infos,
                    std::span<const vk::DescriptorBufferInfo> buffer_infos, u32 set) const;

    const Instance& instance;
    Scheduler& scheduler;
    DescriptorHeap& desc_heap;
    const Shader::Profile& profile;
    vk::UniquePipeline pipeline;
    vk::Result create_result = vk::Result::eSuccess; ///< B4S, 2026-12-08: CreateResult
    vk::UniquePipelineLayout pipeline_layout;
    vk::UniqueDescriptorSetLayout desc_layout;
    std::array<const Shader::Info*, Shader::MaxStageTypes> stages{};
    bool uses_push_descriptors{};
    bool is_compute;
    // B4S M2: the slot layout (SlotLayout above).
    bool slot_layout{};
    vk::UniqueDescriptorSetLayout set0_layout;
    u32 set0_images{}, set0_samplers{};
    std::array<std::vector<Shader::SlotBinding>, Shader::MaxStageTypes> slot_tables;
};

} // namespace Vulkan
