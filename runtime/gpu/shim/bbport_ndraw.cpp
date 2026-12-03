// B4S nDraw native front end, renderer side: the shadow compare (bbport_ndraw.h,
// docs/research/ndraw-native-design.md §7.1).
//
// The expected state follows the game's executor 0xdbf170 and its helpers exactly (verified in the disassembly;
// docs/research/ndraw-native-feasibility.md §11.2-11.3): a cleared state record per chunk, the binding, RT-set,
// state-set and geometry helpers in that order, their pointer and id compares deciding which registers are
// written, the Gnm methods' register numbers and value masks:
//   CB_COLORn_* 0x318 + 15n.. (11 dwords of the RenderTarget, or only CB_COLORn_INFO = 0 when its base is 0),
//   DB 0x10..0x17 (DepthRenderTarget dwords 0-7), 0x0f (+0x2c), 0x02 (+0x20), 0x05 (+0x24), 0x2af (+0x28) when
//   the Z or stencil read base is set, else DB_Z_INFO = DB_STENCIL_INFO = 0;
//   CB_BLEND0_CONTROL 0x1e0 (& 0xffff1fff), CB_TARGET_MASK 0x8e, DB_ALPHA_TO_MASK 0x2dc, CB_BLEND_RED..ALPHA
//   0x105-0x108 (byte / 255 as the x86 code computes it);
//   DB_DEPTH_CONTROL 0x200 (& 0xc07007ff), DB_STENCILREFMASK(_BF) 0x10c/0x10d (ref | masks << 8 | ref << 24),
//   DB_STENCIL_CONTROL 0x10b (& 0xffffff);
//   PA_SU_SC_MODE_CNTL 0x205 (& 0x393fff), PA_SC_MODE_CNTL_0 0x292, POLY_OFFSET clamp 0x2df, front 0x2e0/0x2e1,
//   back 0x2e2/0x2e3 (the raster variant's words);
//   VGT_INDX_OFFSET 0x102, VGT_PRIMITIVE_TYPE (uconfig 0x242); the shader registers the HLE sceGnmSetVsShader /
//   sceGnmSetPsShader write from the VsShader/PsShader register blocks at +8 (SPI_SHADER_PGM_*_VS/PS, RSRC,
//   PA_CL_VS_OUT_CNTL, SPI_VS_OUT_CONFIG, SPI_SHADER_POS_FORMAT, SPI_SHADER_Z/COL_FORMAT, SPI_PS_INPUT_ENA/ADDR,
//   SPI_PS_IN_CONTROL, SPI_BARYC_CNTL, DB_SHADER_CONTROL, CB_SHADER_MASK) when preDraw sets a dirty shader;
//   type 4: DB_RENDER_CONTROL bits 0-1, DB_DEPTH_CLEAR 0x0b, DB_STENCIL_CLEAR 0x0a;
//   the RT set's viewports (0xb4.., 0x10f.., 0x206, 0x8d, the guard band 0x2fa-0x2fd) and scissors (0x94..)
//   as bbport_ndraw_viewport.h computes them (checked against the game's code by tools/ndraw/test);
//   the Gnmx LCUE's user data (SPI_SHADER_USER_DATA_PS/VS_0..15, sh 0x0c/0x4c) and resource tables and the PS
//   input table (SPI_PS_INPUT_CNTL_0.., 0x191) as bbport_ndraw_lcue.h computes them (checked the same way): a
//   user-data dword is compared as a value, a pointer into one of the CUE's tables by the table's content (the
//   dwords this chunk's setters wrote; the address in the game's resource buffer is not known here).
// A register the chunk has not written yet keeps whatever earlier work left in it: not compared.
#include "bbport_ndraw.h"
#include "bbport_ndraw_lcue.h"
#include "bbport_ndraw_viewport.h"
#include "bbport_toggles.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/types.h"
#include "video_core/amdgpu/regs.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"

namespace BbNdraw {
namespace {

template <typename T>
T Rd(u64 address) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(address), sizeof v);
    return v;
}

constexpr u32 Ctx = AmdGpu::Regs::ContextRegWordOffset;
constexpr u32 Sh = AmdGpu::Regs::ShRegWordOffset;
constexpr u32 Uc = AmdGpu::Regs::UconfigRegWordOffset;

enum Field : u8 {
    FKind, FCount, FStart, FBaseVertex, FInstances, FIndexBase, FIndexType, FPrim, FVs, FPs, FColor, FDepthTarget,
    FBlend, FTargetMask, FAlphaToMask, FBlendColor, FDepthControl, FStencilControl, FStencilRef, FRaster, FScMode,
    FPolyOffset, FViewport, FScissor, FPsInputs, FUserData, FTable, FClear, FTex, FSmp, FBuf, NumFields
};
const char* const kFieldName[NumFields] = {
    "kind", "count", "start", "base_vertex", "instances", "index_base", "index_type", "prim", "vs", "ps", "color",
    "depth_target", "blend", "target_mask", "alpha_to_mask", "blend_color", "depth_control", "stencil_control",
    "stencil_ref", "raster", "sc_mode", "poly_offset", "viewport", "scissor", "ps_inputs", "user_data", "table",
    "clear", "tex", "smp", "buf"};

enum Class : u8 { Post = 0, Clear = 1, Other = 2, NumClasses = 3 };
const char* const kClassName[NumClasses] = {"post", "clear", "other"};

struct RegCheck {
    u32 index; // into Regs::reg_array
    u32 value;
    u32 mask;
    u8 field;
};
struct Sharp {
    u8 kind; // 0 T#, 1 S#, 2 CB V#
    u32 w[8];
};
struct Expected {
    u8 cls, type;
    bool indexed, instances_known;
    u32 count, start, instances;
    u64 index_base;
    u32 checks_begin, checks_end;
    u32 sharps_begin, sharps_end;
    u32 vb_begin, vb_end; // vertex buffer ranges (a buffer the VS reads there is explained)
    s32 user_data;        // index into g_user_data, -1 when the CUE was not modelled (ES/GS)
    s32 slot;             // B4S_NDRAW_NATIVE=m2, a native draw: index into g_slot_draws (-1: none)
};

// The user data the CUE writes, per stage (0 PS, 1 VS) and user SGPR, as a draw expects it.
struct UserDataSlot {
    u8 kind;    // 0 not written in this chunk, 1 a dword (value), 2/3 the low/high half of a table pointer
    u32 value;  // the dword, or the pointer's table (index into g_tables)
    u32 offset; // a pointer's dword offset into its table
};
struct UserData {
    UserDataSlot slot[2][16];
};
// A table the CUE copied (bbport_ndraw_lcue.h Out::Table): in g_arena, which dwords this chunk's setters wrote.
struct TableCopy {
    u32 begin, count;
};

