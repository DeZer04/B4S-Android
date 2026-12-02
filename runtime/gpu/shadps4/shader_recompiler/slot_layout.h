// B4S (LIFT, 2026-12-03): API-slot descriptor layout for the nDraw native front end and the PM4 path
// (docs/research/ndraw-native-design.md §16, docs/research/shader-offline.md). Off by default: a stage
// opts in through RuntimeInfo::slot_layout (the IRO of its Gnmx shader object); every other stage keeps
// the sequential layout, byte for byte.
//
// With the slot layout a stage's descriptors no longer depend on the stages bound before it:
//   set 0  sampled images and samplers (DRAW caches it): texture slot s -> stage·64 + s, sampler slot
//          s -> stage·64 + 32 + s, sampled images/samplers no IRO slot names -> stage·64 + 48 + n
//   set 1  per-draw descriptors (pushed with exact ranges): constant-buffer slot s -> stage·32 + s (a
//          read past the bound range returns 0, as on GCN), every other buffer (resource-slot buffers,
//          RW, SRT flat buffer, ...) and every storage image -> stage·32 + 16 + n
//   n counts in the translator's order (buffers, images, samplers); a stage that does not fit (over 16
//   in a free range, push data past its window) is marked slot_layout_failed and keeps the old layout.
//   push data: user-data registers from ud_regs[UdBase(stage) ..], buffer offsets (needs_buffer_offsets)
//          from buf_offsets[BufOffsetBase(stage) + local index]
// stage = SlotStage(hw stage): 0 the VS object (VS, ES, LS), 1 PS, 2 GS, 3 CS.
//
// The IRO (Gnmx InputResourceOffsets, 0xdc bytes, layout verified by DRAW in the LCUE, ndraw design §16):
// u16 per API slot, textures at +0x22 + 2·slot (32), samplers +0x62 (16), CBs +0x82 (20), VBs +0xaa (16);
// 0xffff unused; bit 15 set: the descriptor is in user SGPR (v & 0x3fff), else at dword v of the stage's
// resource table, whose pointer is in SGPR [+7]; [+8..+0xb]: SGPRs pointing at table + 4·u16[+0x16, +0x1a,
// +0x1c, +0x1e]; 0xff: no such SGPR.
#pragma once

#include <array>
#include <cstring>
#include "common/types.h"

namespace Shader {

/// Where a descriptor comes from (the IRO class and slot); set and binding say where it goes.
enum class SlotClass : u8 {
    Texture = 0,      ///< resource slot (+0x22: 0..15 read-only, 16..31 RW): a sampled image in set 0
                      ///< at its slot; a storage image or a buffer in set 1's free range
    Sampler = 1,
    ConstBuffer = 2,
    VertexBuffer = 3, ///< not a descriptor (vertex input); FindSlot only
    OtherImage = 4,   ///< an image or sampler no IRO slot names (slot 0xff)
    OtherBuffer = 5,  ///< a buffer no IRO slot names (slot 0xff)
};

enum class SlotDescriptor : u8 {
    SampledImage = 0,
    StorageImage = 1,
    Sampler = 2,
    StorageBuffer = 3,
    UniformBuffer = 4, ///< reserved: CBs as UBOs (later, behind its own switch)
};

/// What a specialization knows about its stage's slot layout (StageSpecialization::slot_state).
enum class SlotState : u8 {
    Off = 0,     ///< no slot layout: the sequential layout, which depends on the stages bound before
    Unknown = 1, ///< the slot layout is on, but the Info does not hold its table yet (never equal)
    Fixed = 2,   ///< the stage is in the slot layout: independent of the other stages
    Failed = 3,  ///< the slot layout is on but the stage does not fit it: the sequential layout
};

/// One descriptor of a stage under the slot layout, for the pipeline layout and the binding code.
struct SlotBinding {
    SlotClass cls;
    u8 slot;            ///< API slot of cls (0xff for OtherImage / OtherBuffer)
    u8 set;             ///< 0 sampled images and samplers, 1 buffers and storage images
    SlotDescriptor type;
    u16 binding;
    u16 count;          ///< descriptors at the binding (images with per-mip arrays: more than one)
    u16 resource;       ///< index into Info::buffers / images / samplers (by cls and type)
    u16 reserved;
    bool operator==(const SlotBinding&) const = default;
};
static_assert(sizeof(SlotBinding) == 12);

/// Where a dword of the flattened user data came from (filled by the SRT flatten pass).
struct SrtOrigin {
    u8 sgpr;      ///< the user SGPR holding the pointer the dword was read through (0xff: none)
    u8 depth;     ///< pointer depth: 1 read through a user SGPR pointer; 2+ nested; 0 unknown
    u16 dword;    ///< dword offset from that pointer (depth 1)
};

struct alignas(8) SlotLayout {
    static constexpr u32 IroBytes = 0xdc;
    static constexpr u32 TexBase = 0x22, SmpBase = 0x62, CbBase = 0x82, VbBase = 0xaa;
    static constexpr u32 NumTex = 32, NumSmp = 16, NumCb = 20, NumVb = 16;

