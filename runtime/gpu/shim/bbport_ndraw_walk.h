// B4S nDraw native front end: the walk of a chunk of the game's sRender command list the way its executor 0xdbf170
// runs it (docs/research/ndraw-native-design.md §5, §12-§18). Header-only and free of renderer types, so the same
// code runs in three places:
//   - the GPU command thread (bbport_ndraw.cpp OnMarker): the shadow compare's expected state per draw, and the
//     native runs of B4S_NDRAW_NATIVE=1/m2 (version-3 markers);
//   - the game's render threads (bbport_ndraw.cpp b4s_ndraw_build_run, B4S_NDRAW_NATIVE=mesh): the PM4 of a native
//     run in the game's own packet forms (game_form), carried by a version-4 marker;
//   - tools/ndraw/test/test_walk.cpp: against the game's own executor, run natively from a game_code.py blob.
//
// The expected state follows the executor and its helpers exactly (verified in the disassembly;
// docs/research/ndraw-native-feasibility.md §11.2-11.3): a cleared state record per chunk, the binding, RT-set,
// state-set and geometry helpers in that order, their pointer and id compares deciding which registers are written,
// the Gnm methods' register numbers and value masks:
//   CB_COLORn_* 0x318 + 15n.. (11 dwords of the RenderTarget, or only CB_COLORn_INFO = 0 when its base is 0; the
//   Gnmx setRenderTarget 0xeed180 first patches a copy: with compression on (INFO bit 13), no fast clear (bit 14),
//   no FMASK (dword 9) and a CMASK (dword 7), the FMASK fields take the colour surface's: ATTRIB bits 5-9 = bits 0-4,
//   FMASK_SLICE bits 0-21 = SLICE bits 0-21, FMASK = BASE);
//   DB 0x10..0x17 (DepthRenderTarget dwords 0-7), 0x0f (+0x2c), 0x02 (+0x20), 0x05 (+0x24), 0x2af (+0x28) when the
//   Z or stencil read base is set, else DB_Z_INFO = DB_STENCIL_INFO = 0;
//   the target size hints: 0xee7e40 follows the 11 CB dwords with a NOP whose data is RenderTarget dword 6, 0xee7f40
//   the DB block with a NOP whose data is DepthRenderTarget +0x30 (the renderer's last_cb_extent / last_db_extent,
//   liverpool.cpp SetContextReg; a DB written the null way resets it to 0);
//   CB_BLEND0_CONTROL 0x1e0 (& 0xffff1fff), CB_TARGET_MASK 0x8e, DB_ALPHA_TO_MASK 0x2dc, CB_BLEND_RED..ALPHA
//   0x105-0x108 (byte / 255 as the x86 code computes it);
//   DB_DEPTH_CONTROL 0x200 (& 0xc07007ff), DB_STENCILREFMASK(_BF) 0x10c/0x10d (ref | masks << 8 | ref << 24),
//   DB_STENCIL_CONTROL 0x10b (& 0xffffff);
//   PA_SU_SC_MODE_CNTL 0x205 (& 0x393fff), PA_SC_MODE_CNTL_0 0x292, POLY_OFFSET_DB_FMT_CNTL 0x2de = 0x1e9 (0xee96b0(3): entry 3 of the table at 0x1115240),
//   clamp 0x2df, front 0x2e0/0x2e1, back 0x2e2/0x2e3 (the raster variant's words);
//   VGT_INDX_OFFSET 0x102, VGT_PRIMITIVE_TYPE (uconfig 0x242); INDEX_BASE / INDEX_BUFFER_SIZE (IB +0x18 / 2) /
//   INDEX_TYPE 0 when the IB's address changes (0xdc0dd0); the shader registers the HLE sceGnmSetVsShader /
//   sceGnmSetPsShader write from the VsShader/PsShader register blocks at +8 (SPI_SHADER_PGM_*_VS/PS, RSRC,
//   PA_CL_VS_OUT_CNTL, SPI_VS_OUT_CONFIG, SPI_SHADER_POS_FORMAT, SPI_SHADER_Z/COL_FORMAT, SPI_PS_INPUT_ENA/ADDR,
//   SPI_PS_IN_CONTROL, SPI_BARYC_CNTL, DB_SHADER_CONTROL, CB_SHADER_MASK) when preDraw sets a dirty shader;
//   type 4: DB_RENDER_CONTROL bits 0-1, DB_DEPTH_CLEAR 0x0b, DB_STENCIL_CLEAR 0x0a;
//   the RT set's viewports (0xb4.., 0x10f.., 0x206, 0x8d, the guard band 0x2fa-0x2fd) and scissors (0x94..)
//   as bbport_ndraw_viewport.h computes them;
//   the Gnmx LCUE's user data (SPI_SHADER_USER_DATA_PS/VS_0..15, sh 0x0c/0x4c) and resource tables and the PS
//   input table (SPI_PS_INPUT_CNTL_0.., 0x191) as bbport_ndraw_lcue.h computes them;
//   the draw packets: DRAW_INDEX_AUTO (initiator 2, 0xee8240), DRAW_INDEX_OFFSET_2 (max size = count, start,
//   count, initiator 0; 0xee8310), NUM_INSTANCES n around an instanced draw and 1 after it (0xee87d0).
//   VGT_SHADER_STAGES_EN 0x2d5 = 0 at a binding without an ES when the previous one had one or there was none
//   (0xb0 the other way round, 0xee8ea0), and with it VGT_GS_MODE 0x290 = 0 and 0x2e5 = 0 when the GfxContext
//   says a GS ran ([+0xc818], 0xee8a00; read by game-form walks only: the field is the executor's own);
//   on context 0 at the executor's entry VGT_MULTI_PRIM_IB_RESET_EN 0x2a5 = 1, VGT_MULTI_PRIM_IB_RESET_INDX 0x103 =
//   0xffff, PA_CL_CLIP_CNTL 0x204 = [sRender +0x11008b8] & 0xf7fe03f (0xee9500, 0xee9560, 0xee9470).
// Registers =1/=m2 runs did not emit (mesh_only below) are still compared.
// Not modelled (the executor writes them, the walk does not): the rest of a GS pipeline's state (ES/GS shaders and
// rings: such draws are not native), TA_BC_BASE_ADDR (samplers with border colour type 3: such draws are not native,
// UsesBorderColorTable), the ACQUIRE_MEM flushes and the LCUE's code prefetch (the renderer ignores both).
// A register the chunk has not written yet keeps whatever earlier work left in it: not compared, not emitted.
#pragma once

#include "bbport_ndraw_class.h"
#include "bbport_ndraw_lcue.h"
#include "bbport_ndraw_viewport.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace BbNdraw {


// Register word offsets in the renderer's register file (AmdGpu::Regs; bbport_ndraw.cpp checks them).
constexpr std::uint32_t kCtx = 0xA000, kSh = 0x2C00, kUc = 0xC000;

enum Field : std::uint8_t {
    FKind, FCount, FStart, FBaseVertex, FInstances, FIndexBase, FIndexType, FPrim, FVs, FPs, FColor, FDepthTarget,
    FBlend, FTargetMask, FAlphaToMask, FBlendColor, FDepthControl, FStencilControl, FStencilRef, FRaster, FScMode,
    FPolyOffset, FViewport, FScissor, FPsInputs, FUserData, FTable, FClear, FTex, FSmp, FBuf, FExtent, FStages, FEntry,
    NumFields
};
inline const char* const kFieldName[NumFields] = {
    "kind", "count", "start", "base_vertex", "instances", "index_base", "index_type", "prim", "vs", "ps", "color",
    "depth_target", "blend", "target_mask", "alpha_to_mask", "blend_color", "depth_control", "stencil_control",
    "stencil_ref", "raster", "sc_mode", "poly_offset", "viewport", "scissor", "ps_inputs", "user_data", "table",
    "clear", "tex", "smp", "buf", "extent", "stages", "entry"};

