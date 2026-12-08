// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "shader_recompiler/frontend/fetch_shader.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

namespace Vulkan {

void RegisterPipelineData(const ComputePipelineKey& key,
                          ComputePipeline::SerializationSupport& sdata);
void RegisterPipelineData(const GraphicsPipelineKey& key, u64 hash,
                          GraphicsPipeline::SerializationSupport& sdata);
void RegisterShaderMeta(const Shader::Info& info,
                        const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                        const Shader::StageSpecialization& spec, size_t perm_hash, size_t perm_idx);
void RegisterShaderBinary(std::vector<u32>&& spv, u64 pgm_hash, size_t perm_idx);
/// B4S, 2026-12-08: RegisterShaderMeta in two steps, for a permutation translated on a compile worker: the meta's
/// bytes made there (they read the fetch shader's V#s through the job's user data; empty for the slot layout), stored
/// by the GPU thread when it adopts the permutation.
std::vector<u8> BuildShaderMeta(const Shader::Info& info,
                                const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                                const Shader::StageSpecialization& spec, size_t perm_hash, size_t perm_idx);
void SaveShaderMeta(size_t perm_hash, std::vector<u8>&& meta);

/// B4S B4S_NDRAW_NATIVE=mesh (docs/research/ndraw-native-design.md §21.1, gpu/shim/bbport_slot_cache.h): a slot-layout
/// permutation stored under its content (meta and SPIR-V), never under its permutation index. Returns the content.
u64 RegisterSlotPermutation(const Shader::Info& info,
                            const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                            const Shader::StageSpecialization& spec, u64 pgm_hash, std::vector<u32>&& spv);
/// The content of a slot-layout permutation: its specialization and slot state (the loader checks it again).
u64 SlotPermutationContent(const Shader::Info& info, const Shader::StageSpecialization& spec, u64 pgm_hash);
/// A slot-layout pipeline's record: its key and serialization data and, per stage, the program and the permutation
/// content (zero: no stage).
void RegisterSlotPipeline(const GraphicsPipelineKey& key, GraphicsPipeline::SerializationSupport& sdata,
                          const std::array<std::pair<u64, u64>, MaxShaderStages>& stages);
/// Whether slot-layout permutations and pipelines are stored and rebuilt (B4S_NDRAW_SLOT_CACHE, default on).
bool SlotCacheEnabled();

} // namespace Vulkan
