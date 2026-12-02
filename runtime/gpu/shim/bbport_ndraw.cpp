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
//   VGT_INDX_OFFSET 0x102, VGT_PRIMITIVE_TYPE (uconfig 0x242), SPI_SHADER_PGM_LO_VS (sh 0x48) and _PS (sh 0x08)
//   from the VsShader/PsShader register blocks at +8;
//   type 4: DB_RENDER_CONTROL bits 0-1, DB_DEPTH_CLEAR 0x0b, DB_STENCIL_CLEAR 0x0a.
// A register the chunk has not written yet keeps whatever earlier work left in it: not compared.
#include "bbport_ndraw.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
    FPolyOffset, FClear, FTex, FSmp, FBuf, NumFields
};
const char* const kFieldName[NumFields] = {
    "kind", "count", "start", "base_vertex", "instances", "index_base", "index_type", "prim", "vs", "ps", "color",
    "depth_target", "blend", "target_mask", "alpha_to_mask", "blend_color", "depth_control", "stencil_control",
    "stencil_ref", "raster", "sc_mode", "poly_offset", "clear", "tex", "smp", "buf"};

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
    t.push_back({Ctx + 0x102, FBaseVertex});
    t.push_back({Uc + 0x242, FPrim});
    t.push_back({Sh + 0x48, FVs});
    t.push_back({Sh + 0x08, FPs});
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

// The executor's state record for one chunk, and the expected state it implies.
struct Walk {
    std::vector<Expected>& draws;
    std::vector<RegCheck>& checks;
    std::vector<Sharp>& sharps;
    std::vector<std::pair<u64, u64>>& vbs;
    std::vector<u32> value = std::vector<u32>(kTracked.size());
    std::vector<bool> known = std::vector<bool>(kTracked.size());
    u64 rtset = 0, stateset = 0, binding = 0, rtv[4] = {}, dsv = 0, blend = 0, dss = 0, rs = 0, ib = 0;
    u32 index_size = 0;
    bool ib_known = false, instances_one = false;
    std::vector<Sharp> draw_sharps;

    void Set(u32 index, u32 v) {
        if (const auto it = kSlots.find(index); it != kSlots.end()) {
            value[it->second] = v;
            known[it->second] = true;
        }
    }

