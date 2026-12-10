// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <miniz.h>
#if defined(__linux__)
#include <sched.h>
#endif
#include "common/hash.h"
#include "common/serdes.h"
#include "common/thread.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/slot_layout_compute.h"
#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_pipeline_serialization.h" // B4S, 2026-12-08: BuildShaderMeta
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "bbport_ndraw.h"
#include "bbport_slot_cache.h"

namespace Serialization {
/* You should increment versions below once corresponding serialization scheme is changed. */
static constexpr u32 ShaderBinaryVersion = 9u; // engine: GS ring slot fold, 1D images as 2D; MSAA setting
#if defined(__aarch64__)
// B4S: on arm64 the cached SRT walker is srt_vm bytecode, not x86 code, so arm64 caches get their
// own meta version and never load a PC cache's walker. Prebuild recipes skip the walker bytes, so
// PC recipes are still accepted (LoadShaderMeta with sharps).
static constexpr u32 ShaderMetaVersion = 0x100u | 9u;
#else
static constexpr u32 ShaderMetaVersion = 9u;   // recipe: fetch shader V# descriptors serialized
#endif
static constexpr u32 PcShaderMetaVersion = 9u;
// B4S: set in the meta version of a permutation in the slot layout (shader_recompiler/slot_layout.h): its
// meta ends in a slot block. Builds without the slot layout reject the version, so they never take
// such a permutation for one in the sequential layout.
static constexpr u32 SlotMetaFlag = 0x200u;
static constexpr u32 PipelineKeyVersion = 7u;  // engine: GS permutations re-indexed; MSAA setting

// bbport: shader binaries carry no version of their own inside the blob, so embed the version in
// the filename so rebuilt binaries with a bumped version never collide with or load stale SPIR-V.
static std::string ShaderBinaryName(u64 pgm_hash, size_t perm_idx) {
    return fmt::format("{:#018x}_{}_v{}", pgm_hash, perm_idx, ShaderBinaryVersion);
}
} // namespace Serialization

namespace Vulkan {

/// SacredFire: set while the shader prebuild reads recipe entries (see PrebuildFromRecipe).
thread_local bool g_prebuild_reading = false;

void RegisterPipelineData(const ComputePipelineKey& key,
                          ComputePipeline::SerializationSupport& sdata) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar{};
    Serialization::Writer pldata{ar};

    pldata.Write(Serialization::PipelineKeyVersion);
    pldata.Write(u32{1}); // compute

    key.Serialize(ar);
    sdata.Serialize(ar);

    Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey,
                                       fmt::format("c_{:#018x}", key.value), ar.TakeOff());
}

void RegisterPipelineData(const GraphicsPipelineKey& key, u64 hash,
                          GraphicsPipeline::SerializationSupport& sdata) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar{};
    Serialization::Writer pldata{ar};

    pldata.Write(Serialization::PipelineKeyVersion);
    pldata.Write(u32{0}); // graphics

    key.Serialize(ar);
    sdata.Serialize(ar);

    Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey,
                                       fmt::format("g_{:#018x}", hash), ar.TakeOff());
}

void RegisterShaderMeta(const Shader::Info& info,
                        const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                        const Shader::StageSpecialization& spec, size_t perm_hash,
                        size_t perm_idx) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }
    SaveShaderMeta(perm_hash, BuildShaderMeta(info, fetch_shader_data, spec, perm_hash, perm_idx));
}

void SaveShaderMeta(size_t perm_hash, std::vector<u8>&& meta) {
    if (meta.empty() || !Storage::DataBase::Instance().IsOpened()) {
        return;
    }
    Storage::DataBase::Instance().Save(Storage::BlobType::ShaderMeta, fmt::format("{:#018x}", perm_hash),
                                       std::move(meta));
}

std::vector<u8> BuildShaderMeta(const Shader::Info& info,
                                const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                                const Shader::StageSpecialization& spec, size_t perm_hash, size_t perm_idx) {
    // B4S: a permutation in the slot layout (nDraw native, B4S_NDRAW_NATIVE=m2/mesh) is not stored. Its stage
    // binds by the table of one pass's InputResourceOffsets, which the program's Info holds only while that pass
    // is drawn, and the warm-up has no slot request to rebuild its pipeline from: rebuilt in the sequential
    // layout over slot-layout SPIR-V it crashed the driver at every later start (Poco X6, 2026-12-06). Stored at
    // its permutation index it could also replace the sequential permutation another session saved there.
    // These permutations are translated again in each native session (design doc §19.1).
    if (spec.runtime_info.slot_layout.Enabled()) {
        return {};
    }

    Serialization::Archive ar;
    Serialization::Writer meta{ar};

    const bool slot_layout = false; // see above: never stored in the slot layout
    meta.Write(Serialization::ShaderMetaVersion | (slot_layout ? Serialization::SlotMetaFlag : 0u));
    meta.Write(Serialization::ShaderBinaryVersion);

    meta.Write(perm_hash);
    meta.Write(perm_idx);

    spec.Serialize(ar);
    info.Serialize(ar);

    // Record the vertex buffer descriptors read by the fetch shader via user data pointers so
    // offline shader recipe translation can replay this permutation without live guest memory.
    std::vector<Shader::Info::ReplaySharp> sharps;
    if (fetch_shader_data) {
        for (const auto& attrib : fetch_shader_data->attributes) {
            const auto buffer = info.ReadUdReg<AmdGpu::Buffer>(attrib.sgpr_base, attrib.dword_offset);
            Shader::Info::ReplaySharp sharp{attrib.sgpr_base, attrib.dword_offset, {}};
            std::memcpy(sharp.dwords.data(), &buffer,
                        std::min(sizeof(buffer), sizeof(sharp.dwords)));
            sharps.push_back(sharp);
        }
    }
    Serialization::Writer extra{ar};
    extra.Write(static_cast<u32>(sharps.size()));
    for (const auto& sharp : sharps) {
        extra.Write(&sharp, sizeof(sharp));
    }
    if (slot_layout) {
        Shader::SerializeSlotState(ar, info, spec.runtime_info);
    }
    return ar.TakeOff();
}

void RegisterShaderBinary(std::vector<u32>&& spv, u64 pgm_hash, size_t perm_idx) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Storage::DataBase::Instance().Save(Storage::BlobType::ShaderBinary,
                                       Serialization::ShaderBinaryName(pgm_hash, perm_idx),
                                       std::move(spv));
}

static_assert(MaxShaderStages <= BbSlotCache::kMaxStages, "slot pipeline records hold every stage");

bool SlotCacheEnabled() {
    static const bool on = [] {
        const char* env = std::getenv("B4S_NDRAW_SLOT_CACHE");
        return !(env && env[0] == '0');
    }();
    return on;
}

u64 SlotPermutationContent(const Shader::Info& info, const Shader::StageSpecialization& spec, u64 pgm_hash) {
    Serialization::Archive ar;
    spec.Serialize(ar);
    Shader::SerializeSlotState(ar, info, spec.runtime_info);
    const std::vector<u8> bytes = ar.TakeOff();
    return BbSlotCache::Hash(bytes.data(), bytes.size(),
                             pgm_hash ^ (u64(Serialization::ShaderMetaVersion) << 32 | Serialization::ShaderBinaryVersion));
}

u64 RegisterSlotPermutation(const Shader::Info& info,
                            const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                            const Shader::StageSpecialization& spec, u64 pgm_hash, std::vector<u32>&& spv) {
    if (!Storage::DataBase::Instance().IsOpened() || !SlotCacheEnabled() || !spec.runtime_info.slot_layout.Enabled() ||
        spv.empty()) {
        return 0;
    }
    const u64 content = SlotPermutationContent(info, spec, pgm_hash);
    // The meta as the slot layout's always was (version with SlotMetaFlag, its trailing slot block), its
    // permutation hash and index 0: the name carries what identifies it.
    Serialization::Archive ar;
    Serialization::Writer meta{ar};
    meta.Write(Serialization::ShaderMetaVersion | Serialization::SlotMetaFlag);
    meta.Write(Serialization::ShaderBinaryVersion);
    meta.Write(u64{0});
    meta.Write(size_t{0});
    spec.Serialize(ar);
    info.Serialize(ar);
    std::vector<Shader::Info::ReplaySharp> sharps;
    if (fetch_shader_data) {
        for (const auto& attrib : fetch_shader_data->attributes) {
            const auto buffer = info.ReadUdReg<AmdGpu::Buffer>(attrib.sgpr_base, attrib.dword_offset);
            Shader::Info::ReplaySharp sharp{attrib.sgpr_base, attrib.dword_offset, {}};
            std::memcpy(sharp.dwords.data(), &buffer, std::min(sizeof(buffer), sizeof(sharp.dwords)));
            sharps.push_back(sharp);
        }
    }
    Serialization::Writer extra{ar};
    extra.Write(static_cast<u32>(sharps.size()));
    for (const auto& sharp : sharps) {
        extra.Write(&sharp, sizeof(sharp));
    }
    Shader::SerializeSlotState(ar, info, spec.runtime_info);
    Storage::DataBase::Instance().Save(Storage::BlobType::ShaderMeta, BbSlotCache::MetaName(pgm_hash, content),
                                       ar.TakeOff());
    Storage::DataBase::Instance().Save(Storage::BlobType::ShaderBinary,
                                       BbSlotCache::BinaryName(pgm_hash, content, Serialization::ShaderBinaryVersion),
                                       std::move(spv));
    return content;
}

