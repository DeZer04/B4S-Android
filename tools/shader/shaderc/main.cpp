// B4S offline shader translation (docs/research/shader-offline.md): the runtime's shadPS4 shader
// recompiler as a host tool. Translates the permutations of a shader recipe (the renderer's .meta
// files: specialization, Info with the flattened user data, fetch V#s) with the game's GCN code from a
// BBGCN002 pack (tools/shader/spk_pack.py), the way PipelineCache::PrebuildFromRecipe does on the
// device, and reports time, failures and what varies between permutations of one program.
//
//   b4s-shaderc --gcn gcn_shaders.bin --recipe recipe.zip [--out dir] [--profile turnip-a710|turnip-a618|lavapipe]
//               [--jobs N] [--repeat N] [--passes dir [--slot-out dir]] [--shader-flags N] [--opstats]
//               [--a2m VALUE[:LOG2]]
//
// Output (--out): <pgm>_<perm>.spv per translated permutation, failures.txt. Derived from the game: keep
// it on the player's device or under build/, never in git or the APK.
//
// --passes: an extracted nDraw pass dump (tools/ndraw/ndraw_passes.py --extract): every recipe
// permutation of a program the dump has is translated again in the API-slot layout
// (shader_recompiler/slot_layout.h) with the program's IRO, twice (its recorded binding start and
// zero, which must give the same SPIR-V), and its binding table is checked against the slots the game
// bound in each pass. --slot-out: that SPIR-V and the binding tables (<pgm>_<perm>.spv / .slots), and
// features.tsv (per permutation: stage, params written, discard, FragCoord read, depth written).
//
// --shader-flags N: Profile::b4s_shader_flags (shader_recompiler/b4s_shader_flags.h: 0x01 legacy, 0x02 NANVIS,
// 0x04 INVARIANT, 0x08 minmax, 0x10 clamp, 0x20 cvt, 0x40 rsq). Without it, the runtime's set from the same
// B4S_SHADER_* environment (B4sShaderFlagsFromEnv): the default is the GCN NaN rules but cvt, 0x59. --opstats: GCN opcode use (and the clamp modifier) over the recipe's and the dump's programs.
// The pixel shader precision switches come from the environment only, as on the device: B4S_FS_CONTRACT=1|all,
// B4S_FS_RELAXED=1 (b4s_shader_flags.h B4sPrecisionFlags, docs/research/shader-precision.md).
//
// --a2m VALUE[:LOG2] (test only): every pixel shader translated as if its draw had DB_ALPHA_TO_MASK = VALUE
// (and DB_EQAA.ALPHA_TO_MASK_NUM_SAMPLES = LOG2), in its colour buffer 0's export format, the way the
// renderer fills RuntimeInfo::hw.fs.b4s_a2m with B4S_A2M=1 (video_core/renderer_vulkan/b4s_a2m.h). The
// test is only emitted with the B4sA2m shader flag (0x80: --shader-flags, or B4S_A2M in the environment).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <magic_enum/magic_enum.hpp>
#include <miniz.h>

#include "common/hash.h"
#include "common/serdes.h"
#include "shader_recompiler/b4s_shader_flags.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/decode.h"
#include "shader_recompiler/ir/attribute.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/runtime_info.h"
#include "shader_recompiler/slot_layout_compute.h"
#include "shader_recompiler/specialization.h"

namespace Vulkan {
thread_local bool g_prebuild_reading = false;
}

// ---- the renderer's (de)serialization (runtime/gpu/shadps4/video_core/renderer_vulkan/
// vk_pipeline_serialization.cpp:951-1066; that file also needs Vulkan, so the Shader:: part is here) ----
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
        ar.Advance(walker_func_size);   // a recipe's walker is never run (the replay has the flat buffer)
        walker_func = {};
    }
    return true;
}

void StageSpecialization::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer spec{ar};
    spec.Write(start);
    spec.Write(&runtime_info, RuntimeInfoSerializedBytes);   // as the renderer: slot_layout not in it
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