// The registers the executor writes and the field each counts under.
struct Tracked {
    u32 index;
    u8 field;
};
std::vector<Tracked> MakeTracked() {
    std::vector<Tracked> t;
    for (u32 slot = 0; slot < 4; ++slot) {
        for (u32 k = 0; k < 11; ++k) {
            t.push_back({Ctx + 0x318 + 15 * slot + k, FColor});
        }
    }
    for (u32 r : {0x02u, 0x05u, 0x0fu, 0x10u, 0x11u, 0x12u, 0x13u, 0x14u, 0x15u, 0x16u, 0x17u, 0x2afu}) {
        t.push_back({Ctx + r, FDepthTarget});
    }
    t.push_back({Ctx + 0x1e0, FBlend});
    t.push_back({Ctx + 0x8e, FTargetMask});
    t.push_back({Ctx + 0x2dc, FAlphaToMask});
    for (u32 r = 0x105; r <= 0x108; ++r) {
        t.push_back({Ctx + r, FBlendColor});
    }
    t.push_back({Ctx + 0x200, FDepthControl});
    t.push_back({Ctx + 0x10b, FStencilControl});
    t.push_back({Ctx + 0x10c, FStencilRef});
    t.push_back({Ctx + 0x10d, FStencilRef});
    t.push_back({Ctx + 0x205, FRaster});
    t.push_back({Ctx + 0x292, FScMode});
    for (u32 r = 0x2df; r <= 0x2e3; ++r) {
        t.push_back({Ctx + r, FPolyOffset});
    }
    for (u32 i = 0; i < 4; ++i) {
        t.push_back({Ctx + 0xb4 + 2 * i, FViewport});
        t.push_back({Ctx + 0xb5 + 2 * i, FViewport});
        for (u32 k = 0; k < 6; ++k) {
            t.push_back({Ctx + 0x10f + 6 * i + k, FViewport});
        }
        t.push_back({Ctx + 0x94 + 2 * i, FScissor});
        t.push_back({Ctx + 0x95 + 2 * i, FScissor});
    }
    for (u32 r : {0x206u, 0x8du, 0x2fau, 0x2fbu, 0x2fcu, 0x2fdu}) {
        t.push_back({Ctx + r, FViewport});
    }
    for (u32 r = 0x191; r < 0x191 + 32; ++r) {
        t.push_back({Ctx + r, FPsInputs});
    }
    t.push_back({Ctx + 0x102, FBaseVertex});
    t.push_back({Uc + 0x242, FPrim});
    // what the HLE sceGnmSetVsShader / sceGnmSetPsShader write (core/libraries/gnmdriver/gnmdriver.cpp)
    for (u32 r = 0x48; r <= 0x4b; ++r) {
        t.push_back({Sh + r, FVs});
    }
    for (u32 r : {0x207u, 0x1b1u, 0x1c3u}) {
        t.push_back({Ctx + r, FVs});
    }
    for (u32 r = 0x08; r <= 0x0b; ++r) {
        t.push_back({Sh + r, FPs});
    }
    for (u32 r : {0x1c4u, 0x1c5u, 0x1b3u, 0x1b4u, 0x1b6u, 0x1b8u, 0x203u, 0x8fu}) {
        t.push_back({Ctx + r, FPs});
    }
    return t;
}
const std::vector<Tracked> kTracked = MakeTracked();
const std::unordered_map<u32, int> kSlots = [] {
    std::unordered_map<u32, int> slots;
    for (std::size_t i = 0; i < kTracked.size(); ++i) {
        slots.emplace(kTracked[i].index, int(i));
    }
    return slots;
}();
static_assert(sizeof(AmdGpu::Image) == 32 && sizeof(AmdGpu::Sampler) == 16 && sizeof(AmdGpu::Buffer) == 16,
              "T#, S#, V# sizes");

u64 NativeTable(const u32* dwords, u32 n); // B4S_NDRAW_NATIVE=1 (below)
extern std::atomic<u64> walks_invalid;

// The executor's state record for one chunk, and the expected state it implies.
struct Walk {
    std::vector<Expected>& draws;
    std::vector<RegCheck>& checks;
    std::vector<Sharp>& sharps;
    std::vector<std::pair<u64, u64>>& vbs;
    std::vector<UserData>& user_data;
    std::vector<u32>& arena;
    std::vector<u8>& arena_written;
    std::vector<TableCopy>& tables;
    u64 cue; // the GfxContext's CUE (+0x2c8), for the fields the executor does not set; 0 unknown
    // B4S_NDRAW_NATIVE=1, a native run: the PM4 the executor would have written (null: compare only), the real
    // addresses of the tables (by index), and what was emitted so far.
    std::vector<u32>* stream = nullptr;
    std::vector<u64>* table_addresses = nullptr;
    std::vector<u32> value = std::vector<u32>(kTracked.size());
    std::vector<bool> known = std::vector<bool>(kTracked.size());
    u64 rtset = 0, stateset = 0, binding = 0, rtv[4] = {}, dsv = 0, blend = 0, dss = 0, rs = 0, ib = 0;
    u32 index_size = 0;
    bool ib_known = false, instances_one = false;
    RectState rects; // the state record's viewport and scissor rects
    std::vector<Sharp> draw_sharps;
    Lcue lcue;           // the CUE as this chunk's setters leave it (a fresh one: only what the chunk wrote)
    Lcue::Globals lcue_globals;
    UserData ud{};       // the user data the chunk's CUE calls wrote so far
    bool lcue_ok = true; // false once a GS pipeline was bound (not modelled)
    u64 layout = 0;      // the pass's InputLayout (the executor's record +0x58)
    // B4S_NDRAW_NATIVE=m2, a native run: per post-class draw its pass and slot layouts (null: not asked for), and
    // the bound pass's objects (VS + PS; 0 when the binding is not one the slot layout covers).
    std::vector<SlotDraw>* slot_draws = nullptr;
    u64 slot_pass = 0, slot_vso = 0, slot_pso = 0;

    // bbport_ndraw_lcue.h's Out: user data into ud, tables into the arena (pointers to them carry bit 63, the
    // table's index in bits 32..62 and 4 · the dword offset below).
    struct LcueOut {
        Walk& w;
        // The HLE's register writes (gnmdriver.cpp sceGnmSetVsShader / sceGnmSetPsShader), regs = the Gnmx
        // struct's register block (+8).
        void VsShader(u64 regs, u32 modifier) {
            const auto r = [&](u32 i) { return Rd<u32>(regs + 4 * i); };
            w.Set(Sh + 0x48, r(0));
            w.Set(Sh + 0x49, 0);
            w.Set(Sh + 0x4a, modifier == 0 ? r(2) : (r(2) & 0xfcfffc3f) | modifier);
            w.Set(Sh + 0x4b, r(3));
            w.Set(Ctx + 0x207, r(6));
            w.Set(Ctx + 0x1b1, r(4));
            w.Set(Ctx + 0x1c3, r(5));
        }
        void PsShader(u64 regs) {
            const auto r = [&](u32 i) { return Rd<u32>(regs + 4 * i); };
            w.Set(Sh + 0x08, regs ? r(0) : 0);
            w.Set(Sh + 0x09, 0);
            w.Set(Ctx + 0x203, regs ? r(10) : 0);
            if (!regs) {
                return;
            }
            w.Set(Sh + 0x0a, r(2));
            w.Set(Sh + 0x0b, r(3));
            w.Set(Ctx + 0x1c4, r(4));
            w.Set(Ctx + 0x1c5, r(5));
            w.Set(Ctx + 0x1b3, r(6));
            w.Set(Ctx + 0x1b4, r(7));
            w.Set(Ctx + 0x1b6, r(8));
            w.Set(Ctx + 0x1b8, r(9));
            w.Set(Ctx + 0x8f, r(11));
        }
        void Prefetch(u64, u32) {}
        void UserData(u32 stage, u32 sgpr, const u32* v, u32 n, bool region) {
            if (stage != Lcue::kPs && stage != Lcue::kVs) {
                return;
            }
            UserDataSlot* slots = w.ud.slot[stage == Lcue::kVs];
            const u64 pointer = n == 2 ? (v[0] | u64(v[1]) << 32) : 0;
            if (!region && (pointer >> 63)) {
                const u32 table = u32(pointer >> 32) & 0x7fffffff, offset = u32(pointer) / 4;
                if (sgpr < 16) {
                    slots[sgpr] = {2, table, offset};
                }
                if (sgpr + 1 < 16) {
                    slots[sgpr + 1] = {3, table, offset};
                }
                return;
            }
            for (u32 i = 0; i < n && sgpr + i < 16; ++i) {
                slots[sgpr + i] = {1, v[i], 0};
            }
        }
        u64 Table(u32 stage, const u32* dwords, u32 n) {
            if (w.table_addresses) { // a native run: the table the user data points at, in host memory
                w.table_addresses->push_back(NativeTable(dwords, n));
            }
            const u32 index = u32(w.tables.size());
            w.tables.push_back({u32(w.arena.size()), n});
            const auto& written = w.lcue.Written(stage);
            for (u32 i = 0; i < n; ++i) {
                w.arena.push_back(dwords[i]);
                w.arena_written.push_back(i < Lcue::kTableDwords && written[i]);
            }
            return (u64(1) << 63) | (u64(index) << 32);
        }
        void PsInputs(const u32* v, u32 n) {
            for (u32 i = 0; i < n && i < 32; ++i) {
                w.Set(Ctx + 0x191 + i, v[i]);
            }
        }
    };