// The draw classes of the compare's stats. Mesh: an indexed draw (type 1 or 3) with an index buffer.
enum Class : std::uint8_t { ClassPost = 0, ClassClear = 1, ClassMesh = 2, ClassOther = 3, NumClasses = 4 };
inline const char* const kClassName[NumClasses] = {"post", "clear", "mesh", "other"};

struct RegCheck {
    std::uint32_t index; // into Regs::reg_array
    std::uint32_t value;
    std::uint32_t mask;
    std::uint8_t field;
};
struct Sharp {
    std::uint8_t kind; // 0 T#, 1 S#, 2 CB V#
    std::uint32_t w[8];
};
struct Expected {
    std::uint8_t cls, type;
    bool indexed, instances_known;
    std::uint32_t count, start, instances;
    std::uint64_t index_base;
    std::uint32_t checks_begin, checks_end;
    std::uint32_t sharps_begin, sharps_end;
    std::uint32_t vb_begin, vb_end; // vertex buffer ranges (a buffer the VS reads there is explained)
    std::int32_t user_data;         // index into the user data, -1 when the CUE was not modelled (ES/GS)
    std::int32_t slot;              // the draw's SlotRef (B4S_NDRAW_NATIVE=m2/mesh native runs), -1: none
    std::uint32_t extent[5];        // the target size hints: CB slots 0-3, DB
    std::uint8_t extent_known;      // bit i: extent[i] was set in this chunk
};

// The user data the CUE writes, per stage (0 PS, 1 VS) and user SGPR, as a draw expects it.
struct UserDataSlot {
    std::uint8_t kind;    // 0 not written in this chunk, 1 a dword (value), 2/3 the low/high half of a table pointer
    std::uint32_t value;  // the dword, or the pointer's table (index into the tables)
    std::uint32_t offset; // a pointer's dword offset into its table
};
struct UserData {
    UserDataSlot slot[2][16];
};
// A table the CUE copied (bbport_ndraw_lcue.h Out::Table): in the arena, which dwords this chunk's setters wrote.
struct TableCopy {
    std::uint32_t begin, count;
};
// The pass of a native draw and its objects (VS + PS), for the API-slot layout (=m2, =mesh).
struct SlotRef {
    std::uint64_t pass, vso, pso;
};

/// Host memory for a native run's tables and streams: a ring reused from its start when it is full (sized for
/// many frames: what a run points at is read until its command buffer has been decoded).
///
/// Growth (B4S_NDRAW_NATIVE=mesh, design doc §19.2): with `reserve` > `dwords` (memory reserved behind the ring)
/// and `grow_frames` set, a wrap that would come less than grow_frames frames after the ring's previous wrap (or
/// its first allocation) doubles `dwords` instead and the allocation goes on past the old end: memory is reused
/// only once a wrap takes at least grow_frames frames, or when the reserve is used up. `frame` is the frame number
/// the owner sets before it allocates. A wrap within kEarlyWrapFrames frames of the previous one is counted
/// (early_wraps: memory a run may still be read from; expected never).
struct NativeRing {
    std::uint32_t* base = nullptr;
    std::size_t dwords = 0, at = 0;
    std::uint32_t wraps = 0; // times the ring started again from its base
    std::size_t reserve = 0; // dwords reserved at base (0: dwords, no growth)
    std::uint32_t grow_frames = 0, frame = 0;
    std::uint32_t last_wrap_frame = 0, last_gap = ~0u; // the frame of the last wrap, frames between the last two
    std::uint32_t grows = 0, early_wraps = 0;
    bool started = false;
    static constexpr std::uint32_t kEarlyWrapFrames = 4;
    std::uint32_t* Alloc(std::size_t n) {
        n = (n + 3) & ~std::size_t(3);
        if (!base || n > dwords / 8) {
            return nullptr;
        }
        if (!started) {
            started = true;
            last_wrap_frame = frame;
        }
        if (at + n > dwords) {
            const std::uint32_t gap = frame - last_wrap_frame;
            if (gap < grow_frames && dwords * 2 <= reserve) {
                dwords *= 2; // the rest of the reserve: nothing there has been handed out yet
                ++grows;
            } else {
                if (wraps && gap < kEarlyWrapFrames) {
                    ++early_wraps;
                }
                at = 0;
                ++wraps;
                last_wrap_frame = frame;
                last_gap = gap;
            }
        }
        std::uint32_t* p = base + at;
        at += n;
        return p;
    }
};

// The registers the executor writes and the field each counts under. mesh_only: emitted by game-form runs only
// (B4S_NDRAW_NATIVE=1/m2 runs keep their packets as they were).
struct Tracked {
    std::uint32_t index;
    std::uint8_t field;
    bool mesh_only;
};
inline std::vector<Tracked> MakeTracked() {
    std::vector<Tracked> t;
    for (std::uint32_t slot = 0; slot < 4; ++slot) {
        for (std::uint32_t k = 0; k < 11; ++k) {
            t.push_back({kCtx + 0x318 + 15 * slot + k, FColor, false});
        }
    }
    for (std::uint32_t r : {0x02u, 0x05u, 0x0fu, 0x10u, 0x11u, 0x12u, 0x13u, 0x14u, 0x15u, 0x16u, 0x17u, 0x2afu}) {
        t.push_back({kCtx + r, FDepthTarget, false});
    }
    t.push_back({kCtx + 0x1e0, FBlend, false});
    t.push_back({kCtx + 0x8e, FTargetMask, false});
    t.push_back({kCtx + 0x2dc, FAlphaToMask, false});
    for (std::uint32_t r = 0x105; r <= 0x108; ++r) {
        t.push_back({kCtx + r, FBlendColor, false});
    }
    t.push_back({kCtx + 0x200, FDepthControl, false});
    t.push_back({kCtx + 0x10b, FStencilControl, false});
    t.push_back({kCtx + 0x10c, FStencilRef, false});
    t.push_back({kCtx + 0x10d, FStencilRef, false});
    t.push_back({kCtx + 0x205, FRaster, false});
    t.push_back({kCtx + 0x292, FScMode, false});
    for (std::uint32_t r = 0x2df; r <= 0x2e3; ++r) {
        t.push_back({kCtx + r, FPolyOffset, false});
    }
    for (std::uint32_t i = 0; i < 4; ++i) {
        t.push_back({kCtx + 0xb4 + 2 * i, FViewport, false});
        t.push_back({kCtx + 0xb5 + 2 * i, FViewport, false});
        for (std::uint32_t k = 0; k < 6; ++k) {
            t.push_back({kCtx + 0x10f + 6 * i + k, FViewport, false});
        }
        t.push_back({kCtx + 0x94 + 2 * i, FScissor, false});
        t.push_back({kCtx + 0x95 + 2 * i, FScissor, false});
    }
    for (std::uint32_t r : {0x206u, 0x8du, 0x2fau, 0x2fbu, 0x2fcu, 0x2fdu}) {
        t.push_back({kCtx + r, FViewport, false});
    }
    for (std::uint32_t r = 0x191; r < 0x191 + 32; ++r) {
        t.push_back({kCtx + r, FPsInputs, false});
    }
    t.push_back({kCtx + 0x102, FBaseVertex, false});
    t.push_back({kUc + 0x242, FPrim, false});
    // what the HLE sceGnmSetVsShader / sceGnmSetPsShader write (core/libraries/gnmdriver/gnmdriver.cpp)
    for (std::uint32_t r = 0x48; r <= 0x4b; ++r) {
        t.push_back({kSh + r, FVs, false});
    }
    for (std::uint32_t r : {0x207u, 0x1b1u, 0x1c3u}) {
        t.push_back({kCtx + r, FVs, false});
    }
    for (std::uint32_t r = 0x08; r <= 0x0b; ++r) {
        t.push_back({kSh + r, FPs, false});
    }
    for (std::uint32_t r : {0x1c4u, 0x1c5u, 0x1b3u, 0x1b4u, 0x1b6u, 0x1b8u, 0x203u, 0x8fu}) {
        t.push_back({kCtx + r, FPs, false});
    }
    t.push_back({kCtx + 0x2de, FPolyOffset, true}); // POLY_OFFSET_DB_FMT_CNTL with the raster registers
    for (std::uint32_t r : {0x2d5u, 0x290u, 0x2e5u}) { // VGT_SHADER_STAGES_EN, VGT_GS_MODE, VGT_GS_PER_VS
        t.push_back({kCtx + r, FStages, true});
    }
    for (std::uint32_t r : {0x2a5u, 0x103u, 0x204u}) { // context 0's entry registers
        t.push_back({kCtx + r, FEntry, true});
    }
    return t;
}
inline const std::vector<Tracked> kTracked = MakeTracked();
// Register index → its entry in kTracked (-1: not tracked), a flat table: Set runs dozens of times per draw.
inline const std::vector<std::int16_t> kTrackedSlot = [] {
    std::vector<std::int16_t> slots(0x10000, -1);
    for (std::size_t i = 0; i < kTracked.size(); ++i) {
        slots[kTracked[i].index] = std::int16_t(i);
    }
    return slots;
}();

