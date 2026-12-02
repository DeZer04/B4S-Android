// tools/ndraw/test/test_lcue.cpp: checks runtime/gpu/shim/bbport_ndraw_lcue.h against the game's own Gnmx LCUE
// (the shader and resource setters and preDraw 0xeee100, VS + PS path), run natively on x86-64 Linux from the
// blob game_code.py extracts.
// Random shaders (Gnmx VsShader/PsShader structs with input and export semantics), random InputResourceOffsets
// tables (slots unused, in user SGPRs or in the table) and random draws: per draw both shaders are set (from
// small pools, so they repeat), then a few resource setter calls, then preDraw, as the executor does. After
// each preDraw the command buffer the game wrote must equal the one the transcription's Out writes in the same
// PM4 form, and the resource buffer must hold the same bytes. The game's sceGnmSetVsShader/SetPsShader imports
// are stubs writing a NOP of the size the thunks reserve; memcpy is the host's.
// usage: test_lcue <blob> [sequences] [seed]
#include "bbport_ndraw_lcue.h"
#include "game_code.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

namespace {

constexpr std::uint32_t kStageBase[7] = {0x2e40, 0x2c0c, 0x2c4c, 0x2c8c, 0x2ccc, 0x2d0c, 0x2d4c}; // 0x11153d0

extern "C" int StubSetVsShader(std::uint32_t* cmd, std::uint32_t dwords, const std::uint32_t* regs,
                               std::uint32_t modifier) {
    std::memset(cmd, 0, 4 * dwords);
    cmd[0] = 0xC0001000u | ((dwords - 2) << 16);
    cmd[1] = 0x44485356; // 'VSHD'
    const std::uint64_t r = reinterpret_cast<std::uint64_t>(regs);
    cmd[2] = std::uint32_t(r), cmd[3] = std::uint32_t(r >> 32), cmd[4] = modifier;
    return 0;
}
extern "C" int StubSetPsShader(std::uint32_t* cmd, std::uint32_t dwords, const std::uint32_t* regs) {
    std::memset(cmd, 0, 4 * dwords);
    cmd[0] = 0xC0001000u | ((dwords - 2) << 16);
    cmd[1] = 0x44485350; // 'PSHD'
    const std::uint64_t r = reinterpret_cast<std::uint64_t>(regs);
    cmd[2] = std::uint32_t(r), cmd[3] = std::uint32_t(r >> 32);
    return 0;
}
extern "C" void StubStackFail() {
    std::fprintf(stderr, "__stack_chk_fail\n");
    std::abort();
}

// The transcription's output in the game's PM4 form.
struct Out {
    std::vector<std::uint32_t> dcb;
    std::uint8_t* resources;     // the mirror of the game's resource buffer
    std::uint64_t base, cursor;  // the game's resource buffer address and this cursor (same offsets)
    void VsShader(std::uint64_t regs, std::uint32_t modifier) {
        std::uint32_t c[0x1d];
        StubSetVsShader(c, 0x1d, reinterpret_cast<const std::uint32_t*>(regs), modifier);
        dcb.insert(dcb.end(), c, c + 0x1d);
    }
    void PsShader(std::uint64_t regs) {
        std::uint32_t c[0x28];
        StubSetPsShader(c, 0x28, reinterpret_cast<const std::uint32_t*>(regs));
        dcb.insert(dcb.end(), c, c + 0x28);
    }
    void Prefetch(std::uint64_t address, std::uint32_t size) {
        dcb.insert(dcb.end(), {0xc0055000u, 0x60000000u, std::uint32_t(address), std::uint32_t(address >> 32), 0x3022cu,
                               0u, (size & 0x1fffff) | 0x28200000u});
    }
    void UserData(std::uint32_t stage, std::uint32_t sgpr, const std::uint32_t* v, std::uint32_t n, bool region) {
        const std::uint32_t reg = kStageBase[stage] + sgpr - 0x2c00;
        if (region) {
            dcb.insert(dcb.end(), {0xc0001000u, 0x6875000du, 0xc0007600u | (n << 16), reg});
        } else {
            dcb.insert(dcb.end(), {0xc0027600u, reg});
        }
        dcb.insert(dcb.end(), v, v + n);
    }
    std::uint64_t Table(std::uint32_t, const std::uint32_t* dwords, std::uint32_t n) {
        const std::uint64_t at = cursor;
        std::memcpy(resources + (at - base), dwords, 4ull * n);
        cursor += 4ull * n;
        return at;
    }
    void PsInputs(const std::uint32_t* v, std::uint32_t n) {
        dcb.insert(dcb.end(), {0xc0006900u | (n << 16), 0x191u});
        dcb.insert(dcb.end(), v, v + n);
    }
};

struct Dcb { // the GfxContext's command buffer: +8 end, +0x10 cursor, +0x18 grow callback, +0x20 its argument, +0x28 flags
    std::uint64_t unused, end, cursor, grow, grow_arg, flags;
};

template <typename T>
void W(std::uint64_t a, T v) {
    std::memcpy(reinterpret_cast<void*>(a), &v, sizeof v);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <blob> [sequences] [seed]\n", argv[0]);
        return 2;
    }
    std::uint8_t* image = GameCode::Map(argv[1]);
    GameCode::GotSet(image, 0x13fc6d8, reinterpret_cast<const void*>(&std::memcpy));
    GameCode::GotSet(image, 0x13fc6e8, reinterpret_cast<const void*>(&StubStackFail));
    GameCode::GotSet(image, 0x13fd3f0, reinterpret_cast<const void*>(&StubSetPsShader));
    GameCode::GotSet(image, 0x13fd3f8, reinterpret_cast<const void*>(&StubSetVsShader));
    using SetVs = void (*)(void* cue, std::uint64_t vs, std::uint32_t modifier, std::uint64_t fetch, std::uint64_t iro);
    using SetPs = void (*)(void* cue, std::uint64_t ps, std::uint64_t iro);
    using SetRes = void (*)(void* cue, std::uint32_t stage, std::uint32_t slot, std::uint32_t count, const void* d);
    using PreDraw = void (*)(void* cue);
    const auto set_vs = reinterpret_cast<SetVs>(image + 0xeef550);
    const auto set_ps = reinterpret_cast<SetPs>(image + 0xeef5a0);
    const SetRes setters[4] = {reinterpret_cast<SetRes>(image + 0xeef880), reinterpret_cast<SetRes>(image + 0xeef9f0),
                               reinterpret_cast<SetRes>(image + 0xeef620), reinterpret_cast<SetRes>(image + 0xeef750)};
    const auto pre_draw = reinterpret_cast<PreDraw>(image + 0xeee100);

