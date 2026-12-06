// tools/ndraw/test/test_walk.cpp: runtime/gpu/shim/bbport_ndraw_walk.h on random synthetic chunks of the game's
// command list (render-target sets, state sets, bindings with samplers, textures and CBs, geometries with vertex and
// index buffers, Gnmx shaders and InputResourceOffsets tables; commands of types 0, 1, 3, 4 and 5).
//
// Always: each run of native-class entries (bbport_ndraw_class.h, as b4s/ndraw_stats.cpp NativeSplit splits a chunk)
// is walked in the game's packet forms (B4S_NDRAW_NATIVE=mesh: what b4s_ndraw_build_run writes), and that PM4,
// decoded the way liverpool.cpp applies it (registers, the target size hints of the CB/DB packets, index state,
// NUM_INSTANCES, the draws, the private slot NOPs), must give at every draw the state the compare walk of the same
// run expects (its register checks, user data and table contents, size hints, draw parameters, pass).
//
// With a game_code.py blob: the game's own executor 0xdbf170 runs natively on the same data (its imports: host
// memcpy/memset, sceGnmSetVsShader/SetPsShader written as the HLE in gnmdriver.cpp writes them, IsUserPaEnabled 0).
//   (a) Each whole chunk: the executor's PM4, decoded the same way, must match the compare walk's expectations at
//       every draw, every class (the shadow compare of B4S_NDRAW_NATIVE=shadow, offline).
//   (b) Each native run alone (a fresh state record, as NativeSplit calls it): the executor's PM4 and the game-form
//       PM4 must leave the same state at every draw: every context register, the shader and user-data SH registers
//       (table pointers by the tables' content), VGT_PRIMITIVE_TYPE, the size hints, the index state, the instance
//       count and the draw packet's fields.
// usage: test_walk [blob|-] [chunks] [seed] [long]
#include "bbport_ndraw_walk.h"
#include "game_code.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using namespace BbNdraw;

template <typename T>
void W(u64 a, T v) {
    std::memcpy(reinterpret_cast<void*>(a), &v, sizeof v);
}

// ---- the HLE imports, as core/libraries/gnmdriver/gnmdriver.cpp writes them ----
u32* SetReg(u32* cmd, u32 opcode, u32 reg, std::initializer_list<u32> values) {
    *cmd++ = 0xC0000000u | (u32(values.size()) << 16) | (opcode << 8);
    *cmd++ = reg;
    for (const u32 v : values) {
        *cmd++ = v;
    }
    return cmd;
}
void TrailingNop(u32* cmd, u32 data_dwords) {
    cmd[0] = 0xC0001000u | ((data_dwords - 1) << 16);
    std::memset(cmd + 1, 0, 4 * data_dwords);
}
extern "C" int HleSetVsShader(u32* cmd, u32 size, const u32* r, u32 modifier) {
    if (!cmd || size <= 0x1c || !r || (modifier & 0xfcfffc3f) || r[1] != 0) {
        return -1;
    }
    const u32 var = modifier == 0 ? r[2] : (r[2] & 0xfcfffc3f) | modifier;
    cmd = SetReg(cmd, 0x76, 0x48, {r[0], 0});
    cmd = SetReg(cmd, 0x76, 0x4a, {var, r[3]});
    cmd = SetReg(cmd, 0x69, 0x207, {r[6]});
    cmd = SetReg(cmd, 0x69, 0x1b1, {r[4]});
    cmd = SetReg(cmd, 0x69, 0x1c3, {r[5]});
    TrailingNop(cmd, 11);
    return 0;
}
extern "C" int HleSetPsShader(u32* cmd, u32 size, const u32* r) {
    if (!cmd || size <= 0x27) {
        return -1;
    }
    if (!r) {
        cmd = SetReg(cmd, 0x76, 0x08, {0, 0});
        cmd = SetReg(cmd, 0x69, 0x203, {0});
        TrailingNop(cmd, 0x20);
        return 0;
    }
    if (r[1] != 0) {
        return -1;
    }
    cmd = SetReg(cmd, 0x76, 0x08, {r[0], 0});
    cmd = SetReg(cmd, 0x76, 0x0a, {r[2], r[3]});
    cmd = SetReg(cmd, 0x69, 0x1c4, {r[4], r[5]});
    cmd = SetReg(cmd, 0x69, 0x1b3, {r[6], r[7]});
    cmd = SetReg(cmd, 0x69, 0x1b6, {r[8]});
    cmd = SetReg(cmd, 0x69, 0x1b8, {r[9]});
    cmd = SetReg(cmd, 0x69, 0x203, {r[10]});
    cmd = SetReg(cmd, 0x69, 0x8f, {r[11]});
    TrailingNop(cmd, 11);
    return 0;
}
extern "C" int HleUnexpected() {
    std::fprintf(stderr, "FAIL: a GS/ES/HS/LS shader setter was called (no such pipelines are generated)\n");
    std::abort();
}
extern "C" int HleUserPa() {
    return 0;
}
extern "C" void HleStackFail() {
    std::fprintf(stderr, "__stack_chk_fail\n");
    std::abort();
}
extern "C" bool DcbGrow(void*, u32, void*) {
    std::fprintf(stderr, "FAIL: the command buffer ran out of room\n");
    std::abort();
}