void RegisterSlotPipeline(const GraphicsPipelineKey& key, GraphicsPipeline::SerializationSupport& sdata,
                          const std::array<std::pair<u64, u64>, MaxShaderStages>& stages) {
    if (!Storage::DataBase::Instance().IsOpened() || !SlotCacheEnabled()) {
        return;
    }
    BbSlotCache::Record record;
    record.num_stages = MaxShaderStages;
    for (u32 i = 0; i < MaxShaderStages; ++i) {
        if (key.stage_hashes[i] && (!stages[i].first || !stages[i].second)) {
            return; // a stage without its stored permutation: the record could not be rebuilt
        }
        record.stages[i] = {stages[i].first, stages[i].second};
    }
    Serialization::Archive key_ar;
    key.Serialize(key_ar);
    record.key = key_ar.TakeOff();
    Serialization::Archive sdata_ar;
    sdata.Serialize(sdata_ar);
    record.sdata = sdata_ar.TakeOff();
    const u64 name = BbSlotCache::NameHash(record.key, sizeof(key.stage_hashes), record);
    Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey, BbSlotCache::RecordName(name),
                                       BbSlotCache::Encode(record));
}

bool LoadShaderMeta(Serialization::Archive& ar, Shader::Info& info,
                    std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                    Shader::StageSpecialization& spec, size_t& perm_idx,
                    std::vector<Shader::Info::ReplaySharp>* sharps = nullptr, bool allow_slot = false) {
    Serialization::Reader meta{ar};

    u32 meta_version{};
    meta.Read(meta_version);
    const bool slot_layout = (meta_version & Serialization::SlotMetaFlag) != 0;
    meta_version &= ~Serialization::SlotMetaFlag;
    // B4S: a slot-layout permutation is loaded only by the slot pass (§21.1: PreloadSlotPipelines, which builds
    // its pipelines in the slot layout); everywhere else (index-named metas written before 2026-12-06 among them) it
    // is skipped like a stale one: a pipeline of it rebuilt in the sequential layout over slot-layout SPIR-V crashed
    // the driver in the warm-up.
    if (slot_layout && !allow_slot) {
        return false;
    }
    const bool valid_meta_version =
        sharps ? (meta_version == Serialization::ShaderMetaVersion ||
                  meta_version == Serialization::PcShaderMetaVersion || meta_version == 8u)
               : (meta_version == Serialization::ShaderMetaVersion);
    if (!valid_meta_version) {
        return false;
    }

    u32 binary_version{};
    meta.Read(binary_version);
    if (binary_version != Serialization::ShaderBinaryVersion) {
        return false;
    }

    u64 perm_hash_ar{};
    meta.Read(perm_hash_ar);
    meta.Read(perm_idx);

    spec.Deserialize(ar);
    info.Deserialize(ar);
    if (sharps) {
        if (meta_version >= 9u) {
            Serialization::Reader extra{ar};
            u32 count{};
            extra.Read(count);
            if (count > 64) {
                return false;
            }
            sharps->resize(count);
            for (auto& sharp : *sharps) {
                extra.Read(&sharp, sizeof(sharp));
            }
        } else {
            sharps->clear();
        }
    }
    if (slot_layout) {
        // B4S: the slot block follows the fetch V#s (read above for a recipe, skipped here otherwise)
        if (!sharps) {
            Serialization::Reader extra{ar};
            u32 count{};
            extra.Read(count);
            if (count > 64) {
                return false;
            }
            ar.Advance(count * sizeof(Shader::Info::ReplaySharp));
        }
        if (!Shader::DeserializeSlotState(ar, info, spec.runtime_info)) {
            return false;
        }
    }
    spec.slot_state = Shader::GetSlotState(info, spec.runtime_info);

    // Motion vertex shaders embed session-local buffer device addresses. They must be
    // recompiled for the current allocation, never loaded from a previous process.
    if (info.hw_stage == Shader::HwStage::Vertex && spec.runtime_info.hw.vs.motion_vectors) {
        return false;
    }

    // engine: only the vertex stage carries a fetch shader. Stages are loaded in SwStage order
    // (fragment, tessellation, vertex, geometry), and an unconditional assignment let a geometry
    // stage clear the fetch shader the vertex stage had just set: every preloaded pipeline with a
    // geometry shader (the game's fur) was built without vertex inputs. RefreshGraphicsKey keeps the
    // last stage that had one; do the same here.
    if (spec.fetch_shader_data) {
        fetch_shader_data = spec.fetch_shader_data;
    }
    return true;
}

void ComputePipelineKey::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer key{ar};
    key.Write(value);
}

bool ComputePipelineKey::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader key{ar};
    key.Read(value);
    return true;
}

void ComputePipeline::SerializationSupport::Serialize(Serialization::Archive& ar) const {
    // Nothing here yet
    return;
}

bool ComputePipeline::SerializationSupport::Deserialize(Serialization::Archive& ar) {
    // Nothing here yet
    return true;
}

bool PipelineCache::LoadComputePipeline(Serialization::Archive& ar) {
    compute_key.Deserialize(ar);

    ComputePipeline::SerializationSupport sdata{};
    sdata.Deserialize(ar);

    std::vector<u8> meta_blob;
    Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta,
                                       fmt::format("{:#018x}", compute_key.value), meta_blob);
    if (meta_blob.empty()) {
        return false;
    }

    Serialization::Archive meta_ar{std::move(meta_blob)};

    if (!LoadPipelineStage(meta_ar, 0)) {
        return false;
    }

    // engine: built before it is inserted: a pipeline the driver rejects while preloading throws
    // (Serialization::CorruptData) and leaves no empty entry behind.
    auto pipeline =
        std::make_unique<ComputePipeline>(instance, scheduler, desc_heap, profile, *pipeline_cache,
                                          compute_key, *sel.infos[0], sel.modules[0], sdata, true);
    const auto [it, is_new] = compute_pipelines.try_emplace(compute_key);
    ASSERT(is_new);
    it.value() = std::move(pipeline);

    sel.infos.fill(nullptr);
    sel.modules.fill(nullptr);

    return true;
}

void GraphicsPipelineKey::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer key{ar};

    key.Write(this, sizeof(*this));
}

bool GraphicsPipelineKey::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader key{ar};

    key.Read(this, sizeof(*this));
    return true;
}

void GraphicsPipeline::SerializationSupport::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer sdata{ar};

    sdata.Write(&vertex_attributes, sizeof(vertex_attributes));
    sdata.Write(&vertex_bindings, sizeof(vertex_bindings));
    sdata.Write(&divisors, sizeof(divisors));
    sdata.Write(multisampling);
    sdata.Write(tcs);
    sdata.Write(tes);
}

bool GraphicsPipeline::SerializationSupport::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader sdata{ar};

    sdata.Read(&vertex_attributes, sizeof(vertex_attributes));
    sdata.Read(&vertex_bindings, sizeof(vertex_bindings));
    sdata.Read(&divisors, sizeof(divisors));
    sdata.Read(multisampling);
    sdata.Read(tcs);
    sdata.Read(tes);
    return true;
}