// The executor's state record for one chunk, and the expected state it implies.
struct Walk {
    std::vector<Expected>& draws;
    std::vector<RegCheck>& checks;
    std::vector<Sharp>& sharps;
    std::vector<std::pair<std::uint64_t, std::uint64_t>>& vbs;
    std::vector<UserData>& user_data;
    std::vector<std::uint32_t>& arena;
    std::vector<std::uint8_t>& arena_written;
    std::vector<TableCopy>& tables;
    std::uint64_t cue; // the GfxContext's CUE (+0x2c8), for the fields the executor does not set; 0 unknown

    Walk(std::vector<Expected>& draws_, std::vector<RegCheck>& checks_, std::vector<Sharp>& sharps_,
         std::vector<std::pair<std::uint64_t, std::uint64_t>>& vbs_, std::vector<UserData>& user_data_,
         std::vector<std::uint32_t>& arena_, std::vector<std::uint8_t>& arena_written_, std::vector<TableCopy>& tables_,
         std::uint64_t cue_)
        : draws(draws_), checks(checks_), sharps(sharps_), vbs(vbs_), user_data(user_data_), arena(arena_),
          arena_written(arena_written_), tables(tables_), cue(cue_) {}

    // false: only the draws and the stream (b4s_ndraw_build_run): no checks, sharps, vertex ranges, user data or
    // table copies for a compare.
    bool record = true;
    // A native run: the PM4 the executor would have written (null: compare only), the real addresses of the tables
    // (by index) and the ring they are copied into. game_form (B4S_NDRAW_NATIVE=mesh): the render-target, depth and
    // index-buffer packets in the game's own forms (with the size hints), DRAW_INDEX_OFFSET_2 for indexed draws,
    // NUM_INSTANCES around instanced ones, and a private NOP per draw with its pass for the API-slot layout.
    std::vector<std::uint32_t>* stream = nullptr;
    std::vector<std::uint64_t>* table_addresses = nullptr;
    NativeRing* table_ring = nullptr;
    bool game_form = false;
    std::atomic<std::uint64_t>* invalid_counter = nullptr; // Invalid() counts here
    std::vector<std::uint32_t> value = std::vector<std::uint32_t>(kTracked.size());
    std::vector<bool> known = std::vector<bool>(kTracked.size());
    std::uint64_t rtset = 0, stateset = 0, binding = 0, rtv[4] = {}, dsv = 0, blend = 0, dss = 0, rs = 0, ib = 0;
    std::uint32_t index_size = 0;
    bool ib_known = false, instances_one = false;
    RectState rects; // the state record's viewport and scissor rects
    std::vector<Sharp> draw_sharps;
    Lcue lcue;           // the CUE as this chunk's setters leave it (a fresh one: only what the chunk wrote)
    Lcue::Globals lcue_globals;
    UserData ud{};       // the user data the chunk's CUE calls wrote so far
    bool lcue_ok = true; // false once a GS pipeline was bound (not modelled)
    std::uint64_t layout = 0; // the pass's InputLayout (the executor's record +0x58)
    // The chunk's sRender and context (the context-0 entry registers; 0 / ~0: unknown), whether the previous binding
    // had an ES, and whether the GfxContext says a GS ran (game-form walks: [GfxContext +0xc818] before the executor).
    std::uint64_t srender = 0;
    std::uint32_t context = ~0u;
    bool prev_es = false, gs_mode = false;
    // The size hints the decoder holds after the chunk's target writes (CB slots 0-3, DB) and which are set.
    std::uint32_t extent[5] = {};
    std::uint8_t extent_known = 0;
    // B4S_NDRAW_NATIVE=m2/mesh, a native run: per draw its pass and objects (null: not asked for), and the bound
    // pass's objects (VS + PS; 0 when the binding is not one the slot layout covers).
    std::vector<SlotRef>* slot_refs = nullptr;
    std::uint64_t slot_pass = 0, slot_vso = 0, slot_pso = 0;
    bool slot_ps = false; // the bound pass's PS object has a shader
    // A game-form run met something it does not model (a draw type other than 0/1/3, a border colour table, a draw
    // without the CUE's user data, a table the ring could not take): the run must go to the executor.
    bool unsupported = false;

