// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <span>

#include <boost/container/small_vector.hpp>
#include <boost/container/static_vector.hpp>

#include "shader_recompiler/resource.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_pipeline_common.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

Pipeline::Pipeline(const Instance& instance_, Scheduler& scheduler_, DescriptorHeap& desc_heap_,
                   const Shader::Profile& profile_, vk::PipelineCache pipeline_cache,
                   bool is_compute_ /*= false*/)
    : instance{instance_}, scheduler{scheduler_}, desc_heap{desc_heap_}, profile{profile_},
      is_compute{is_compute_} {}

Pipeline::~Pipeline() = default;


namespace {
// The descriptor set the heap path (no push descriptors) bound last on this recording thread, to skip binding
// it again. B4S M2: a set 0 bound for the slot layout resets it (it replaces whatever set 0 was bound).
// B4S, 2026-12-07 (B4S_TLS_SLOTS): per recording thread as before, without the TLSDESC call of a thread_local; the
// raw handles (vulkan-hpp's handle constructors are not constexpr, and the slots are constant-initialized).
struct BoundSet {
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkCommandBuffer cmdbuf = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
};
constinit BbPm4::ThreadSlots<BoundSet, 8> bound_sets;
BoundSet& BoundSetOfThread() {
    return bound_sets.Get<BoundSet>();
}
} // namespace

void Pipeline::BindResources(DescriptorWrites& set_writes, const Shader::PushData& push_data,
                             std::span<const vk::DescriptorImageInfo> image_infos,
                             std::span<const vk::DescriptorBufferInfo> buffer_infos,
                             vk::DescriptorSet set0) const {
    const auto bind_point =
        IsCompute() ? vk::PipelineBindPoint::eCompute : vk::PipelineBindPoint::eGraphics;
    const auto stage_flags = IsCompute() ? vk::ShaderStageFlagBits::eCompute : AllGraphicsStageBits;
    const vk::PipelineLayout layout = *pipeline_layout;
    scheduler.Record([layout, stage_flags, push_data](vk::CommandBuffer cmdbuf) {
        cmdbuf.pushConstants(layout, stage_flags, 0u, sizeof(push_data), &push_data);
    });

    // B4S M2 (slot layout): set 0 from the descriptor-set cache, written before this and not again while a
    // submission that binds it is pending; then set 1, pushed like the sequential layout's set 0. Set 0 first:
    // binding it with this layout may disturb a set 1 bound with another one.
    if (slot_layout) {
        if (set0) {
            scheduler.Record([bind_point, layout, set0](vk::CommandBuffer cmdbuf) {
                BoundSetOfThread() = {};
                cmdbuf.bindDescriptorSets(bind_point, layout, 0, set0, {});
            });
        }
        if (set_writes.empty()) {
            return;
        }
        if (uses_push_descriptors) {
            PushWrites(set_writes, image_infos, buffer_infos, 1);
            return;
        }
        const auto desc_set = desc_heap.Commit(*desc_layout);
        for (auto& set_write : set_writes) {
            set_write.dstSet = desc_set;
        }
        instance.GetDevice().updateDescriptorSets(set_writes, {});
        scheduler.Record([bind_point, layout, desc_set](vk::CommandBuffer cmdbuf) {
            cmdbuf.bindDescriptorSets(bind_point, layout, 1, desc_set, {});
        });
        return;
    }

    // Bind descriptor set.
    if (set_writes.empty()) {
        return;
    }

    if (uses_push_descriptors) {
        PushWrites(set_writes, image_infos, buffer_infos, 0);
        return;
    }

    // Descriptor set updates are device calls: they stay on this thread.
    const auto desc_set = desc_heap.Commit(*desc_layout);
    for (auto& set_write : set_writes) {
        set_write.dstSet = desc_set;
    }
    instance.GetDevice().updateDescriptorSets(set_writes, {});
    scheduler.Record([bind_point, layout, desc_set](vk::CommandBuffer cmdbuf) {
        auto& bound_set = BoundSetOfThread();
        const BoundSet now{static_cast<VkDescriptorSet>(desc_set), static_cast<VkCommandBuffer>(cmdbuf),
                           static_cast<VkPipelineLayout>(layout)};
        if (bound_set.cmdbuf != now.cmdbuf || bound_set.set != now.set || bound_set.layout != now.layout) {
            cmdbuf.bindDescriptorSets(bind_point, layout, 0, desc_set, {});
            bound_set = now;
        }
    });
}

