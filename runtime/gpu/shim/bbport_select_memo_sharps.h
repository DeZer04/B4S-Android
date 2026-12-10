// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-10 (agent NATIVE, docs/research/native-engine-2026-12-10.md §6): B4S_SELECT_MEMO's per-stage part of
// the key, the sharps exactly as the pipeline selection reads them. Shared by PipelineCache::MemoKey and the host test
// tools/shader/shaderc/test_select_memo_spec.cpp, which checks it against the real Shader::StageSpecialization: equal
// hashes must mean equal specializations (the memo never answers what the selection would not), and a sharp whose
// base address or bound size alone changed (a constant buffer in the game's per-frame memory) must hash alike (the
// memo still answers in the next frame).
#pragma once

#include <cstring>

#include "bbport_select_memo.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/slot_layout.h"

namespace BbSelectMemo {

/// A buffer sharp as the selection sees it: StageSpecialization reads its stride, formats, swizzle and whether it
/// is bound (num_records != 0, its operator bool), never its base address (a constant buffer's changes every frame)
/// nor its size (only the motion-vector path reads sizes, and MemoKey does not key draws on it).
inline void HashBufferSharp(Hasher& hasher, AmdGpu::Buffer sharp) {
    sharp.base_address = 0;
    sharp.num_records = sharp.num_records != 0 ? 1 : 0;
    std::uint64_t words[2];
    static_assert(sizeof(sharp) == sizeof(words));
    std::memcpy(words, &sharp, sizeof(words));
    hasher.Add(words[0]);
    hasher.Add(words[1]);
}

/// Every sharp the stage's StageSpecialization reads, read the same way (the resources' GetSharp on the flattened
/// user data, which the caller has refreshed for this draw). Image and sampler sharps whole: their objects persist.
inline void HashStageSharps(Hasher& hasher, const Shader::Info& info) {
    hasher.Add(std::uint64_t(info.buffers.size()) | (std::uint64_t(info.images.size()) << 16) |
               (std::uint64_t(info.samplers.size()) << 32) | (std::uint64_t(info.fmasks.size()) << 48));
    for (const auto& desc : info.buffers) {
        HashBufferSharp(hasher, desc.GetSharp(info));
    }
    for (const auto& desc : info.images) {
        const AmdGpu::Image sharp = desc.GetSharp(info);
        hasher.AddBytes(&sharp, sizeof(sharp));
    }
    for (const auto& desc : info.fmasks) {
        const AmdGpu::Image sharp = desc.GetSharp(info);
        hasher.AddBytes(&sharp, sizeof(sharp));
    }
    for (const auto& desc : info.samplers) {
        const AmdGpu::Sampler sharp = desc.GetSharp(info);
        hasher.AddBytes(&sharp, sizeof(sharp));
    }
}

/// The stage's slot-layout part (B4S_NDRAW_NATIVE=m2/mesh, docs/research/ndraw-native-design.md §17): what
/// RuntimeInfo::Initialize takes from the front end's request (`layout`, the request's entry for this stage, or null)
/// and what GetSlotState reads from the program's Info. False when that state is Unknown (the Info holds another IRO's
/// table): the selection then always translates a new permutation (an Unknown specialization equals nothing), so such
/// a draw must not be keyed. (2026-12-10, round 2.)
inline bool HashStageSlot(Hasher& hasher, const Shader::Info& info, const Shader::SlotLayout* layout) {
    const bool enabled = layout && layout->Enabled();
    if (enabled && info.slot_iro_hash != layout->iro_hash) {
        return false;
    }
    hasher.Add(enabled ? layout->iro_hash : 0);
    hasher.Add(info.slot_iro_hash);
    hasher.Add(info.slot_layout_failed ? 1 : 0);
    return true;
}

/// The vertex stage's fetch shader as the selection reads it: its parse (attributes and the offset registers; the
/// caller has made sure it is the parse of the code there now) and the V# each attribute reads through its user-data
/// pointer (StageSpecialization's vs_attribs: number class, swizzle, whether bound), the base address left out.
inline void HashFetchAttributes(Hasher& hasher, const Shader::Gcn::FetchShaderData& data, const Shader::Info& info) {
    hasher.Add(std::uint64_t(std::uint8_t(data.vertex_offset_sgpr)) |
               (std::uint64_t(std::uint8_t(data.instance_offset_sgpr)) << 8) |
               (std::uint64_t(data.attributes.size()) << 16));
    for (const auto& attrib : data.attributes) {
        hasher.Add(std::uint64_t(attrib.semantic) | (std::uint64_t(attrib.dest_vgpr) << 8) |
                   (std::uint64_t(attrib.num_elements) << 16) | (std::uint64_t(attrib.sgpr_base) << 24) |
                   (std::uint64_t(attrib.dword_offset) << 32) | (std::uint64_t(attrib.instance_data) << 40) |
                   (std::uint64_t(attrib.inst_offset) << 48) | (std::uint64_t(attrib.data_format) << 56));
        hasher.Add(attrib.num_format);
        HashBufferSharp(hasher, attrib.GetSharp(info));
    }
}

} // namespace BbSelectMemo