// ---- the decoder: what liverpool.cpp keeps of the packets the executor or a native run writes ----
constexpr u32 kSentinel = 0xD5D5D5D5u;
struct DrawState {
    bool indexed;
    u32 count, start, max_size, initiator, instances, index_type, index_size;
    u64 index_base;
    u32 cb_extent[8], db_extent;
    u64 slot_pass, slot_iro[2]; // the private slot NOP ahead of the draw (0: none)
    u32 slot_flags;             // its flags (Walk::kSlotRingOnly)
    std::vector<u32> ctx, sh;   // context registers 0..0x3ff, SH registers 0..0xff
    u32 prim;                   // uconfig 0x242
};
struct Decoder {
    std::vector<u32> regs = std::vector<u32>(0x10000, kSentinel);
    u32 cb_extent[8], db_extent = kSentinel, instances = 1, index_type = kSentinel, index_size = kSentinel;
    u64 index_base = ~0ull, slot_pass = 0, slot_iro[2] = {};
    u32 slot_flags = 0;
    std::vector<DrawState> draws;
    int bad = 0;
    u64 packets = 0; // type-3 packets decoded (what the GPU command thread applies one by one)
    Decoder() {
        std::fill(std::begin(cb_extent), std::end(cb_extent), kSentinel);
    }
    void Snapshot(bool indexed, u32 count, u32 start, u32 max_size, u32 initiator) {
        DrawState d{indexed, count, start, max_size, initiator, instances, index_type, index_size, index_base, {},
                    db_extent, slot_pass, {slot_iro[0], slot_iro[1]}, slot_flags, {}, {}, regs[kUc + 0x242]};
        std::memcpy(d.cb_extent, cb_extent, sizeof cb_extent);
        d.ctx.assign(regs.begin() + kCtx, regs.begin() + kCtx + 0x400);
        d.sh.assign(regs.begin() + kSh, regs.begin() + kSh + 0x100);
        draws.push_back(std::move(d));
        slot_pass = 0, slot_iro[0] = slot_iro[1] = 0, slot_flags = 0;
    }
    void Run(const u32* p, std::size_t n) {
        for (std::size_t at = 0; at < n;) {
            const u32 h = p[at];
            if ((h >> 30) == 2) {
                ++at;
                continue;
            }
            if ((h >> 30) != 3) {
                std::printf("FAIL decoder: not a type-3 packet %#x at %zu\n", h, at);
                ++bad;
                return;
            }
            const u32 count = (h >> 16) & 0x3fff, op = (h >> 8) & 0xff;
            const u32* b = p + at + 1;
            const std::size_t words = count + 2;
            ++packets;
            switch (op) {
            case 0x10: // NOP: the slot NOP (the size hints are read at their target packets, as liverpool.cpp does)
                if (count + 1 >= Walk::kSlotNopDwords - 1 && b[0] == Walk::kSlotNopMagic) {
                    slot_pass = b[1] | u64(b[2]) << 32;
                    slot_iro[0] = b[3] | u64(b[4]) << 32;
                    slot_iro[1] = b[5] | u64(b[6]) << 32;
                    slot_flags = b[7];
                }
                break;
            case 0x69: { // SET_CONTEXT_REG, with liverpool.cpp's size hints
                const u32 reg = b[0];
                for (u32 i = 0; i < count; ++i) {
                    regs[kCtx + reg + i] = b[1 + i];
                }
                const u32* payload = b + 1;
                if (reg >= 0x318 && reg <= 0x381 && (reg - 0x318) % 15 == 0) {
                    cb_extent[(reg - 0x318) / 15] =
                        (count == 0x0e || count == 0x0d || count == 0x0b) && at + words + 2 <= n &&
                                payload[count] == 0xc0001000
                            ? payload[count + 1]
                            : 0;
                } else if (reg == 0x10) {
                    db_extent = count == 8 && at + 24 <= n && payload[20] == 0xc0001000 ? payload[21] : 0;
                }
                break;
            }
            case 0x76:
            case 0x79:
                for (u32 i = 0; i < count; ++i) {
                    regs[(op == 0x76 ? kSh : kUc) + b[0] + i] = b[1 + i];
                }
                break;
            case 0x2a: index_type = b[0]; break;
            case 0x26: index_base = b[0] | u64(b[1]) << 32; break;
            case 0x13: index_size = b[0]; break;
            case 0x2f: instances = b[0]; break;
            case 0x2d: Snapshot(false, b[0], 0, 0, b[1]); break;
            case 0x35: Snapshot(true, b[2], b[1], b[0], b[3]); break;
            case 0x50: // DMA_DATA (the LCUE's code prefetch), ACQUIRE_MEM, EVENT_WRITE: no state the renderer keeps
            case 0x58:
            case 0x46: break;
            default:
                std::printf("FAIL decoder: opcode %#x\n", op);
                ++bad;
                break;
            }
            at += words;
        }
    }
};

// ---- the synthetic world ----
struct World {
    std::mt19937 rng;
    std::vector<std::unique_ptr<u8[]>> blocks;
    u8* cur = nullptr;
    std::size_t left = 0;
    explicit World(u32 seed) : rng(seed) {}
    int In(int lo, int hi) {
        return std::uniform_int_distribution<int>(lo, hi)(rng);
    }
    u64 Alloc(std::size_t n) {
        n = (n + 63) & ~std::size_t(63);
        if (n > left) {
            blocks.emplace_back(new u8[1 << 22]());
            cur = blocks.back().get();
            left = 1 << 22;
        }
        const u64 a = reinterpret_cast<u64>(cur);
        cur += n, left -= n;
        return a;
    }
    void Fill(u64 a, std::size_t n) {
        for (std::size_t i = 0; i < n; i += 4) {
            W<u32>(a + i, rng());
        }
    }
    template <typename T>
    T Pick(const std::vector<T>& v) {
        return v[std::size_t(In(0, int(v.size()) - 1))];
    }