bool PipelineCache::LoadGraphicsPipeline(Serialization::Archive& ar) {
    sel.graphics_key.Deserialize(ar);

    GraphicsPipeline::SerializationSupport sdata{};
    sdata.Deserialize(ar);

    for (int stage_idx = 0; stage_idx < MaxShaderStages; ++stage_idx) {
        const auto& hash = sel.graphics_key.stage_hashes[stage_idx];
        if (!hash) {
            continue;
        }

        std::vector<u8> meta_blob;
        Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta,
                                           fmt::format("{:#018x}", hash), meta_blob);
        if (meta_blob.empty()) {
            return false;
        }

        Serialization::Archive meta_ar{std::move(meta_blob)};

        if (!LoadPipelineStage(meta_ar, stage_idx)) {
            return false;
        }
    }

    // B4S: built from its serialized data; not the selection's runtime infos (not this pipeline's: see
    // PreparePreload)
    static const std::array<Shader::RuntimeInfo, MaxShaderStages> preload_runtime_infos{};
    auto pipeline = std::make_unique<GraphicsPipeline>(
        instance, scheduler, desc_heap, profile, sel.graphics_key, *pipeline_cache, sel.infos,
        preload_runtime_infos, sel.fetch_shader, sel.modules, sdata, true);
    const auto [it, is_new] = graphics_pipelines.try_emplace(sel.graphics_key);
    ASSERT(is_new);
    it.value() = std::move(pipeline);

    sel.infos.fill(nullptr);
    sel.modules.fill(nullptr);
    sel.fetch_shader.reset();

    return true;
}

bool PipelineCache::LoadPipelineStage(Serialization::Archive& ar, size_t stage) {
    auto program = std::make_unique<Program>();
    Shader::StageSpecialization spec{};
    spec.info = &program->info;
    size_t perm_idx{};
    if (!LoadShaderMeta(ar, program->info, sel.fetch_shader, spec, perm_idx)) {
        return false;
    }

    std::vector<u32> spv{};
    Storage::DataBase::Instance().Load(
        Storage::BlobType::ShaderBinary,
        Serialization::ShaderBinaryName(program->info.pgm_hash, perm_idx), spv);
    // engine: a SPIR-V binary starts with its magic number and a 5-word header; anything else is
    // a damaged file (crash or power loss while it was written) the driver must not see.
    if (spv.size() < 5 || spv[0] != 0x07230203u) {
        if (!spv.empty()) {
            throw Serialization::CorruptData{"damaged SPIR-V in the shader cache"};
        }
        return false;
    }

    // Permutation hash depends on shader variation index. To prevent collisions, we need insert it
    // at the exact position rather than append

    vk::ShaderModule module{};
    // engine: a module the driver rejects is a damaged entry (WarmUp rebuilds the cache), not a
    // fatal error as in CompileSPV.
    const auto compile = [&] {
        auto [result, created] = instance.GetDevice().createShaderModule(
            {.codeSize = spv.size() * sizeof(u32), .pCode = spv.data()});
        if (result != vk::Result::eSuccess) {
            throw Serialization::CorruptData{"cached SPIR-V rejected by the driver"};
        }
        return created;
    };

    auto [it_pgm, new_program] = program_cache.try_emplace(program->info.pgm_hash);
    if (new_program) {
        module = compile();
        it_pgm.value() = std::move(program);
    } else {
        const auto& it = std::ranges::find(it_pgm.value()->modules, spec, &Program::Module::spec);
        if (it != it_pgm.value()->modules.end()) {
            // A matching permutation is valid only at its original index. A different index means
            // the store holds entries from more than one cache generation, so this pipeline is
            // left to compile at runtime.
            const auto idx = std::distance(it_pgm.value()->modules.begin(), it);
            if (perm_idx != idx) {
                LOG_WARNING(Render_Vulkan,
                            "Cached permutation {} of {}_{:x} conflicts with index {}, skipping "
                            "preload",
                            perm_idx, program->info.hw_stage, program->info.pgm_hash, idx);
                return false;
            }
            module = it->module;
        } else {
            module = compile();
        }
        // B4S slot layout: the program's Info carries the binding table of the slot layout it is used in
        if (spec.runtime_info.slot_layout.Enabled() &&
            it_pgm.value()->info.slot_iro_hash != program->info.slot_iro_hash) {
            Shader::AdoptSlotState(it_pgm.value()->info, program->info);
        }
    }
    it_pgm.value()->InsertPermut(module, std::move(spec), perm_idx);

    sel.infos[stage] = &it_pgm.value()->info;
    sel.modules[stage] = module;

    return true;
}

namespace {

std::filesystem::path EnvPath(const char* name) {
#ifdef _WIN32
    const std::wstring wide(name, name + std::strlen(name));
    const wchar_t* value = _wgetenv(wide.c_str());
    return value && *value ? std::filesystem::path{value} : std::filesystem::path{};
#else
    const char* value = std::getenv(name);
    return value && *value ? std::filesystem::path{value} : std::filesystem::path{};
#endif
}

bool ReadWhole(const std::filesystem::path& path, std::vector<u8>& out) {
    std::ifstream file{path, std::ios::binary};
    if (!file) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(file), {});
    return true;
}

std::string ReadText(const std::filesystem::path& path) {
    std::ifstream file{path};
    return file ? std::string(std::istreambuf_iterator<char>(file), {}) : std::string{};
}

void WriteText(const std::filesystem::path& path, const std::string& text, bool append = false) {
    std::ofstream file{path, append ? std::ios::app : std::ios::trunc};
    file << text;
}

/// scripts/gcn_shaders.py: "BBGCN002", u32 count, u32 0, count x {u64 hash, u32 offset,
/// u32 bytes, u32 type, u32 0}, then the code of each shader. Geometry copy shaders (type 6)
/// share a hash with their geometry shader and are kept separate.
struct GcnPack {
    static constexpr u32 CopyShaderType = 6;
    std::vector<u8> data;
    std::unordered_map<u64, std::span<const u32>> code;
    std::unordered_map<u64, std::span<const u32>> copy_code;

    bool Load(const std::filesystem::path& path) {
        constexpr size_t EntrySize = 24;
        if (!ReadWhole(path, data) || data.size() < 16 ||
            std::memcmp(data.data(), "BBGCN002", 8) != 0) {
            return false;
        }
        u32 count{};
        std::memcpy(&count, data.data() + 8, sizeof(count));
        if (16 + u64{count} * EntrySize > data.size()) {
            return false;
        }
        for (u32 i = 0; i < count; ++i) {
            const u8* entry = data.data() + 16 + u64{i} * EntrySize;
            u64 hash{};
            u32 offset{}, bytes{}, type{};
            std::memcpy(&hash, entry, 8);
            std::memcpy(&offset, entry + 8, 4);
            std::memcpy(&bytes, entry + 12, 4);
            std::memcpy(&type, entry + 16, 4);
            if (offset % 4 || bytes % 4 || bytes == 0 || u64{offset} + bytes > data.size()) {
                return false;
            }
            const std::span shader{reinterpret_cast<const u32*>(data.data() + offset), bytes / 4};
            (type == CopyShaderType ? copy_code : code).emplace(hash, shader);
        }
        return true;
    }
};

/// B4S BB_WARMUP_THREADS=<1..8> (default 1: the serial loops as before): threads that create the
/// cached and recipe pipelines in the driver, and translate recipe shaders.
u32 WarmupThreads() {
    const char* env = std::getenv("BB_WARMUP_THREADS");
    if (!env || !*env) {
        return 1;
    }
    return std::clamp<u32>(u32(std::strtoul(env, nullptr, 10)), 1u, 8u);
}

/// B4S BB_WARMUP_FIRST=<file>: hex program hashes (any whitespace-separated tokens, e.g. a GPU profile's
/// list of hot shaders); pipelines using one of these programs are created first.
std::unordered_set<u64> WarmupFirst() {
    std::unordered_set<u64> hot;
    const auto path = EnvPath("BB_WARMUP_FIRST");
    if (path.empty()) {
        return hot;
    }
    std::ifstream file{path};
    std::string token;
    while (file >> token) {
        char* end{};
        const u64 value = std::strtoull(token.c_str(), &end, 16);
        if (end != token.c_str() && value) {
            hot.insert(value);
        }
    }
    return hot;
}

/// A warm-up worker: named, and kept on the fastest cores the thread may use (the CPUs with the
/// highest cpuinfo_max_freq within its affinity; Poco X6: the four Cortex-A78). Placement is asked
/// within the allowed set, so it cannot fail for a cpuset reason (big-core-placement.md).
void PlaceWarmupWorker(u32 index) {
    Common::SetCurrentThreadName(fmt::format("bb:Warmup{}", index).c_str());
#if defined(__linux__)
    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) {
        return;
    }
    long best = 0;
    cpu_set_t fast;
    CPU_ZERO(&fast);
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (!CPU_ISSET(cpu, &allowed)) {
            continue;
        }
        char path[96];
        std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", cpu);
        std::ifstream file{path};
        long freq = 0;
        if (!(file >> freq)) {
            continue;
        }
        if (freq > best) {
            best = freq;
            CPU_ZERO(&fast);
        }
        if (freq == best) {
            CPU_SET(cpu, &fast);
        }
    }
    if (best && CPU_COUNT(&fast) < CPU_COUNT(&allowed)) {
        sched_setaffinity(0, sizeof(fast), &fast);
    }