    void Binding(u64 B) {
        draw_sharps.clear();
        if (!B) {
            return;
        }
        const u64 P = Rd<u64>(B + 8);
        const u64 vso = Rd<u64>(P + 0x28), pso = Rd<u64>(P + 0x30);
        const u64 es = Rd<u64>(vso + 0x20);
        if (!es) { // a GS pipeline binds the ES there: not compared (none in battle)
            const u64 vs = Rd<u64>(vso + 0x18);
            Set(Sh + 0x48, vs ? Rd<u32>(vs + 8) : 0);
        }
        const u64 ps = Rd<u64>(pso + 0x18);
        Set(Sh + 0x08, ps ? Rd<u32>(ps + 8) : 0);
        const u64 list = Rd<u64>(P + 8);
        const u32 g0 = Rd<u32>(P + 0x10), g1 = Rd<u32>(P + 0x14), g2 = Rd<u32>(P + 0x18);
        const u32 bases[3] = {0, g0 & 0xff, (g0 & 0xff) + (g1 & 0xff)};
        const u32 groups[3] = {g0, g1, g2};
        for (int s = 0; s < 3; ++s) {
            const u32 ns = (groups[s] >> 8) & 0xff, nt = (groups[s] >> 16) & 0xff, nc = groups[s] >> 24;
            u32 k = bases[s];
            const auto resource = [&](u32 w) { return Rd<u64>(B + 0x10 + 8ull * ((w >> 6) & 0x3ff)); };
            for (u32 i = 0; i < ns; ++i) {
                const u64 smp = resource(Rd<u32>(list + 4ull * k++));
                Sharp sh{1, {}};
                std::memcpy(sh.w, reinterpret_cast<const void*>(smp + 0x50), 16);
                draw_sharps.push_back(sh);
            }
            for (u32 i = 0; i < nt; ++i) {
                const u64 tex = resource(Rd<u32>(list + 4ull * k++));
                Sharp sh{0, {}};
                std::memcpy(sh.w, reinterpret_cast<const void*>(Rd<u64>(tex + 0x40)), 32);
                draw_sharps.push_back(sh);
            }
            for (u32 i = 0; i < nc; ++i) {
                const u32 w = Rd<u32>(list + 4ull * k++);
                const u64 address = resource(w) & ~u64(0xf);
                const u32 size = w >> 16;
                Sharp sh{2, {}};
                sh.w[0] = u32(address);
                sh.w[1] = u32((address >> 32) & 0xfff) | 0x100000; // stride 16 (0xee5fa0)
                sh.w[2] = (size + 15) >> 4;
                sh.w[3] = 0x20077fac;
                draw_sharps.push_back(sh);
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
        rtset = R;
    }

    void StateSet(u64 S) {
        if (S == stateset || !S) {
            return;
        }
        const u64 prev = stateset;
        const u64 bl = Rd<u64>(S + 8), ds = Rd<u64>(S + 0x10), r = Rd<u64>(S + 0x18);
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

    void Geometry(u64 G, Expected& e) {
        e.vb_begin = u32(vbs.size());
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

    // One draw packet: binding, RT set, state set, geometry, VGT_INDX_OFFSET, the packet.
    void Draw(u64 c, u8 type, bool indexed, u32 count, u32 start, u32 base_vertex, u32 instances, u32 clear_flags,
              u64 clear_cmd) {
        Expected e{};
        e.type = type;
        Binding(Rd<u64>(c + 0x18));
        RtSet(Rd<u64>(c + 8));
        StateSet(Rd<u64>(c + 0x10));
        const u64 G = Rd<u64>(c + 0x20);
        Geometry(G, e);
        Set(Ctx + 0x102, base_vertex);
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
                Draw(cmd, 2, false, Rd<u32>(cmd + 0x28), 0, Rd<u32>(cmd + 0x2c), Rd<u32>(cmd + 0x30), 0, 0);
                break;
            case 3:
                Draw(cmd, 3, true, Rd<u32>(cmd + 0x28), Rd<u32>(cmd + 0x2c), Rd<u32>(cmd + 0x30), Rd<u32>(cmd + 0x34),
                     0, 0);
                break;
            case 4: {
                const u64 inner = Rd<u64>(cmd + 0x20);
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

Mode GetMode() {
    static const Mode mode = [] {
        const char* env = std::getenv("B4S_NDRAW_NATIVE");
        if (!env || !*env || env[0] == '0') {
            return Mode::Off;
        }
        std::printf("GPU: nDraw native front end: shadow compare (B4S_NDRAW_NATIVE=%s): the game's executor still "
                    "writes PM4; each draw is compared with the state its nDraw objects imply%s\n",
                    env, std::strcmp(env, "shadow") ? " (native replay is not built yet)" : "");
        return Mode::Shadow;
    }();
    return mode;
}

void OnMarker(const u32* payload, u32 dwords) {
    if (dwords < MarkerDwords || payload[0] != MarkerMagic || payload[1] != 1) {
        return;
    }
    markers.fetch_add(1, std::memory_order_relaxed);
    if (g_next < g_draws.size()) {
        missed_draws.fetch_add(g_draws.size() - g_next, std::memory_order_relaxed);
    }
    g_draws.clear();
    g_checks.clear();
    g_sharps.clear();
    g_vbs.clear();
    g_next = 0;
    g_current = nullptr;
    const u64 entries = payload[4] | u64(payload[5]) << 32;
    const u32 count = payload[6];
    if (!entries || count > 0x40000) {
        return;
    }
    Walk walk{g_draws, g_checks, g_sharps, g_vbs};
    walk.Run(entries, count);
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