    void Set(u32 index, u32 v) {
        if (const auto it = kSlots.find(index); it != kSlots.end()) {
            value[it->second] = v;
            known[it->second] = true;
        }
    }

    // An object chain the model cannot follow (a null pass, shader object or state object): what the executor
    // wrote is no longer known, so nothing more is compared in this chunk (registers set again later are).
    bool invalid = false;
    void Invalid() {
        invalid = true;
        lcue_ok = false;
        std::fill(known.begin(), known.end(), false);
        walks_invalid.fetch_add(1, std::memory_order_relaxed);
    }

    // A native run's PM4: every register the executor has written by now whose value changed since it was last
    // emitted (SET_CONTEXT_REG / SET_SH_REG / SET_UCONFIG_REG, one each), the user data (table pointers as host
    // addresses), NUM_INSTANCES = 1 once, then DRAW_INDEX_AUTO (draw initiator 2, as 0xee8240 writes it).
    std::vector<u32> emitted_value = std::vector<u32>(kTracked.size());
    std::vector<bool> emitted = std::vector<bool>(kTracked.size());
    u32 ud_value[2][16] = {};
    bool ud_emitted[2][16] = {}, instances_emitted = false;
    void Packet(u32 index, u32 v) {
        const u32 opcode = index >= Uc ? 0x79 : index >= Ctx ? 0x69 : 0x76;
        const u32 offset = index >= Uc ? index - Uc : index >= Ctx ? index - Ctx : index - Sh;
        stream->insert(stream->end(), {0xC0016000u | (opcode << 8), offset, v});
    }
    void Emit(u32 count) {
        for (std::size_t i = 0; i < kTracked.size(); ++i) {
            if (known[i] && (!emitted[i] || emitted_value[i] != value[i])) {
                Packet(kTracked[i].index, value[i]);
                emitted[i] = true;
                emitted_value[i] = value[i];
            }
        }
        for (u32 st = 0; st < 2; ++st) {
            for (u32 i = 0; i < 16; ++i) {
                const UserDataSlot& slot = ud.slot[st][i];
                if (!slot.kind) {
                    continue;
                }
                u32 v = slot.value;
                if (slot.kind >= 2) {
                    const u64 address = (*table_addresses)[slot.value] + 4ull * slot.offset;
                    v = slot.kind == 2 ? u32(address) : u32(address >> 32);
                }
                if (!ud_emitted[st][i] || ud_value[st][i] != v) {
                    Packet(Sh + (st ? 0x4c : 0x0c) + i, v);
                    ud_emitted[st][i] = true;
                    ud_value[st][i] = v;
                }
            }
        }
        if (!instances_emitted) {
            stream->insert(stream->end(), {0xC0002F00u, 1u}); // NUM_INSTANCES
            instances_emitted = true;
        }
        stream->insert(stream->end(), {0xC0012D00u, count, 2u}); // DRAW_INDEX_AUTO
    }

    void Binding(u64 B) {
        draw_sharps.clear();
        slot_pass = 0;
        if (!B) {
            return;
        }
        const u64 P = Rd<u64>(B + 8);
        const u64 vso = P ? Rd<u64>(P + 0x28) : 0, pso = P ? Rd<u64>(P + 0x30) : 0;
        if (!vso || !pso) { // an object the executor would not draw (or one still being built): not modelled
            Invalid();
            return;
        }
        const u64 es = Rd<u64>(vso + 0x20);
        LcueOut out{*this};
        layout = Rd<u64>(P + 0x58);
        if (!es) { // a GS pipeline binds the ES there: not compared (none in battle)
            const u64 vs = Rd<u64>(vso + 0x18);
            if (!vs) {
                Invalid();
                return;
            }
            lcue.SetVsShader(vs, Rd<u32>(vso + 0x30), Rd<u64>(vso + 0x28), vso + 0x34); // 0xeef550
            if (slot_draws) {
                slot_pass = P, slot_vso = vso, slot_pso = pso;
            }
        } else {
            lcue_ok = false;
        }
        const u64 ps = Rd<u64>(pso + 0x18);
        lcue.SetPsShader(ps, pso + 0x20); // 0xeef5a0 (the shader registers: preDraw, LcueOut::VsShader/PsShader)
        const u64 list = Rd<u64>(P + 8);
        const u32 g0 = Rd<u32>(P + 0x10), g1 = Rd<u32>(P + 0x14), g2 = Rd<u32>(P + 0x18);
        const u32 bases[3] = {0, g0 & 0xff, (g0 & 0xff) + (g1 & 0xff)};
        const u32 groups[3] = {g0, g1, g2};
        for (int s = 0; s < 3; ++s) {
            const u32 ns = (groups[s] >> 8) & 0xff, nt = (groups[s] >> 16) & 0xff, nc = groups[s] >> 24;
            const u32 stage = s == 0 ? (es ? 4 : Lcue::kVs) : s == 1 ? Lcue::kPs : 3; // VS (or ES), PS, GS
            const bool modelled = stage == Lcue::kVs || stage == Lcue::kPs;
            u32 k = bases[s];
            const auto resource = [&](u32 w) { return Rd<u64>(B + 0x10 + 8ull * ((w >> 6) & 0x3ff)); };
            for (u32 i = 0; i < ns; ++i) {
                const u32 w = Rd<u32>(list + 4ull * k++);
                const u64 smp = resource(w);
                Sharp sh{1, {}};
                std::memcpy(sh.w, reinterpret_cast<const void*>(smp + 0x50), 16);
                draw_sharps.push_back(sh);
                if (modelled) {
                    lcue.SetSamplers(out, stage, w & 0x3f, 1, sh.w); // 0xeef9f0
                }
            }
            for (u32 i = 0; i < nt; ++i) {
                const u32 w = Rd<u32>(list + 4ull * k++);
                const u64 tex = resource(w);
                Sharp sh{0, {}};
                std::memcpy(sh.w, reinterpret_cast<const void*>(Rd<u64>(tex + 0x40)), 32);
                draw_sharps.push_back(sh);
                if (modelled) {
                    lcue.SetTextures(out, stage, w & 0x3f, 1, sh.w); // 0xeef880
                }
            }
            for (u32 i = 0; i < nc; ++i) {
                const u32 w = Rd<u32>(list + 4ull * k++);
                const u64 address = resource(w) & ~u64(0xf);
                const u32 size = w >> 16;
                u32 v[4];
                CbSharp(v, address, size); // 0xee5fa0: stride 16
                Sharp sh{2, {}};
                std::memcpy(sh.w, v, sizeof v);
                draw_sharps.push_back(sh);
                if (modelled) {
                    lcue.SetConstantBuffers(out, stage, w & 0x3f, 1, v); // 0xeef620
                }
            }
        }
        // VGT_PRIMITIVE_TYPE: written when the header's bits 21..28 differ from the previous binding's
        const u32 header = Rd<u32>(B);
        if (!binding || ((Rd<u32>(binding) ^ header) & 0x1fe00000)) {
            static constexpr u32 kPrim[5] = {1, 2, 3, 4, 6};
            const u32 index = (header >> 21) & 0xff;
            Set(Uc + 0x242, (index <= 4 ? kPrim[index] : 1) & 0x3f);
        }
        binding = B;
    }