#endif
}

double MsSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

} // namespace

struct PipelineCache::PreloadJob {
    bool ready = false;
    bool compute = false;
    bool hot = false;
    bool failed = false;
    GraphicsPipelineKey gkey{};
    ComputePipelineKey ckey{};
    GraphicsPipeline::SerializationSupport gdata{};
    ComputePipeline::SerializationSupport cdata{};
    std::array<const Shader::Info*, MaxShaderStages> infos{};
    std::array<Shader::RuntimeInfo, MaxShaderStages> runtime_infos{};
    std::optional<Shader::Gcn::FetchShaderData> fetch{};
    std::array<vk::ShaderModule, MaxShaderStages> modules{};
    std::unique_ptr<GraphicsPipeline> graphics;
    std::unique_ptr<ComputePipeline> compute_pipeline;
};

/// LoadGraphicsPipeline / LoadComputePipeline up to the pipeline object: the key, the stage metas and
/// their shader modules (program_cache, on this thread), captured for a worker to create.
bool PipelineCache::PreparePreload(Serialization::Archive& ar, bool compute, PreloadJob& job) {
    const auto reset = [this] {
        sel.infos.fill(nullptr);
        sel.modules.fill(nullptr);
        sel.fetch_shader.reset();
    };
    job.compute = compute;
    if (compute) {
        compute_key.Deserialize(ar);
        job.cdata.Deserialize(ar);
        std::vector<u8> meta_blob;
        Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta,
                                           fmt::format("{:#018x}", compute_key.value), meta_blob);
        if (meta_blob.empty()) {
            reset();
            return false;
        }
        Serialization::Archive meta_ar{std::move(meta_blob)};
        if (!LoadPipelineStage(meta_ar, 0)) {
            reset();
            return false;
        }
        job.ckey = compute_key;
    } else {
        sel.graphics_key.Deserialize(ar);
        job.gdata.Deserialize(ar);
        for (int stage_idx = 0; stage_idx < MaxShaderStages; ++stage_idx) {
            const auto hash = sel.graphics_key.stage_hashes[stage_idx];
            if (!hash) {
                continue;
            }
            std::vector<u8> meta_blob;
            Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta,
                                               fmt::format("{:#018x}", hash), meta_blob);
            if (meta_blob.empty()) {
                reset();
                return false;
            }
            Serialization::Archive meta_ar{std::move(meta_blob)};
            if (!LoadPipelineStage(meta_ar, stage_idx)) {
                reset();
                return false;
            }
        }
        job.gkey = sel.graphics_key;
    }
    job.infos = sel.infos;
    // B4S: a preloaded pipeline is built from its serialized data; the selection's runtime infos are not its own
    // (LoadPipelineStage does not set them), and GraphicsPipeline must never take a slot layout from them.
    job.runtime_infos = {};
    job.fetch = sel.fetch_shader;
    job.modules = sel.modules;
    reset();
    return true;
}

/// The pipelines of `blobs` (PipelineKey blobs) into graphics_pipelines / compute_pipelines: prepared
/// here, created by `threads` workers (the calling thread, the GPU command thread at start-up, only
/// waits), inserted here in blob order. Damaged entries (corrupt data, rejected by the driver) count
/// in `damaged` as in the serial loop. created[i] = 1 for each blob whose pipeline was inserted.
u32 PipelineCache::PreloadParallel(std::vector<std::vector<u8>>& blobs, u32 threads, u32& damaged,
                                   const char* what, std::vector<u8>* created) {
    const auto started = std::chrono::steady_clock::now();
    const auto first = WarmupFirst();
    std::vector<PreloadJob> jobs(blobs.size());
    std::vector<u32> order;
    order.reserve(blobs.size());
    if (created) {
        created->assign(blobs.size(), 0);
    }
    for (size_t i = 0; i < blobs.size(); ++i) {
        try {
            Serialization::Archive ar{std::move(blobs[i])};
            Serialization::Reader pldata{ar};
            u32 version{}, is_compute{};
            pldata.Read(version);
            if (version != Serialization::PipelineKeyVersion) {
                continue;
            }
            pldata.Read(is_compute);
            if (!PreparePreload(ar, is_compute != 0, jobs[i])) {
                continue;
            }
        } catch (const std::exception& e) {
            if (damaged++ == 0) {
                LOG_WARNING(Render, "Pipeline cache: damaged entry ({})", e.what());
            }
            sel.infos.fill(nullptr);
            sel.modules.fill(nullptr);
            sel.fetch_shader.reset();
            continue;
        }
        auto& job = jobs[i];
        job.ready = true;
        for (const Shader::Info* info : job.infos) {
            job.hot |= info && first.contains(info->pgm_hash);
        }
        order.push_back(u32(i));
    }
    std::stable_partition(order.begin(), order.end(), [&](u32 i) { return jobs[i].hot; });
    const u32 num_hot = u32(std::count_if(order.begin(), order.end(), [&](u32 i) { return jobs[i].hot; }));
    const double prepare_ms = MsSince(started);

    const auto create_started = std::chrono::steady_clock::now();
    std::atomic<size_t> next{0};
    std::atomic<u32> hot_left{num_hot};
    std::atomic<u64> hot_us{0};
    const auto worker = [&](u32 index) {
        PlaceWarmupWorker(index);
        for (size_t k; (k = next.fetch_add(1, std::memory_order_relaxed)) < order.size();) {
            auto& job = jobs[order[k]];
            try {
                if (job.compute) {
                    job.compute_pipeline = std::make_unique<ComputePipeline>(
                        instance, scheduler, desc_heap, profile, *pipeline_cache, job.ckey,
                        *job.infos[0], job.modules[0], job.cdata, true);
                } else {
                    job.graphics = std::make_unique<GraphicsPipeline>(
                        instance, scheduler, desc_heap, profile, job.gkey, *pipeline_cache, job.infos,
                        job.runtime_infos, job.fetch, job.modules, job.gdata, true);
                }
            } catch (const std::exception&) {
                job.failed = true;
            }
            if (job.hot && hot_left.fetch_sub(1) == 1) {
                hot_us = u64(MsSince(create_started) * 1000.0);
            }
        }
    };
    const u32 workers = std::max<u32>(1, std::min<u32>(threads, u32(order.size())));
    std::vector<std::thread> pool;
    pool.reserve(workers);
    for (u32 j = 0; j < workers; ++j) {
        pool.emplace_back(worker, j);
    }
    for (auto& thread : pool) {
        thread.join();
    }
    const double create_ms = MsSince(create_started);

    u32 loaded = 0;
    for (size_t i = 0; i < jobs.size(); ++i) {
        auto& job = jobs[i];
        if (!job.ready) {
            continue;
        }
        if (job.failed) {
            if (damaged++ == 0) {
                LOG_WARNING(Render, "Pipeline cache: damaged entry (rejected by the driver)");
            }
            continue;
        }
        if (job.compute) {
            const auto [it, is_new] = compute_pipelines.try_emplace(job.ckey);
            if (!is_new) {
                continue;
            }
            it.value() = std::move(job.compute_pipeline);
        } else {
            const auto [it, is_new] = graphics_pipelines.try_emplace(job.gkey);
            if (!is_new) {
                continue;
            }
            it.value() = std::move(job.graphics);
        }
        ++loaded;
        if (created) {
            (*created)[i] = 1;
        }
    }
    std::printf("warm-up: %u pipelines in %.0f ms on %u threads (%s; prepare %.0f ms, create %.0f ms",
                loaded, MsSince(started), workers, what, prepare_ms, create_ms);
    if (num_hot) {
        std::printf("; %u of BB_WARMUP_FIRST's first, ready after %.0f ms", num_hot, hot_us.load() / 1000.0);
    }
    std::printf(")\n");
    std::fflush(stdout);
    return loaded;
}

