// B4S nDraw native front end: the Gnmx LightweightConstantUpdateEngine (the "CUE" at GfxContext +0x2c8) as the
// game's executor drives it for a VS + PS draw (docs/research/ndraw-native-design.md §14.3). Header-only and free
// of renderer types: tools/ndraw/test/test_lcue.cpp checks it against the game's own x86 code (the setters,
// preDraw and their callees, run natively from a game_code.py blob), output for output.
//
// Verified in the disassembly:
//   - SetVsShader 0xeef550 (VsShader*, modifier, fetch shader, InputResourceOffsets*) marks the VS resources
//     dirty; the VS shader is dirty when it changed. SetPsShader 0xeef5a0 (PsShader*, IRO*) sets "PS resources
//     dirty" to ps != 0; the PS shader is dirty when it changed.
//   - The four resource setters (textures 0xeef880, samplers 0xeef9f0, CBs 0xeef620, VBs 0xeef750) share a
//     template: per API slot the IRO entry (u16 at +0x22/+0x62/+0x82/+0xaa + 2·slot) is skipped when 0xffff;
//     with bit 15 the descriptor (8 or 4 dwords) goes to user SGPR (entry & 0x3fff) at once (0xee90e0); else
//     it goes into the stage's CPU table at dword (entry & 0x3fff). The stage's resources are then dirty.
//   - preDraw 0xeee100, the VS + PS path (0xeeed91; [cue+0xc070] neither 0xb0, 0xad nor 0x45):
//       1. a dirty VS: sceGnmSetVsShader(cmd, 0x1d, VsShader+8, modifier) (0xee8890), then with the CUE's
//          prefetch flag [cue+0x50] a DMA_DATA prefetch of the code (0xee80e0); a dirty PS: sceGnmSetPsShader
//          (cmd, 0x28, PsShader+8 or 0) (0xee8820), and its prefetch;
//       2. the embedded constants (code + size, [shader+4]·16 bytes, V# by 0xee5fa0): VS through the CB
//          setter at slot 15, PS inline through IRO +0xa0;
//       3. per dirty stage (VS first): its table (IRO +0 dwords) copied into the resource buffer (cursor
//          [cue+8]), then the user-data pointers (0xee9040, two dwords at the stage's user-data base + sgpr):
//          +7 the table, +8/+9/+0xa/+0xb the table + 4·(+0x16/+0x1a/+0x1c/+0x1e), +0xc [cue+0x58], one dword
//          each for +0xd/+0xe (VS [cue+0xc0c0]/[cue+0xc0e0], PS [cue+0xc0bc]/[cue+0xc0dc]); VS only, after
//          those: +4 the fetch shader, +5/+6 the table + 4·(+0x18/+0x20), +0xf one dword ([cue+0xc558]·
//          [cue+0xc55a], u16 each); 0xff = none;
//       4. with a dirty VS or PS and a PS with input semantics ([PsShader+0x38]): the PS input table
//          (0xf045f0: each PS input semantic looked up among the VS exports) to SPI_PS_INPUT_CNTL_0.. (0xee84b0);
//       5. the dirty flags cleared.
//   - Reset 0xeedfe0 (frame begin): flags and pointers cleared, the PS shader marked dirty; the CPU tables kept.
// Not modelled: the dispatch-draw mirror ([cue+0xc58c], off in this game: inferred), GS/ES/HS/LS stages.
#pragma once

#include <bitset>
#include <cstdint>
#include <cstring>

