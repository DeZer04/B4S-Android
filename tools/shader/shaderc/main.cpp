// B4S offline shader translation (docs/research/shader-offline.md): the runtime's shadPS4 shader
// recompiler as a host tool. Translates the permutations of a shader recipe (the renderer's .meta
// files: specialization, Info with the flattened user data, fetch V#s) with the game's GCN code from a
// BBGCN002 pack (tools/shader/spk_pack.py), the way PipelineCache::PrebuildFromRecipe does on the
// device, and reports time, failures and what varies between permutations of one program.
//
//   b4s-shaderc --gcn gcn_shaders.bin --recipe recipe.zip [--out dir] [--profile turnip-a710|lavapipe]
//               [--jobs N] [--repeat N]
//
// Output (--out): <pgm>_<perm>.spv per translated permutation, stats.json. Derived from the game: keep
// it on the player's device or under build/, never in git or the APK.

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
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <miniz.h>

#include "common/hash.h"
#include "common/serdes.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/runtime_info.h"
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
    spec.Write(runtime_info);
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
    spec.Read(runtime_info);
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
    if (name == "turnip-a710") {
        // Poco X6 (Adreno 710, Turnip from Mesa 27-devel: build/phone-logs/20261202-ndraw/game.log).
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

} // namespace

int main(int argc, char** argv) {
    std::string gcn_path, recipe_path, out_dir, profile_name = "turnip-a710";
    unsigned jobs = std::max(1u, std::thread::hardware_concurrency() / 2);
    int repeat = 1;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string k = argv[i];
        if (k == "--gcn") gcn_path = argv[i + 1];
        else if (k == "--recipe") recipe_path = argv[i + 1];
        else if (k == "--out") out_dir = argv[i + 1];
        else if (k == "--profile") profile_name = argv[i + 1];
        else if (k == "--jobs") jobs = std::max(1, std::atoi(argv[i + 1]));
        else if (k == "--repeat") repeat = std::max(1, std::atoi(argv[i + 1]));
    }
    if (gcn_path.empty() || recipe_path.empty()) {
        std::fprintf(stderr, "usage: b4s-shaderc --gcn pack --recipe recipe.zip [--out dir] [--profile "
                             "turnip-a710|lavapipe] [--jobs N] [--repeat N]\n");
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

    const Shader::Profile profile = MakeProfile(profile_name);
    Shader::Info::any_replay.store(true);
    std::vector<Result> results(metas.size());
    std::vector<std::vector<u32>> spirv(out_dir.empty() ? 0 : metas.size());
    std::atomic<size_t> next{0};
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