void PipelineCache::PrebuildFromRecipe() {
    auto& db = Storage::DataBase::Instance();
    const auto dir = db.FolderPath();
    if (dir.empty()) {
        return;
    }
    auto recipe_path = EnvPath("BB_SHADER_RECIPE");
    if (recipe_path == "0") {
        return;
    }
    if (recipe_path.empty() && std::filesystem::is_regular_file("shaders/recipe.zip")) {
        recipe_path = "shaders/recipe.zip";
    }
    auto gcn_path = EnvPath("BB_GCN_SHADERS");
    if (gcn_path.empty() && std::filesystem::is_regular_file("out/gcn_shaders.bin")) {
        gcn_path = "out/gcn_shaders.bin";
    }
    if (recipe_path.empty() || gcn_path.empty()) {
        return;
    }

    std::vector<u8> recipe;
    mz_zip_archive zip{};
    if (!ReadWhole(recipe_path, recipe) ||
        !mz_zip_reader_init_mem(&zip, recipe.data(), recipe.size(), 0)) {
        std::printf("Shaders: the shader recipe %s could not be read\n",
                    recipe_path.string().c_str());
        return;
    }
    struct ZipEnd {
        mz_zip_archive* zip;
        ~ZipEnd() {
            mz_zip_reader_end(zip);
        }
    } zip_end{&zip};
    const u32 files = mz_zip_reader_get_num_files(&zip);

    u64 id = 0xcbf29ce484222325ull ^ (u64{Serialization::ShaderBinaryVersion} << 40) ^
             (u64{Serialization::ShaderMetaVersion} << 20) ^ Serialization::PipelineKeyVersion;
    for (u32 i = 0; i < files; ++i) {
        mz_zip_archive_file_stat stat{};
        if (mz_zip_reader_file_stat(&zip, i, &stat)) {
            id = (id ^ stat.m_crc32 ^ (u64{stat.m_uncomp_size} << 32)) * 0x100000001b3ull;
        }
    }
    recipe_id = id;
    const std::string id_text = fmt::format("{:016x}", id);
    const auto marker = dir / "recipe.done";
    if (ReadText(marker).starts_with(id_text)) {
        return;
    }

    const auto attempt = dir / "recipe.attempt";
    const auto bad_list = dir / "recipe.bad";
    std::unordered_set<u32> bad;
    // B4S BB_WARMUP_THREADS: shaders are translated on several threads; a start that died while they
    // ran (attempt "<id> parallel") cannot name the shader, so this start translates one by one and
    // the serial attempt marker finds it.
    u32 warmup_threads = WarmupThreads();
    if (const auto text = ReadText(attempt); text.starts_with(id_text + " parallel")) {
        warmup_threads = 1;
    } else if (text.starts_with(id_text + " ")) {
        WriteText(bad_list, text + "\n", true);
    }
    {
        std::ifstream list{bad_list};
        std::string line_id;
        u32 index{};
        while (list >> line_id >> index) {
            if (line_id == id_text) {
                bad.insert(index);
            }
        }
    }

    GcnPack pack;
    if (!pack.Load(gcn_path)) {
        std::printf("Shaders: no game shaders at %s; the recipe waits for the next start\n",
                    gcn_path.string().c_str());
        return;
    }

    std::unordered_set<u64> own;
    std::unordered_set<std::string> own_keys;
    std::error_code ec;
    const std::string spv_suffix = fmt::format("_v{}.spv", Serialization::ShaderBinaryVersion);
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        const auto name = entry.path().filename().string();
        if (name.ends_with(".key")) {
            own_keys.insert(name);
            continue;
        }
        if (!name.ends_with(spv_suffix)) {
            continue;
        }
        char* end{};
        const u64 pgm = std::strtoull(name.c_str(), &end, 16);
        if (!end || *end != '_') {
            continue;
        }
        const u64 perm = std::strtoull(end + 1, nullptr, 10);
        std::ifstream meta{dir / fmt::format("{:#018x}.meta", HashCombine(pgm, perm)),
                           std::ios::binary};
        u32 versions[2]{};
        if (meta.read(reinterpret_cast<char*>(versions), sizeof(versions)) &&
            versions[0] == Serialization::ShaderMetaVersion && // B4S: a slot-layout meta is never loaded
            versions[1] == Serialization::ShaderBinaryVersion) {
            own.insert(pgm);
        }
    }

    const auto started = std::chrono::steady_clock::now();
    u32 metas = 0;
    for (u32 i = 0; i < files; ++i) {
        char name[MZ_ZIP_MAX_ARCHIVE_FILENAME_SIZE]{};
        mz_zip_reader_get_filename(&zip, i, name, sizeof(name));
        metas += std::string_view{name}.ends_with(".meta");
    }
    std::printf("Shaders: preparing %u shaders of the recipe for this GPU (once)\n", metas);
    std::fflush(stdout);

    std::unordered_set<u64> built;
    u32 n_built = 0, n_theirs = 0, n_missing = 0, n_skipped = 0, n_failed = 0, seen = 0;
    // B4S BB_WARMUP_THREADS > 1: entries are read and checked here, translated on worker threads,
    // then checked and stored here in recipe order (the serial loop's steps, split).
    struct Pending {
        u32 index{};
        u64 perm_hash{};
        size_t perm_idx{};
        u64 pgm{};
        Shader::Info rec{};
        Shader::StageSpecialization spec{};
        std::vector<Shader::Info::ReplaySharp> sharps;
        std::array<u32, Shader::ShaderParams::NumShaderUserData> user_data{};
        std::span<const u32> code;
        Shader::RuntimeInfo runtime_info{};
        Shader::Backend::Bindings binding{};
        std::optional<Shader::Info> info;
        std::vector<u32> spv;
        bool missed = false;
    };
    std::vector<std::unique_ptr<Pending>> pending;
    for (u32 i = 0; i < files; ++i) {
        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&zip, i, &stat) ||
            !std::string_view{stat.m_filename}.ends_with(".meta")) {
            continue;
        }
        if (++seen % 500 == 0) {
            std::printf("Shaders: %u of %u\n", seen, metas);
            std::fflush(stdout);
        }
        if (bad.contains(i)) {
            ++n_failed;
            continue;
        }
        const u64 perm_hash = std::strtoull(stat.m_filename, nullptr, 16);
        std::vector<u8> blob(stat.m_uncomp_size);
        if (!mz_zip_reader_extract_to_mem(&zip, i, blob.data(), blob.size(), 0)) {
            ++n_skipped;
            continue;
        }
        Shader::Info rec{};
        std::optional<Shader::Gcn::FetchShaderData> fetch{};
        Shader::StageSpecialization spec{};
        size_t perm_idx{};
        std::vector<Shader::Info::ReplaySharp> sharps;
        bool loaded = false;
        g_prebuild_reading = true;
        try {
            Serialization::Archive ar{std::move(blob)};
            loaded = LoadShaderMeta(ar, rec, fetch, spec, perm_idx, &sharps);
        } catch (const std::exception&) {
            loaded = false;
        }
        g_prebuild_reading = false;
        const u64 pgm = rec.pgm_hash;
        if (!loaded || HashCombine(pgm, u64{perm_idx}) != perm_hash ||
            rec.flattened_ud_buf.size() < Shader::ShaderParams::NumShaderUserData ||
            (rec.has_fetch_shader && !spec.fetch_shader_data) ||
            rec.sw_stage == Shader::SwStage::TessellationControl ||
            rec.sw_stage == Shader::SwStage::TessellationEval) {
            ++n_skipped;
            continue;
        }
        if (own.contains(pgm)) {
            ++n_theirs;
            continue;
        }
        const auto code = pack.code.find(pgm);
        if (code == pack.code.end()) {
            ++n_missing;
            continue;
        }

        std::array<u32, Shader::ShaderParams::NumShaderUserData> user_data{};
        std::copy_n(rec.flattened_ud_buf.begin(), user_data.size(), user_data.begin());
        const Shader::ShaderParams params{
            .user_data = user_data, .code = code->second, .hash = pgm};
        Shader::Info info{rec.hw_stage, rec.sw_stage, params};
        auto runtime_info = spec.runtime_info;
        auto binding = spec.start;
        if (rec.hw_stage == Shader::HwStage::Geometry) {
            const auto copy = pack.copy_code.find(runtime_info.hw.gs.vs_copy_hash);
            if (copy == pack.copy_code.end()) {
                ++n_missing;
                continue;
            }
            runtime_info.hw.gs.vs_copy = copy->second;
        }

        if (warmup_threads > 1) {
            auto entry = std::make_unique<Pending>();
            entry->index = i;
            entry->perm_hash = perm_hash;
            entry->perm_idx = perm_idx;
            entry->pgm = pgm;
            entry->rec = std::move(rec);
            entry->spec = std::move(spec);
            entry->sharps = std::move(sharps);
            entry->user_data = user_data;
            entry->code = code->second;
            entry->runtime_info = runtime_info;
            entry->binding = binding;
            pending.push_back(std::move(entry));
            continue;
        }

        WriteText(attempt, fmt::format("{} {}", id_text, i));
        const Shader::Info::Replay replay{&rec.flattened_ud_buf, &spec.fetch_shader_data, sharps};
        Shader::Info::any_replay.store(true, std::memory_order_relaxed); // before the TLS (B4S)
        Shader::Info::replay = &replay;
        struct ReplayEnd {
            ~ReplayEnd() {
                Shader::Info::replay = nullptr;
            }
        } replay_end;
        std::vector<u32> spv;
        try {
            auto program = Shader::TranslateProgram(params.code, pools, info, runtime_info, profile);
            spv = Shader::Backend::SPIRV::EmitSPIRV(profile, runtime_info, program, binding);
        } catch (const std::exception&) {
            spv.clear();
        }

        const bool same = !spv.empty() && !replay.missed && !info.translation_failed &&
                          info.buffers.size() == rec.buffers.size() &&
                          info.images.size() == rec.images.size() &&
                          info.samplers.size() == rec.samplers.size() &&
                          info.fmasks.size() == rec.fmasks.size() &&
                          info.ud_mask.mask == rec.ud_mask.mask &&
                          info.has_fetch_shader == rec.has_fetch_shader &&
                          info.flattened_ud_buf.size() == rec.flattened_ud_buf.size();
        if (!same) {
            ++n_failed;
            continue;
        }
        auto [result, module] = instance.GetDevice().createShaderModule(
            {.codeSize = spv.size() * sizeof(u32), .pCode = spv.data()});
        if (result != vk::Result::eSuccess) {
            ++n_failed;
            continue;
        }
        instance.GetDevice().destroyShaderModule(module);

        RegisterShaderBinary(std::move(spv), pgm, perm_idx);
        RegisterShaderMeta(info, spec.fetch_shader_data, spec, perm_hash, perm_idx);
        built.insert(perm_hash);
        ++n_built;
    }
    if (!pending.empty()) {
        WriteText(attempt, id_text + " parallel");
        Shader::Info::any_replay.store(true, std::memory_order_relaxed); // before the TLS (B4S)
        const auto translate_started = std::chrono::steady_clock::now();
        std::atomic<size_t> next{0};
        const auto worker = [&](u32 index) {
            PlaceWarmupWorker(index);
            Shader::Pools worker_pools;
            for (size_t k; (k = next.fetch_add(1, std::memory_order_relaxed)) < pending.size();) {
                Pending& p = *pending[k];
                const Shader::ShaderParams params{.user_data = p.user_data, .code = p.code, .hash = p.pgm};
                const Shader::Info::Replay replay{&p.rec.flattened_ud_buf, &p.spec.fetch_shader_data,
                                                  p.sharps};
                Shader::Info::replay = &replay;
                p.info.emplace(p.rec.hw_stage, p.rec.sw_stage, params);
                try {
                    auto program = Shader::TranslateProgram(params.code, worker_pools, *p.info,
                                                            p.runtime_info, profile);
                    p.spv = Shader::Backend::SPIRV::EmitSPIRV(profile, p.runtime_info, program, p.binding);
                } catch (const std::exception&) {
                    p.spv.clear();
                }
                p.missed = replay.missed;
                Shader::Info::replay = nullptr;
                worker_pools.ReleaseContents();
            }
        };
        const u32 workers = std::max<u32>(1, std::min<u32>(warmup_threads, u32(pending.size())));
        std::vector<std::thread> pool;
        for (u32 j = 0; j < workers; ++j) {
            pool.emplace_back(worker, j);
        }
        for (auto& thread : pool) {
            thread.join();
        }
        std::printf("warm-up: %zu recipe shaders translated in %.0f ms on %u threads\n", pending.size(),
                    MsSince(translate_started), workers);
        for (const auto& entry : pending) {
            Pending& p = *entry;
            const Shader::Info& info = *p.info;
            const bool same = !p.spv.empty() && !p.missed && !info.translation_failed &&
                              info.buffers.size() == p.rec.buffers.size() &&
                              info.images.size() == p.rec.images.size() &&
                              info.samplers.size() == p.rec.samplers.size() &&
                              info.fmasks.size() == p.rec.fmasks.size() &&
                              info.ud_mask.mask == p.rec.ud_mask.mask &&
                              info.has_fetch_shader == p.rec.has_fetch_shader &&
                              info.flattened_ud_buf.size() == p.rec.flattened_ud_buf.size();
            if (!same) {
                ++n_failed;
                continue;
            }
            auto [result, module] = instance.GetDevice().createShaderModule(
                {.codeSize = p.spv.size() * sizeof(u32), .pCode = p.spv.data()});
            if (result != vk::Result::eSuccess) {
                ++n_failed;
                continue;
            }
            instance.GetDevice().destroyShaderModule(module);
            // RegisterShaderMeta reads the fetch shader's V#s through the replay, as in the serial loop
            const Shader::Info::Replay replay{&p.rec.flattened_ud_buf, &p.spec.fetch_shader_data, p.sharps};
            Shader::Info::replay = &replay;
            RegisterShaderBinary(std::move(p.spv), p.pgm, p.perm_idx);
            RegisterShaderMeta(info, p.spec.fetch_shader_data, p.spec, p.perm_hash, p.perm_idx);
            Shader::Info::replay = nullptr;
            built.insert(p.perm_hash);
            ++n_built;
        }
        pending.clear();
    }
    std::filesystem::remove(attempt, ec);
    db.Flush();
    const auto translated = std::chrono::steady_clock::now();

    u32 n_keys = 0, n_keys_skipped = 0, n_keys_rejected = 0;
    std::vector<std::string> key_names;
    std::vector<std::vector<u8>> key_blobs, key_saved;
    for (u32 i = 0; i < files; ++i) {
        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&zip, i, &stat) ||
            !std::string_view{stat.m_filename}.ends_with(".key")) {
            continue;
        }
        const std::string name{stat.m_filename};
        if (own_keys.contains(name)) {
            continue;
        }
        std::vector<u8> blob(stat.m_uncomp_size);
        if (!mz_zip_reader_extract_to_mem(&zip, i, blob.data(), blob.size(), 0)) {
            ++n_keys_skipped;
            continue;
        }
        bool usable = false, compute = false;
        try {
            Serialization::Archive ar{std::vector<u8>{blob}};
            Serialization::Reader reader{ar};
            u32 version{}, is_compute{};
            reader.Read(version);
            reader.Read(is_compute);
            compute = is_compute != 0;
            if (version == Serialization::PipelineKeyVersion) {
                if (compute) {
                    ComputePipelineKey key{};
                    key.Deserialize(ar);
                    usable = built.contains(key.value) && !compute_pipelines.contains(key);
                } else {
                    GraphicsPipelineKey key{};
                    key.Deserialize(ar);
                    usable = !graphics_pipelines.contains(key);
                    for (const u64 hash : key.stage_hashes) {
                        usable &= hash == 0 || built.contains(hash);
                    }
                }
            }
        } catch (const std::exception&) {
            usable = false;
        }
        if (!usable) {
            ++n_keys_skipped;
            continue;
        }
        if (warmup_threads > 1) { // created below, on the warm-up threads
            key_names.push_back(name.substr(0, name.size() - 4));
            key_blobs.push_back(blob);
            key_saved.push_back(std::move(blob));
            continue;
        }
        bool created = false;
        try {
            Serialization::Archive ar{std::vector<u8>{blob}};
            Serialization::Reader reader{ar};
            u32 version{}, is_compute{};
            reader.Read(version);
            reader.Read(is_compute);
            created = compute ? LoadComputePipeline(ar) : LoadGraphicsPipeline(ar);
        } catch (const std::exception&) {
            created = false;
            ++n_keys_rejected;
        }
        sel.infos.fill(nullptr);
        sel.modules.fill(nullptr);
        sel.fetch_shader.reset();
        if (!created) {
            ++n_keys_skipped;
            continue;
        }
        db.Save(Storage::BlobType::PipelineKey, name.substr(0, name.size() - 4), std::move(blob));
        ++n_keys;
    }
    if (!key_blobs.empty()) {
        std::vector<u8> created;
        PreloadParallel(key_blobs, warmup_threads, n_keys_rejected, "recipe", &created);
        for (size_t k = 0; k < key_names.size(); ++k) {
            if (!created[k]) {
                ++n_keys_skipped;
                continue;
            }
            db.Save(Storage::BlobType::PipelineKey, key_names[k], std::move(key_saved[k]));
            ++n_keys;
        }
    }
    db.Flush();

    ForgetMemo(); // B4S B4S_SELECT_MEMO: the pipelines and programs it points to go
    graphics_pipelines.clear();
    compute_pipelines.clear();
    std::unordered_set<VkShaderModule> modules;
    for (const auto& [_, program] : program_cache) {
        if (!program) {
            continue;
        }
        for (const auto& permutation : program->modules) {
            if (permutation.module) {
                modules.insert(VkShaderModule(permutation.module));
            }
        }
    }
    for (const VkShaderModule module : modules) {
        instance.GetDevice().destroyShaderModule(vk::ShaderModule{module});
    }
    program_cache.clear();

    WriteText(marker, id_text + "\n");
    const auto now = std::chrono::steady_clock::now();
    std::printf("Shaders: recipe prepared in %.1f s: %u shaders in %.1f s (%u already in cache, "
                "%u not in game files, %u not usable, %u failed), %u pipelines in %.1f s "
                "(%u left out, %u rejected by driver)\n",
                std::chrono::duration<double>(now - started).count(), n_built,
                std::chrono::duration<double>(translated - started).count(), n_theirs, n_missing,
                n_skipped, n_failed, n_keys,
                std::chrono::duration<double>(now - translated).count(), n_keys_skipped,
                n_keys_rejected);
    std::fflush(stdout);
}