namespace BbNdraw {

// The CB V# 0xee5fa0 builds: address & ~0 (the caller aligns), stride 16, (size + 15) / 16 records.
inline void CbSharp(std::uint32_t (&v)[4], std::uint64_t address, std::uint32_t size) {
    v[0] = std::uint32_t(address);
    v[1] = (std::uint32_t(address >> 32) & 0xfff) | 0x100000;
    v[2] = (size + 15) >> 4;
    v[3] = 0x20077fac;
}

// The VB V# 0xee5e80 builds for an InputLayout element (the executor's geometry helper 0xdc0dd0: address = VB +0x20
// + the stream's offset + the element's offset (+ stride · the instance step for a per-instance element), records
// = (VB size - stream offset) / stride, the element's format word, the stream's stride byte).
inline void VertexSharp(std::uint32_t (&v)[4], std::uint64_t address, std::uint32_t format, std::uint32_t stride,
                        std::uint32_t records) {
    v[0] = std::uint32_t(address);
    v[1] = (std::uint32_t(address >> 32) & 0xfff) | ((stride << 16) & 0x3fff0000);
    v[2] = records;
    const std::uint32_t lo = format & 0xff;
    const bool small = lo != 0 && lo < 0xf, plain = !(format & 0x800);
    v[3] = ((format >> 12) & 0xfff) | ((format << 4) & 0x7000) | (small && plain ? (lo & 0xf) << 15 : 0) | 0x20000000;
}

// The PS input table 0xf045f0: per PS input semantic (u16), the VS export (2 bytes: semantic, parameter) with
// the same semantic byte gives the parameter (0x20 when none), plus the input's flag bits.
inline void PsInputTable(std::uint32_t* out, const std::uint8_t* exports, std::uint32_t num_exports,
                         const std::uint8_t* inputs, std::uint32_t num_inputs) {
    for (std::uint32_t i = 0; i < num_inputs; ++i) {
        std::uint16_t in;
        std::memcpy(&in, inputs + 2 * i, 2);
        std::uint32_t param = 0x20;
        for (std::uint32_t j = 0; j < num_exports; ++j) {
            if (exports[2 * j] == (in & 0xff)) {
                param = exports[2 * j + 1];
                break;
            }
        }
        std::uint32_t v = (((in >> 7) & 0x1e0) | param) & 0x3f;
        v |= ((in >> 8) & 3) << 8;
        v |= (((in >> 10) | (in >> 12)) & 1) << 10;
        out[i] = v;
    }
}

// What the CUE emits, in order (Out):
//   void VsShader(u64 regs, u32 modifier);  sceGnmSetVsShader(cmd, 0x1d, regs, modifier)
//   void PsShader(u64 regs);                 sceGnmSetPsShader(cmd, 0x28, regs), regs 0: no PS
//   void Prefetch(u64 address, u32 size);    0xee80e0
//   void UserData(u32 stage, u32 sgpr, const u32* values, u32 count, bool region);
//       region false: 0xee9040 (a pointer, 2 dwords); true: 0xee90e0 (a NOP marker, then the dwords)
//   u64 Table(u32 stage, const u32* dwords, u32 count); the copy into the resource buffer; returns its address
//   void PsInputs(const u32* values, u32 count);  SPI_PS_INPUT_CNTL_0..
// Stages: 1 PS, 2 VS (Gnm's ShaderStage numbering).
class Lcue {
public:
    static constexpr std::uint32_t kPs = 1, kVs = 2;
    static constexpr std::uint32_t kTableDwords = 0x600;

    // CUE fields set outside the executor (read from the GfxContext's CUE when replaying).
    struct Globals {
        std::uint64_t global_table = 0;                    // [cue+0x58]
        std::uint32_t vs_d = 0, vs_e = 0, ps_d = 0, ps_e = 0; // [cue+0xc0c0], [+0xc0e0], [+0xc0bc], [+0xc0dc]
        std::uint16_t f0 = 0, f1 = 0;                      // [cue+0xc558], [+0xc55a]
        bool prefetch = false;                             // [cue+0x50]
    };

    void Reset() {
        vs_ = ps_ = 0;
        iro_[kPs] = iro_[kVs] = 0;
        vs_dirty_ = res_dirty_[kPs] = res_dirty_[kVs] = false;
        ps_dirty_ = true;
    }

    void SetVsShader(std::uint64_t vs, std::uint32_t modifier, std::uint64_t fetch, std::uint64_t iro) {
        res_dirty_[kVs] = true;
        vs_dirty_ |= vs_ != vs;
        iro_[kVs] = iro;
        vs_ = vs;
        fetch_ = fetch;
        modifier_ = modifier;
    }
    void SetPsShader(std::uint64_t ps, std::uint64_t iro) {
        res_dirty_[kPs] = ps != 0;
        ps_dirty_ |= ps_ != ps;
        iro_[kPs] = iro;
        ps_ = ps;
    }

