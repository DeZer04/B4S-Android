// B4S: slot-layout pipelines in the shader cache (B4S_NDRAW_NATIVE=mesh; docs/research/ndraw-native-design.md §21.1).
// Header-only and free of renderer types: tools/ndraw/test/test_slot_cache.cpp runs it on a PC.
//
// Sequential permutations are stored by permutation index ("<pgm hash + index>.meta", "<pgm>_<index>_v9.spv") and
// their pipeline keys name them by that index; the warm-up puts each back at its index. A slot-layout permutation
// (the stage translated for one pass's InputResourceOffsets table) is stored by its content instead:
//   "slot_<pgm>_<content>.meta" and "slot_<pgm>_<content>_v<binary version>.spv", content = a hash of its
// specialization (runtime info with the slot layout, resources) and its slot state (IRO hash, binding table). The
// index such a permutation gets in a session never names a file, so it cannot take the place of a sequential one
// (§19.1's second hazard). Its pipelines go into records of their own:
//   "slotpipe_<name>.key", whose first dword (kRecordVersion) is never a pipeline-key version: the regular warm-up and
//   builds before §21 skip them as stale. A record holds the pipeline key (its stage hashes as the writing session
//   had them; the warm-up puts in the indices the permutations get now), the pipeline's serialization data, and per
//   stage its program hash and permutation content.
// The warm-up rebuilds a record only with =mesh in the slot layout, every stage loaded from its own content-named
// meta (with the slot layout in its runtime info and the binding table of that IRO in its Info), and only when the
// pipeline's layout check says the stages fit: the pipeline gets exactly the layout its SPIR-V was translated for.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace BbSlotCache {

inline constexpr std::uint32_t kRecordVersion = 0x534C5001u; // 'SL' 'P' 1
inline constexpr std::uint32_t kMaxStages = 8;

struct Stage {
    std::uint64_t pgm_hash = 0; ///< 0: no stage
    std::uint64_t content = 0;  ///< the permutation's content hash (its meta and SPIR-V names)
};

struct Record {
    std::vector<std::uint8_t> key;   ///< GraphicsPipelineKey::Serialize's bytes
    std::vector<std::uint8_t> sdata; ///< GraphicsPipeline::SerializationSupport::Serialize's bytes
    std::array<Stage, kMaxStages> stages{};
    std::uint32_t num_stages = 0;    ///< entries of `stages` used (the renderer's MaxShaderStages)
};

/// 64-bit FNV-1a, then a final mix (names only: a collision costs a wrong file name, which the loader rejects by
/// recomputing the content).
inline std::uint64_t Hash(const void* data, std::size_t size, std::uint64_t seed = 0) {
    std::uint64_t h = 0xcbf29ce484222325ull ^ (seed * 0x9E3779B97F4A7C15ull);
    const auto* p = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        h = (h ^ p[i]) * 0x100000001b3ull;
    }
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    return h ? h : 1;
}

inline std::string Hex(std::uint64_t v) {
    char text[17];
    std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(v));
    return text;
}
inline std::string MetaName(std::uint64_t pgm_hash, std::uint64_t content) {
    return "slot_" + Hex(pgm_hash) + "_" + Hex(content);
}
inline std::string BinaryName(std::uint64_t pgm_hash, std::uint64_t content, std::uint32_t binary_version) {
    return MetaName(pgm_hash, content) + "_v" + std::to_string(binary_version);
}
inline std::string RecordName(std::uint64_t name_hash) {
    return "slotpipe_" + Hex(name_hash);
}

/// The record's name hash: the key without its stage hashes (`stage_hash_bytes` at its start, session-specific
/// indices) and the stages' programs and contents, so a session writing the same pipeline again finds its file.
inline std::uint64_t NameHash(std::span<const std::uint8_t> key, std::size_t stage_hash_bytes, const Record& r) {
    std::uint64_t h = Hash(key.data() + std::min(stage_hash_bytes, key.size()),
                           key.size() - std::min(stage_hash_bytes, key.size()), key.size());
    for (std::uint32_t i = 0; i < r.num_stages && i < kMaxStages; ++i) {
        h = Hash(&r.stages[i], sizeof(Stage), h);
    }
    return h;
}

inline std::vector<std::uint8_t> Encode(const Record& r) {
    std::vector<std::uint8_t> out;
    const auto put = [&](const void* p, std::size_t n) {
        const auto* b = static_cast<const std::uint8_t*>(p);
        out.insert(out.end(), b, b + n);
    };
    const auto put32 = [&](std::uint32_t v) { put(&v, 4); };
    put32(kRecordVersion);
    put32(std::uint32_t(r.key.size()));
    put(r.key.data(), r.key.size());
    put32(std::uint32_t(r.sdata.size()));
    put(r.sdata.data(), r.sdata.size());
    const std::uint32_t n = std::min<std::uint32_t>(r.num_stages, kMaxStages);
    put32(n);
    put(r.stages.data(), n * sizeof(Stage));
    const std::uint64_t check = Hash(out.data(), out.size());
    put(&check, 8);
    return out;
}

/// False for anything that is not a whole, intact record of this version (cut short, damaged, another format), or
/// whose key or serialization data do not have the sizes this build expects (`key_size`, `sdata_size`; 0: any).
inline bool Decode(std::span<const std::uint8_t> in, Record& r, std::size_t key_size = 0, std::size_t sdata_size = 0) {
    std::size_t at = 0;
    const auto take = [&](void* p, std::size_t n) {
        if (n > in.size() - at) {
            return false;
        }
        std::memcpy(p, in.data() + at, n);
        at += n;
        return true;
    };
    if (in.size() < 8 + 4) {
        return false;
    }
    std::uint64_t check = 0;
    std::memcpy(&check, in.data() + in.size() - 8, 8);
    if (check != Hash(in.data(), in.size() - 8)) {
        return false;
    }
    in = in.first(in.size() - 8);
    std::uint32_t version = 0, len = 0, n = 0;
    if (!take(&version, 4) || version != kRecordVersion || !take(&len, 4) || len > in.size() - at ||
        (key_size && len != key_size)) {
        return false;
    }
    r.key.assign(in.begin() + at, in.begin() + at + len);
    at += len;
    if (!take(&len, 4) || len > in.size() - at || (sdata_size && len != sdata_size)) {
        return false;
    }
    r.sdata.assign(in.begin() + at, in.begin() + at + len);
    at += len;
    if (!take(&n, 4) || n > kMaxStages) {
        return false;
    }
    r.stages = {};
    r.num_stages = n;
    return take(r.stages.data(), n * sizeof(Stage)) && at == in.size();
}

/// Whether a record's first dword says it is one (the regular warm-up hands these to the slot pass).
inline bool IsRecord(std::span<const std::uint8_t> blob) {
    std::uint32_t version = 0;
    if (blob.size() < 4) {
        return false;
    }
    std::memcpy(&version, blob.data(), 4);
    return version == kRecordVersion;
}

} // namespace BbSlotCache