    // Gnmx shaders (as test_lcue.cpp, with the register block the HLE accepts: PGM_HI 0, a valid modifier)
    u64 Shader(bool ps) {
        const u64 sh = Alloc(0x100);
        Fill(sh + 0x10, 0xf0);
        W<u32>(sh, (rng() & 0x7fffff) | (u32(In(0, 8)) << 24));
        W<u16>(sh + 4, In(0, 3) ? 0 : u16(In(1, 8)));
        W<u32>(sh + 8, rng());
        W<u32>(sh + 0xc, 0);
        if (ps) {
            W<u8>(sh + 0x38, u8(In(0, 8)));
        } else {
            W<u8>(sh + 0x24, u8(In(0, 4)));
            W<u8>(sh + 0x25, u8(In(0, 8)));
        }
        return sh;
    }
    // An InputResourceOffsets table as the shader compiler lays one out: the user SGPRs (16) not shared between the
    // pointer fields (+4..+0xc, two each), the dword fields (+0xd..+0xf) and the descriptors kept in SGPRs (8 dwords
    // for a T#, 4 for the rest); the other descriptors at random dwords of the table (they may overlap).
    void Iro(u64 iro) {
        const u32 n = u32(In(48, 400));
        std::memset(reinterpret_cast<void*>(iro), 0xff, 0xdc);
        W<u16>(iro, u16(n));
        u32 next = u32(In(0, 2));
        const auto take = [&](u32 count) -> int {
            if (next + count > 16) {
                return -1;
            }
            next += count;
            return int(next - count);
        };
        for (int b = 4; b < 0x10; ++b) {
            if (In(0, 2) == 0) {
                const int sgpr = take(b <= 0xc ? 2 : 1);
                W<u8>(iro + b, sgpr < 0 ? 0xff : u8(sgpr));
            }
        }
        for (int f = 0x16; f <= 0x20; f += 2) {
            W<u16>(iro + f, u16(In(0, int(n) - 1)));
        }
        for (int e = 0x22; e < 0xdc; e += 2) {
            const int kind = In(0, 9);
            const int sgpr = kind == 4 ? take(e < 0x62 ? 8 : 4) : -1;
            W<u16>(iro + e, kind < 4     ? 0xffff
                            : sgpr >= 0  ? u16(0x8000 | sgpr)
                                         : u16(In(0, int(n) - 8)));
        }
    }
    u64 VsObject() {
        const u64 o = Alloc(0x110);
        W<u64>(o + 0x18, Shader(false));
        W<u64>(o + 0x28, (u64(rng()) << 8) | 0x7000000000ull); // the fetch shader's address
        W<u32>(o + 0x30, In(0, 2) ? 0 : (rng() & 0x030003c0u));  // the modifier (bits the HLE accepts)
        Iro(o + 0x34);
        return o;
    }
    u64 PsObject() {
        const u64 o = Alloc(0x100);
        W<u64>(o + 0x18, In(0, 7) ? Shader(true) : 0);
        Iro(o + 0x20);
        return o;
    }
    u64 InputLayout() {
        const u64 l = Alloc(0x10), n = u64(In(1, 6));
        const u64 el = Alloc(16 * n);
        W<u32>(l, u32(n));
        W<u64>(l + 8, el);
        for (u64 i = 0; i < n; ++i) {
            W<u32>(el + 16 * i, u32(In(0, 1))); // streams 0 and 1 (every geometry has both)
            W<u32>(el + 16 * i + 4, u32(In(0, 15)) * 4);
            W<u8>(el + 16 * i + 8, u8(In(0, 5) == 0));
            W<u32>(el + 16 * i + 0xc, In(0, 3) ? (rng() & 0xffff) : rng());
        }
        return l;
    }
    // A pass and a binding: samplers, textures and CBs for the VS and PS groups.
    u64 Binding(u64 pass_vso, u64 pass_pso, u64 layout, bool border_table) {
        const u64 pass = Alloc(0x60);
        u32 ns[2], nt[2], nc[2];
        u32 total = 0;
        for (int s = 0; s < 2; ++s) {
            ns[s] = u32(In(0, 3)), nt[s] = u32(In(0, 4)), nc[s] = u32(In(0, 4));
            total += ns[s] + nt[s] + nc[s];
        }
        const u64 list = Alloc(4 * total + 4);
        const u64 b = Alloc(0x10 + 8 * total);
        W<u32>(b, (u32(In(0, 6)) << 21) | (rng() & 0x1fffff)); // primitive type index (5, 6: point list)
        W<u64>(b + 8, pass);
        u32 k = 0;
        for (int s = 0; s < 2; ++s) {
            W<u32>(pass + 0x10 + 4 * s, (ns[s] + nt[s] + nc[s]) | (ns[s] << 8) | (nt[s] << 16) | (nc[s] << 24));
            const auto slots = [&](u32 count, int limit) {
                std::vector<u32> v;
                while (v.size() < count) {
                    const u32 x = u32(In(0, limit - 1));
                    if (std::find(v.begin(), v.end(), x) == v.end()) {
                        v.push_back(x);
                    }
                }
                return v;
            };
            for (const u32 slot : slots(ns[s], 16)) {
                const u64 smp = Alloc(0x60);
                Fill(smp + 0x40, 0x20);
                u32 w3 = rng() & 0x3fffffff;
                if (border_table && slot == 0 && s == 1) {
                    w3 |= 0xc0000000u;
                } else if (In(0, 1)) {
                    w3 |= u32(In(0, 2)) << 30;
                }
                W<u32>(smp + 0x5c, w3);
                W<u64>(b + 0x10 + 8 * k, smp);
                W<u32>(list + 4 * k, slot | (k << 6));
                ++k;
            }
            for (const u32 slot : slots(nt[s], 32)) {
                const u64 tex = Alloc(0x90), tsharp = Alloc(32);
                Fill(tsharp, 32);
                W<u32>(tex + 0x14, 0);
                W<u64>(tex + 0x40, tsharp);
                W<u64>(b + 0x10 + 8 * k, tex);
                W<u32>(list + 4 * k, slot | (k << 6));
                ++k;
            }
            for (const u32 slot : slots(nc[s], 20)) {
                W<u64>(b + 0x10 + 8 * k, (u64(rng()) << 12) | u64(In(0, 15)));
                W<u32>(list + 4 * k, slot | (k << 6) | (u32(In(1, 256)) * 16 << 16));
                ++k;
            }
        }
        W<u64>(pass + 8, list);
        W<u32>(pass + 0x18, 0);
        W<u64>(pass + 0x28, pass_vso);
        W<u64>(pass + 0x30, pass_pso);
        W<u64>(pass + 0x58, layout);
        return b;
    }
    u64 Buffer(u32 size) {
        const u64 o = Alloc(0x38);
        W<u32>(o + 0x18, size);
        W<u64>(o + 0x20, (u64(rng()) << 8) & 0xffffffffffull); // a 40-bit GPU address
        return o;
    }
    u64 Geometry(bool ib) {
        const u64 g = Alloc(0x40);
        for (int s = 0; s < 4; ++s) {
            if (s < 2 || In(0, 1)) {
                W<u64>(g + 8 * s, Buffer(u32(In(1 << 10, 1 << 20))));
                W<u8>(g + 0x20 + s, u8(In(1, 16) * 4));
                W<u32>(g + 0x24 + 4 * s, u32(In(0, 255)) * 4);
            }
        }
        W<u64>(g + 0x38, ib ? Buffer(u32(In(64, 1 << 20)) & ~1u) : 0);
        return g;
    }
    u64 RtSet(const std::vector<u64>& rtvs, const std::vector<u64>& dsvs) {
        const u64 r = Alloc(0xe0);
        for (int i = 0; i < 4; ++i) {
            W<u64>(r + 8 * i, i == 0 || In(0, 2) ? Pick(rtvs) : 0);
        }
        W<u64>(r + 0x20, In(0, 3) ? Pick(dsvs) : 0);
        const int w = In(16, 2048), h = In(16, 2048);
        W<u32>(r + 0x28, In(0, 1) ? 0x200u : 0u);
        const auto rect = [&](u64 at) {
            const int x0 = In(-8, w), y0 = In(-8, h);
            W<int>(at, x0), W<int>(at + 4, y0), W<int>(at + 8, In(x0, w + 8)), W<int>(at + 12, In(y0, h + 8));
        };
        for (int i = 0; i < 4; ++i) {
            rect(r + 0x2c + 16 * i);
            rect(r + 0x80 + 16 * i);
        }
        W<u32>(r + 0x6c, u32(In(0, 4)));
        rect(r + 0x70);
        rect(r + 0xc4);
        W<u16>(r + 0xd4, u16(w)), W<u16>(r + 0xd6, u16(h));
        return r;
    }
    u64 Rtv() {
        const u64 v = Alloc(0x70), rt = Alloc(0x40);
        Fill(rt, 0x40);
        if (!In(0, 5)) {
            W<u32>(rt, 0); // no base: CB_COLORn_INFO = 0 only
        }
        // the Gnmx patch (0xeed180): compression on, no fast clear, no FMASK, a CMASK
        if (In(0, 2) == 0) {
            W<u32>(rt + 0x10, (Rd<u32>(rt + 0x10) | 0x2000) & ~0x4000u);
            W<u32>(rt + 0x24, 0);
            W<u32>(rt + 0x1c, rng() | 1);
        }
        W<u64>(v + 0x20, rt);
        return v;
    }
    u64 Dsv() {
        const u64 v = Alloc(0x88), drt = Alloc(0x40);
        Fill(drt, 0x40);
        if (!In(0, 4)) {
            W<u32>(drt + 8, 0), W<u32>(drt + 0xc, 0); // no read bases: Z/stencil info 0 only
        }
        W<u64>(v + 0x20, drt);
        return v;
    }
    u64 StateObject(std::size_t size, u32 id) {
        const u64 o = Alloc(size);
        Fill(o + 0x14, size - 0x14);
        W<u32>(o + 0x10, id);
        return o;
    }
};