    // `dwords` per descriptor: 8 for T#, 4 for S#, CB V# and VB V#.
    template <typename Out>
    void SetTextures(Out& out, std::uint32_t stage, std::uint32_t slot, std::uint32_t count, const std::uint32_t* d) {
        Set(out, stage, 0x22, slot, count, d, 8);
    }
    template <typename Out>
    void SetSamplers(Out& out, std::uint32_t stage, std::uint32_t slot, std::uint32_t count, const std::uint32_t* d) {
        Set(out, stage, 0x62, slot, count, d, 4);
    }
    template <typename Out>
    void SetConstantBuffers(Out& out, std::uint32_t stage, std::uint32_t slot, std::uint32_t count,
                            const std::uint32_t* d) {
        Set(out, stage, 0x82, slot, count, d, 4);
    }
    template <typename Out>
    void SetVertexBuffers(Out& out, std::uint32_t stage, std::uint32_t slot, std::uint32_t count,
                          const std::uint32_t* d) {
        Set(out, stage, 0xaa, slot, count, d, 4);
    }

    /// The CPU table dwords a setter or the embedded constants wrote since construction (or ClearWritten).
    const std::bitset<kTableDwords>& Written(std::uint32_t stage) const {
        return written_[stage];
    }
    void ClearWritten() {
        for (auto& w : written_) {
            w.reset();
        }
    }

    template <typename Out>
    void PreDraw(Out& out, const Globals& g) {
        const std::uint64_t vs = vs_, ps = ps_;
        if (vs_dirty_) {
            out.VsShader(vs + 8, modifier_);
            if (g.prefetch) {
                out.Prefetch(std::uint64_t(R32(vs + 8)) << 8, R32(vs) & 0x7fffff);
            }
        }
        if (ps_dirty_) {
            out.PsShader(ps ? ps + 8 : 0);
            if (g.prefetch && ps) {
                out.Prefetch(std::uint64_t(R32(ps + 8)) << 8, R32(ps) & 0x7fffff);
            }
        }
        if ((vs_dirty_ || res_dirty_[kVs]) && vs && R16(vs + 4)) {
            std::uint32_t v[4];
            CbSharp(v, EmbeddedConstants(vs), std::uint32_t(R16(vs + 4)) << 4);
            SetConstantBuffers(out, kVs, 15, 1, v);
        }
        if ((ps_dirty_ || res_dirty_[kPs]) && ps && R16(ps + 4)) {
            std::uint32_t v[4];
            CbSharp(v, EmbeddedConstants(ps), std::uint32_t(R16(ps + 4)) << 4);
            const std::uint32_t entry = R16(iro_[kPs] + 0xa0);
            if (entry != 0xffff) {
                if (entry & 0x8000) {
                    out.UserData(kPs, entry & 0x3fff, v, 4, true);
                } else {
                    Store(kPs, entry & 0x3fff, v, 4);
                }
            }
            res_dirty_[kPs] = true;
        }
        if (res_dirty_[kVs]) {
            const std::uint64_t t = Pointers(out, kVs, g.global_table, g.vs_d, g.vs_e);
            const std::uint64_t iro = iro_[kVs];
            Pointer(out, kVs, R8(iro + 4), fetch_);
            Pointer(out, kVs, R8(iro + 5), t + 4ull * R16(iro + 0x18));
            Pointer(out, kVs, R8(iro + 6), t + 4ull * R16(iro + 0x20));
            if (R8(iro + 0xf) != 0xff) {
                const std::uint32_t v = std::uint32_t(g.f0) * g.f1;
                out.UserData(kVs, R8(iro + 0xf), &v, 1, true);
            }
        }
        if (res_dirty_[kPs]) {
            Pointers(out, kPs, g.global_table, g.ps_d, g.ps_e);
        }
        if ((vs_dirty_ || ps_dirty_) && ps && R8(ps + 0x38)) {
            std::uint32_t values[256];
            const std::uint32_t n = R8(ps + 0x38);
            const std::uint64_t exports = vs + 4ull * (R8(vs + 3) + R8(vs + 0x24)) + 0x28;
            const std::uint64_t inputs = ps + 4ull * R8(ps + 3) + 0x3c;
            PsInputTable(values, reinterpret_cast<const std::uint8_t*>(exports), R8(vs + 0x25),
                         reinterpret_cast<const std::uint8_t*>(inputs), n);
            out.PsInputs(values, n);
        }
        res_dirty_[kPs] = false;
        vs_dirty_ = ps_dirty_ = false;
        res_dirty_[kVs] = false;
    }

private:
    template <typename T>
    static T Rd(std::uint64_t address) {
        T v;
        std::memcpy(&v, reinterpret_cast<const void*>(address), sizeof v);
        return v;
    }
    static std::uint32_t R32(std::uint64_t a) {
        return Rd<std::uint32_t>(a);
    }
    static std::uint32_t R16(std::uint64_t a) {
        return Rd<std::uint16_t>(a);
    }
    static std::uint32_t R8(std::uint64_t a) {
        return Rd<std::uint8_t>(a);
    }
    // The embedded constants follow the code: [shader+8] << 8 | [shader+0xc] << 40, plus the code size.
    static std::uint64_t EmbeddedConstants(std::uint64_t shader) {
        return (R32(shader) & 0x7fffff) + ((std::uint64_t(R32(shader + 8)) << 8) | (std::uint64_t(R32(shader + 0xc)) << 40));
    }