void Pipeline::PushWrites(DescriptorWrites& set_writes,
                          std::span<const vk::DescriptorImageInfo> image_infos,
                          std::span<const vk::DescriptorBufferInfo> buffer_infos, u32 set) const {
    const auto bind_point =
        IsCompute() ? vk::PipelineBindPoint::eCompute : vk::PipelineBindPoint::eGraphics;
    const vk::PipelineLayout layout = *pipeline_layout;
    if (!scheduler.IsRecordingDeferred()) {
        scheduler.Record([&](vk::CommandBuffer cmdbuf) {
            cmdbuf.pushDescriptorSetKHR(bind_point, layout, set, set_writes);
        });
        return;
    }
    // Writes and the infos they point to are laid out in the recording chunk, with the
    // pointers already aimed at those copies: the command only carries a span.
    // engine: when every write points into the caller's info arrays (draws and
    // dispatches), each array is copied once and the pointers are rebased: a copy per
    // descriptor (two per write) cost the draw recording thread ~3% of its time.
    const auto within = [](const auto* p, u32 count, const auto& array) {
        return p >= array.data() && p + count <= array.data() + array.size();
    };
    bool bulk = !image_infos.empty() || !buffer_infos.empty();
    for (const auto& write : set_writes) {
        if (!bulk) {
            break;
        }
        bulk = !write.pTexelBufferView &&
               (!write.pImageInfo || within(write.pImageInfo, write.descriptorCount,
                                            image_infos)) &&
               (!write.pBufferInfo || within(write.pBufferInfo, write.descriptorCount,
                                             buffer_infos));
    }
    if (bulk) {
        scheduler.ReserveRecordData(set_writes.size() * sizeof(vk::WriteDescriptorSet) +
                                    image_infos.size_bytes() + buffer_infos.size_bytes() +
                                    256);
        const auto writes =
            scheduler.RecordData(std::span<const vk::WriteDescriptorSet>{set_writes});
        const auto images = scheduler.RecordData(image_infos);
        const auto buffers = scheduler.RecordData(buffer_infos);
        auto* patched = const_cast<vk::WriteDescriptorSet*>(writes.data());
        for (size_t i = 0; i < writes.size(); ++i) {
            auto& write = patched[i];
            if (write.pImageInfo) {
                write.pImageInfo = images.data() + (write.pImageInfo - image_infos.data());
            }
            if (write.pBufferInfo) {
                write.pBufferInfo = buffers.data() + (write.pBufferInfo - buffer_infos.data());
            }
        }
        scheduler.Record([bind_point, layout, writes, set](vk::CommandBuffer cmdbuf) {
            cmdbuf.pushDescriptorSetKHR(bind_point, layout, set, writes);
        });
        return;
    }
    size_t bytes = set_writes.size() * sizeof(vk::WriteDescriptorSet) + 64;
    for (const auto& write : set_writes) {
        bytes += write.descriptorCount *
                     (sizeof(vk::DescriptorBufferInfo) + sizeof(vk::DescriptorImageInfo) +
                      sizeof(vk::BufferView)) +
                 32;
    }
    scheduler.ReserveRecordData(bytes);
    const auto writes = scheduler.RecordData(std::span<const vk::WriteDescriptorSet>{set_writes});
    auto* patched = const_cast<vk::WriteDescriptorSet*>(writes.data());
    for (size_t i = 0; i < writes.size(); ++i) {
        auto& write = patched[i];
        if (write.pBufferInfo) {
            write.pBufferInfo = scheduler.RecordData(std::span{write.pBufferInfo, write.descriptorCount}).data();
        }
        if (write.pImageInfo) {
            write.pImageInfo = scheduler.RecordData(std::span{write.pImageInfo, write.descriptorCount}).data();
        }
        if (write.pTexelBufferView) {
            write.pTexelBufferView =
                scheduler.RecordData(std::span{write.pTexelBufferView, write.descriptorCount}).data();
        }
    }
    scheduler.Record([bind_point, layout, writes, set](vk::CommandBuffer cmdbuf) {
        cmdbuf.pushDescriptorSetKHR(bind_point, layout, set, writes);
    });
}

vk::DescriptorSet Pipeline::CommitSet0() const {
    return desc_heap.Commit(*set0_layout);
}

std::string Pipeline::GetDebugString() const {
    std::string stage_desc;
    for (const auto& stage : stages) {
        if (stage) {
            const auto shader_name = PipelineCache::GetShaderName(stage->hw_stage, stage->pgm_hash);
            if (stage_desc.empty()) {
                stage_desc = shader_name;
            } else {
                stage_desc = fmt::format("{},{}", stage_desc, shader_name);
            }
        }
    }
    return stage_desc;
}

} // namespace Vulkan