    void RtSet(u64 R) {
        if (R == rtset || !R) {
            return;
        }
        for (u32 i = 0; i < 4; ++i) {
            const u64 v = Rd<u64>(R + 8 * i);
            if (!v || v == rtv[i]) {
                continue;
            }
            rtv[i] = v;
            const u64 rt = Rd<u64>(v + 0x20);
            if (rt && Rd<u32>(rt) != 0) {
                for (u32 k = 0; k < 11; ++k) {
                    Set(Ctx + 0x318 + 15 * i + k, Rd<u32>(rt + 4 * k));
                }
            } else {
                Set(Ctx + 0x31c + 15 * i, 0); // CB_COLORn_INFO: the slot is off
            }
        }
        const u64 d = Rd<u64>(R + 0x20);
        if (d != dsv) {
            dsv = d;
            const u64 drt = d ? Rd<u64>(d + 0x20) : 0;
            if (drt && (Rd<u32>(drt + 8) || Rd<u32>(drt + 0xc))) {
                for (u32 k = 0; k < 8; ++k) {
                    Set(Ctx + 0x10 + k, Rd<u32>(drt + 4 * k));
                }
                Set(Ctx + 0x0f, Rd<u32>(drt + 0x2c));
                Set(Ctx + 0x02, Rd<u32>(drt + 0x20));
                Set(Ctx + 0x05, Rd<u32>(drt + 0x24));
                Set(Ctx + 0x2af, Rd<u32>(drt + 0x28));
            } else {
                Set(Ctx + 0x10, 0);
                Set(Ctx + 0x11, 0);
            }
        }
        RtSetRects r;
        std::memcpy(&r, reinterpret_cast<const void*>(R + RtSetRectsOffset), sizeof r);
        rects.Apply(r, [this](u32 reg, u32 v) { Set(Ctx + reg, v); });
        rtset = R;
    }

    void StateSet(u64 S) {
        if (S == stateset || !S) {
            return;
        }
        const u64 prev = stateset;
        const u64 bl = Rd<u64>(S + 8), ds = Rd<u64>(S + 0x10), r = Rd<u64>(S + 0x18);
        if (!bl || !ds || !r) {
            Invalid();
            return;
        }
        const u32 word = Rd<u32>(S + 4);
        if (bl != blend) {
            const bool fresh = !prev || !blend;
            if (fresh || Rd<u32>(blend + 0x10) != Rd<u32>(bl + 0x10)) {
                Set(Ctx + 0x1e0, Rd<u32>(bl + 0x24) & 0xffff1fff);
                Set(Ctx + 0x8e, Rd<u32>(bl + 0x28));
                Set(Ctx + 0x2dc, Rd<u32>(bl + 0x2c));
            }
            if (fresh || Rd<u32>(S) != Rd<u32>(prev)) {
                u32 scale_bits = 0x3b808081; // 1 / 255, as the x86 code multiplies
                float scale;
                std::memcpy(&scale, &scale_bits, 4);
                const u32 color = Rd<u32>(S);
                for (u32 c = 0; c < 4; ++c) {
                    const float f = float((color >> (8 * c)) & 0xff) * scale;
                    u32 bits;
                    std::memcpy(&bits, &f, 4);
                    Set(Ctx + 0x105 + c, bits);
                }
            }
            blend = bl;
        }
        const bool ref_differs = prev && (word & 0xff) != (Rd<u32>(prev + 4) & 0xff);
        if (ds != dss || ref_differs) {
            if (!prev || !dss || ref_differs || Rd<u32>(dss + 0x10) != Rd<u32>(ds + 0x10)) {
                Set(Ctx + 0x200, Rd<u32>(ds + 0x1c) & 0xc07007ff);
                const u32 ref = (word & 0xff) | (u32(Rd<u16>(ds + 0x21)) << 8) | (word << 24);
                Set(Ctx + 0x10c, ref);
                Set(Ctx + 0x10d, ref);
                Set(Ctx + 0x10b, Rd<u32>(ds + 0x24) & 0xffffff);
            }
            dss = ds;
        }
        const bool variant_differs = prev && ((word ^ Rd<u32>(prev + 4)) & 0x100);
        if (r != rs || variant_differs) {
            if (!prev || !rs || variant_differs || Rd<u32>(rs + 0x10) != Rd<u32>(r + 0x10)) {
                const u64 v = r + ((word >> 8) & 1) * 0x20;
                Set(Ctx + 0x205, Rd<u32>(v + 0x24) & 0x393fff);
                Set(Ctx + 0x292, (Rd<u32>(v + 0x2c) & 1) | ((Rd<u32>(v + 0x28) << 1) & 2));
                Set(Ctx + 0x2e0, Rd<u32>(v + 0x30));
                Set(Ctx + 0x2e1, Rd<u32>(v + 0x34));
                Set(Ctx + 0x2e2, Rd<u32>(v + 0x38));
                Set(Ctx + 0x2e3, Rd<u32>(v + 0x3c));
                Set(Ctx + 0x2df, Rd<u32>(v + 0x40));
            }
            rs = r;
        }
        stateset = S;
    }

    void Geometry(u64 G, Expected& e, u32 step) {
        e.vb_begin = u32(vbs.size());
        if (G && layout) { // 0xdc0dd0: a V# per InputLayout element (0xee5e80), then setVertexBuffers(VS, 0, n)
            u32 records[4];
            for (u32 s = 0; s < 4; ++s) {
                const u64 vb = Rd<u64>(G + 8 * s);
                const u32 stride = Rd<u8>(G + 0x20 + s);
                records[s] = vb && stride ? (Rd<u32>(vb + 0x18) - Rd<u32>(G + 0x24 + 4 * s)) / stride : 0;
            }
            const u32 n = std::min<u32>(Rd<u32>(layout), 16);
            const u64 elements = Rd<u64>(layout + 8);
            u32 v[16][4] = {};
            bool ok = true;
            for (u32 i = 0; i < n; ++i) {
                const u64 el = elements + 16ull * i;
                const u32 stream = Rd<u32>(el) & 3;
                const u64 vb = Rd<u64>(G + 8 * stream);
                const u32 stride = Rd<u8>(G + 0x20 + stream);
                if (!vb) {
                    ok = false; // the executor would read through a null VB: not modelled
                    break;
                }
                const u64 address = Rd<u64>(vb + 0x20) + Rd<u32>(G + 0x24 + 4 * stream) + Rd<u32>(el + 4) +
                                    (Rd<u8>(el + 8) ? u64(stride) * step : 0);
                VertexSharp(v[i], address, Rd<u32>(el + 0xc), stride, records[stream]);
            }
            if (!ok) {
                lcue_ok = false;
            } else if (lcue_ok) { // the VS stage (the ES with a GS pipeline: not modelled)
                LcueOut out{*this};
                lcue.SetVertexBuffers(out, Lcue::kVs, 0, n, v[0]);
            }
        }
        if (G) {
            const u64 ibo = Rd<u64>(G + 0x38);
            const u64 address = ibo ? Rd<u64>(ibo + 0x20) : 0;
            if (address != ib) {
                ib = address;
                if (address) {
                    ib_known = true;
                    index_size = Rd<u32>(ibo + 0x18) >> 1;
                }
            }
            for (int s = 0; s < 4; ++s) {
                if (const u64 vb = Rd<u64>(G + 8 * s)) {
                    const u64 base = Rd<u64>(vb + 0x20);
                    vbs.push_back({base, base + Rd<u32>(vb + 0x18)});
                }
            }
        }
        e.vb_end = u32(vbs.size());
    }