// B4S §21.1: one stage of a slot-layout pipeline record: its content-named meta and SPIR-V, checked against the
// content they were stored under, the permutation in its program (an equal one again, else a new index after the
// others), the program's Info given this IRO's binding table. Fills the stage's entries; false: not rebuildable.
bool PipelineCache::LoadSlotStage(u64 pgm_hash, u64 content, u32 stage, GraphicsPipelineKey& key,
                                  std::array<const Shader::Info*, MaxShaderStages>& infos,
                                  std::array<Shader::RuntimeInfo, MaxShaderStages>& runtime_infos,
                                  std::array<vk::ShaderModule, MaxShaderStages>& modules,
                                  std::optional<Shader::Gcn::FetchShaderData>& fetch) {
    std::vector<u8> meta_blob;
    Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta, BbSlotCache::MetaName(pgm_hash, content),
                                       meta_blob);
    if (meta_blob.empty()) {
        return false;
    }
    Serialization::Archive meta_ar{std::move(meta_blob)};
    auto loaded = std::make_unique<Program>();
    Shader::StageSpecialization spec{};
    spec.info = &loaded->info;
    size_t perm_idx{};
    std::optional<Shader::Gcn::FetchShaderData> stage_fetch;
    if (!LoadShaderMeta(meta_ar, loaded->info, stage_fetch, spec, perm_idx, nullptr, true) ||
        !spec.runtime_info.slot_layout.Enabled() || spec.slot_state != Shader::SlotState::Fixed ||
        loaded->info.pgm_hash != pgm_hash || SlotPermutationContent(loaded->info, spec, pgm_hash) != content) {
        return false;
    }
    std::vector<u32> spv;
    Storage::DataBase::Instance().Load(Storage::BlobType::ShaderBinary,
                                       BbSlotCache::BinaryName(pgm_hash, content, Serialization::ShaderBinaryVersion),
                                       spv);
    if (spv.size() < 5 || spv[0] != 0x07230203u) {
        return false;
    }
    const auto compile = [&]() -> vk::ShaderModule {
        auto [result, created] = instance.GetDevice().createShaderModule(
            {.codeSize = spv.size() * sizeof(u32), .pCode = spv.data()});
        return result == vk::Result::eSuccess ? created : vk::ShaderModule{};
    };
    Program* program = nullptr;
    size_t index = 0;
    vk::ShaderModule module{};
    auto found = program_cache.find(pgm_hash);
    if (found == program_cache.end()) {
        if (!(module = compile())) {
            return false;
        }
        loaded->AddPermut(module, std::move(spec));
        loaded->modules[0].slot_content = content;
        program = loaded.get();
        program_cache.emplace(pgm_hash, std::move(loaded));
    } else {
        program = found.value().get();
        const auto it = std::ranges::find(program->modules, spec, &Program::Module::spec);
        if (it != program->modules.end()) {
            index = std::distance(program->modules.begin(), it);
            module = it->module;
        } else {
            if (!(module = compile())) {
                return false;
            }
            program->AddPermut(module, std::move(spec));
            index = program->modules.size() - 1;
            program->modules[index].slot_content = content;
        }
        // One IRO per program binary (GetProgram matches slot permutations on the Info's table): this one's now.
        Shader::AdoptSlotState(program->info, loaded->info);
        if (program->info_template) {
            Shader::AdoptSlotState(*program->info_template, loaded->info);
        }
    }
    const auto& stored = program->modules[index].spec;
    infos[stage] = &program->info;
    runtime_infos[stage] = stored.runtime_info;
    modules[stage] = module;
    if (stored.fetch_shader_data) {
        fetch = stored.fetch_shader_data;
    }
    key.stage_hashes[stage] = HashCombine(pgm_hash, index);
    return true;
}