    // bbport_ndraw_lcue.h's Out: user data into ud, tables into the arena (pointers to them carry bit 63, the
    // table's index in bits 32..62 and 4 · the dword offset below).
    struct LcueOut {
        Walk& w;
        // The HLE's register writes (gnmdriver.cpp sceGnmSetVsShader / sceGnmSetPsShader), regs = the Gnmx
        // struct's register block (+8).
        void VsShader(std::uint64_t regs, std::uint32_t modifier) {
            const auto r = [&](std::uint32_t i) { return Rd<std::uint32_t>(regs + 4 * i); };
            w.Set(kSh + 0x48, r(0));
            w.Set(kSh + 0x49, 0);
            w.Set(kSh + 0x4a, modifier == 0 ? r(2) : (r(2) & 0xfcfffc3f) | modifier);
            w.Set(kSh + 0x4b, r(3));
            w.Set(kCtx + 0x207, r(6));
            w.Set(kCtx + 0x1b1, r(4));
            w.Set(kCtx + 0x1c3, r(5));
        }
        void PsShader(std::uint64_t regs) {
            const auto r = [&](std::uint32_t i) { return Rd<std::uint32_t>(regs + 4 * i); };
            w.Set(kSh + 0x08, regs ? r(0) : 0);
            w.Set(kSh + 0x09, 0);
            w.Set(kCtx + 0x203, regs ? r(10) : 0);
            if (!regs) {
                return;
            }
            w.Set(kSh + 0x0a, r(2));
            w.Set(kSh + 0x0b, r(3));
            w.Set(kCtx + 0x1c4, r(4));
            w.Set(kCtx + 0x1c5, r(5));
            w.Set(kCtx + 0x1b3, r(6));
            w.Set(kCtx + 0x1b4, r(7));
            w.Set(kCtx + 0x1b6, r(8));
            w.Set(kCtx + 0x1b8, r(9));
            w.Set(kCtx + 0x8f, r(11));
        }
        void Prefetch(std::uint64_t, std::uint32_t) {}
        void UserData(std::uint32_t stage, std::uint32_t sgpr, const std::uint32_t* v, std::uint32_t n, bool region) {
            if (stage != Lcue::kPs && stage != Lcue::kVs) {
                return;
            }
            UserDataSlot* slots = w.ud.slot[stage == Lcue::kVs];
            const std::uint64_t pointer = n == 2 ? (v[0] | std::uint64_t(v[1]) << 32) : 0;
            const std::size_t made = w.table_addresses ? w.table_addresses->size() : w.tables.size();
            if (!region && (pointer >> 63) && ((pointer >> 32) & 0x7fffffff) < made) { // a table of this chunk
                const std::uint32_t table = std::uint32_t(pointer >> 32) & 0x7fffffff;
                const std::uint32_t offset = std::uint32_t(pointer) / 4;
                if (sgpr < 16) {
                    slots[sgpr] = {2, table, offset};
                }
                if (sgpr + 1 < 16) {
                    slots[sgpr + 1] = {3, table, offset};
                }
                return;
            }
            for (std::uint32_t i = 0; i < n && sgpr + i < 16; ++i) {
                slots[sgpr + i] = {1, v[i], 0};
            }
        }
        std::uint64_t Table(std::uint32_t stage, const std::uint32_t* dwords, std::uint32_t n) {
            if (w.table_addresses) { // a native run: the table the user data points at, in host memory
                std::uint32_t* copy = w.table_ring ? w.table_ring->Alloc(n) : nullptr;
                if (copy) {
                    std::memcpy(copy, dwords, 4ull * n);
                } else {
                    w.unsupported = true;
                }
                w.table_addresses->push_back(reinterpret_cast<std::uint64_t>(copy));
            }
            const std::uint32_t index = std::uint32_t(w.table_addresses ? w.table_addresses->size() - 1 : w.tables.size());
            if (w.record) {
                w.tables.push_back({std::uint32_t(w.arena.size()), n});
                const auto& written = w.lcue.Written(stage);
                for (std::uint32_t i = 0; i < n; ++i) {
                    w.arena.push_back(dwords[i]);
                    w.arena_written.push_back(i < Lcue::kTableDwords && written[i]);
                }
            }
            return (std::uint64_t(1) << 63) | (std::uint64_t(index) << 32);
        }
        void PsInputs(const std::uint32_t* v, std::uint32_t n) {
            for (std::uint32_t i = 0; i < n && i < 32; ++i) {
                w.Set(kCtx + 0x191 + i, v[i]);
            }
        }
    };

    void Set(std::uint32_t index, std::uint32_t v) {
        if (const int slot = kTrackedSlot[index & 0xffff]; slot >= 0) {
            value[slot] = v;
            known[slot] = true;
        }
    }

    // An object chain the model cannot follow (a null pass, shader object or state object): what the executor
    // wrote is no longer known, so nothing more is compared in this chunk (registers set again later are).
    bool invalid = false;
    void Invalid() {
        invalid = true;
        lcue_ok = false;
        std::fill(known.begin(), known.end(), false);
        if (invalid_counter) {
            invalid_counter->fetch_add(1, std::memory_order_relaxed);
        }
    }

    // A native run's PM4: every register the executor has written by now whose value changed since it was last
    // emitted (SET_CONTEXT_REG / SET_SH_REG / SET_UCONFIG_REG, one each), the user data (table pointers as host
    // addresses), NUM_INSTANCES = 1 once, then DRAW_INDEX_AUTO (draw initiator 2, as 0xee8240 writes it).
    // game_form: first the packets the target and index-buffer writes queued (pending), in the game's forms.
    std::vector<std::uint32_t> emitted_value = std::vector<std::uint32_t>(kTracked.size());
    std::vector<bool> emitted = std::vector<bool>(kTracked.size());
    std::uint32_t ud_value[2][16] = {};
    bool ud_emitted[2][16] = {}, instances_emitted = false;
    std::vector<std::uint32_t> pending;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> changed; // game_form: (register, value) for this draw
    void Packet(std::uint32_t index, std::uint32_t v) {
        const std::uint32_t opcode = index >= kUc ? 0x79 : index >= kCtx ? 0x69 : 0x76;
        const std::uint32_t offset = index >= kUc ? index - kUc : index >= kCtx ? index - kCtx : index - kSh;
        stream->insert(stream->end(), {0xC0016000u | (opcode << 8), offset, v});
    }
    // A register a pending packet writes: what Emit's loop would otherwise send again.
    void Sent(std::uint32_t index, std::uint32_t v) {
        if (const int slot = kTrackedSlot[index & 0xffff]; slot >= 0) {
            emitted[slot] = true;
            emitted_value[slot] = v;
        }
    }
    void Emit(const Expected& e, std::uint32_t instances) {
        stream->insert(stream->end(), pending.begin(), pending.end());
        pending.clear();
        // game_form: the changed registers in index order, consecutive ones in one SET_*_REG packet (the decoder
        // applies packets one by one). The CB and DB target registers only ever come in pending's blocks, so no
        // packet here starts where the decoder looks for a size hint.
        changed.clear();
        const auto send = [&](std::uint32_t index, std::uint32_t v) {
            if (game_form) {
                changed.push_back({index, v});
            } else {
                Packet(index, v);
            }
        };
        for (std::size_t i = 0; i < kTracked.size(); ++i) {
            if (known[i] && (!emitted[i] || emitted_value[i] != value[i]) && (game_form || !kTracked[i].mesh_only)) {
                send(kTracked[i].index, value[i]);
                emitted[i] = true;
                emitted_value[i] = value[i];
            }
        }
        for (std::uint32_t st = 0; st < 2; ++st) {
            for (std::uint32_t i = 0; i < 16; ++i) {
                const UserDataSlot& slot = ud.slot[st][i];
                if (!slot.kind) {
                    continue;
                }
                std::uint32_t v = slot.value;
                if (slot.kind >= 2) {
                    const std::uint64_t address = (*table_addresses)[slot.value] + 4ull * slot.offset;
                    v = slot.kind == 2 ? std::uint32_t(address) : std::uint32_t(address >> 32);
                }
                if (!ud_emitted[st][i] || ud_value[st][i] != v) {
                    send(kSh + (st ? 0x4c : 0x0c) + i, v);
                    ud_emitted[st][i] = true;
                    ud_value[st][i] = v;
                }
            }
        }
        if (game_form && !changed.empty()) {
            std::sort(changed.begin(), changed.end());
            for (std::size_t a = 0; a < changed.size();) {
                const std::uint32_t first = changed[a].first;
                const std::uint32_t base = first >= kUc ? kUc : first >= kCtx ? kCtx : kSh;
                const std::uint32_t opcode = base == kUc ? 0x79 : base == kCtx ? 0x69 : 0x76;
                std::size_t b = a + 1;
                while (b < changed.size() && changed[b].first == first + (b - a) && b - a < 0x3fff) {
                    ++b;
                }
                stream->push_back(0xC0000000u | (std::uint32_t(b - a) << 16) | (opcode << 8));
                stream->push_back(first - base);
                for (std::size_t k = a; k < b; ++k) {
                    stream->push_back(changed[k].second);
                }
                a = b;
            }
        }
        if (!game_form) {
            if (!instances_emitted) {
                stream->insert(stream->end(), {0xC0002F00u, 1u}); // NUM_INSTANCES
                instances_emitted = true;
            }
            stream->insert(stream->end(), {0xC0012D00u, e.count, 2u}); // DRAW_INDEX_AUTO
            return;
        }
        if (e.slot >= 0) { // the pass and copies of its InputResourceOffsets tables (SlotNop below)
            const SlotRef& ref = (*slot_refs)[e.slot];
            if (e.slot != last_slot) {
                last_slot = e.slot;
                std::uint32_t* iro = table_ring ? table_ring->Alloc(2 * kIroDwords) : nullptr;
                if (!iro) {
                    unsupported = true;
                    return;
                }
                std::memcpy(iro, reinterpret_cast<const void*>(ref.vso + 0x34), 4 * kIroDwords);
                std::memcpy(iro + kIroDwords, reinterpret_cast<const void*>(ref.pso + 0x20), 4 * kIroDwords);
                slot_iro = reinterpret_cast<std::uint64_t>(iro);
            }
            const std::uint64_t ps_iro = slot_iro + 4 * kIroDwords;
            // kSlotRingOnly (design doc §19.4): every pointer the bound stages' SRT walks can follow is a table of
            // this run. The VS's user data and shader are always written in the run (a fresh CUE: SetVsShader marks
            // them dirty); the PS's when the pass has a PS shader; without one the PS is off only if this run wrote
            // SPI_SHADER_PGM_LO_PS = 0 (else the PS of the work before the run is still bound). And neither
            // InputResourceOffsets has the global-table pointer (+0xc), which points at game memory.
            const auto* vs_iro_bytes = reinterpret_cast<const std::uint8_t*>(slot_iro);
            const auto* ps_iro_bytes = reinterpret_cast<const std::uint8_t*>(ps_iro);
            const int ps_reg = kTrackedSlot[kSh + 0x08];
            const bool ps_off = ps_reg >= 0 && emitted[ps_reg] && emitted_value[ps_reg] == 0;
            const bool ring_only =
                vs_iro_bytes[0xc] == 0xff && (slot_ps ? ps_iro_bytes[0xc] == 0xff : ps_off);
            stream->insert(stream->end(), {0xC0001000u | ((kSlotNopDwords - 2) << 16), kSlotNopMagic,
                                           std::uint32_t(ref.pass), std::uint32_t(ref.pass >> 32),
                                           std::uint32_t(slot_iro), std::uint32_t(slot_iro >> 32),
                                           std::uint32_t(ps_iro), std::uint32_t(ps_iro >> 32),
                                           ring_only ? kSlotRingOnly : 0u});
        }
        const std::uint32_t n = e.type == 3 || e.type == 2 ? instances : 1; // §20.3: type 2, the instanced auto draw
        if (!instances_emitted || instances_value != n) {
            stream->insert(stream->end(), {0xC0002F00u, n}); // NUM_INSTANCES
            instances_emitted = true;
            instances_value = n;
        }
        if (e.indexed) {
            stream->insert(stream->end(), {0xC0033500u, e.count, e.start, e.count, 0u}); // DRAW_INDEX_OFFSET_2
        } else {
            stream->insert(stream->end(), {0xC0012D00u, e.count, 2u}); // DRAW_INDEX_AUTO
        }
        if (n != 1) { // the executor sets NUM_INSTANCES back to 1 right after an instanced draw
            stream->insert(stream->end(), {0xC0002F00u, 1u});
            instances_value = 1;
        }
    }
    // The private NOP ahead of a game-form draw: its pass and host copies of the VS and PS objects'
    // InputResourceOffsets tables (bbport_ndraw.cpp NativeSlot), so the GPU thread reads no game object.
    static constexpr std::uint32_t kSlotNopMagic = 0x4E44534Cu; // 'NDSL'
    static constexpr std::uint32_t kSlotNopDwords = 9;          // header + 8: magic, pass, VS IRO, PS IRO, flags
    static constexpr std::uint32_t kSlotRingOnly = 1;           // flags: see Emit (§19.4)
    static constexpr std::uint32_t kIroDwords = 0xdc / 4;
    std::int32_t last_slot = -1;
    std::uint64_t slot_iro = 0;
    std::uint32_t instances_value = 1;