    // B4S_NDRAW_NATIVE=m2: the slot layouts of the bound pass from its objects' InputResourceOffsets tables (the
    // previous draw's again when it is the same pass with the same tables: runs repeat their pass).
    s32 SlotFor() {
        constexpr u32 bytes = Shader::SlotLayout::IroBytes;
        const u64 tables[2] = {slot_vso + 0x34, slot_pso + 0x20};
        if (!slot_draws->empty()) {
            const SlotDraw& last = slot_draws->back();
            if (last.pass == slot_pass &&
                !std::memcmp(last.layouts[0].iro.data(), reinterpret_cast<const void*>(tables[0]), bytes) &&
                !std::memcmp(last.layouts[1].iro.data(), reinterpret_cast<const void*>(tables[1]), bytes)) {
                return s32(slot_draws->size() - 1);
            }
        }
        SlotDraw& d = slot_draws->emplace_back();
        d.pass = slot_pass;
        for (u32 stage = 0; stage < 2; ++stage) { // Shader::SlotStage: 0 the VS object, 1 PS
            d.layouts[stage].Set(reinterpret_cast<const u8*>(tables[stage]), bytes, stage);
        }
        return s32(slot_draws->size() - 1);
    }

    // One draw packet: binding, RT set, state set, geometry, VGT_INDX_OFFSET, the packet.
    void Draw(u64 c, u8 type, bool indexed, u32 count, u32 start, u32 base_vertex, u32 instances, u32 clear_flags,
              u64 clear_cmd, u32 step = 0) {
        Expected e{};
        e.type = type;
        Binding(Rd<u64>(c + 0x18));
        RtSet(Rd<u64>(c + 8));
        StateSet(Rd<u64>(c + 0x10));
        const u64 G = Rd<u64>(c + 0x20);
        Geometry(G, e, step);
        Set(Ctx + 0x102, base_vertex);
        e.user_data = -1;
        if (lcue_ok && cue) { // preDraw 0xeee100, called right before the draw packet
            LcueOut out{*this};
            lcue.PreDraw(out, lcue_globals);
            e.user_data = s32(user_data.size());
            user_data.push_back(ud);
        }
        e.indexed = indexed;
        e.count = count;
        e.start = start;
        e.index_base = indexed && ib_known ? ib : 0;
        if (instances) {
            e.instances = instances;
            e.instances_known = true;
        } else {
            e.instances = 1;
            e.instances_known = instances_one;
        }
        e.cls = type == 4 ? Clear : (type == 0 && count <= 6 && (!G || !Rd<u64>(G + 0x38))) ? Post : Other;
        e.slot = slot_draws && slot_pass && e.cls == Post ? SlotFor() : -1;
        e.checks_begin = u32(checks.size());
        for (std::size_t i = 0; i < kTracked.size(); ++i) {
            if (known[i]) {
                checks.push_back({kTracked[i].index, value[i], ~0u, kTracked[i].field});
            }
        }
        if (clear_flags & 0x30) { // type 4: DB_RENDER_CONTROL clear enables and the clear values
            checks.push_back({Ctx + 0x0, ((clear_flags >> 4) & 1) | ((clear_flags >> 4) & 2), 3, FClear});
            if (clear_flags & 0x10) {
                checks.push_back({Ctx + 0x0b, Rd<u32>(clear_cmd + 8), ~0u, FClear});
            }
            if (clear_flags & 0x20) {
                checks.push_back({Ctx + 0x0a, Rd<u8>(clear_cmd + 0xc), 0xff, FClear});
            }
        }
        e.checks_end = u32(checks.size());
        e.sharps_begin = u32(sharps.size());
        sharps.insert(sharps.end(), draw_sharps.begin(), draw_sharps.end());
        e.sharps_end = u32(sharps.size());
        draws.push_back(e);
        if (stream) {
            Emit(count);
        }
        if (instances) {
            instances_one = true; // the executor resets NUM_INSTANCES to 1 after an instanced draw
        }
    }

    // 0xdbf170's loop.
    void Run(u64 entries, u32 count) {
        struct {
            u64 cur, end;
        } st[80];
        int d = 0;
        st[0] = {entries, entries + 16ull * count};
        Set(Ctx + 0x102, 0); // VGT_INDX_OFFSET = 0 at the executor's entry
        if (cue) {
            lcue_globals.global_table = Rd<u64>(cue + 0x58);
            lcue_globals.vs_d = Rd<u32>(cue + 0xc0c0), lcue_globals.vs_e = Rd<u32>(cue + 0xc0e0);
            lcue_globals.ps_d = Rd<u32>(cue + 0xc0bc), lcue_globals.ps_e = Rd<u32>(cue + 0xc0dc);
            lcue_globals.f0 = Rd<u16>(cue + 0xc558), lcue_globals.f1 = Rd<u16>(cue + 0xc55a);
            lcue_globals.prefetch = Rd<u8>(cue + 0x50) != 0;
            if (Rd<u32>(cue + 0xc58c) & 0xff) {
                lcue_ok = false; // the dispatch-draw mirror: not modelled
            }
        }
        for (;;) {
            u64 e = st[d].cur;
            st[d].cur += 16;
            if (e >= st[d].end) {
                for (;;) {
                    if (d <= 0) {
                        return;
                    }
                    --d;
                    e = st[d].cur;
                    if (e < st[d].end) {
                        st[d].cur = e + 16;
                        break;
                    }
                }
            }
            const u64 cmd = Rd<u64>(e + 8);
            const u32 type = (Rd<u32>(cmd) >> 16) & 0xf;
            switch (type) {
            case 0: Draw(cmd, 0, false, Rd<u32>(cmd + 0x28), 0, Rd<u32>(cmd + 0x2c), 0, 0, 0); break;
            case 1:
                Draw(cmd, 1, true, Rd<u32>(cmd + 0x28), Rd<u32>(cmd + 0x2c), Rd<u32>(cmd + 0x30), 0, 0, 0);
                break;
            case 2:
                Draw(cmd, 2, false, Rd<u32>(cmd + 0x28), 0, Rd<u32>(cmd + 0x2c), Rd<u32>(cmd + 0x30), 0, 0,
                     Rd<u32>(cmd + 0x34));
                break;
            case 3:
                Draw(cmd, 3, true, Rd<u32>(cmd + 0x28), Rd<u32>(cmd + 0x2c), Rd<u32>(cmd + 0x30), Rd<u32>(cmd + 0x34),
                     0, 0, Rd<u32>(cmd + 0x38));
                break;
            case 4: {
                const u64 inner = Rd<u64>(cmd + 0x20);
                if (!inner) {
                    Invalid();
                    break;
                }
                Draw(inner, 4, false, Rd<u32>(inner + 0x28), 0, Rd<u32>(inner + 0x2c), 0, Rd<u32>(cmd + 4), cmd);
                break;
            }
            case 5: {
                const u64 ref = Rd<u64>(cmd + 0x30);
                if (st[d].cur < st[d].end) {
                    const u64 next = Rd<u64>(st[d].cur + 8);
                    if ((Rd<u32>(next) & 0xf0000) == 0x50000 && Rd<u64>(next + 0x28) == Rd<u64>(cmd + 0x28) &&
                        Rd<u32>(next + 0x14) == Rd<u32>(cmd + 0x14) && Rd<u32>(next + 0x20) == Rd<u32>(cmd + 0x20) &&
                        Rd<u32>(next + 0x1c) == Rd<u32>(cmd + 0x1c) && Rd<u32>(next + 0x18) == Rd<u32>(cmd + 0x18) &&
                        Rd<u32>(next + 0x24) == Rd<u32>(cmd + 0x24) && Rd<u64>(next + 8) == Rd<u64>(cmd + 8)) {
                        st[d].cur += 16;
                    }
                }
                if (!ref) {
                    Invalid();
                    break;
                }
                Draw(ref, 5, false, Rd<u32>(ref + 0x28), 0, Rd<u32>(ref + 0x2c), 0, 0, 0);
                break;
            }
            case 6:
                if (d + 1 < 80) {
                    const u64 list = Rd<u64>(cmd + 0x10);
                    ++d;
                    st[d] = {list, list + 16ull * Rd<u32>(cmd + 0x18)};
                }
                break;
            default: break;
            }
        }
    }
};