// What a chunk is made of: pools of objects (so pointers and ids repeat) and the entries.
struct Chunk {
    std::vector<u64> entries; // command pointers
    u64 list = 0;             // the list memory ({key, command} pairs), with room for the executor's prefetch
};

// "long": battle-like chunks (hundreds of entries, nearly all of the native classes), for the per-draw sizes.
bool g_long = false;

Chunk MakeChunk(World& w) {
    std::vector<u64> rtvs, dsvs, rtsets, statesets, bindings, post_bindings, border_bindings, mesh_geo, auto_geo;
    for (int i = 0; i < 5; ++i) {
        rtvs.push_back(w.Rtv());
    }
    for (int i = 0; i < 3; ++i) {
        dsvs.push_back(w.Dsv());
    }
    for (int i = 0; i < 3; ++i) {
        rtsets.push_back(w.RtSet(rtvs, dsvs));
    }
    std::vector<u64> blends, dsss, rss;
    for (int i = 0; i < 3; ++i) {
        blends.push_back(w.StateObject(0x30, u32(w.In(0, 2))));
        dsss.push_back(w.StateObject(0x28, u32(w.In(0, 2))));
        rss.push_back(w.StateObject(0x68, u32(w.In(0, 2))));
    }
    for (int i = 0; i < 4; ++i) {
        const u64 s = w.Alloc(0x20);
        W<u32>(s, w.rng());
        W<u32>(s + 4, w.rng() & 0x1ff);
        W<u64>(s + 8, w.Pick(blends)), W<u64>(s + 0x10, w.Pick(dsss)), W<u64>(s + 0x18, w.Pick(rss));
        statesets.push_back(s);
    }
    std::vector<u64> vsos, psos, layouts;
    for (int i = 0; i < 3; ++i) {
        vsos.push_back(w.VsObject());
        psos.push_back(w.PsObject());
        layouts.push_back(w.InputLayout());
    }
    for (int i = 0; i < 5; ++i) {
        bindings.push_back(w.Binding(w.Pick(vsos), w.Pick(psos), w.Pick(layouts), false));
    }
    for (int i = 0; i < 2; ++i) {
        post_bindings.push_back(w.Binding(w.Pick(vsos), w.Pick(psos), w.In(0, 1) ? 0 : w.Pick(layouts), false));
        border_bindings.push_back(w.Binding(w.Pick(vsos), w.Pick(psos), w.Pick(layouts), true));
    }
    for (int i = 0; i < 4; ++i) {
        mesh_geo.push_back(w.Geometry(true));
        auto_geo.push_back(w.Geometry(false));
    }
    const auto command = [&](u32 type, u64 binding, u64 geometry) {
        const u64 c = w.Alloc(0x40);
        w.Fill(c, 0x40);
        W<u32>(c, (type << 16) | (w.rng() & 0xfff0ffffu));
        W<u64>(c + 8, w.Pick(rtsets)), W<u64>(c + 0x10, w.Pick(statesets)), W<u64>(c + 0x18, binding);
        W<u64>(c + 0x20, geometry);
        W<u32>(c + 0x28, type == 0 ? u32(w.In(3, 9)) : u32(w.In(3, 30000)));
        W<u32>(c + 0x2c, u32(w.In(0, 3)) == 0 ? u32(w.In(0, 5000)) : 0);
        W<u32>(c + 0x30, u32(w.In(0, 3)) == 0 ? u32(w.In(0, 5000)) : 0);
        W<u32>(c + 0x34, u32(w.In(0, 4)));
        W<u32>(c + 0x38, u32(w.In(0, 3)));
        return c;
    };
    Chunk chunk;
    const int n = g_long ? w.In(100, 360) : w.In(1, 40);
    for (int i = 0; i < n; ++i) {
        const int kind = g_long ? (w.In(0, 99) < 88 ? w.In(0, 54) : w.In(55, 69)) : w.In(0, 99);
        u64 c;
        if (kind < 45) { // indexed mesh
            c = command(1, w.Pick(bindings), w.Pick(mesh_geo));
        } else if (kind < 55) { // instanced indexed mesh
            c = command(3, w.Pick(bindings), w.Pick(mesh_geo));
        } else if (kind < 70) { // auto draw: post-pass class (<= 6 vertices) or not
            c = command(0, w.Pick(post_bindings), w.Pick(auto_geo));
        } else if (kind < 78) { // a sampler with a border colour table: left to the executor
            c = command(1, w.Pick(border_bindings), w.Pick(mesh_geo));
        } else if (kind < 88) { // type 4: depth/stencil clear by a full-screen draw
            c = w.Alloc(0x40);
            W<u32>(c, 4u << 16);
            W<u32>(c + 4, u32(w.In(0, 3)) << 4);
            W<u32>(c + 8, w.rng()), W<u32>(c + 0xc, w.rng());
            W<u64>(c + 0x20, command(0, w.Pick(post_bindings), w.Pick(auto_geo)));
        } else { // type 5: a reference to a shared draw (sometimes twice in a row: the second one is skipped)
            c = w.Alloc(0x40);
            w.Fill(c, 0x40);
            W<u32>(c, 5u << 16);
            W<u64>(c + 0x30, command(0, w.Pick(post_bindings), w.Pick(auto_geo)));
            if (w.In(0, 2) == 0 && i + 1 < n) {
                chunk.entries.push_back(c);
                const u64 twin = w.Alloc(0x40);
                std::memcpy(reinterpret_cast<void*>(twin), reinterpret_cast<const void*>(c), 0x40);
                c = twin;
                ++i;
            }
        }
        chunk.entries.push_back(c);
    }
    chunk.list = w.Alloc(16 * chunk.entries.size() + 0x80);
    for (std::size_t i = 0; i < chunk.entries.size(); ++i) {
        W<u64>(chunk.list + 16 * i, i);
        W<u64>(chunk.list + 16 * i + 8, chunk.entries[i]);
    }
    return chunk;
}