    u64 iro_hash;  ///< 0: off (the sequential layout); else a hash of iro and the stage
    std::array<u8, IroBytes> iro;
    u32 pad;

    bool Enabled() const noexcept {
        return iro_hash != 0;
    }
    bool operator==(const SlotLayout& other) const noexcept {
        return iro_hash == other.iro_hash;
    }

    /// Turns the slot layout on for a stage with this IRO (FNV-1a 64 over the bytes and the stage).
    void Set(const u8* table, size_t size, u32 stage) noexcept {
        iro.fill(0xff);
        std::memcpy(iro.data(), table, size < IroBytes ? size : IroBytes);
        u64 h = 0xcbf29ce484222325ull ^ stage;
        for (const u8 b : iro) {
            h = (h ^ b) * 0x100000001b3ull;
        }
        iro_hash = h ? h : 1;
    }

    u16 Entry(u32 offset) const noexcept {
        return u16(iro[offset] | (iro[offset + 1] << 8));
    }

    /// The API slot of `cls` whose descriptor sits at user SGPR `sgpr` (depth 0) or at dword `dword` read
    /// through the pointer in `sgpr` (depth 1); -1 if none.
    int FindSlot(SlotClass cls, bool in_sgpr, u32 sgpr, u32 dword) const noexcept {
        u32 base = 0, count = 0;
        switch (cls) {
        case SlotClass::Texture: base = TexBase, count = NumTex; break;
        case SlotClass::Sampler: base = SmpBase, count = NumSmp; break;
        case SlotClass::ConstBuffer: base = CbBase, count = NumCb; break;
        case SlotClass::VertexBuffer: base = VbBase, count = NumVb; break;
        default: return -1;
        }
        u32 table_dword = ~0u;
        if (!in_sgpr) {
            if (sgpr == iro[7]) {
                table_dword = dword;
            } else {
                static constexpr u32 kSubPtr[4] = {8, 9, 0xa, 0xb};
                static constexpr u32 kSubOff[4] = {0x16, 0x1a, 0x1c, 0x1e};
                for (u32 i = 0; i < 4; ++i) {
                    if (iro[kSubPtr[i]] != 0xff && sgpr == iro[kSubPtr[i]]) {
                        table_dword = dword + Entry(kSubOff[i]);
                    }
                }
            }
            if (table_dword == ~0u) {
                return -1;
            }
        }
        for (u32 s = 0; s < count; ++s) {
            const u16 e = Entry(base + 2 * s);
            if (e == 0xffff) {
                continue;
            }
            if (in_sgpr ? (e & 0x8000) && (e & 0x3fff) == sgpr : !(e & 0x8000) && e == table_dword) {
                return int(s);
            }
        }
        return -1;
    }
};

/// Fixed numbering (see the top of the file).
constexpr u32 SlotTextureBinding(u32 stage, u32 slot) {
    return stage * 64 + slot;
}
constexpr u32 SlotSamplerBinding(u32 stage, u32 slot) {
    return stage * 64 + 32 + slot;
}
constexpr u32 SlotOtherImageBinding(u32 stage, u32 n) {
    return stage * 64 + 48 + n;
}
constexpr u32 SlotCbBinding(u32 stage, u32 slot) {
    return stage * 32 + slot;
}
constexpr u32 SlotOtherBufferBinding(u32 stage, u32 n) {
    return stage * 32 + 16 + n;
}
/// Push data windows: user-data registers (16 in all) and buffer offsets (40 in all) per stage.
constexpr u32 SlotUdBase(u32 stage) {
    return stage == 1 ? 6 : stage == 2 ? 12 : 0; // VS 0..5, PS 6..11, GS 12..15, CS 0..
}
constexpr u32 SlotUdCount(u32 stage) {
    return stage == 1 ? 6 : stage == 2 ? 4 : stage == 0 ? 6 : 16;
}
constexpr u32 SlotBufOffsetBase(u32 stage) {
    return stage == 1 ? 16 : stage == 2 ? 32 : 0; // VS 0..15, PS 16..31, GS 32..39, CS 0..
}
constexpr u32 SlotBufOffsetCount(u32 stage) {
    return stage == 1 ? 16 : stage == 2 ? 8 : stage == 0 ? 16 : 40;
}

} // namespace Shader