// The current chunk's expected draws (GPU command thread).
std::vector<Expected> g_draws;
std::vector<RegCheck> g_checks;
std::vector<Sharp> g_sharps;
std::vector<std::pair<u64, u64>> g_vbs;
std::vector<UserData> g_user_data;
std::vector<u32> g_arena;
std::vector<u8> g_arena_written;
std::vector<TableCopy> g_tables;
// B4S_NDRAW_NATIVE=1: the current native run's PM4 and table addresses (GPU command thread), and the host memory
// those tables live in: a ring of 4 MB, used again only many frames later (the renderer reads the sharps through
// the user data when it draws).
std::vector<u32> g_native_stream;
std::vector<u64> g_table_addresses;
std::unique_ptr<u32[]> g_native_ring;
std::size_t g_native_at;
constexpr std::size_t kNativeRingDwords = 1u << 20;
std::atomic<u64> native_runs, native_draws;
// B4S_NDRAW_NATIVE=m2: the current native run's slot layouts (Expected::slot), and the window's counts.
std::vector<SlotDraw> g_slot_draws;
std::atomic<u64> slot_draws_bound, fallbacks[int(Fallback::Count)];
std::atomic<u64> cache_counts[8]; // CacheCounts, in order (alive: the latest value)
// The passes refused (CountFallback): written by the GPU command thread, read by the game's render threads
// (b4s_ndraw_pass_refused). Open addressing over the pass pointer, never emptied: a pass refused once stays PM4
// (a freed pass whose pointer comes back for another one is refused too, which only costs that one the M2 way).
// A full table takes no more passes; their draws keep falling back one by one.
constexpr std::size_t kRefusedSlots = 4096;
std::atomic<u64> g_refused[kRefusedSlots];
std::atomic<u32> g_refused_count;
std::size_t RefusedHome(u64 pass) {
    return std::size_t(((pass >> 3) * 0x9E3779B97F4A7C15ull) >> 52) % kRefusedSlots;
}
bool Refused(u64 pass) {
    if (!pass || !g_refused_count.load(std::memory_order_acquire)) {
        return false;
    }
    for (std::size_t i = 0, at = RefusedHome(pass); i < 32; ++i, at = (at + 1) % kRefusedSlots) {
        const u64 v = g_refused[at].load(std::memory_order_acquire);
        if (v == pass) {
            return true;
        }
        if (!v) {
            return false;
        }
    }
    return false;
}
void Refuse(u64 pass) {
    if (!pass || Refused(pass)) {
        return;
    }
    for (std::size_t i = 0, at = RefusedHome(pass); i < 32; ++i, at = (at + 1) % kRefusedSlots) {
        if (!g_refused[at].load(std::memory_order_relaxed)) { // one writer: no race on the slot
            g_refused[at].store(pass, std::memory_order_release);
            g_refused_count.fetch_add(1, std::memory_order_release);
            return;
        }
    }
}
std::atomic<u64> walks_invalid; // chunks whose objects the model could not follow (Walk::Invalid)
std::atomic<u64> walks_faulted; // walks a fault on a stale object pointer ended (OnMarker)

u64 NativeTable(const u32* dwords, u32 n) {
    if (!g_native_ring) {
        g_native_ring.reset(new u32[kNativeRingDwords]);
    }
    const std::size_t size = (std::size_t(n) + 3) & ~std::size_t(3);
    if (g_native_at + size > kNativeRingDwords) {
        g_native_at = 0;
    }
    u32* table = g_native_ring.get() + g_native_at;
    std::memcpy(table, dwords, 4ull * n);
    g_native_at += size;
    return reinterpret_cast<u64>(table);
}
std::size_t g_next = 0;
const Expected* g_current = nullptr;

// Counts for the report (the presenter thread reads them).
std::atomic<u64> markers, compared[NumClasses], matched[NumClasses], unexpected_draws, missed_draws,
    field_mismatch[NumFields], fetched[3], unexplained[3], skipped_pipe;
std::mutex examples_mutex;
std::vector<std::string> examples; // the first differences of the window
std::array<u32, NumFields> example_count{};

void Example(u8 field, const char* what, u32 reg, u64 want, u64 got, const Expected& e) {
    std::scoped_lock lk{examples_mutex};
    if (examples.size() >= 12 || example_count[field] >= 2) {
        return;
    }
    ++example_count[field];
    char text[200];
    std::snprintf(text, sizeof text, "%s%s%s reg %#x: expected %#llx, got %#llx (type %u, %s)", kFieldName[field],
                  what[0] ? " " : "", what, reg, static_cast<unsigned long long>(want),
                  static_cast<unsigned long long>(got), e.type, kClassName[e.cls]);
    examples.emplace_back(text);
}

} // namespace

} // namespace BbNdraw

/// B4S_NDRAW_NATIVE=1: whether the renderer draws native runs (b4s/ndraw_stats.cpp asks before it skips the
/// executor). Not with the draw pipe (BB_DRAW_PIPE=1): its registers run ahead of the decoder.
extern "C" int b4s_ndraw_native_ready(void) {
    static const bool ready = [] {
        const char* pipe = std::getenv("BB_DRAW_PIPE");
        const bool on = BbNdraw::GetMode() == BbNdraw::Mode::Native && !(pipe && pipe[0] && pipe[0] != '0');
        if (BbNdraw::GetMode() == BbNdraw::Mode::Native && !on) {
            std::printf("GPU: B4S_NDRAW_NATIVE=1 needs the draw pipe off (BB_DRAW_PIPE): shadow compare only\n");
        }
        return on;
    }();
    return ready ? 1 : 0;
}

/// B4S_NDRAW_NATIVE=m2: whether the renderer refused a pass (b4s/ndraw_stats.cpp NativeEligible asks: its draws then
/// go to the executor). Any thread.
extern "C" int b4s_ndraw_pass_refused(std::uint64_t pass) {
    return BbNdraw::Refused(pass) ? 1 : 0;
}