    template <typename Out>
    void Set(Out& out, std::uint32_t stage, std::uint32_t base, std::uint32_t slot, std::uint32_t count,
             const std::uint32_t* d, std::uint32_t dwords) {
        for (std::uint32_t k = 0; k < count; ++k, d += dwords) {
            const std::uint32_t entry = R16(iro_[stage] + base + 2 * (slot + k));
            if (entry == 0xffff) {
                continue;
            }
            if (entry & 0x8000) {
                out.UserData(stage, entry & 0x3fff, d, dwords, true);
            } else {
                Store(stage, entry & 0x3fff, d, dwords);
            }
        }
        res_dirty_[stage] = true;
    }

    void Store(std::uint32_t stage, std::uint32_t at, const std::uint32_t* d, std::uint32_t dwords) {
        for (std::uint32_t i = 0; i < dwords && at + i < kTableDwords; ++i) {
            table_[stage][at + i] = d[i];
            written_[stage].set(at + i);
        }
    }

    template <typename Out>
    static void Pointer(Out& out, std::uint32_t stage, std::uint32_t sgpr, std::uint64_t pointer) {
        if (sgpr != 0xff) {
            const std::uint32_t v[2] = {std::uint32_t(pointer), std::uint32_t(pointer >> 32)};
            out.UserData(stage, sgpr, v, 2, false);
        }
    }

    // The table copy and the pointers both stages have (+7..+0xe); returns the table's address.
    template <typename Out>
    std::uint64_t Pointers(Out& out, std::uint32_t stage, std::uint64_t global_table, std::uint32_t d,
                           std::uint32_t e) {
        const std::uint64_t iro = iro_[stage];
        const std::uint64_t t = out.Table(stage, table_[stage], R16(iro));
        Pointer(out, stage, R8(iro + 7), t);
        Pointer(out, stage, R8(iro + 8), t + 4ull * R16(iro + 0x16));
        Pointer(out, stage, R8(iro + 9), t + 4ull * R16(iro + 0x1a));
        Pointer(out, stage, R8(iro + 0xa), t + 4ull * R16(iro + 0x1c));
        Pointer(out, stage, R8(iro + 0xb), t + 4ull * R16(iro + 0x1e));
        Pointer(out, stage, R8(iro + 0xc), global_table);
        if (R8(iro + 0xd) != 0xff) {
            out.UserData(stage, R8(iro + 0xd), &d, 1, true);
        }
        if (R8(iro + 0xe) != 0xff) {
            out.UserData(stage, R8(iro + 0xe), &e, 1, true);
        }
        return t;
    }

    std::uint32_t table_[3][kTableDwords] = {}; // the CPU tables (GfxContext +0x2c8 +0x70 + stage·0x1800)
    std::bitset<kTableDwords> written_[3];
    std::uint64_t iro_[3] = {};
    std::uint64_t vs_ = 0, ps_ = 0, fetch_ = 0;
    std::uint32_t modifier_ = 0;
    bool vs_dirty_ = false, ps_dirty_ = false, res_dirty_[3] = {};
};

} // namespace BbNdraw