    void Binding(std::uint64_t B) {
        draw_sharps.clear();
        slot_pass = 0;
        slot_ps = false;
        if (!B) {
            return;
        }
        const std::uint64_t P = Rd<std::uint64_t>(B + 8);
        const std::uint64_t vso = P ? Rd<std::uint64_t>(P + 0x28) : 0, pso = P ? Rd<std::uint64_t>(P + 0x30) : 0;
        if (!vso || !pso) { // an object the executor would not draw (or one still being built): not modelled
            Invalid();
            return;
        }
        const std::uint64_t es = Rd<std::uint64_t>(vso + 0x20);
        // 0xdc1060's stage switch: VGT_SHADER_STAGES_EN (0xee8ea0) when the binding changes between ES and no ES (or
        // is the chunk's first), VGT_GS_MODE (0xee8a00) back to off while the GfxContext says a GS ran.
        if (!es && (!binding || prev_es)) {
            if (gs_mode) {
                Set(kCtx + 0x290, 0);
                Set(kCtx + 0x2e5, 0);
                gs_mode = false;
            }
            Set(kCtx + 0x2d5, 0);
        } else if (es && (!binding || !prev_es)) {
            Set(kCtx + 0x2d5, 0xb0);
        }
        prev_es = es != 0;
        LcueOut out{*this};
        layout = Rd<std::uint64_t>(P + 0x58);
        if (!es) { // a GS pipeline binds the ES there: not compared (none in battle)
            const std::uint64_t vs = Rd<std::uint64_t>(vso + 0x18);
            if (!vs) {
                Invalid();
                return;
            }
            lcue.SetVsShader(vs, Rd<std::uint32_t>(vso + 0x30), Rd<std::uint64_t>(vso + 0x28), vso + 0x34); // 0xeef550
            if (slot_refs) {
                slot_pass = P, slot_vso = vso, slot_pso = pso;
            }
        } else {
            lcue_ok = false;
        }
        const std::uint64_t ps = Rd<std::uint64_t>(pso + 0x18);
        slot_ps = ps != 0;
        lcue.SetPsShader(ps, pso + 0x20); // 0xeef5a0 (the shader registers: preDraw, LcueOut::VsShader/PsShader)
        const std::uint64_t list = Rd<std::uint64_t>(P + 8);
        const std::uint32_t g0 = Rd<std::uint32_t>(P + 0x10), g1 = Rd<std::uint32_t>(P + 0x14),
                            g2 = Rd<std::uint32_t>(P + 0x18);
        const std::uint32_t bases[3] = {0, g0 & 0xff, (g0 & 0xff) + (g1 & 0xff)};
        const std::uint32_t groups[3] = {g0, g1, g2};
        for (int s = 0; s < 3; ++s) {
            const std::uint32_t ns = (groups[s] >> 8) & 0xff, nt = (groups[s] >> 16) & 0xff, nc = groups[s] >> 24;
            const std::uint32_t stage = s == 0 ? (es ? 4 : Lcue::kVs) : s == 1 ? Lcue::kPs : 3; // VS (or ES), PS, GS
            const bool modelled = stage == Lcue::kVs || stage == Lcue::kPs;
            std::uint32_t k = bases[s];
            const auto resource = [&](std::uint32_t w) {
                return Rd<std::uint64_t>(B + 0x10 + 8ull * ((w >> 6) & 0x3ff));
            };
            for (std::uint32_t i = 0; i < ns; ++i) {
                const std::uint32_t w = Rd<std::uint32_t>(list + 4ull * k++);
                const std::uint64_t smp = resource(w);
                Sharp sh{1, {}};
                std::memcpy(sh.w, reinterpret_cast<const void*>(smp + 0x50), 16);
                if (game_form && (sh.w[3] >> 30) == 3) {
                    unsupported = true; // a border colour table (TA_BC_BASE_ADDR): not modelled
                }
                if (record) {
                    draw_sharps.push_back(sh);
                }
                if (modelled) {
                    lcue.SetSamplers(out, stage, w & 0x3f, 1, sh.w); // 0xeef9f0
                }
            }
            for (std::uint32_t i = 0; i < nt; ++i) {
                const std::uint32_t w = Rd<std::uint32_t>(list + 4ull * k++);
                const std::uint64_t tex = resource(w);
                Sharp sh{0, {}};
                std::memcpy(sh.w, reinterpret_cast<const void*>(Rd<std::uint64_t>(tex + 0x40)), 32);
                if (record) {
                    draw_sharps.push_back(sh);
                }
                if (modelled) {
                    lcue.SetTextures(out, stage, w & 0x3f, 1, sh.w); // 0xeef880
                }
            }
            for (std::uint32_t i = 0; i < nc; ++i) {
                const std::uint32_t w = Rd<std::uint32_t>(list + 4ull * k++);
                const std::uint64_t address = resource(w) & ~std::uint64_t(0xf);
                const std::uint32_t size = w >> 16;
                std::uint32_t v[4];
                CbSharp(v, address, size); // 0xee5fa0: stride 16
                Sharp sh{2, {}};
                std::memcpy(sh.w, v, sizeof v);
                if (record) {
                    draw_sharps.push_back(sh);
                }
                if (modelled) {
                    lcue.SetConstantBuffers(out, stage, w & 0x3f, 1, v); // 0xeef620
                }
            }
        }
        // VGT_PRIMITIVE_TYPE: written when the header's bits 21..28 differ from the previous binding's
        const std::uint32_t header = Rd<std::uint32_t>(B);
        if (!binding || ((Rd<std::uint32_t>(binding) ^ header) & 0x1fe00000)) {
            static constexpr std::uint32_t kPrim[5] = {1, 2, 3, 4, 6};
            const std::uint32_t index = (header >> 21) & 0xff;
            Set(kUc + 0x242, (index <= 4 ? kPrim[index] : 1) & 0x3f);
        }
        binding = B;
    }