namespace BbNdraw {

Mode GetMode() {
    static const Mode mode = [] {
        const char* env = std::getenv("B4S_NDRAW_NATIVE");
        if (!env || !*env || env[0] == '0') {
            return Mode::Off;
        }
        const bool m2 = std::strcmp(env, "m2") == 0;
        const Mode m = std::strcmp(env, "1") == 0 || m2   ? Mode::Native
                       : std::strcmp(env, "compare") == 0 ? Mode::Compare
                                                          : Mode::Shadow;
        std::printf("GPU: nDraw native front end (B4S_NDRAW_NATIVE=%s): %s; each draw the executor writes is "
                    "compared with the state its nDraw objects imply\n",
                    env,
                    m2 ? "runs of post-pass draws drawn from their objects (no executor PM4) in the API-slot layout, "
                         "set 0 from the descriptor-set cache (M2; a pass that does not fit goes back to PM4), the "
                         "rest compared"
                    : m == Mode::Native ? "runs of post-pass draws drawn from their objects (no executor PM4), the "
                                          "rest compared"
                    : m == Mode::Compare
                        ? "the image compare is not built yet (TODO, design doc §15.4): shadow compare only"
                        : "shadow compare");
        return m;
    }();
    return mode;
}

bool M2() {
    static const bool m2 = [] {
        const char* env = std::getenv("B4S_NDRAW_NATIVE");
        return env && std::strcmp(env, "m2") == 0;
    }();
    return m2;
}

const SlotDraw* CurrentSlotDraw() {
    if (!g_current || g_current->slot < 0 || std::size_t(g_current->slot) >= g_slot_draws.size()) {
        return nullptr;
    }
    const SlotDraw& draw = g_slot_draws[g_current->slot];
    if (Refused(draw.pass)) {
        fallbacks[int(Fallback::Refused)].fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }
    return &draw;
}

void CountFallback(u64 pass, Fallback why) {
    fallbacks[int(why)].fetch_add(1, std::memory_order_relaxed);
    if (why == Fallback::StageFailed || why == Fallback::Unsupported || why == Fallback::Bind) {
        Refuse(pass);
    }
}

void CountSlotDraw() {
    slot_draws_bound.fetch_add(1, std::memory_order_relaxed);
}

void AddCacheCounts(const CacheCounts& c) {
    const u64 values[8] = {c.hits, c.misses, c.one_shots, c.touches, c.alive, c.allocated, c.reused, c.retired};
    for (int i = 0; i < 8; ++i) {
        if (i == 4) {
            cache_counts[i].store(values[i], std::memory_order_relaxed);
        } else {
            cache_counts[i].fetch_add(values[i], std::memory_order_relaxed);
        }
    }
}

const std::vector<u32>* OnMarker(const u32* payload, u32 dwords) {
    const bool native = dwords >= MarkerDwords && payload[1] == MarkerNativeVersion;
    if (dwords < MarkerDwords || payload[0] != MarkerMagic || (payload[1] != MarkerVersion && !native)) {
        return nullptr;
    }
    markers.fetch_add(1, std::memory_order_relaxed);
    if (g_next < g_draws.size()) {
        missed_draws.fetch_add(g_draws.size() - g_next, std::memory_order_relaxed);
    }
    g_draws.clear();
    g_checks.clear();
    g_sharps.clear();
    g_vbs.clear();
    g_user_data.clear();
    g_arena.clear();
    g_arena_written.clear();
    g_tables.clear();
    g_next = 0;
    g_current = nullptr;
    const u64 entries = payload[4] | u64(payload[5]) << 32;
    const u32 count = payload[6];
    if (!entries || count > 0x40000) {
        return nullptr;
    }
    const u64 gfx = payload[9] | u64(payload[10]) << 32;
    Walk walk{g_draws, g_checks, g_sharps, g_vbs, g_user_data, g_arena, g_arena_written, g_tables, gfx ? gfx + 0x2c8 : 0};
    g_slot_draws.clear();
    if (native) { // the guest skipped the executor for this run (b4s/ndraw_stats.cpp NativeSplit): draw it here
        g_native_stream.clear();
        g_table_addresses.clear();
        walk.stream = &g_native_stream;
        walk.table_addresses = &g_table_addresses;
        if (M2()) {
            walk.slot_draws = &g_slot_draws;
        }
    }
    // The walk reads the game's objects when the decoder reaches the marker. A pointer there can be stale: an
    // object freed or reused by then (phone, 2026-12-03, battle start after the scene load: an RT set whose RTV
    // pointer was 0x176fa). A fault in the walk returns here (runtime_fault_recover, as the draw-preparation
    // workers do); the chunk keeps the draws walked so far, the rest are not compared (or not drawn, in a native
    // run: the guest side does not make runs native right after a long pause, see b4s/ndraw_stats.cpp).
    sigjmp_buf recover;
    if (sigsetjmp(recover, 0)) {
        runtime_fault_recover = nullptr;
        walks_faulted.fetch_add(1, std::memory_order_relaxed);
    } else {
        runtime_fault_recover = &recover;
        walk.Run(entries, count);
        runtime_fault_recover = nullptr;
    }
    if (!native) {
        return nullptr;
    }
    native_runs.fetch_add(1, std::memory_order_relaxed);
    native_draws.fetch_add(g_draws.size(), std::memory_order_relaxed);
    return &g_native_stream;
}

void OnDraw(const AmdGpu::Regs& regs, bool indexed, u32 index_offset) {
    g_current = nullptr;
    if (g_next >= g_draws.size()) {
        unexpected_draws.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const Expected& e = g_draws[g_next++];
    g_current = &e;
    compared[e.cls].fetch_add(1, std::memory_order_relaxed);
    bool ok = true;
    const auto mismatch = [&](u8 field, const char* what, u32 reg, u64 want, u64 got) {
        ok = false;
        field_mismatch[field].fetch_add(1, std::memory_order_relaxed);
        Example(field, what, reg, want, got, e);
    };
    if (indexed != e.indexed) {
        mismatch(FKind, "indexed", 0, e.indexed, indexed);
    }
    if (regs.num_indices != e.count) {
        mismatch(FCount, "", 0, e.count, regs.num_indices);
    }
    if (e.indexed && indexed) {
        if (index_offset != e.start) {
            mismatch(FStart, "", 0, e.start, index_offset);
        }
        if (e.index_base && (regs.index_base_address.Address<u64>() & ~u64(1)) != (e.index_base & ~u64(1))) {
            mismatch(FIndexBase, "", 0, e.index_base, regs.index_base_address.Address<u64>());
        }
        if (regs.index_buffer_type.index_type != AmdGpu::IndexType::Index16) {
            mismatch(FIndexType, "16-bit", 0, 0, u64(regs.index_buffer_type.index_type));
        }
    }
    if (e.instances_known && regs.num_instances.NumInstances() != e.instances) {
        mismatch(FInstances, "", 0, e.instances, regs.num_instances.NumInstances());
    }
    for (u32 i = e.checks_begin; i < e.checks_end; ++i) {
        const RegCheck& c = g_checks[i];
        const u32 got = regs.reg_array[c.index];
        if ((got & c.mask) != (c.value & c.mask)) {
            const u32 reg = c.index >= Uc ? c.index - Uc : c.index >= Ctx ? c.index - Ctx : c.index - Sh;
            mismatch(c.field, c.index >= Uc ? "uconfig" : c.index >= Ctx ? "" : "sh", reg, c.value & c.mask,
                     got & c.mask);
        }
    }
    if (e.user_data >= 0) { // the CUE's user data: dwords by value, table pointers by the tables' content
        const UserData& ud = g_user_data[e.user_data];
        for (u32 st = 0; st < 2; ++st) {
            const u32 base = Sh + (st ? 0x4c : 0x0c);
            for (u32 i = 0; i < 16; ++i) {
                const UserDataSlot& slot = ud.slot[st][i];
                const u32 got = regs.reg_array[base + i];
                if (slot.kind == 1 && got != slot.value) {
                    mismatch(FUserData, st ? "VS" : "PS", (st ? 0x4c : 0x0c) + i, slot.value, got);
                } else if (slot.kind == 2 && i + 1 < 16 && ud.slot[st][i + 1].kind == 3) {
                    const u64 pointer = got | u64(regs.reg_array[base + i + 1]) << 32;
                    const TableCopy& t = g_tables[slot.value];
                    for (u32 d = slot.offset; d < t.count; ++d) {
                        if (!g_arena_written[t.begin + d]) {
                            continue;
                        }
                        const u32 actual = pointer ? Rd<u32>(pointer + 4ull * (d - slot.offset)) : 0;
                        if (actual != g_arena[t.begin + d]) {
                            mismatch(FTable, st ? "VS table dword" : "PS table dword", d, g_arena[t.begin + d], actual);
                            break;
                        }
                    }
                }
            }
        }
    }
    if (ok) {
        matched[e.cls].fetch_add(1, std::memory_order_relaxed);
    }
}

void OnPipeline(const Vulkan::GraphicsPipeline* pipeline) {
    if (!g_current || !pipeline) {
        return;
    }
    const Expected& e = *g_current;
    g_current = nullptr;
    const auto explained = [&](u8 kind, const u32* w, u32 dwords) {
        for (u32 i = e.sharps_begin; i < e.sharps_end; ++i) {
            const Sharp& s = g_sharps[i];
            if (s.kind == kind && !std::memcmp(s.w, w, 4 * dwords)) {
                return true;
            }
        }
        return false;
    };
    for (const Shader::Info* info : pipeline->GetStages()) {
        if (!info) {
            continue;
        }
        const u32* flat = info->FlatUserData().data();
        for (const auto& image : info->images) {
            AmdGpu::Image sharp{};
            if (!image.Fetch(flat, &sharp)) {
                continue;
            }
            fetched[0].fetch_add(1, std::memory_order_relaxed);
            u32 w[8];
            std::memcpy(w, &sharp, sizeof w);
            if (!explained(0, w, image.is_r128 ? 4 : 8)) {
                unexplained[0].fetch_add(1, std::memory_order_relaxed);
                field_mismatch[FTex].fetch_add(1, std::memory_order_relaxed);
                Example(FTex, "T# dw0", 0, 0, w[0], e);
            }
        }
        for (const auto& sampler : info->samplers) {
            AmdGpu::Sampler sharp{};
            if (!sampler.sharp_fetch.Fetch(flat, &sharp)) {
                continue;
            }
            fetched[1].fetch_add(1, std::memory_order_relaxed);
            u32 w[4];
            std::memcpy(w, &sharp, sizeof w);
            if (!explained(1, w, 4)) {
                unexplained[1].fetch_add(1, std::memory_order_relaxed);
                field_mismatch[FSmp].fetch_add(1, std::memory_order_relaxed);
                Example(FSmp, "S# dw0", 0, 0, w[0], e);
            }
        }
        for (const auto& buffer : info->buffers) {
            if (buffer.IsSpecial() || buffer.post_op == Shader::SharpFetchPostOp::OffsetByProgramBase) {
                continue; // the renderer's own buffers, constants embedded in the shader
            }
            AmdGpu::Buffer sharp{};
            if (!buffer.sharp_fetch.Fetch(flat, &sharp)) {
                continue;
            }
            fetched[2].fetch_add(1, std::memory_order_relaxed);
            u32 w[4];
            std::memcpy(w, &sharp, sizeof w);
            if (explained(2, w, 4)) {
                continue;
            }
            const u64 base = sharp.base_address;
            bool vertex = false;
            for (u32 i = e.vb_begin; i < e.vb_end && !vertex; ++i) {
                vertex = base >= g_vbs[i].first && base < g_vbs[i].second;
            }
            if (!vertex) {
                unexplained[2].fetch_add(1, std::memory_order_relaxed);
                field_mismatch[FBuf].fetch_add(1, std::memory_order_relaxed);
                Example(FBuf, "V# base", 0, 0, base, e);
            }
        }
    }
}

void Report(double frames, double seconds) {
    if (!Active() || frames <= 0) {
        return;
    }
    (void)seconds;
    u64 all = 0, ok = 0;
    std::string classes;
    for (int c = 0; c < NumClasses; ++c) {
        const u64 n = compared[c].exchange(0), m = matched[c].exchange(0);
        all += n;
        ok += m;
        char item[64];
        std::snprintf(item, sizeof item, "%s%s %.0f/frame (%.1f %% matched)", c ? ", " : "", kClassName[c], n / frames,
                      n ? 100.0 * double(m) / double(n) : 0.0);
        classes += item;
    }
    std::string fields;
    for (int f = 0; f < NumFields; ++f) {
        if (const u64 n = field_mismatch[f].exchange(0)) {
            char item[48];
            std::snprintf(item, sizeof item, " %s=%.1f", kFieldName[f], n / frames);
            fields += item;
        }
    }
    const double tex = fetched[0].exchange(0) / frames, smp = fetched[1].exchange(0) / frames,
                 buf = fetched[2].exchange(0) / frames;
    const double runs = native_runs.exchange(0) / frames, drawn = native_draws.exchange(0) / frames;
    if (const u64 n = walks_faulted.exchange(0)) {
        std::printf("Native shadow: %llu chunk walks ended by a fault on a stale object pointer (the rest of those "
                    "chunks not compared)\n",
                    static_cast<unsigned long long>(n));
    }
    if (const u64 n = walks_invalid.exchange(0)) {
        std::printf("Native shadow: %llu chunk walks stopped at a null pass, shader or state object (the rest of "
                    "those chunks not compared)\n",
                    static_cast<unsigned long long>(n));
    }
    if (GetMode() == Mode::Native) {
        std::printf("Native runs (B4S_NDRAW_NATIVE=%s): %.1f runs/frame, %.1f draws/frame drawn from their objects "
                    "(compared below with the rest)\n",
                    M2() ? "m2" : "1", runs, drawn);
    }
    if (M2()) {
        u64 c[8], f[int(Fallback::Count)];
        for (int i = 0; i < 8; ++i) {
            c[i] = i == 4 ? cache_counts[i].load() : cache_counts[i].exchange(0);
        }
        for (int i = 0; i < int(Fallback::Count); ++i) {
            f[i] = fallbacks[i].exchange(0);
        }
        const auto ull = [](u64 v) { return static_cast<unsigned long long>(v); };
        std::printf("M2 (B4S_NDRAW_NATIVE=m2): %.1f draws/frame in the slot layout; set 0 per frame: %.1f cache hits, "
                    "%.1f misses, %.1f one-shots, %.1f rebinds of the previous draw's; sets: %llu allocated, %llu "
                    "reused, %llu retired, %llu alive; fallbacks per frame: refused pass %.1f, no pipeline yet %.1f, "
                    "stage does not fit %.1f, unsupported table %.1f, bind %.1f (dropped), set 0 from the heap %.1f; "
                    "%u passes refused\n",
                    slot_draws_bound.exchange(0) / frames, c[0] / frames, c[1] / frames, c[2] / frames, c[3] / frames,
                    ull(c[5]), ull(c[6]), ull(c[7]), ull(c[4]), f[int(Fallback::Refused)] / frames,
                    f[int(Fallback::NoPipeline)] / frames, f[int(Fallback::StageFailed)] / frames,
                    f[int(Fallback::Unsupported)] / frames, f[int(Fallback::Bind)] / frames,
                    f[int(Fallback::HeapSet0)] / frames, g_refused_count.load());
    }
    std::printf("Native shadow (B4S_NDRAW_NATIVE): %.1f markers/frame; draws compared %.0f/frame, %.1f %% fully matched "
                "(%s); PM4 draws without a marker %.1f/frame, expected draws not seen %.1f/frame; mismatches per "
                "frame by field:%s; descriptors read per frame: T# %.0f (%.1f unexplained), S# %.0f (%.1f), "
                "buffers %.0f (%.1f)\n",
                markers.exchange(0) / frames, all / frames, all ? 100.0 * double(ok) / double(all) : 0.0, classes.c_str(),
                unexpected_draws.exchange(0) / frames, missed_draws.exchange(0) / frames,
                fields.empty() ? " none" : fields.c_str(), tex, unexplained[0].exchange(0) / frames, smp,
                unexplained[1].exchange(0) / frames, buf, unexplained[2].exchange(0) / frames);
    std::scoped_lock lk{examples_mutex};
    for (const std::string& example : examples) {
        std::printf("Native shadow: first difference: %s\n", example.c_str());
    }
    examples.clear();
    example_count.fill(0);
}

} // namespace BbNdraw