// ---- the game's executor ----
struct Game {
    std::uint8_t* image = nullptr;
    u64 srender = 0, gfx = 0;
    std::unique_ptr<u8[]> sr_mem, gfx_mem, res_mem;
    std::unique_ptr<u32[]> dcb_mem;
    static constexpr std::size_t kDcbDwords = 1u << 22, kResBytes = 1u << 24;
    Lcue::Globals globals;

    void Init(const char* blob, std::mt19937& rng) {
        image = GameCode::Map(blob);
        GameCode::GotSet(image, 0x13fc6d8, reinterpret_cast<const void*>(&std::memcpy));
        GameCode::GotSet(image, 0x13fc6e0, reinterpret_cast<const void*>(&std::memset));
        GameCode::GotSet(image, 0x13fc6e8, reinterpret_cast<const void*>(&HleStackFail));
        GameCode::GotSet(image, 0x13fd3f0, reinterpret_cast<const void*>(&HleSetPsShader));
        GameCode::GotSet(image, 0x13fd3f8, reinterpret_cast<const void*>(&HleSetVsShader));
        for (u64 slot = 0x13fd400; slot <= 0x13fd418; slot += 8) {
            GameCode::GotSet(image, slot, reinterpret_cast<const void*>(&HleUnexpected));
        }
        GameCode::GotSet(image, 0x13fd438, reinterpret_cast<const void*>(&HleUserPa));
        sr_mem.reset(new u8[0x1101000]());
        gfx_mem.reset(new u8[0x10000]());
        res_mem.reset(new u8[kResBytes]());
        dcb_mem.reset(new u32[kDcbDwords]());
        srender = reinterpret_cast<u64>(sr_mem.get());
        gfx = reinterpret_cast<u64>(gfx_mem.get());
        W<u32>(srender + 0x11008b8, rng());
        globals.prefetch = rng() & 1;
        globals.global_table = (u64(rng()) << 32) | rng();
        globals.vs_d = rng(), globals.vs_e = rng(), globals.ps_d = rng(), globals.ps_e = rng();
        globals.f0 = u16(rng()), globals.f1 = u16(rng());
    }
    // The GfxContext as after the frame begin (0xeefd60: the CUE reset), its command buffer empty.
    void Reset() {
        std::memset(gfx_mem.get(), 0, 0x10000);
        const u64 dcb = reinterpret_cast<u64>(dcb_mem.get());
        W<u64>(gfx, dcb), W<u64>(gfx + 8, dcb + 4 * kDcbDwords), W<u64>(gfx + 0x10, dcb);
        W<u64>(gfx + 0x18, reinterpret_cast<u64>(&DcbGrow)), W<u64>(gfx + 0x20, 0);
        const u64 cue = gfx + 0x2c8;
        W<u64>(cue + 8, reinterpret_cast<u64>(res_mem.get()));
        W<u8>(cue + 0x50, globals.prefetch);
        W<u64>(cue + 0x58, globals.global_table);
        W<u64>(cue + 0x60, gfx);
        W<u32>(cue + 0xc0c0, globals.vs_d), W<u32>(cue + 0xc0e0, globals.vs_e);
        W<u32>(cue + 0xc0bc, globals.ps_d), W<u32>(cue + 0xc0dc, globals.ps_e);
        W<u16>(cue + 0xc558, globals.f0), W<u16>(cue + 0xc55a, globals.f1);
    }
    // 0xdbf170(sRender, context) on `count` entries at `list`: its PM4.
    std::vector<u32> Execute(u64 list, u32 count, u32 context) {
        Reset();
        const u64 desc = srender + 0x1100900 + 0x20ull * context;
        W<u64>(desc + 8, gfx), W<u64>(desc + 0x10, list), W<u32>(desc + 0x18, count);
        using Exec = void (*)(u64, u32);
        reinterpret_cast<Exec>(image + 0xdbf170)(srender, context);
        const u32* begin = dcb_mem.get();
        const u32* end = reinterpret_cast<const u32*>(Rd<u64>(gfx + 0x10));
        return {begin, end};
    }
};

// ---- the walk ----
struct WalkOut {
    std::vector<Expected> draws;
    std::vector<RegCheck> checks;
    std::vector<Sharp> sharps;
    std::vector<std::pair<u64, u64>> vbs;
    std::vector<UserData> user_data;
    std::vector<u32> arena;
    std::vector<u8> arena_written;
    std::vector<TableCopy> tables;
    std::vector<u32> stream;
    std::vector<u64> table_addresses;
    std::vector<SlotRef> slots;
    bool invalid = false, unsupported = false;
};
// game_form: the native run's PM4 (b4s_ndraw_build_run); else the compare's expectations (OnMarker).
void RunWalk(WalkOut& o, u64 srender, u64 gfx, u32 context, u64 list, u32 count, bool game_form, NativeRing* ring) {
    auto walk = std::make_unique<Walk>(o.draws, o.checks, o.sharps, o.vbs, o.user_data, o.arena, o.arena_written,
                                       o.tables, gfx + 0x2c8);
    walk->srender = srender;
    walk->context = context;
    if (game_form) {
        walk->record = false;
        walk->stream = &o.stream;
        walk->table_addresses = &o.table_addresses;
        walk->table_ring = ring;
        walk->game_form = true;
        walk->slot_refs = &o.slots;
    }
    walk->Run(list, count);
    o.invalid = walk->invalid;
    o.unsupported = walk->unsupported;
}