namespace {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr u32 ShaderBinaryVersion = 9;   // vk_pipeline_serialization.cpp
constexpr u32 PipelineKeyVersion = 7;

bool ReadWhole(const std::filesystem::path& path, std::vector<u8>& out) {
    std::ifstream f{path, std::ios::binary};
    if (!f) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

struct GcnPack {   // BBGCN002, as PipelineCache::PrebuildFromRecipe reads it
    std::vector<u8> data;
    std::unordered_map<u64, std::span<const u32>> code, copy_code;
    std::unordered_map<u64, u32> type;
    bool Load(const std::filesystem::path& path) {
        if (!ReadWhole(path, data) || data.size() < 16 || std::memcmp(data.data(), "BBGCN002", 8)) {
            return false;
        }
        u32 count{};
        std::memcpy(&count, data.data() + 8, 4);
        for (u32 i = 0; i < count; ++i) {
            const u8* e = data.data() + 16 + u64{i} * 24;
            u64 hash{};
            u32 offset{}, bytes{}, t{};
            std::memcpy(&hash, e, 8);
            std::memcpy(&offset, e + 8, 4);
            std::memcpy(&bytes, e + 12, 4);
            std::memcpy(&t, e + 16, 4);
            if (offset % 4 || bytes % 4 || !bytes || u64{offset} + bytes > data.size()) {
                return false;
            }
            const std::span s{reinterpret_cast<const u32*>(data.data() + offset), bytes / 4};
            (t == 6 ? copy_code : code).emplace(hash, s);
            if (t != 6) {
                type[hash] = t;
            }
        }
        return true;
    }
};

struct Meta {   // one recipe permutation (LoadShaderMeta with sharps)
    std::string name;
    u64 perm_hash{};
    size_t perm_idx{};
    u32 meta_version{};
    Shader::Info info{};
    std::optional<Shader::Gcn::FetchShaderData> fetch;
    Shader::StageSpecialization spec;
    std::vector<Shader::Info::ReplaySharp> sharps;
};

bool LoadMeta(std::vector<u8>&& blob, Meta& m) {
    Vulkan::g_prebuild_reading = true;
    try {
        Serialization::Archive ar{std::move(blob)};
        Serialization::Reader r{ar};
        u32 binary_version{};
        r.Read(m.meta_version);
        const bool slot_block = (m.meta_version & 0x200u) != 0;   // SlotMetaFlag
        m.meta_version &= ~0x200u;
        if (m.meta_version != 9u && m.meta_version != 8u && m.meta_version != 0x109u) {
            return false;
        }
        r.Read(binary_version);
        if (binary_version != ShaderBinaryVersion) {
            return false;
        }
        u64 perm_hash_ar{};
        r.Read(perm_hash_ar);
        r.Read(m.perm_idx);
        m.spec.Deserialize(ar);
        m.info.Deserialize(ar);
        if ((m.meta_version & 0xff) >= 9u) {
            u32 count{};
            r.Read(count);
            if (count > 64) {
                return false;
            }
            m.sharps.resize(count);
            for (auto& s : m.sharps) {
                r.Read(&s, sizeof(s));
            }
        }
        if (slot_block && !Shader::DeserializeSlotState(ar, m.info, m.spec.runtime_info)) {
            Vulkan::g_prebuild_reading = false;
            return false;
        }
        m.spec.slot_state = Shader::GetSlotState(m.info, m.spec.runtime_info);
    } catch (const std::exception&) {
        Vulkan::g_prebuild_reading = false;
        return false;
    }
    Vulkan::g_prebuild_reading = false;
    return true;
}

Shader::Profile MakeProfile(const std::string& name) {
    Shader::Profile p{};
    p.supported_spirv = 0x00010600;
    p.sparse_page_shift = 0;
    if (name == "turnip-a710" || name == "turnip-a618") {
        // Poco X6 (Adreno 710, Turnip from Mesa 27-devel: build/phone-logs/20261202-ndraw/game.log).
        // turnip-a618: the same features (Turnip's a6xx gen1, vulkaninfo over the drm-shim), but no subgroup
        // operations in fragment shaders (B4sNoFragSubgroups; docs/research/adreno6xx-menu-hang.md).
        // From Turnip's feature support, not read from the phone (the phone's profile.bin is authoritative).
        p.max_viewport_width = p.max_viewport_height = 16384;
        p.max_shared_memory_size = 32768;
        p.subgroup_size = 128;
        p.support_int8 = p.support_int16 = p.support_int64 = p.support_float16 = true;
        p.support_float64 = false;
        p.supports_denorm_behavior_independence = true;
        p.supports_rounding_mode_independence = true;
        p.support_fp16_denorm_preserve = false;
        p.support_fp16_denorm_flush = true;
        p.support_fp32_denorm_flush = true;
        p.support_fp16_signed_zero_inf_nan_preserve = true;
        p.support_fp32_signed_zero_inf_nan_preserve = true;
        p.supports_fragment_shader_barycentric = false;
        p.supports_shader_stencil_export = true;
        p.supports_workgroup_explicit_memory_layout = true;
        p.needs_buffer_offsets = true;   // minStorageBufferOffsetAlignment 64
    } else {   // lavapipe (the build host's own Vulkan device)
        p.max_viewport_width = p.max_viewport_height = 16384;
        p.max_shared_memory_size = 65536;
        p.subgroup_size = 8;
        p.support_int8 = p.support_int16 = p.support_int64 = p.support_float16 = p.support_float64 = true;
        p.supports_denorm_behavior_independence = true;
        p.supports_rounding_mode_independence = true;
        p.support_fp32_denorm_preserve = p.support_fp32_denorm_flush = true;
        p.supports_shader_stencil_export = true;
        p.needs_buffer_offsets = true;
    }
    return p;
}

const char* StageName(Shader::HwStage s) {
    switch (s) {
    case Shader::HwStage::Fragment: return "ps";
    case Shader::HwStage::Vertex: return "vs";
    case Shader::HwStage::Geometry: return "gs";
    case Shader::HwStage::Export: return "es";
    case Shader::HwStage::Hull: return "hs";
    case Shader::HwStage::Local: return "ls";
    case Shader::HwStage::Compute: return "cs";
    }
    return "other";
}

struct Result {
    std::string status;   // ok, skipped:<why>, missing, failed:<why>
    double ms = 0;
    size_t spv_words = 0;
};

// Which parts of two permutations' specializations differ (labels joined by '+').
std::string SpecDiff(const Meta& a, const Meta& b) {
    std::vector<std::string> d;
    if (!(a.spec.runtime_info == b.spec.runtime_info)) d.push_back("runtime_info");
    if (a.spec.fetch_shader_data != b.spec.fetch_shader_data) d.push_back("fetch");
    if (!(a.spec.vs_attribs == b.spec.vs_attribs)) d.push_back("vs_attribs");
    if (!(a.spec.buffers == b.spec.buffers)) d.push_back("buffers");
    if (!(a.spec.images == b.spec.images)) d.push_back("images");
    if (!(a.spec.samplers == b.spec.samplers)) d.push_back("samplers");
    if (!(a.spec.fmasks == b.spec.fmasks)) d.push_back("fmasks");
    if (std::memcmp(&a.spec.start, &b.spec.start, sizeof(a.spec.start))) d.push_back("binding_start");
    if (a.spec.bitset != b.spec.bitset) d.push_back("bound_set");
    if (d.empty()) return "none";
    std::string s;
    for (auto& x : d) s += (s.empty() ? "" : "+") + x;
    return s;
}

// ---- --passes: the nDraw pass dump (ndraw_passes.py --extract) ----
using SlotKey = std::pair<int, u32>;   // (Shader::SlotClass, API slot)

struct PassUse {   // one pass's draw with a program
    u32 pass{};
    std::set<SlotKey> bound;   // what the game bound for the program's stage group
};

struct DumpProgram {
    int dump_stage = -1;                 // 0 vs, 1 ps, 2 gs, 3 es (ndraw_passes.py)
    std::vector<std::vector<u8>> iros;   // distinct IROs (one expected)
    std::vector<PassUse> uses;
};

u32 LoadPasses(const std::filesystem::path& dir, std::map<u64, DumpProgram>& out) {
    u32 n = 0;
    for (;; ++n) {
        std::ifstream f{dir / ("pass" + std::to_string(n) + ".txt")};
        if (!f) break;
        std::string first, line;
        std::getline(f, first);
        std::vector<std::pair<int, u64>> shaders;   // (stage, code hash)
        if (const auto at = first.find("shaders="); at != std::string::npos) {
            std::stringstream list{first.substr(at + 8, first.find(' ', at) - at - 8)};
            for (std::string item; std::getline(list, item, ',');) {
                const auto colon = item.find(':');
                if (colon != std::string::npos)
                    shaders.emplace_back(std::atoi(item.c_str()), std::strtoull(item.c_str() + colon + 1, nullptr, 16));
            }
        }
        std::map<std::string, std::set<SlotKey>> bound;   // stage group -> slots
        while (std::getline(f, line)) {
            char group[16]{}, cls[16]{};
            unsigned slot = 0;
            if (std::sscanf(line.c_str(), " %15s %15s slot %u", group, cls, &slot) != 3) continue;
            const std::string c{cls};
            const int k = c == "textures" ? int(Shader::SlotClass::Texture)
                        : c == "samplers" ? int(Shader::SlotClass::Sampler)
                        : c == "cbs"      ? int(Shader::SlotClass::ConstBuffer) : -1;
            if (k >= 0) bound[group].insert({k, slot});
        }
        for (const auto& [stage, hash] : shaders) {
            const int object = stage == 1 ? 1 : stage == 2 ? 2 : 0;   // the pass's shader objects: VS, PS, GS
            std::vector<u8> iro;
            if (!ReadWhole(dir / ("pass" + std::to_string(n) + "-iro" + std::to_string(object) + ".bin"), iro) ||
                iro.size() < Shader::SlotLayout::IroBytes) continue;
            iro.resize(Shader::SlotLayout::IroBytes);
            auto& d = out[hash];
            d.dump_stage = stage;
            if (std::find(d.iros.begin(), d.iros.end(), iro) == d.iros.end()) d.iros.push_back(iro);
            d.uses.push_back({n, bound[stage == 1 ? "ps" : stage == 2 ? "gs" : "vs/es"]});
        }
    }
    return n;
}

struct SlotResult {   // a recipe permutation translated in the slot layout
    bool in_dump = false;
    std::string status;            // ok, stage-mismatch, failed:<why>
    std::vector<u32> spv;
    std::vector<Shader::SlotBinding> bindings;
    std::vector<std::string> other_kinds;   // what each unnamed descriptor is
    bool failed = false;           // did not fit (slot_layout_failed)
    std::string fit_reason;
    bool start_nonzero = false, start_independent = false;
    u64 iro_hash = 0;
    u32 ud_regs = 0, stage = 0;
    u32 params = 0;   // parameter exports written (0 for a VS: position only, a depth-pass candidate)
    bool discard = false, frag_coord = false, depth = false;
};

const char* ClassName(Shader::SlotClass c) {
    switch (c) {
    case Shader::SlotClass::Texture: return "tex";
    case Shader::SlotClass::Sampler: return "smp";
    case Shader::SlotClass::ConstBuffer: return "cb";
    case Shader::SlotClass::VertexBuffer: return "vb";
    case Shader::SlotClass::OtherImage: return "other-img";
    case Shader::SlotClass::OtherBuffer: return "other-buf";
    }
    return "?";
}

const char* DescName(Shader::SlotDescriptor d) {
    switch (d) {
    case Shader::SlotDescriptor::SampledImage: return "sampled-image";
    case Shader::SlotDescriptor::StorageImage: return "storage-image";
    case Shader::SlotDescriptor::Sampler: return "sampler";
    case Shader::SlotDescriptor::StorageBuffer: return "storage-buffer";
    case Shader::SlotDescriptor::UniformBuffer: return "uniform-buffer";
    }
    return "?";
}

const char* BufferTypeName(Shader::BufferType t) {
    switch (t) {
    case Shader::BufferType::Guest: return "guest";
    case Shader::BufferType::Flatbuf: return "flatbuf";
    case Shader::BufferType::BdaPagetable: return "bda";
    case Shader::BufferType::FaultBuffer: return "fault";
    case Shader::BufferType::GdsBuffer: return "gds";
    case Shader::BufferType::SharedMemory: return "lds";
    case Shader::BufferType::ClipPlanes: return "clip";
    }
    return "?";
}

} // namespace

int main(int argc, char** argv) {
    std::string gcn_path, recipe_path, out_dir, profile_name = "turnip-a710", passes_dir, slot_out_dir;
    unsigned jobs = std::max(1u, std::thread::hardware_concurrency() / 2);
    int repeat = 1;
    long shader_flags = -1;   // -1: B4sShaderFlagsFromEnv(), as the runtime
    u32 a2m_value = 0, a2m_log2 = 0; // --a2m
    bool opstats = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--opstats") {
            opstats = true;
            argv[i] = const_cast<char*>("");
        }
    }
    for (int i = 1; i + 1 < argc; i += 2) {
        while (i + 1 < argc && !*argv[i]) ++i;
        if (i + 1 >= argc) break;
        const std::string k = argv[i];
        if (k == "--gcn") gcn_path = argv[i + 1];
        else if (k == "--recipe") recipe_path = argv[i + 1];
        else if (k == "--out") out_dir = argv[i + 1];
        else if (k == "--profile") profile_name = argv[i + 1];
        else if (k == "--jobs") jobs = std::max(1, std::atoi(argv[i + 1]));
        else if (k == "--repeat") repeat = std::max(1, std::atoi(argv[i + 1]));
        else if (k == "--passes") passes_dir = argv[i + 1];
        else if (k == "--slot-out") slot_out_dir = argv[i + 1];
        else if (k == "--shader-flags") shader_flags = std::strtol(argv[i + 1], nullptr, 0);
        else if (k == "--a2m") {
            char* end = nullptr;
            a2m_value = u32(std::strtoul(argv[i + 1], &end, 0));
            a2m_log2 = end && *end == ':' ? u32(std::strtoul(end + 1, nullptr, 0)) : 0;
        }
    }
    if (gcn_path.empty() || recipe_path.empty()) {
        std::fprintf(stderr, "usage: b4s-shaderc --gcn pack --recipe recipe.zip [--out dir] [--profile "
                             "turnip-a710|turnip-a618|lavapipe] [--jobs N] [--repeat N]\n");
        return 2;
    }
    GcnPack pack;
    if (!pack.Load(gcn_path)) {
        std::fprintf(stderr, "cannot read GCN pack %s\n", gcn_path.c_str());
        return 1;
    }
    std::vector<u8> zipdata;
    mz_zip_archive zip{};
    if (!ReadWhole(recipe_path, zipdata) || !mz_zip_reader_init_mem(&zip, zipdata.data(), zipdata.size(), 0)) {
        std::fprintf(stderr, "cannot read recipe %s\n", recipe_path.c_str());
        return 1;
    }
    const auto t_load0 = std::chrono::steady_clock::now();
    std::vector<Meta> metas;
    std::vector<std::vector<u8>> keys;
    u32 bad_meta = 0;
    for (u32 i = 0, n = mz_zip_reader_get_num_files(&zip); i < n; ++i) {
        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
        const std::string_view name{st.m_filename};
        if (!name.ends_with(".meta") && !name.ends_with(".key")) continue;
        std::vector<u8> blob(st.m_uncomp_size);
        if (!mz_zip_reader_extract_to_mem(&zip, i, blob.data(), blob.size(), 0)) continue;
        if (name.ends_with(".key")) {
            keys.push_back(std::move(blob));
            continue;
        }
        Meta m;
        m.name = std::string(name);
        m.perm_hash = std::strtoull(st.m_filename, nullptr, 16);
        if (!LoadMeta(std::move(blob), m)) {
            ++bad_meta;
            continue;
        }
        metas.push_back(std::move(m));
    }
    mz_zip_reader_end(&zip);
    const double load_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_load0).count();
    std::printf("recipe: %zu metas read (%u unreadable), %zu keys, %.2f s; pack: %zu programs (+%zu copy)\n",
                metas.size(), bad_meta, keys.size(), load_s, pack.code.size(), pack.copy_code.size());

    std::map<u64, DumpProgram> dump;
    u32 dump_passes = 0;
    if (!passes_dir.empty()) {
        dump_passes = LoadPasses(passes_dir, dump);
        std::printf("passes: %u read from %s, %zu programs\n", dump_passes, passes_dir.c_str(), dump.size());
    }
    std::vector<SlotResult> slot_results(dump.empty() ? 0 : metas.size());

    const Shader::Profile profile = [&] {
        auto p = MakeProfile(profile_name);
        p.b4s_shader_flags = shader_flags < 0 ? Shader::B4sShaderFlagsFromEnv() : u8(shader_flags);
        return p;
    }();
    // B4S_FRAG_SUBGROUP=auto|off|on as on the device; the turnip-a618 GPU has no fragment subgroup operations
    const bool no_frag_subgroups = Shader::B4sSetNoFragSubgroups(profile_name != "turnip-a618");
    std::printf("pixel shaders %s subgroup operations (B4S_FRAG_SUBGROUP, profile %s)\n",
                no_frag_subgroups ? "without" : "with", profile_name.c_str());
    // B4S_NAN_EXPORT=auto|on|off as on the device; no profile here is an Arm GPU's (Turnip, lavapipe), so auto is off
    // and B4S_NAN_EXPORT=on gives a Mali's translation (docs/research/effect-flood-2026-12-09.md)
    const bool nan_export = Shader::B4sSetNanExport(0x5143);
    std::printf("fixed-point colour exports: NaN %s (B4S_NAN_EXPORT)\n", nan_export ? "becomes 0" : "as exported");
    std::printf("shader flags: %#x (default %#x)\n", unsigned{profile.b4s_shader_flags},
                unsigned{Shader::B4sDefaultShaderFlags});
    // B4S_FS_CONTRACT / B4S_FS_RELAXED as on the device (docs/research/shader-precision.md)
    std::printf("pixel shader precision: %#x, cache folder suffix \"%s\"\n", unsigned{Shader::B4sPrecisionFlags()},
                Shader::B4sShaderCacheSuffix(profile.b4s_shader_flags).c_str());

    if (opstats) {
        // GCN opcodes of the recipe's programs and the dump's, as TranslateProgram decodes them
        std::set<u64> pgms, in_dump;
        for (const auto& m : metas) pgms.insert(m.info.pgm_hash);
        for (const auto& [h, d] : dump) pgms.insert(h), in_dump.insert(h);
        struct OpStat { u64 count = 0, clamp = 0, omod = 0; u32 programs = 0, dump_programs = 0; };
        std::map<std::string, OpStat> ops;
        u32 decoded = 0, decoded_dump = 0;
        for (const u64 h : pgms) {
            const auto code = pack.code.find(h);
            if (code == pack.code.end()) continue;
            Shader::Gcn::GcnCodeSlice slice(code->second.data(), code->second.data() + code->second.size());
            Shader::Gcn::GcnDecodeContext decoder;
            std::set<std::string> seen;
            while (!slice.atEnd()) {
                const auto inst = decoder.decodeInstruction(slice);
                const std::string name{magic_enum::enum_name(inst.opcode)};
                auto& st = ops[name];
                ++st.count;
                if (inst.dst_count && inst.dst[0].output_modifier.clamp) ++st.clamp;
                if (inst.dst_count && inst.dst[0].output_modifier.multiplier != 0.f) ++st.omod;
                if (seen.insert(name).second) {
                    ++st.programs;
                    st.dump_programs += in_dump.count(h) != 0;
                }
            }
            ++decoded;
            decoded_dump += in_dump.count(h) != 0;
        }
        std::printf("opstats: %u programs decoded (%u of the dump's)\n"
                    "  %-24s %9s %8s %8s %8s %8s\n", decoded, decoded_dump, "opcode", "uses", "programs",
                    "dump", "clamp", "omod");
        u64 clamp_total = 0;
        for (const auto& [name, st] : ops) {
            clamp_total += st.clamp;
            const bool interesting =
                name.find("LEGACY") != std::string::npos || name.find("CLAMP") != std::string::npos ||
                name.find("_F32") != std::string::npos || name.find("_F16") != std::string::npos ||
                name.find("_F64") != std::string::npos || name.starts_with("EXP") || name.find("CMPX") != std::string::npos;
            if (interesting || st.clamp)
                std::printf("  %-24s %9llu %8u %8u %8llu %8llu\n", name.c_str(), (unsigned long long)st.count,
                            st.programs, st.dump_programs, (unsigned long long)st.clamp,
                            (unsigned long long)st.omod);
        }
        std::printf("  clamp modifier uses in all: %llu\n", (unsigned long long)clamp_total);
    }
    Shader::Info::any_replay.store(true);
    std::vector<Result> results(metas.size());
    std::vector<std::vector<u32>> spirv(out_dir.empty() ? 0 : metas.size());
    std::atomic<size_t> next{0};
    std::atomic<u32> a2m_states{0};
    const auto t0 = std::chrono::steady_clock::now();
    auto worker = [&] {
        Shader::Pools pools;
        for (size_t i; (i = next.fetch_add(1)) < metas.size();) {
            const Meta& rec = metas[i];
            Result& res = results[i];
            const u64 pgm = rec.info.pgm_hash;
            if (HashCombine(pgm, u64{rec.perm_idx}) != rec.perm_hash) { res.status = "skipped:hash"; continue; }
            if (rec.info.flattened_ud_buf.size() < Shader::ShaderParams::NumShaderUserData) { res.status = "skipped:ud"; continue; }
            if (rec.info.has_fetch_shader && !rec.spec.fetch_shader_data) { res.status = "skipped:fetch"; continue; }
            if (rec.info.sw_stage == Shader::SwStage::TessellationControl ||
                rec.info.sw_stage == Shader::SwStage::TessellationEval) { res.status = "skipped:tess"; continue; }
            const auto code = pack.code.find(pgm);
            if (code == pack.code.end()) { res.status = "missing"; continue; }
            std::array<u32, Shader::ShaderParams::NumShaderUserData> user_data{};
            std::copy_n(rec.info.flattened_ud_buf.begin(), user_data.size(), user_data.begin());
            const Shader::ShaderParams params{.user_data = user_data, .code = code->second, .hash = pgm};
            auto runtime_info = rec.spec.runtime_info;
            if ((a2m_value & 1) && rec.info.hw_stage == Shader::HwStage::Fragment) {
                runtime_info.hw.fs.b4s_a2m = Shader::B4sA2mPack(
                    Shader::B4sA2mMode::Game, a2m_value, a2m_log2,
                    static_cast<u32>(runtime_info.hw.fs.color_buffers[0].export_format));
                a2m_states += runtime_info.hw.fs.b4s_a2m != 0;
            }
            if (rec.info.hw_stage == Shader::HwStage::Geometry) {
                const auto copy = pack.copy_code.find(runtime_info.hw.gs.vs_copy_hash);
                if (copy == pack.copy_code.end()) { res.status = "missing:copy"; continue; }
                runtime_info.hw.gs.vs_copy = copy->second;
            }
            const Shader::Info::Replay replay{&rec.info.flattened_ud_buf, &rec.spec.fetch_shader_data, rec.sharps};
            Shader::Info::replay = &replay;
            std::vector<u32> spv;
            double best = 1e30;
            for (int r = 0; r < repeat; ++r) {
                Shader::Info info{rec.info.hw_stage, rec.info.sw_stage, params};
                auto rt = runtime_info;
                auto binding = rec.spec.start;
                replay.missed = false;
                const auto a = std::chrono::steady_clock::now();
                try {
                    auto program = Shader::TranslateProgram(params.code, pools, info, rt, profile);
                    spv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, program, binding);
                } catch (const std::exception& e) {
                    spv.clear();
                    res.status = std::string("failed:") + e.what();
                }
                pools.ReleaseContents();
                best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count());
                if (spv.empty()) break;
                const bool same = !replay.missed && !info.translation_failed &&
                                  info.buffers.size() == rec.info.buffers.size() &&
                                  info.images.size() == rec.info.images.size() &&
                                  info.samplers.size() == rec.info.samplers.size() &&
                                  info.fmasks.size() == rec.info.fmasks.size() &&
                                  info.ud_mask.mask == rec.info.ud_mask.mask &&
                                  info.has_fetch_shader == rec.info.has_fetch_shader &&
                                  info.flattened_ud_buf.size() == rec.info.flattened_ud_buf.size();
                if (!same) {
                    char why[160];
                    std::snprintf(why, sizeof why, " buf %zu/%zu img %zu/%zu smp %zu/%zu fm %zu/%zu ud %x/%x flat %zu/%zu",
                                  info.buffers.size(), rec.info.buffers.size(), info.images.size(), rec.info.images.size(),
                                  info.samplers.size(), rec.info.samplers.size(), info.fmasks.size(), rec.info.fmasks.size(),
                                  info.ud_mask.mask, rec.info.ud_mask.mask, info.flattened_ud_buf.size(),
                                  rec.info.flattened_ud_buf.size());
                    res.status = std::string(replay.missed ? "failed:replay-miss" : info.translation_failed ? "failed:translation"
                                                                                                         : "failed:resources-differ") + why;
                    spv.clear();
                    break;
                }
                res.status = "ok";
            }
            // --passes: the same permutation in the slot layout, with the program's IRO from the dump
            if (const auto d = dump.find(pgm); d != dump.end() && res.status == "ok") {
                SlotResult& sr = slot_results[i];
                sr.in_dump = true;
                sr.stage = Shader::SlotStage(rec.info.hw_stage);
                const int ds = d->second.dump_stage;
                if (int(sr.stage) != (ds == 1 ? 1 : ds == 2 ? 2 : 0)) {
                    sr.status = "stage-mismatch";
                }
                for (int run = 0; run < 2 && sr.status != "stage-mismatch"; ++run) {
                    Shader::Info info{rec.info.hw_stage, rec.info.sw_stage, params};
                    auto rt = runtime_info;
                    rt.slot_layout.Set(d->second.iros[0].data(), d->second.iros[0].size(), sr.stage);
                    // run 0 with the recorded binding start, run 1 with none: the SPIR-V must not differ
                    auto binding = run == 0 ? rec.spec.start : Shader::Backend::Bindings{};
                    replay.missed = false;
                    std::vector<u32> s;
                    try {
                        auto program = Shader::TranslateProgram(params.code, pools, info, rt, profile);
                        s = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, program, binding);
                    } catch (const std::exception& e) {
                        sr.status = std::string("failed:") + e.what();
                    }
                    pools.ReleaseContents();
                    if (s.empty() || replay.missed || info.translation_failed) {
                        if (run == 1) sr.status = "failed:second run";
                        else if (sr.status.empty()) sr.status = "failed:translation";
                        break;
                    }
                    if (run == 1) {
                        sr.start_independent = s == sr.spv;
                        break;
                    }
                    sr.status = "ok";
                    sr.spv = std::move(s);
                    sr.bindings = info.slot_bindings;
                    sr.failed = info.slot_layout_failed;
                    sr.iro_hash = info.slot_iro_hash;
                    sr.ud_regs = info.ud_mask.NumRegs();
                    sr.start_nonzero = rec.spec.start.unified || rec.spec.start.buffer || rec.spec.start.user_data;
                    for (u32 p = 0; p < 32; ++p)
                        sr.params += info.stores.GetAny(Shader::IR::Attribute(u32(Shader::IR::Attribute::Param0) + p));
                    sr.discard = info.has_discard;
                    sr.frag_coord = info.loads.GetAny(Shader::IR::Attribute::FragCoord);
                    sr.depth = info.stores.Get(Shader::IR::Attribute::Depth);
                    if (sr.failed) {
                        sr.fit_reason = sr.ud_regs > Shader::SlotUdCount(sr.stage) ? "user data"
                                        : info.buffers.size() > Shader::SlotBufOffsetCount(sr.stage) ? "buffers"
                                                                                                    : "bindings";
                    }
                    for (const auto& b : sr.bindings) {
                        if (b.type == Shader::SlotDescriptor::StorageBuffer && b.cls != Shader::SlotClass::ConstBuffer)
                            sr.other_kinds.push_back(std::string(b.cls == Shader::SlotClass::Texture ? "res-slot " : "unnamed ") +
                                                     BufferTypeName(info.buffers[b.resource].buffer_type) + " buffer");
                        else if (b.cls == Shader::SlotClass::OtherImage)
                            sr.other_kinds.push_back(std::string("unnamed ") + DescName(b.type));
                        else if (b.type == Shader::SlotDescriptor::StorageImage)
                            sr.other_kinds.push_back("res-slot storage-image");
                    }
                }
            }
            Shader::Info::replay = nullptr;
            res.ms = best;
            res.spv_words = spv.size();
            if (!out_dir.empty() && !spv.empty()) spirv[i] = std::move(spv);
        }
    };
    std::vector<std::thread> threads;
    for (unsigned j = 0; j < jobs; ++j) threads.emplace_back(worker);
    for (auto& t : threads) t.join();
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    // ---- report ----
    std::map<std::string, u32> status;
    std::map<std::string, std::vector<double>> times;
    double cpu_ms = 0;
    size_t spv_bytes = 0;
    for (size_t i = 0; i < metas.size(); ++i) {
        const auto& r = results[i];
        std::string s = r.status.substr(0, r.status.find(':') == std::string::npos ? r.status.size()
                                                                                    : std::min<size_t>(r.status.size(), 60));
        ++status[s];
        if (r.status == "ok") {
            times[StageName(metas[i].info.hw_stage)].push_back(r.ms);
            cpu_ms += r.ms;
            spv_bytes += r.spv_words * 4;
        }
    }
    std::printf("translated in %.2f s wall with %u threads (%.1f s of translation time; profile %s)\n", wall, jobs,
                cpu_ms / 1000, profile_name.c_str());
    for (auto& [k, v] : status) std::printf("  %-60s %u\n", k.c_str(), v);
    for (auto& [stage, v] : times) {
        std::sort(v.begin(), v.end());
        double sum = 0;
        for (double x : v) sum += x;
        std::printf("  %s: %zu ok, mean %.2f ms, median %.2f, p95 %.2f, max %.2f\n", stage.c_str(), v.size(),
                    sum / v.size(), v[v.size() / 2], v[v.size() * 95 / 100], v.back());
    }
    std::printf("SPIR-V: %.1f MB\n", spv_bytes / 1e6);
    if (a2m_value & 1) {
        std::printf("--a2m %#x:%u: %u pixel shader permutations with an alpha-to-mask state (shader flag 0x80 %s)\n",
                    a2m_value, a2m_log2, a2m_states.load(), (profile.b4s_shader_flags & Shader::B4sA2m) ? "on" : "off");
    }

    // permutations per program, and what differs from the first permutation
    std::map<u64, std::vector<size_t>> by_pgm;
    for (size_t i = 0; i < metas.size(); ++i) by_pgm[metas[i].info.pgm_hash].push_back(i);
    std::map<size_t, u32> perm_hist;
    std::map<std::string, u32> diff_hist;
    std::map<std::string, u32> diff_by_stage;
    for (auto& [pgm, v] : by_pgm) {
        ++perm_hist[v.size()];
        std::sort(v.begin(), v.end(), [&](size_t a, size_t b) { return metas[a].perm_idx < metas[b].perm_idx; });
        for (size_t k = 1; k < v.size(); ++k) {
            const auto d = SpecDiff(metas[v[0]], metas[v[k]]);
            ++diff_hist[d];
            ++diff_by_stage[std::string(StageName(metas[v[0]].info.hw_stage)) + " " + d];
        }
    }
    std::printf("programs: %zu (permutations per program:", by_pgm.size());
    for (auto& [n, c] : perm_hist) std::printf(" %zux%u", n, c);
    std::printf(")\nwhat differs from the program's first permutation:\n");
    for (auto& [d, c] : diff_by_stage) std::printf("  %-70s %u\n", d.c_str(), c);

    // pipeline keys: VS+PS pairs
    u32 gkeys = 0, ckeys = 0, other = 0, complete = 0;
    std::set<std::pair<u64, u64>> pairs;
    std::set<u64> perm_set;
    for (auto& m : metas) perm_set.insert(m.perm_hash);
    for (auto& k : keys) {
        if (k.size() < 8 + 40) { ++other; continue; }
        u32 version{}, is_compute{};
        std::memcpy(&version, k.data(), 4);
        std::memcpy(&is_compute, k.data() + 4, 4);
        if (version != PipelineKeyVersion) { ++other; continue; }
        if (is_compute) { ++ckeys; continue; }
        ++gkeys;
        u64 h[5];
        std::memcpy(h, k.data() + 8, sizeof(h));   // stage_hashes, by SwStage: FS, TCS, TES, VS, GS
        pairs.insert({h[3], h[0]});
        bool all = true;
        for (u64 x : h) all &= x == 0 || perm_set.count(x);
        complete += all;
    }
    std::printf("keys: %u graphics (%zu distinct VS+PS permutation pairs, %u with every stage in the recipe), "
                "%u compute, %u other version\n", gkeys, pairs.size(), complete, ckeys, other);

    // ---- --passes: the slot layout ----
    if (!dump.empty()) {
        u32 multi_iro = 0, dump_in_recipe = 0;
        for (auto& [h, d] : dump) {
            multi_iro += d.iros.size() > 1;
            dump_in_recipe += by_pgm.count(h) != 0;
        }
        std::printf("\nslot layout: %zu dump programs (%u with more than one IRO), %u with recipe permutations\n",
                    dump.size(), multi_iro, dump_in_recipe);
        std::map<std::string, u32> st, reasons, kinds, cls_count;
        u32 fit = 0, nofit = 0, nonzero = 0, indep = 0, dep = 0, uses_ok = 0, uses_bad = 0, extra_bound = 0;
        u32 unnamed_guest = 0, unnamed_guest_with_free_slot = 0;
        std::vector<std::string> bad_examples;
        for (size_t i = 0; i < metas.size(); ++i) {
            const auto& sr = slot_results[i];
            if (!sr.in_dump) continue;
            ++st[sr.status.substr(0, 40)];
            if (sr.status != "ok") continue;
            if (sr.failed) {
                ++nofit;
                ++reasons[sr.fit_reason];
                continue;
            }
            ++fit;
            if (sr.start_nonzero) {
                ++nonzero;
                (sr.start_independent ? indep : dep) += 1;
            }
            for (const auto& k : sr.other_kinds) ++kinds[k];
            std::set<SlotKey> named;
            bool has_unnamed_guest = false;
            for (const auto& b : sr.bindings) {
                ++cls_count[std::string(ClassName(b.cls)) + " " + DescName(b.type) + " set " + std::to_string(b.set)];
                if (b.cls == Shader::SlotClass::Texture || b.cls == Shader::SlotClass::Sampler ||
                    b.cls == Shader::SlotClass::ConstBuffer)
                    named.insert({int(b.cls), b.slot});
                if (b.cls == Shader::SlotClass::OtherImage ||
                    (b.cls == Shader::SlotClass::OtherBuffer && metas[i].info.buffers.size() > b.resource &&
                     metas[i].info.buffers[b.resource].buffer_type == Shader::BufferType::Guest))
                    has_unnamed_guest = true;
            }
            unnamed_guest += has_unnamed_guest;
            bool free_slot = false;
            for (const auto& use : dump.at(metas[i].info.pgm_hash).uses) {
                std::vector<SlotKey> missing;
                for (const auto& k : named)
                    if (!use.bound.count(k)) missing.push_back(k);
                for (const auto& k : use.bound)
                    if (!named.count(k)) ++extra_bound, free_slot = true;
                if (missing.empty()) {
                    ++uses_ok;
                } else {
                    ++uses_bad;
                    if (bad_examples.size() < 12) {
                        std::string m;
                        for (auto& [c, s] : missing) m += std::string(" ") + ClassName(Shader::SlotClass(c)) + std::to_string(s);
                        char line[200];
                        std::snprintf(line, sizeof line, "%#018llx_%zu pass %u: the shader names, the game does not bind:%s",
                                      (unsigned long long)metas[i].info.pgm_hash, metas[i].perm_idx, use.pass, m.c_str());
                        bad_examples.push_back(line);
                    }
                }
            }
            unnamed_guest_with_free_slot += has_unnamed_guest && free_slot;
        }
        std::printf("permutations of dump programs, translated in the slot layout:\n");
        for (auto& [k, v] : st) std::printf("  %-40s %u\n", k.c_str(), v);
        std::printf("fit the slot layout: %u; do not fit: %u", fit, nofit);
        for (auto& [k, v] : reasons) std::printf(" (%s %u)", k.c_str(), v);
        std::printf("\nbinding start recorded non-zero: %u; SPIR-V the same with a zero start: %u, different: %u\n",
                    nonzero, indep, dep);
        std::printf("descriptors by class, type and set (fitting permutations):\n");
        for (auto& [k, v] : cls_count) std::printf("  %-50s %u\n", k.c_str(), v);
        std::printf("descriptors no CB slot names (set 1 free range) or no slot names at all:\n");
        for (auto& [k, v] : kinds) std::printf("  %-50s %u\n", k.c_str(), v);
        std::printf("check against the passes (permutation x pass): %u every named slot bound by the game, %u not; "
                    "%u slots the game bound that the shader does not name; %u permutations with an unnamed guest "
                    "resource (%u of them where the game bound a slot the shader does not name)\n",
                    uses_ok, uses_bad, extra_bound, unnamed_guest, unnamed_guest_with_free_slot);
        for (auto& l : bad_examples) std::printf("  %s\n", l.c_str());
        // permutations per program: distinct SPIR-V in the sequential and in the slot layout
        u32 progs = 0, seq_distinct = 0, slot_distinct = 0, perms = 0;
        for (auto& [pgm, v] : by_pgm) {
            if (!dump.count(pgm)) continue;
            std::set<std::vector<u32>> a, b;
            u32 n = 0;
            for (size_t k : v) {
                if (results[k].status != "ok" || slot_results[k].status != "ok" || slot_results[k].failed) continue;
                ++n;
                b.insert(slot_results[k].spv);
                if (!spirv.empty()) a.insert(spirv[k]);
            }
            if (!n) continue;
            ++progs;
            perms += n;
            seq_distinct += spirv.empty() ? 0 : a.size();
            slot_distinct += b.size();
        }
        std::printf("dump programs fitting: %u with %u recipe permutations; distinct SPIR-V: sequential %u%s, slot %u\n",
                    progs, perms, seq_distinct, spirv.empty() ? " (needs --out)" : "", slot_distinct);
        if (!slot_out_dir.empty()) {
            std::filesystem::create_directories(slot_out_dir);
            std::ofstream feat{std::filesystem::path(slot_out_dir) / "features.tsv"};
            feat << "pgm\tperm\tstage\tparams\tdiscard\tfrag_coord\tdepth\n";
            for (size_t i = 0; i < metas.size(); ++i) {
                const auto& sr = slot_results[i];
                if (sr.status != "ok") continue;
                char h[24];
                std::snprintf(h, sizeof h, "%#018llx", (unsigned long long)metas[i].info.pgm_hash);
                feat << h << '\t' << metas[i].perm_idx << '\t' << StageName(metas[i].info.hw_stage) << '\t'
                     << sr.params << '\t' << sr.discard << '\t' << sr.frag_coord << '\t' << sr.depth << '\n';
            }
            for (size_t i = 0; i < metas.size(); ++i) {
                const auto& sr = slot_results[i];
                if (sr.status != "ok") continue;
                char name[96];
                std::snprintf(name, sizeof name, "%#018llx_%zu", (unsigned long long)metas[i].info.pgm_hash, metas[i].perm_idx);
                const auto base = std::filesystem::path(slot_out_dir) / name;
                if (!sr.failed) {
                    std::ofstream f{base.string() + ".spv", std::ios::binary};
                    f.write(reinterpret_cast<const char*>(sr.spv.data()), sr.spv.size() * 4);
                }
                std::ofstream t{base.string() + ".slots"};
                t << "# " << StageName(metas[i].info.hw_stage) << " slot stage " << sr.stage << " iro_hash "
                  << std::hex << sr.iro_hash << std::dec << (sr.failed ? " does not fit: " + sr.fit_reason : " fits")
                  << "\n# set binding count type class slot resource\n";
                for (const auto& b : sr.bindings)
                    t << int(b.set) << ' ' << b.binding << ' ' << b.count << ' ' << DescName(b.type) << ' '
                      << ClassName(b.cls) << ' ' << (b.slot == 0xff ? -1 : int(b.slot)) << ' ' << b.resource << '\n';
            }
        }
    }

    if (!out_dir.empty()) {
        std::filesystem::create_directories(out_dir);
        for (size_t i = 0; i < metas.size(); ++i) {
            if (spirv[i].empty()) continue;
            char name[96];
            std::snprintf(name, sizeof name, "%#018llx_%zu.spv", (unsigned long long)metas[i].info.pgm_hash, metas[i].perm_idx);
            std::ofstream f{std::filesystem::path(out_dir) / name, std::ios::binary};
            f.write(reinterpret_cast<const char*>(spirv[i].data()), spirv[i].size() * 4);
        }
        std::ofstream f{std::filesystem::path(out_dir) / "failures.txt"};
        for (size_t i = 0; i < metas.size(); ++i)
            if (results[i].status != "ok")
                f << metas[i].name << ' ' << StageName(metas[i].info.hw_stage) << ' ' << results[i].status << '\n';
    }
    return 0;
}