    void RtSet(std::uint64_t R) {
        if (R == rtset || !R) {
            return;
        }
        // The Gnmx patch of the RenderTarget copy (0xeed180) applies to the compare and to game-form runs; the
        // native runs of =1/=m2 keep the packets they had.
        const bool gnmx_patch = !stream || game_form;
        for (std::uint32_t i = 0; i < 4; ++i) {
            const std::uint64_t v = Rd<std::uint64_t>(R + 8 * i);
            if (!v || v == rtv[i]) {
                continue;
            }
            rtv[i] = v;
            const std::uint64_t rt = Rd<std::uint64_t>(v + 0x20);
            if (rt && Rd<std::uint32_t>(rt) != 0) {
                std::uint32_t d[11];
                std::memcpy(d, reinterpret_cast<const void*>(rt), sizeof d);
                if (gnmx_patch && !(d[4] & 0x4000) && (d[4] & 0x2000) && d[9] == 0 && d[7] != 0) {
                    d[5] = (d[5] & 0xfffffc1f) | ((d[5] & 0x1f) << 5);
                    d[10] = (d[10] & 0xffc00000) | (d[2] & 0x3fffff);
                    d[9] = d[0];
                }
                for (std::uint32_t k = 0; k < 11; ++k) {
                    Set(kCtx + 0x318 + 15 * i + k, d[k]);
                }
                extent[i] = d[6]; // 0xee7e40's NOP after the 11 dwords
                extent_known |= std::uint8_t(1u << i);
                if (stream && game_form) {
                    pending.insert(pending.end(), {0xC00B6900u, 0x318 + 15 * i});
                    pending.insert(pending.end(), d, d + 11);
                    pending.insert(pending.end(), {0xC0001000u, d[6]});
                    for (std::uint32_t k = 0; k < 11; ++k) {
                        Sent(kCtx + 0x318 + 15 * i + k, d[k]);
                    }
                }
            } else {
                Set(kCtx + 0x31c + 15 * i, 0); // CB_COLORn_INFO: the slot is off (its size hint stays)
                if (stream && game_form) {
                    pending.insert(pending.end(), {0xC0016900u, 0x31c + 15 * i, 0u});
                    Sent(kCtx + 0x31c + 15 * i, 0);
                }
            }
        }
        const std::uint64_t d = Rd<std::uint64_t>(R + 0x20);
        if (d != dsv) {
            dsv = d;
            const std::uint64_t drt = d ? Rd<std::uint64_t>(d + 0x20) : 0;
            if (drt && (Rd<std::uint32_t>(drt + 8) || Rd<std::uint32_t>(drt + 0xc))) {
                std::uint32_t v[13];
                std::memcpy(v, reinterpret_cast<const void*>(drt), sizeof v);
                for (std::uint32_t k = 0; k < 8; ++k) {
                    Set(kCtx + 0x10 + k, v[k]);
                }
                Set(kCtx + 0x0f, v[11]);
                Set(kCtx + 0x02, v[8]);
                Set(kCtx + 0x05, v[9]);
                Set(kCtx + 0x2af, v[10]);
                extent[4] = v[12]; // 0xee7f40's NOP after the block
                if (stream && game_form) {
                    pending.insert(pending.end(), {0xC0086900u, 0x10u});
                    pending.insert(pending.end(), v, v + 8);
                    pending.insert(pending.end(), {0xC0016900u, 0x0fu, v[11], 0xC0016900u, 0x02u, v[8], 0xC0016900u,
                                                   0x05u, v[9], 0xC0016900u, 0x2afu, v[10], 0xC0001000u, v[12]});
                    for (std::uint32_t k = 0; k < 8; ++k) {
                        Sent(kCtx + 0x10 + k, v[k]);
                    }
                    Sent(kCtx + 0x0f, v[11]), Sent(kCtx + 0x02, v[8]), Sent(kCtx + 0x05, v[9]);
                    Sent(kCtx + 0x2af, v[10]);
                }
            } else {
                Set(kCtx + 0x10, 0);
                Set(kCtx + 0x11, 0);
                extent[4] = 0; // a DB_Z_INFO packet of one register resets the hint
                if (stream && game_form) {
                    pending.insert(pending.end(), {0xC0016900u, 0x10u, 0u, 0xC0016900u, 0x11u, 0u});
                    Sent(kCtx + 0x10, 0), Sent(kCtx + 0x11, 0);
                }
            }
            extent_known |= 0x10;
        }
        RtSetRects r;
        std::memcpy(&r, reinterpret_cast<const void*>(R + RtSetRectsOffset), sizeof r);
        rects.Apply(r, [this](std::uint32_t reg, std::uint32_t v) { Set(kCtx + reg, v); });
        rtset = R;
    }