int failures = 0;
// Where tables may be read (the executor's resource buffer, the native ring): a pointer elsewhere is a failure.
std::vector<std::pair<u64, u64>> g_readable;
bool Readable(u64 p, u64 bytes) {
    for (const auto& [lo, hi] : g_readable) {
        if (p >= lo && p + bytes <= hi) {
            return true;
        }
    }
    return false;
}
u64 compared_draws = 0, compared_regs = 0, compared_tables = 0;
void Fail(const char* what, int chunk, std::size_t draw, u32 reg, u64 want, u64 got) {
    if (++failures <= 25) {
        std::printf("FAIL chunk %d draw %zu: %s reg %#x: expected %#llx, got %#llx\n", chunk, draw, what, reg,
                    (unsigned long long)want, (unsigned long long)got);
    }
}

// A decoded draw against the compare walk's expectations (bbport_ndraw.cpp OnDraw, on the decoder's state).
void CheckExpected(const WalkOut& w, const Decoder& d, int chunk) {
    if (d.draws.size() != w.draws.size()) {
        Fail("draw count", chunk, 0, 0, w.draws.size(), d.draws.size());
        return;
    }
    for (std::size_t k = 0; k < w.draws.size(); ++k) {
        const Expected& e = w.draws[k];
        const DrawState& s = d.draws[k];
        ++compared_draws;
        if (s.indexed != e.indexed) {
            Fail("indexed", chunk, k, 0, e.indexed, s.indexed);
        }
        if (s.count != e.count) {
            Fail("count", chunk, k, 0, e.count, s.count);
        }
        if (e.indexed) {
            if (s.start != e.start || s.max_size != e.count || s.index_type != 0) {
                Fail("start / max size / index type", chunk, k, 0, e.start, s.start);
            }
            if (e.index_base && (s.index_base & ~1ull) != (e.index_base & ~1ull)) {
                Fail("index base", chunk, k, 0, e.index_base, s.index_base);
            }
        }
        if (e.instances_known && s.instances != e.instances) {
            Fail("instances", chunk, k, 0, e.instances, s.instances);
        }
        for (u32 i = e.checks_begin; i < e.checks_end; ++i) {
            const RegCheck& c = w.checks[i];
            const u32 got = c.index >= kUc ? s.prim : c.index >= kCtx ? s.ctx[c.index - kCtx] : s.sh[c.index - kSh];
            ++compared_regs;
            if ((got & c.mask) != (c.value & c.mask)) {
                Fail(kFieldName[c.field], chunk, k, c.index, c.value & c.mask, got & c.mask);
            }
        }
        for (u32 i = 0; i < 5; ++i) {
            if (e.extent_known & (1u << i)) {
                const u32 got = i < 4 ? s.cb_extent[i] : s.db_extent;
                if (got != e.extent[i]) {
                    Fail("extent", chunk, k, i, e.extent[i], got);
                }
            }
        }
        if (e.user_data < 0) {
            continue;
        }
        const UserData& ud = w.user_data[e.user_data];
        for (u32 st = 0; st < 2; ++st) {
            const u32 base = st ? 0x4c : 0x0c;
            for (u32 i = 0; i < 16; ++i) {
                const UserDataSlot& slot = ud.slot[st][i];
                const u32 got = s.sh[base + i];
                if (slot.kind == 1 && got != slot.value) {
                    Fail("user data", chunk, k, base + i, slot.value, got);
                } else if (slot.kind == 2 && i + 1 < 16 && ud.slot[st][i + 1].kind == 3) {
                    const u64 pointer = got | u64(s.sh[base + i + 1]) << 32;
                    const TableCopy& t = w.tables[slot.value];
                    ++compared_tables;
                    if (t.count > slot.offset && !Readable(pointer, 4ull * (t.count - slot.offset))) {
                        Fail("table pointer", chunk, k, base + i, 0, pointer);
                        continue;
                    }
                    for (u32 q = slot.offset; q < t.count; ++q) {
                        if (w.arena_written[t.begin + q] &&
                            Rd<u32>(pointer + 4ull * (q - slot.offset)) != w.arena[t.begin + q]) {
                            Fail("table dword", chunk, k, q, w.arena[t.begin + q], Rd<u32>(pointer + 4ull * (q - slot.offset)));
                            break;
                        }
                    }
                }
            }
        }
    }
}