// B4S §21.1: the slot-layout pipeline records (BbSlotCache), rebuilt in the slot layout. A record is skipped (and
// its draws compile as before) when anything does not check: a stage's files, their content, the layout check.
u32 PipelineCache::PreloadSlotPipelines(std::vector<std::vector<u8>>& records) {
    const auto started = std::chrono::steady_clock::now();
    u32 loaded = 0, skipped = 0;
    for (auto& blob : records) {
        try {
            BbSlotCache::Record record;
            GraphicsPipelineKey key{};
            if (!BbSlotCache::Decode(blob, record, sizeof(GraphicsPipelineKey)) ||
                record.num_stages != MaxShaderStages) {
                ++skipped;
                continue;
            }
            std::memcpy(&key, record.key.data(), sizeof(key));
            Serialization::Archive sdata_ar{std::vector<u8>(record.sdata)};
            GraphicsPipeline::SerializationSupport sdata{};
            sdata.Deserialize(sdata_ar);
            std::array<const Shader::Info*, MaxShaderStages> infos{};
            std::array<Shader::RuntimeInfo, MaxShaderStages> runtime_infos{};
            std::array<vk::ShaderModule, MaxShaderStages> modules{};
            std::optional<Shader::Gcn::FetchShaderData> fetch{};
            bool ok = true;
            for (u32 stage = 0; stage < MaxShaderStages && ok; ++stage) {
                const auto& s = record.stages[stage];
                if (!s.pgm_hash) {
                    ok = key.stage_hashes[stage] == 0;
                    continue;
                }
                ok = LoadSlotStage(s.pgm_hash, s.content, stage, key, infos, runtime_infos, modules, fetch);
            }
            if (!ok || GraphicsPipeline::CheckSlotLayout(infos, runtime_infos) != GraphicsPipeline::SlotFit::Fits) {
                ++skipped;
                continue;
            }
            if (graphics_pipelines.find(key) != graphics_pipelines.end()) {
                continue;
            }
            auto pipeline = std::make_unique<GraphicsPipeline>(instance, scheduler, desc_heap, profile, key,
                                                               *pipeline_cache, infos, runtime_infos, fetch, modules,
                                                               sdata, true);
            if (!pipeline->Handle() || !pipeline->SlotLayout()) {
                ++skipped;
                continue;
            }
            graphics_pipelines.emplace(key, std::move(pipeline));
            ++loaded;
        } catch (const std::exception&) {
            ++skipped;
        }
    }
    std::printf("Shaders: %u slot-layout pipelines rebuilt from the cache in %.0f ms (B4S_NDRAW_NATIVE=mesh), %u "
                "skipped (design doc §21.1)\n",
                loaded, MsSince(started), skipped);
    std::fflush(stdout);
    return loaded;
}