    void StateSet(std::uint64_t S) {
        if (S == stateset || !S) {
            return;
        }
        const std::uint64_t prev = stateset;
        const std::uint64_t bl = Rd<std::uint64_t>(S + 8), ds = Rd<std::uint64_t>(S + 0x10),
                            r = Rd<std::uint64_t>(S + 0x18);
        if (!bl || !ds || !r) {
            Invalid();
            return;
        }
        const std::uint32_t word = Rd<std::uint32_t>(S + 4);
        if (bl != blend) {
            const bool fresh = !prev || !blend;
            if (fresh || Rd<std::uint32_t>(blend + 0x10) != Rd<std::uint32_t>(bl + 0x10)) {
                Set(kCtx + 0x1e0, Rd<std::uint32_t>(bl + 0x24) & 0xffff1fff);
                Set(kCtx + 0x8e, Rd<std::uint32_t>(bl + 0x28));
                Set(kCtx + 0x2dc, Rd<std::uint32_t>(bl + 0x2c));
            }
            if (fresh || Rd<std::uint32_t>(S) != Rd<std::uint32_t>(prev)) {
                std::uint32_t scale_bits = 0x3b808081; // 1 / 255, as the x86 code multiplies
                float scale;
                std::memcpy(&scale, &scale_bits, 4);
                const std::uint32_t color = Rd<std::uint32_t>(S);
                for (std::uint32_t c = 0; c < 4; ++c) {
                    const float f = float((color >> (8 * c)) & 0xff) * scale;
                    std::uint32_t bits;
                    std::memcpy(&bits, &f, 4);
                    Set(kCtx + 0x105 + c, bits);
                }
            }
            blend = bl;
        }
        const bool ref_differs = prev && (word & 0xff) != (Rd<std::uint32_t>(prev + 4) & 0xff);
        if (ds != dss || ref_differs) {
            if (!prev || !dss || ref_differs || Rd<std::uint32_t>(dss + 0x10) != Rd<std::uint32_t>(ds + 0x10)) {
                Set(kCtx + 0x200, Rd<std::uint32_t>(ds + 0x1c) & 0xc07007ff);
                const std::uint32_t ref = (word & 0xff) | (std::uint32_t(Rd<std::uint16_t>(ds + 0x21)) << 8) | (word << 24);
                Set(kCtx + 0x10c, ref);
                Set(kCtx + 0x10d, ref);
                Set(kCtx + 0x10b, Rd<std::uint32_t>(ds + 0x24) & 0xffffff);
            }
            dss = ds;
        }
        const bool variant_differs = prev && ((word ^ Rd<std::uint32_t>(prev + 4)) & 0x100);
        if (r != rs || variant_differs) {
            if (!prev || !rs || variant_differs || Rd<std::uint32_t>(rs + 0x10) != Rd<std::uint32_t>(r + 0x10)) {
                const std::uint64_t v = r + ((word >> 8) & 1) * 0x20;
                Set(kCtx + 0x205, Rd<std::uint32_t>(v + 0x24) & 0x393fff);
                Set(kCtx + 0x292, (Rd<std::uint32_t>(v + 0x2c) & 1) | ((Rd<std::uint32_t>(v + 0x28) << 1) & 2));
                Set(kCtx + 0x2de, 0x1e9); // 0xee96b0(3): [0x1115240 + 4 * 3]
                Set(kCtx + 0x2e0, Rd<std::uint32_t>(v + 0x30));
                Set(kCtx + 0x2e1, Rd<std::uint32_t>(v + 0x34));
                Set(kCtx + 0x2e2, Rd<std::uint32_t>(v + 0x38));
                Set(kCtx + 0x2e3, Rd<std::uint32_t>(v + 0x3c));
                Set(kCtx + 0x2df, Rd<std::uint32_t>(v + 0x40));
            }
            rs = r;
        }
        stateset = S;
    }

    void Geometry(std::uint64_t G, Expected& e, std::uint32_t step) {
        e.vb_begin = std::uint32_t(vbs.size());
        if (G && layout) { // 0xdc0dd0: a V# per InputLayout element (0xee5e80), then setVertexBuffers(VS, 0, n)
            std::uint32_t records[4];
            for (std::uint32_t s = 0; s < 4; ++s) {
                const std::uint64_t vb = Rd<std::uint64_t>(G + 8 * s);
                const std::uint32_t stride = Rd<std::uint8_t>(G + 0x20 + s);
                records[s] = vb && stride ? (Rd<std::uint32_t>(vb + 0x18) - Rd<std::uint32_t>(G + 0x24 + 4 * s)) / stride
                                          : 0;
            }
            const std::uint32_t n = std::min<std::uint32_t>(Rd<std::uint32_t>(layout), 16);
            const std::uint64_t elements = Rd<std::uint64_t>(layout + 8);
            std::uint32_t v[16][4] = {};
            bool ok = true;
            for (std::uint32_t i = 0; i < n; ++i) {
                const std::uint64_t el = elements + 16ull * i;
                const std::uint32_t stream_index = Rd<std::uint32_t>(el) & 3;
                const std::uint64_t vb = Rd<std::uint64_t>(G + 8 * stream_index);
                const std::uint32_t stride = Rd<std::uint8_t>(G + 0x20 + stream_index);
                if (!vb) {
                    ok = false; // the executor would read through a null VB: not modelled
                    break;
                }
                const std::uint64_t address = Rd<std::uint64_t>(vb + 0x20) + Rd<std::uint32_t>(G + 0x24 + 4 * stream_index) +
                                              Rd<std::uint32_t>(el + 4) + (Rd<std::uint8_t>(el + 8) ? std::uint64_t(stride) * step : 0);
                VertexSharp(v[i], address, Rd<std::uint32_t>(el + 0xc), stride, records[stream_index]);
            }
            if (!ok) {
                lcue_ok = false;
            } else if (lcue_ok) { // the VS stage (the ES with a GS pipeline: not modelled)
                LcueOut out{*this};
                lcue.SetVertexBuffers(out, Lcue::kVs, 0, n, v[0]);
            }
        }
        if (G) {
            const std::uint64_t ibo = Rd<std::uint64_t>(G + 0x38);
            const std::uint64_t address = ibo ? Rd<std::uint64_t>(ibo + 0x20) : 0;
            if (address != ib) {
                ib = address;
                if (address) {
                    ib_known = true;
                    index_size = Rd<std::uint32_t>(ibo + 0x18) >> 1;
                    if (stream && game_form) { // INDEX_BASE 0xee8720, INDEX_BUFFER_SIZE 0xee8780, INDEX_TYPE 0xee86d0
                        pending.insert(pending.end(), {0xC0012600u, std::uint32_t(address) & ~1u,
                                                       std::uint32_t(address >> 32) & 0xff, 0xC0001300u, index_size,
                                                       0xC0002A00u, 0u});
                    }
                }
            }
            if (record) {
                for (int s = 0; s < 4; ++s) {
                    if (const std::uint64_t vb = Rd<std::uint64_t>(G + 8 * s)) {
                        const std::uint64_t base = Rd<std::uint64_t>(vb + 0x20);
                        vbs.push_back({base, base + Rd<std::uint32_t>(vb + 0x18)});
                    }
                }
            }
        }
        e.vb_end = std::uint32_t(vbs.size());
    }

    // The pass of a native draw (=m2, =mesh): the previous draw's again when it is the same pass with the same
    // objects (runs repeat their pass).
    std::int32_t SlotFor() {
        if (!slot_refs->empty()) {
            const SlotRef& last = slot_refs->back();
            if (last.pass == slot_pass && last.vso == slot_vso && last.pso == slot_pso) {
                return std::int32_t(slot_refs->size() - 1);
            }
        }
        slot_refs->push_back({slot_pass, slot_vso, slot_pso});
        return std::int32_t(slot_refs->size() - 1);
    }