// The executor's state against the native run's at each draw (both decoded): every register, user-data table
// pointers by content (the dwords the compare walk `w` says were written), everything else the decoder keeps.
void CheckSame(const WalkOut& w, const Decoder& game, const Decoder& native, const WalkOut& built, int chunk) {
    if (game.draws.size() != native.draws.size() || game.draws.size() != w.draws.size() ||
        built.draws.size() != w.draws.size()) {
        Fail("draw count (native)", chunk, 0, 0, game.draws.size(), native.draws.size());
        return;
    }
    for (std::size_t k = 0; k < game.draws.size(); ++k) {
        const DrawState& g = game.draws[k];
        const DrawState& n = native.draws[k];
        const Expected& e = w.draws[k];
        const UserData* ud = e.user_data >= 0 ? &w.user_data[e.user_data] : nullptr;
        for (u32 r = 0; r < 0x400; ++r) {
            ++compared_regs;
            if (g.ctx[r] != n.ctx[r]) {
                Fail("native: context register", chunk, k, r, g.ctx[r], n.ctx[r]);
            }
        }
        for (u32 r = 0; r < 0x100; ++r) {
            const bool user = (r >= 0x0c && r < 0x1c) || (r >= 0x4c && r < 0x5c);
            const UserDataSlot* slot = user && ud ? &ud->slot[r >= 0x4c][r - (r >= 0x4c ? 0x4c : 0x0c)] : nullptr;
            const u32 i = r - (r >= 0x4c ? 0x4c : 0x0c);
            if (slot && slot->kind == 2 && i + 1 < 16 && ud->slot[r >= 0x4c][i + 1].kind == 3) {
                const u64 pg = g.sh[r] | u64(g.sh[r + 1]) << 32, pn = n.sh[r] | u64(n.sh[r + 1]) << 32;
                const TableCopy& t = w.tables[slot->value];
                ++compared_tables;
                const u64 bytes = t.count > slot->offset ? 4ull * (t.count - slot->offset) : 0;
                if (!Readable(pg, bytes) || !Readable(pn, bytes)) {
                    Fail("native: table pointer", chunk, k, r, pg, pn);
                    continue;
                }
                for (u32 q = slot->offset; q < t.count; ++q) {
                    if (w.arena_written[t.begin + q] &&
                        Rd<u32>(pg + 4ull * (q - slot->offset)) != Rd<u32>(pn + 4ull * (q - slot->offset))) {
                        Fail("native: table dword", chunk, k, q, Rd<u32>(pg + 4ull * (q - slot->offset)),
                             Rd<u32>(pn + 4ull * (q - slot->offset)));
                        break;
                    }
                }
                continue;
            }
            if (slot && slot->kind >= 2) {
                continue; // a table pointer's half: compared above with its table (a lone half: not comparable)
            }
            ++compared_regs;
            if (g.sh[r] != n.sh[r]) {
                Fail("native: SH register", chunk, k, r, g.sh[r], n.sh[r]);
            }
        }
        if (g.prim != n.prim) {
            Fail("native: VGT_PRIMITIVE_TYPE", chunk, k, 0x242, g.prim, n.prim);
        }
        for (u32 i = 0; i < 8; ++i) {
            if (g.cb_extent[i] != n.cb_extent[i]) {
                Fail("native: CB size hint", chunk, k, i, g.cb_extent[i], n.cb_extent[i]);
            }
        }
        if (g.db_extent != n.db_extent) {
            Fail("native: DB size hint", chunk, k, 0, g.db_extent, n.db_extent);
        }
        if (g.indexed != n.indexed || g.count != n.count || g.start != n.start || g.max_size != n.max_size ||
            g.initiator != n.initiator || g.instances != n.instances) {
            Fail("native: draw packet / instances", chunk, k, 0, (u64(g.count) << 32) | g.instances,
                 (u64(n.count) << 32) | n.instances);
        }
        if (g.indexed && (g.index_base != n.index_base || g.index_type != n.index_type || g.index_size != n.index_size)) {
            Fail("native: index buffer", chunk, k, 0, g.index_base, n.index_base);
        }
        // the slot NOP: the draw's pass and copies of its objects' InputResourceOffsets tables
        const std::int32_t ref = built.draws[k].slot;
        if (ref < 0 || std::size_t(ref) >= built.slots.size() || n.slot_pass != built.slots[ref].pass ||
            !n.slot_iro[0] || !n.slot_iro[1] ||
            std::memcmp(reinterpret_cast<const void*>(n.slot_iro[0]),
                        reinterpret_cast<const void*>(built.slots[ref].vso + 0x34), 0xdc) ||
            std::memcmp(reinterpret_cast<const void*>(n.slot_iro[1]),
                        reinterpret_cast<const void*>(built.slots[ref].pso + 0x20), 0xdc)) {
            Fail("native: slot NOP", chunk, k, 0, u64(ref), n.slot_pass);
        }
    }
}