void PipelineCache::WarmUp() {
    if (!EmulatorSettings.IsPipelineCacheEnabled()) {
        return;
    }

    Storage::DataBase::Instance().Open();

    // Check if cache is compatible
    const u32 versions[3]{Serialization::ShaderMetaVersion, Serialization::ShaderBinaryVersion,
                          Serialization::PipelineKeyVersion};
    std::vector<u8> expected(sizeof(profile) + sizeof(versions));
    std::memcpy(expected.data(), &profile, sizeof(profile));
    std::memcpy(expected.data() + sizeof(profile), versions, sizeof(versions));

    std::vector<u8> profile_data{};
    Storage::DataBase::Instance().Load(Storage::BlobType::ShaderProfile, "profile", profile_data);
    bool fresh = false;
    if (profile_data.empty()) {
        Storage::DataBase::Instance().FinishPreload();
        Storage::DataBase::Instance().Save(Storage::BlobType::ShaderProfile, "profile",
                                           std::vector<u8>{expected});
        fresh = true;
    } else {
        Shader::Profile cached_profile{};
        const bool sized = profile_data.size() == expected.size();
        if (sized) {
            std::memcpy(&cached_profile, profile_data.data(), sizeof(cached_profile));
        }
        if (!sized || cached_profile != profile ||
            std::memcmp(profile_data.data() + sizeof(profile), versions, sizeof(versions)) != 0) {
            // engine: upstream closed the cache for the session here, so it was never rewritten
            // and every later session compiled every shader again (stutters on each new area).
            // Start a fresh cache for this build and GPU instead.
            LOG_WARNING(Render,
                        "Pipeline cache isn't compatible with current system: rebuilding it");
            Storage::DataBase::Instance().Clear();
            Storage::DataBase::Instance().FinishPreload();
            Storage::DataBase::Instance().Save(Storage::BlobType::ShaderProfile, "profile",
                                               std::vector<u8>{expected});
            fresh = true;
        }
    }
    if (fresh && EmulatorSettings.IsPipelineCacheArchived()) {
        return;
    }
    PrebuildFromRecipe();
    const auto load_started = std::chrono::steady_clock::now();

    u32 num_pipelines{};
    u32 num_total_pipelines{};
    u32 num_damaged{};
    std::vector<std::vector<u8>> slot_records; // B4S §21.1: slot-layout pipeline records, for the slot pass

    if (const u32 warmup_threads = WarmupThreads(); warmup_threads > 1) {
        std::vector<std::vector<u8>> blobs;
        Storage::DataBase::Instance().ForEachBlob(Storage::BlobType::PipelineKey,
                                                  [&](std::vector<u8>&& data) {
                                                      ++num_total_pipelines;
                                                      if (BbSlotCache::IsRecord(data)) { // B4S §21.1
                                                          slot_records.push_back(std::move(data));
                                                          return;
                                                      }
                                                      blobs.push_back(std::move(data));
                                                  });
        num_pipelines = PreloadParallel(blobs, warmup_threads, num_damaged, "cache");
    } else {
    Storage::DataBase::Instance().ForEachBlob(
        Storage::BlobType::PipelineKey, [&](std::vector<u8>&& data) {
            ++num_total_pipelines;
            // engine: a damaged entry (cut short by a crash or a power loss, or rejected by the
            // driver) used to stop the game at every start until the cache was deleted by hand
            // (issues #28, #38, #39). It is counted here and the cache is rebuilt below.
            if (BbSlotCache::IsRecord(data)) { // B4S §21.1: for the slot pass below
                slot_records.push_back(std::move(data));
                return;
            }
            try {
                Serialization::Archive ar{std::move(data)};
                Serialization::Reader pldata{ar};

                u32 version{};
                pldata.Read(version);
                if (version != Serialization::PipelineKeyVersion) {
                    return;
                }

                u32 is_compute{};
                pldata.Read(is_compute);

                bool result{};
                if (is_compute) {
                    result = LoadComputePipeline(ar);
                } else {
                    result = LoadGraphicsPipeline(ar);
                }

                if (result) {
                    ++num_pipelines;
                }
            } catch (const std::exception& e) {
                if (num_damaged++ == 0) {
                    LOG_WARNING(Render, "Pipeline cache: damaged entry ({})", e.what());
                }
                sel.infos.fill(nullptr);
                sel.modules.fill(nullptr);
                sel.fetch_shader.reset();
            }
        });
    }

    if (num_damaged) {
        // Nothing preloaded is trusted: modules of a damaged entry may sit in programs that later
        // lookups would reuse. Start as with no cache and write a fresh one.
        LOG_WARNING(Render, "Pipeline cache: {} damaged entries, rebuilding it", num_damaged);
        ForgetMemo(); // B4S B4S_SELECT_MEMO: the pipelines and programs it points to go
        graphics_pipelines.clear();
        compute_pipelines.clear();
        std::unordered_set<VkShaderModule> modules;
        for (const auto& [_, program] : program_cache) {
            if (!program) {
                continue;
            }
            for (const auto& permutation : program->modules) {
                if (permutation.module) {
                    modules.insert(VkShaderModule(permutation.module));
                }
            }
        }
        for (const VkShaderModule module : modules) {
            instance.GetDevice().destroyShaderModule(vk::ShaderModule{module});
        }
        program_cache.clear();
        Storage::DataBase::Instance().Clear();
        Storage::DataBase::Instance().FinishPreload();
        Storage::DataBase::Instance().Save(Storage::BlobType::ShaderProfile, "profile",
                                           std::move(expected));
        if (recipe_id) {
            WriteText(Storage::DataBase::Instance().FolderPath() / "recipe.done",
                      fmt::format("{:016x} off\n", recipe_id));
        }
        return;
    }

    // B4S §21.1: slot-layout pipelines, after every sequential one (their permutations take the indices after those
    // the sequential pipelines put back), with =mesh in the slot layout only.
    if (!slot_records.empty()) {
        num_total_pipelines -= u32(slot_records.size());
        if (SlotCacheEnabled() && BbNdraw::Mesh() && BbNdraw::M2()) {
            PreloadSlotPipelines(slot_records);
        }
    }

    if (num_pipelines) {
        std::printf("Shaders: %u pipelines loaded from the cache in %.1f s\n", num_pipelines,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - load_started)
                        .count());
        if (WarmupThreads() == 1) { // B4S: the same line as the parallel path, for A/B logs
            std::printf("warm-up: %u pipelines in %.0f ms on 1 threads (cache)\n", num_pipelines,
                        MsSince(load_started));
        }
        std::fflush(stdout);
    }

    LOG_INFO(Render, "Preloaded {} pipelines", num_pipelines);
    if (num_total_pipelines > num_pipelines) {
        LOG_WARNING(Render, "{} stale pipelines were found. Consider re-generating the cache",
                    num_total_pipelines - num_pipelines);
    }

    Storage::DataBase::Instance().FinishPreload();
}

void PipelineCache::Sync() {
    Storage::DataBase::Instance().Close();
}

} // namespace Vulkan

namespace Shader {

void Info::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer info{ar};

    info.Write(this, sizeof(InfoPersistent));
    info.Write(flattened_ud_buf);
    srt_info.Serialize(ar);
}

bool Info::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader info{ar};

    info.Read(this, sizeof(Shader::InfoPersistent));
    info.Read(flattened_ud_buf);

    return srt_info.Deserialize(ar);
}

void Gcn::FetchShaderData::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer fetch{ar};
    ar.Grow(6 + attributes.size() * sizeof(VertexAttribute));

    fetch.Write(size);
    fetch.Write(vertex_offset_sgpr);
    fetch.Write(instance_offset_sgpr);
    fetch.Write(attributes);
}

bool Gcn::FetchShaderData::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader fetch{ar};

    fetch.Read(size);
    fetch.Read(vertex_offset_sgpr);
    fetch.Read(instance_offset_sgpr);
    fetch.Read(attributes);

    return true;
}

void PersistentSrtInfo::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer srt{ar};

    srt.Write(this, sizeof(*this));
    if (walker_func_size) {
        srt.Write(SrtWalkerCode(walker_func), walker_func_size);
    }
}

bool PersistentSrtInfo::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader srt{ar};

    srt.Read(this, sizeof(*this));

    if (walker_func_size) {
        // engine: the size is checked before the code is registered (it becomes executable):
        // a cut-short file must not have bytes past its end run as the walker.
        const auto code = ar.CurrPtr();
        ar.Advance(walker_func_size);
        walker_func = Vulkan::g_prebuild_reading ? nullptr : RegisterWalkerCode(code, walker_func_size);
    }

    return true;
}

void StageSpecialization::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer spec{ar};

    spec.Write(start);
    // B4S: the members before slot_layout, as before it existed (runtime_info.h); the slot layout goes in
    // the meta's slot block
    spec.Write(&runtime_info, RuntimeInfoSerializedBytes);

    spec.Write(bitset.to_string());

    if (fetch_shader_data) {
        spec.Write(sizeof(*fetch_shader_data));
        fetch_shader_data->Serialize(ar);
    } else {
        spec.Write(size_t{0});
    }

    spec.Write(vs_attribs);
    spec.Write(buffers);
    spec.Write(images);
    spec.Write(fmasks);
    spec.Write(samplers);
}

bool StageSpecialization::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader spec{ar};

    spec.Read(start);
    spec.Read(&runtime_info, RuntimeInfoSerializedBytes);
    runtime_info.slot_layout = {};

    std::string bits{};
    spec.Read(bits);
    bitset = std::bitset<MaxStageResources>(bits);

    u64 fetch_data_size{};
    spec.Read(fetch_data_size);

    if (fetch_data_size) {
        Gcn::FetchShaderData fetch_data;
        fetch_data.Deserialize(ar);
        fetch_shader_data = fetch_data;
    }

    spec.Read(vs_attribs);
    spec.Read(buffers);
    spec.Read(images);
    spec.Read(fmasks);
    spec.Read(samplers);

    return true;
}

} // namespace Shader