    // One draw packet: binding, RT set, state set, geometry, VGT_INDX_OFFSET, the packet.
    void Draw(std::uint64_t c, std::uint8_t type, bool indexed, std::uint32_t count, std::uint32_t start,
              std::uint32_t base_vertex, std::uint32_t instances, std::uint32_t clear_flags, std::uint64_t clear_cmd,
              std::uint32_t step = 0) {
        Expected e{};
        e.type = type;
        Binding(Rd<std::uint64_t>(c + 0x18));
        RtSet(Rd<std::uint64_t>(c + 8));
        StateSet(Rd<std::uint64_t>(c + 0x10));
        const std::uint64_t G = Rd<std::uint64_t>(c + 0x20);
        Geometry(G, e, step);
        Set(kCtx + 0x102, base_vertex);
        e.user_data = -1;
        if (lcue_ok && cue) { // preDraw 0xeee100, called right before the draw packet
            LcueOut out{*this};
            lcue.PreDraw(out, lcue_globals);
            if (record) {
                e.user_data = std::int32_t(user_data.size());
                user_data.push_back(ud);
            }
        } else if (game_form) {
            unsupported = true; // a draw without the CUE's user data
        }
        e.indexed = indexed;
        e.count = count;
        e.start = start;
        e.index_base = indexed && ib_known ? ib : 0;
        const bool instanced = type == 2 || type == 3; // NUM_INSTANCES = the command's count, even 0 (0xee87d0)
        if (instanced) {
            e.instances = instances;
            e.instances_known = true;
        } else {
            e.instances = 1;
            e.instances_known = instances_one;
        }
        const bool has_ib = G && Rd<std::uint64_t>(G + 0x38);
        e.cls = type == 4                              ? ClassClear
                : (type == 0 && count <= 6 && !has_ib) ? ClassPost
                : ((type == 1 || type == 3) && has_ib) ? ClassMesh
                                                       : ClassOther;
        e.slot = slot_refs && slot_pass && (e.cls == ClassPost || game_form) ? SlotFor() : -1;
        std::memcpy(e.extent, extent, sizeof e.extent);
        e.extent_known = extent_known;
        e.checks_begin = std::uint32_t(checks.size());
        if (record) {
            for (std::size_t i = 0; i < kTracked.size(); ++i) {
                if (known[i]) {
                    checks.push_back({kTracked[i].index, value[i], ~0u, kTracked[i].field});
                }
            }
            if (clear_flags & 0x30) { // type 4: DB_RENDER_CONTROL clear enables and the clear values
                checks.push_back({kCtx + 0x0, ((clear_flags >> 4) & 1) | ((clear_flags >> 4) & 2), 3, FClear});
                if (clear_flags & 0x10) {
                    checks.push_back({kCtx + 0x0b, Rd<std::uint32_t>(clear_cmd + 8), ~0u, FClear});
                }
                if (clear_flags & 0x20) {
                    checks.push_back({kCtx + 0x0a, Rd<std::uint8_t>(clear_cmd + 0xc), 0xff, FClear});
                }
            }
        }
        e.checks_end = std::uint32_t(checks.size());
        e.sharps_begin = std::uint32_t(sharps.size());
        sharps.insert(sharps.end(), draw_sharps.begin(), draw_sharps.end());
        e.sharps_end = std::uint32_t(sharps.size());
        draws.push_back(e);
        if (stream) {
            if (game_form && type > 3) { // §20.3: types 0-3 (clears and references stay with the executor)
                unsupported = true;
            } else {
                Emit(e, instances);
            }
        }
        if (instanced) {
            instances_one = true; // the executor resets NUM_INSTANCES to 1 after an instanced draw
        }
    }

    // 0xdbf170's loop.
    void Run(std::uint64_t entries, std::uint32_t count) {
        struct {
            std::uint64_t cur, end;
        } st[80];
        int d = 0;
        st[0] = {entries, entries + 16ull * count};
        if (context == 0 && srender) { // 0xee9500, 0xee9560, 0xee9470
            Set(kCtx + 0x2a5, 1);
            Set(kCtx + 0x103, 0xffff);
            Set(kCtx + 0x204, Rd<std::uint32_t>(srender + 0x11008b8) & 0xf7fe03f);
        }
        Set(kCtx + 0x102, 0); // VGT_INDX_OFFSET = 0 at the executor's entry
        if (game_form && cue) {
            gs_mode = Rd<std::uint32_t>(cue - 0x2c8 + 0xc818) != 0;
        }
        if (cue) {
            lcue_globals.global_table = Rd<std::uint64_t>(cue + 0x58);
            lcue_globals.vs_d = Rd<std::uint32_t>(cue + 0xc0c0), lcue_globals.vs_e = Rd<std::uint32_t>(cue + 0xc0e0);
            lcue_globals.ps_d = Rd<std::uint32_t>(cue + 0xc0bc), lcue_globals.ps_e = Rd<std::uint32_t>(cue + 0xc0dc);
            lcue_globals.f0 = Rd<std::uint16_t>(cue + 0xc558), lcue_globals.f1 = Rd<std::uint16_t>(cue + 0xc55a);
            lcue_globals.prefetch = Rd<std::uint8_t>(cue + 0x50) != 0;
            if (Rd<std::uint32_t>(cue + 0xc58c) & 0xff) {
                lcue_ok = false; // the dispatch-draw mirror: not modelled
            }
        }
        for (;;) {
            std::uint64_t e = st[d].cur;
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
            const std::uint64_t cmd = Rd<std::uint64_t>(e + 8);
            const std::uint32_t type = (Rd<std::uint32_t>(cmd) >> 16) & 0xf;
            switch (type) {
            case 0:
                Draw(cmd, 0, false, Rd<std::uint32_t>(cmd + 0x28), 0, Rd<std::uint32_t>(cmd + 0x2c), 0, 0, 0);
                break;
            case 1:
                Draw(cmd, 1, true, Rd<std::uint32_t>(cmd + 0x28), Rd<std::uint32_t>(cmd + 0x2c),
                     Rd<std::uint32_t>(cmd + 0x30), 0, 0, 0);
                break;
            case 2:
                Draw(cmd, 2, false, Rd<std::uint32_t>(cmd + 0x28), 0, Rd<std::uint32_t>(cmd + 0x2c),
                     Rd<std::uint32_t>(cmd + 0x30), 0, 0, Rd<std::uint32_t>(cmd + 0x34));
                break;
            case 3:
                Draw(cmd, 3, true, Rd<std::uint32_t>(cmd + 0x28), Rd<std::uint32_t>(cmd + 0x2c),
                     Rd<std::uint32_t>(cmd + 0x30), Rd<std::uint32_t>(cmd + 0x34), 0, 0, Rd<std::uint32_t>(cmd + 0x38));
                break;
            case 4: {
                const std::uint64_t inner = Rd<std::uint64_t>(cmd + 0x20);
                if (!inner) {
                    Invalid();
                    break;
                }
                Draw(inner, 4, false, Rd<std::uint32_t>(inner + 0x28), 0, Rd<std::uint32_t>(inner + 0x2c), 0,
                     Rd<std::uint32_t>(cmd + 4), cmd);
                break;
            }
            case 5: {
                const std::uint64_t ref = Rd<std::uint64_t>(cmd + 0x30);
                if (st[d].cur < st[d].end) {
                    const std::uint64_t next = Rd<std::uint64_t>(st[d].cur + 8);
                    if ((Rd<std::uint32_t>(next) & 0xf0000) == 0x50000 &&
                        Rd<std::uint64_t>(next + 0x28) == Rd<std::uint64_t>(cmd + 0x28) &&
                        Rd<std::uint32_t>(next + 0x14) == Rd<std::uint32_t>(cmd + 0x14) &&
                        Rd<std::uint32_t>(next + 0x20) == Rd<std::uint32_t>(cmd + 0x20) &&
                        Rd<std::uint32_t>(next + 0x1c) == Rd<std::uint32_t>(cmd + 0x1c) &&
                        Rd<std::uint32_t>(next + 0x18) == Rd<std::uint32_t>(cmd + 0x18) &&
                        Rd<std::uint32_t>(next + 0x24) == Rd<std::uint32_t>(cmd + 0x24) &&
                        Rd<std::uint64_t>(next + 8) == Rd<std::uint64_t>(cmd + 8)) {
                        st[d].cur += 16;
                    }
                }
                if (!ref) {
                    Invalid();
                    break;
                }
                Draw(ref, 5, false, Rd<std::uint32_t>(ref + 0x28), 0, Rd<std::uint32_t>(ref + 0x2c), 0, 0, 0);
                break;
            }
            case 6:
                if (d + 1 < 80) {
                    const std::uint64_t list = Rd<std::uint64_t>(cmd + 0x10);
                    ++d;
                    st[d] = {list, list + 16ull * Rd<std::uint32_t>(cmd + 0x18)};
                }
                break;
            default: break;
            }
        }
    }
};

} // namespace BbNdraw