// B4S_NDRAW_NATIVE=mesh, design doc §19.4 (the identity path takes a worker's flattened user data as it is when the
// draw's 'NDSL' says ring-only): at each native draw, every user-data pointer the stages' InputResourceOffsets name
// for the SRT walk (+5/+6 VS only, +7..+0xb both) points into the run's table ring, and the global-table field +0xc
// is the only other pointer the walk can follow: with it 0xff (ring_only) nothing outside the ring is reachable, with
// it set its SGPRs hold the CUE's global table.
u64 ring_only_draws = 0, ring_pointers = 0;
void CheckRingOnly(const Decoder& native, u64 ring_lo, u64 ring_hi, u64 global_table, int chunk) {
    for (std::size_t k = 0; k < native.draws.size(); ++k) {
        const DrawState& n = native.draws[k];
        if (!n.slot_iro[0] || !n.slot_iro[1]) {
            Fail("ring-only: no slot NOP", chunk, k, 0, 0, 0);
            continue;
        }
        const u8* iro[2] = {reinterpret_cast<const u8*>(n.slot_iro[0]), reinterpret_cast<const u8*>(n.slot_iro[1])};
        const bool ring_only = (n.slot_flags & Walk::kSlotRingOnly) != 0;
        ring_only_draws += ring_only;
        if (!ring_only) {
            continue;
        }
        if (iro[0][0xc] != 0xff) {
            Fail("ring-only: the VS IRO has the global-table pointer", chunk, k, 0, 0xff, iro[0][0xc]);
        }
        for (u32 st = 0; st < 2; ++st) { // 0 VS (SH 0x4c..), 1 PS (SH 0x0c..)
            if (st == 1 && n.sh[0x08] == 0) {
                continue; // no PS bound (this run wrote SPI_SHADER_PGM_LO_PS = 0)
            }
            if (st == 1 && n.sh[0x08] == kSentinel) {
                Fail("ring-only: a PS from before the run may be bound", chunk, k, 0x08, 0, n.sh[0x08]);
                continue;
            }
            if (st == 1 && iro[1][0xc] != 0xff) {
                Fail("ring-only: the PS IRO has the global-table pointer", chunk, k, 0, 0xff, iro[1][0xc]);
            }
            const u32 base = st == 0 ? 0x4c : 0x0c;
            const auto pair = [&](u32 sgpr) { return u64(n.sh[base + sgpr]) | u64(n.sh[base + sgpr + 1]) << 32; };
            for (u32 field = st == 0 ? 5 : 7; field <= 0xb; ++field) {
                const u32 sgpr = iro[st][field];
                if (sgpr == 0xff || sgpr + 1 >= 16) {
                    continue;
                }
                ++ring_pointers;
                const u64 p = pair(sgpr);
                if (p < ring_lo || p >= ring_hi) {
                    Fail("ring-only: a table pointer outside the ring", chunk, k, base + sgpr, ring_lo, p);
                }
            }
            (void)global_table;
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    const char* blob = argc > 1 && std::strcmp(argv[1], "-") ? argv[1] : nullptr;
    const int chunks = argc > 2 ? std::atoi(argv[2]) : 400;
    const u32 seed = argc > 3 ? u32(std::atoi(argv[3])) : 1u;
    g_long = argc > 4 && !std::strcmp(argv[4], "long");
    World world(seed);
    std::mt19937 rng(seed * 7 + 1);
    Game game;
    if (blob) {
        game.Init(blob, rng);
    } else { // the walk only: a GfxContext with the CUE's fields, no executor
        game.sr_mem.reset(new u8[0x1101000]());
        game.gfx_mem.reset(new u8[0x10000]());
        game.srender = reinterpret_cast<u64>(game.sr_mem.get());
        game.gfx = reinterpret_cast<u64>(game.gfx_mem.get());
        game.res_mem.reset(new u8[16]());
        game.dcb_mem.reset(new u32[16]());
        W<u32>(game.srender + 0x11008b8, rng());
        game.globals.prefetch = rng() & 1;
        game.globals.global_table = (u64(rng()) << 32) | rng();
        game.globals.vs_d = rng(), game.globals.ps_d = rng();
        game.Reset();
    }
    std::unique_ptr<u32[]> ring_memory(new u32[1u << 22]);
    NativeRing ring{ring_memory.get(), 1u << 22, 0};
    g_readable.push_back({reinterpret_cast<u64>(ring_memory.get()), reinterpret_cast<u64>(ring_memory.get() + (1u << 22))});
    if (blob) {
        g_readable.push_back({reinterpret_cast<u64>(game.res_mem.get()),
                              reinterpret_cast<u64>(game.res_mem.get()) + Game::kResBytes});
    }
    u64 native_packets = 0, pm4_packets = 0;
    u64 runs = 0, native_draws = 0, border_runs = 0, whole_draws = 0, classes[NumClasses] = {}, pm4_dwords = 0,
        native_dwords = 0;
    for (int c = 0; c < chunks && failures < 25; ++c) {
        const Chunk chunk = MakeChunk(world);
        const u32 count = u32(chunk.entries.size());
        // (a) the whole chunk: the executor's PM4 against the compare walk (shadow compare)
        if (blob) {
            const u32 context = u32(world.In(0, 1));
            WalkOut w;
            game.Reset();
            RunWalk(w, game.srender, game.gfx, context, chunk.list, count, false, nullptr);
            const std::vector<u32> pm4 = game.Execute(chunk.list, count, context);
            Decoder d;
            d.Run(pm4.data(), pm4.size());
            failures += d.bad;
            CheckExpected(w, d, c);
            whole_draws += w.draws.size();
            for (const Expected& e : w.draws) {
                ++classes[e.cls];
            }
        }
        // the native runs, as NativeSplit splits the chunk (border colour tables left to the executor)
        for (u32 a = 0; a < count;) {
            const auto eligible = [&](u32 i) {
                const u64 cmd = chunk.entries[i];
                return ClassOf(cmd) != NativeClass::None && !UsesBorderColorTable(Rd<u64>(cmd + 0x18));
            };
            const bool native = eligible(a);
            u32 b = a + 1;
            while (b < count && eligible(b) == native) {
                ++b;
            }
            if (!native) {
                for (u32 i = a; i < b; ++i) {
                    const u64 cmd = chunk.entries[i];
                    border_runs += ClassOf(cmd) != NativeClass::None; // eligible but for its border colour table
                }
                a = b;
                continue;
            }
            const u64 list = chunk.list + 16ull * a;
            const u32 context = 1;
            game.Reset();
            WalkOut expect, built;
            RunWalk(expect, game.srender, game.gfx, context, list, b - a, false, nullptr);
            RunWalk(built, game.srender, game.gfx, context, list, b - a, true, &ring);
            ++runs;
            native_draws += built.draws.size();
            native_dwords += built.stream.size();
            if (built.invalid || built.unsupported || built.draws.size() != b - a) {
                Fail("native run not built", c, 0, a, b - a, built.draws.size());
                a = b;
                continue;
            }
            Decoder decoded;
            decoded.Run(built.stream.data(), built.stream.size());
            native_packets += decoded.packets;
            failures += decoded.bad;
            CheckExpected(expect, decoded, c); // the emission round trip
            CheckRingOnly(decoded, reinterpret_cast<u64>(ring_memory.get()),
                          reinterpret_cast<u64>(ring_memory.get() + (1u << 22)), game.globals.global_table, c);
            if (blob) { // (b) against the executor on the same run
                const std::vector<u32> pm4 = game.Execute(list, b - a, context);
                pm4_dwords += pm4.size();
                Decoder g;
                g.Run(pm4.data(), pm4.size());
                pm4_packets += g.packets;
                failures += g.bad;
                CheckSame(expect, g, decoded, built, c);
            }
            a = b;
        }
    }
    char executor[64] = "";
    if (blob && native_draws) {
        std::snprintf(executor, sizeof executor, "; the executor's %.1f dwords, %.1f packets",
                      double(pm4_dwords) / double(native_draws), double(pm4_packets) / double(native_draws));
    }
    std::printf("%s: %d chunks (seed %u)%s; %llu native runs (%llu draws; per draw %.1f PM4 dwords, %.1f packets built%s), %llu "
                "native-class entries left to the executor for a border colour table; %llu whole-chunk draws "
                "(post %llu, clear %llu, mesh %llu, other %llu); %llu draws, %llu registers and %llu tables compared; "
                "ring-only (no global-table pointer) %llu native draws, %llu table pointers checked in the ring; "
                "%d failures\n",
                failures ? "FAILED" : "passed", chunks, seed,
                blob ? " against the game's executor 0xdbf170" : " (no blob: the walk only)", (unsigned long long)runs,
                (unsigned long long)native_draws, native_draws ? double(native_dwords) / double(native_draws) : 0.0,
                native_draws ? double(native_packets) / double(native_draws) : 0.0, executor, (unsigned long long)border_runs, (unsigned long long)whole_draws, (unsigned long long)classes[ClassPost],
                (unsigned long long)classes[ClassClear], (unsigned long long)classes[ClassMesh], (unsigned long long)classes[ClassOther],
                (unsigned long long)compared_draws, (unsigned long long)compared_regs,
                (unsigned long long)compared_tables, (unsigned long long)ring_only_draws,
                (unsigned long long)ring_pointers, failures);
    return failures ? 1 : 0;
}