    const int sequences = argc > 2 ? std::atoi(argv[2]) : 300;
    std::mt19937 rng(argc > 3 ? std::uint32_t(std::atoi(argv[3])) : 1u);
    const auto in = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };

    static std::uint8_t cue_mem[0x10000];
    static std::uint32_t dcb_words[0x4000];
    static std::uint8_t res_game[1 << 20], res_ours[1 << 20];
    static std::uint8_t objects[1 << 16];
    Dcb dcb{};
    std::uint64_t draws = 0, words = 0, user_data = 0, tables = 0, bad = 0;
    for (int s = 0; s < sequences && bad < 5; ++s) {
        std::memset(cue_mem, 0, sizeof cue_mem);
        const std::uint64_t cue = reinterpret_cast<std::uint64_t>(cue_mem);
        W<std::uint64_t>(cue + 0x60, reinterpret_cast<std::uint64_t>(&dcb));
        const std::uint64_t rbase = reinterpret_cast<std::uint64_t>(res_game);
        W<std::uint64_t>(cue + 8, rbase);
        BbNdraw::Lcue::Globals g;
        g.prefetch = in(0, 1);
        g.global_table = (std::uint64_t(rng()) << 32) | rng();
        g.vs_d = rng(), g.vs_e = rng(), g.ps_d = rng(), g.ps_e = rng();
        g.f0 = std::uint16_t(rng()), g.f1 = std::uint16_t(rng());
        W<std::uint8_t>(cue + 0x50, g.prefetch);
        W<std::uint64_t>(cue + 0x58, g.global_table);
        W<std::uint32_t>(cue + 0xc0c0, g.vs_d), W<std::uint32_t>(cue + 0xc0e0, g.vs_e);
        W<std::uint32_t>(cue + 0xc0bc, g.ps_d), W<std::uint32_t>(cue + 0xc0dc, g.ps_e);
        W<std::uint16_t>(cue + 0xc558, g.f0), W<std::uint16_t>(cue + 0xc55a, g.f1);
        // Objects: 3 VS, 3 PS, 6 InputResourceOffsets tables (0xdc bytes each).
        std::memset(objects, 0, sizeof objects);
        const std::uint64_t obj = reinterpret_cast<std::uint64_t>(objects);
        std::uint64_t vs[3], ps[4], iro[6];
        for (int k = 0; k < 3; ++k) {
            vs[k] = obj + 0x100 * k, ps[k] = obj + 0x400 + 0x100 * k;
            for (const std::uint64_t sh : {vs[k], ps[k]}) {
                W<std::uint32_t>(sh, (rng() & 0x7fffff) | (std::uint32_t(in(0, 8)) << 24));
                W<std::uint16_t>(sh + 4, in(0, 3) ? 0 : std::uint16_t(in(1, 8)));
                W<std::uint32_t>(sh + 8, rng());
                W<std::uint32_t>(sh + 0xc, rng() & 0xff);
                for (int b = 0x10; b < 0x100; b += 4) {
                    if (b != 0x24 && b != 0x38) {
                        W<std::uint32_t>(sh + b, rng());
                    }
                }
            }
            W<std::uint8_t>(vs[k] + 0x24, std::uint8_t(in(0, 4)));
            W<std::uint8_t>(vs[k] + 0x25, std::uint8_t(in(0, 8)));
            W<std::uint8_t>(ps[k] + 0x38, std::uint8_t(in(0, 8)));
            // a few PS input semantics that match VS exports
            const std::uint64_t exports = vs[k] + 4ull * (objects[vs[k] - obj + 3] + objects[vs[k] - obj + 0x24]) + 0x28;
            const std::uint64_t inputs = ps[k] + 4ull * objects[ps[k] - obj + 3] + 0x3c;
            for (int i = 0; i < 4; ++i) {
                if (in(0, 1)) {
                    W<std::uint8_t>(inputs + 2 * i, *reinterpret_cast<std::uint8_t*>(exports + 2 * in(0, 3)));
                }
            }
        }
        ps[3] = 0;
        for (int k = 0; k < 6; ++k) {
            iro[k] = obj + 0x800 + 0x100 * k;
            const std::uint32_t n = std::uint32_t(in(32, 400));
            W<std::uint16_t>(iro[k], std::uint16_t(n));
            for (int b = 4; b < 0x10; ++b) {
                W<std::uint8_t>(iro[k] + b, in(0, 2) ? 0xff : std::uint8_t(in(0, 14)));
            }
            for (int f = 0x16; f <= 0x20; f += 2) {
                W<std::uint16_t>(iro[k] + f, std::uint16_t(in(0, int(n) - 1)));
            }
            for (int e = 0x22; e < 0xdc; e += 2) {
                const int kind = in(0, 9);
                W<std::uint16_t>(iro[k] + e, kind < 4 ? 0xffff
                                             : kind == 4 ? std::uint16_t(0x8000 | in(0, 15))
                                                         : std::uint16_t(in(0, int(n) - 8)));
            }
        }
        BbNdraw::Lcue ours;
        std::uint64_t res_cursor = rbase;
        const int n_draws = in(1, 20);
        for (int d = 0; d < n_draws; ++d) {
            dcb.end = reinterpret_cast<std::uint64_t>(dcb_words + 0x4000);
            dcb.cursor = reinterpret_cast<std::uint64_t>(dcb_words);
            Out out{{}, res_ours, rbase, res_cursor};
            const std::uint64_t v = vs[in(0, 2)], p = ps[in(0, 3)];
            const std::uint64_t vi = iro[in(0, 5)], pi = iro[in(0, 5)];
            const std::uint64_t fetch = (std::uint64_t(rng()) << 8) | 0x7000000000ull;
            const std::uint32_t modifier = rng();
            set_vs(cue_mem + 0, v, modifier, fetch, vi); // rdi = the CUE (GfxContext +0x2c8)
            ours.SetVsShader(v, modifier, fetch, vi);
            set_ps(cue_mem, p, pi);
            ours.SetPsShader(p, pi);
            const int calls = in(0, 8);
            for (int c = 0; c < calls; ++c) {
                const int kind = in(0, 3);
                const std::uint32_t stage = in(0, 3) ? 1 + in(0, 1) : (kind == 3 ? 2 : 1);
                const std::uint32_t count = std::uint32_t(in(1, 3));
                const std::uint32_t slot = std::uint32_t(in(0, (kind == 2 ? 20 : 16) - int(count)));
                std::uint32_t desc[3 * 8];
                for (auto& w : desc) {
                    w = rng();
                }
                setters[kind](cue_mem, stage, slot, count, desc);
                switch (kind) {
                case 0: ours.SetTextures(out, stage, slot, count, desc); break;
                case 1: ours.SetSamplers(out, stage, slot, count, desc); break;
                case 2: ours.SetConstantBuffers(out, stage, slot, count, desc); break;
                default: ours.SetVertexBuffers(out, stage, slot, count, desc); break;
                }
            }
            pre_draw(cue_mem);
            ours.PreDraw(out, g);
            ++draws;
            const std::uint64_t game_end = *reinterpret_cast<std::uint64_t*>(cue + 8);
            const std::size_t n = (dcb.cursor - reinterpret_cast<std::uint64_t>(dcb_words)) / 4;
            words += n;
            for (std::size_t i = 0; i < out.dcb.size();) { // SET_SH_REG packets (user data)
                const std::uint32_t h = out.dcb[i];
                user_data += ((h >> 8) & 0xff) == 0x76;
                i += 2 + ((h >> 16) & 0x3fff);
            }
            tables += out.cursor != res_cursor;
            const bool same_dcb = n == out.dcb.size() && !std::memcmp(dcb_words, out.dcb.data(), 4 * n);
            const bool same_res = game_end == out.cursor &&
                                  !std::memcmp(res_game + (res_cursor - rbase), res_ours + (res_cursor - rbase),
                                               game_end - res_cursor);
            if (!same_dcb || !same_res) {
                if (++bad <= 5) {
                    std::printf("FAIL sequence %d draw %d: command buffer %s (game %zu dwords, ours %zu), resource buffer "
                                "%s (game +%#llx, ours +%#llx)\n",
                                s, d, same_dcb ? "same" : "differs", n, out.dcb.size(), same_res ? "same" : "differs",
                                (unsigned long long)(game_end - rbase), (unsigned long long)(out.cursor - rbase));
                    for (std::size_t i = 0; i < std::max(n, out.dcb.size()) && i < 80; ++i) {
                        const std::uint32_t a = i < n ? dcb_words[i] : 0, b = i < out.dcb.size() ? out.dcb[i] : 0;
                        std::printf("  %s %3zu %#010x %#010x\n", a == b ? " " : "!", i, a, b);
                    }
                }
            }
            res_cursor = game_end;
        }
    }
    // The VB V# builder 0xee5e80 (address, format word, stride byte, records) against VertexSharp.
    using VSharp = void (*)(std::uint32_t* v, std::uint64_t address, std::uint32_t format, std::uint32_t stride,
                            std::uint32_t records);
    const auto vsharp = reinterpret_cast<VSharp>(image + 0xee5e80);
    std::uint64_t vsharp_bad = 0;
    for (int i = 0; i < 200000; ++i) {
        const std::uint64_t address = (std::uint64_t(rng()) << 32) | rng();
        const std::uint32_t format = in(0, 3) ? (rng() & 0xffff) : rng(), stride = rng() & 0x3ff, records = rng();
        std::uint32_t game[4], v[4];
        vsharp(game, address, format, stride, records);
        BbNdraw::VertexSharp(v, address, format, stride, records);
        if (std::memcmp(game, v, 16) && ++vsharp_bad <= 3) {
            std::printf("FAIL VB V#: address %#llx format %#x stride %u: game %08x %08x %08x %08x, ours %08x %08x %08x %08x\n",
                        (unsigned long long)address, format, stride, game[0], game[1], game[2], game[3], v[0], v[1], v[2],
                        v[3]);
        }
    }
    bad += vsharp_bad;
    std::printf("VB V#: 200000 random inputs, %llu differ\n", (unsigned long long)vsharp_bad);
    std::printf("%s: %llu draws in %d sequences (preDraw and the setters of the game against bbport_ndraw_lcue.h), "
                "%llu command-buffer dwords, %llu user-data writes, %llu table copies; %llu draws differ\n",
                bad ? "FAILED" : "passed", (unsigned long long)draws, sequences, (unsigned long long)words,
                (unsigned long long)user_data, (unsigned long long)tables, (unsigned long long)bad);
    return bad ? 1 : 0;
}
