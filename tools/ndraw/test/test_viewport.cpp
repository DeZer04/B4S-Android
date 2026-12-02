// tools/ndraw/test/test_viewport.cpp: checks runtime/gpu/shim/bbport_ndraw_viewport.h against the game's own
// RT-set helper 0xdc02a0, run natively on x86-64 Linux from the blob that game_code.py extracts.
// Each sequence starts from a zeroed state record, as an executor chunk does. It then calls the helper with
// random RT-set records that have no render-target or depth slots, so only the viewport and scissor part runs.
// The records alternate between two addresses, so every call passes the helper's "same RT set" check, and
// some repeat the previous rects, which exercises the state record's copies. The register writes the helper
// emits (PM4 SET_CONTEXT_REG) must equal RectState::Apply's, in order and bit for bit. On x86 that includes
// the sign of a NaN guard band (0/0 for an empty viewport 0); ARM's default NaN is positive.
// usage: test_viewport <blob> [sequences] [seed]
#include "bbport_ndraw_viewport.h"
#include "game_code.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <random>
#include <utility>
#include <vector>

namespace {

using Writes = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

// The GfxContext's command buffer as the Gnm methods use it: +8 end, +0x10 cursor, +0x18 grow callback.
struct Dcb {
    std::uint64_t unused, end, cursor, grow, grow_arg;
};

Writes Decode(const std::uint32_t* words, std::size_t n) {
    Writes w;
    for (std::size_t k = 0; k < n;) {
        const std::uint32_t header = words[k];
        const std::uint32_t body = ((header >> 16) & 0x3fff) + 1;
        if (header >> 30 != 3 || ((header >> 8) & 0xff) != 0x69 || k + 1 + body > n) {
            std::fprintf(stderr, "unexpected packet %#010x\n", header);
            std::exit(1);
        }
        for (std::uint32_t j = 1; j < body; ++j) {
            w.emplace_back(words[k + 1] + j - 1, words[k + 1 + j]);
        }
        k += 1 + body;
    }
    return w;
}

void Rect(std::mt19937& rng, std::int32_t* r, int w, int h) {
    const auto in = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    const int kind = in(0, 99);
    if (kind < 30) {
        r[0] = 0, r[1] = 0, r[2] = w, r[3] = h;
    } else if (kind < 40) {
        r[0] = r[1] = r[2] = r[3] = 0;
    } else if (kind < 55) { // outside the target or inverted
        for (int i = 0; i < 4; ++i) {
            r[i] = in(-300, (i & 1 ? h : w) + 300);
        }
    } else {
        r[0] = in(0, w), r[1] = in(0, h);
        r[2] = in(r[0], w + 64), r[3] = in(r[1], h + 64);
    }
}

void Record(std::mt19937& rng, BbNdraw::RtSetRects& r) {
    const auto in = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    static constexpr int kSizes[5][2] = {{1920, 1080}, {960, 540}, {480, 270}, {1024, 1024}, {256, 256}};
    int w, h;
    if (in(0, 9) < 7) {
        const int k = in(0, 4);
        w = kSizes[k][0], h = kSizes[k][1];
    } else {
        w = in(1, 4096), h = in(1, 4096);
    }
    std::memset(&r, 0, sizeof r);
    r.flags = in(0, 1) ? 0x200 : 0;
    if (in(0, 4) == 0) {
        r.flags |= std::uint32_t(rng()) & ~0x200u;
    }
    for (int i = 0; i < 4; ++i) {
        Rect(rng, r.viewports[i], w, h);
        if (in(0, 1)) {
            Rect(rng, r.scissors[i], w, h);
        }
    }
    r.viewport_count = std::uint32_t(in(0, 4));
    Rect(rng, r.viewport, w, h);
    r.scissor_count = std::uint32_t(in(0, 4));
    if (in(0, 1)) {
        Rect(rng, r.scissor, w, h);
    }
    r.width = std::uint16_t(w), r.height = std::uint16_t(h);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <blob> [sequences] [seed]\n", argv[0]);
        return 2;
    }
    std::uint8_t* image = GameCode::Map(argv[1]);
    const int sequences = argc > 2 ? std::atoi(argv[2]) : 2000;
    std::mt19937 rng(argc > 3 ? std::uint32_t(std::atoi(argv[3])) : 1u);
    using RtSet = void (*)(void* self, void* state, void* record);
    const auto rtset = reinterpret_cast<RtSet>(image + 0xdc02a0);

    alignas(64) static std::uint8_t state[0x2278];
    alignas(64) static std::uint8_t records[2][0x100];
    static std::uint32_t buffer[0x10000];
    Dcb dcb{};
    std::uint64_t calls = 0, writes = 0, viewport_calls = 0, scissor_calls = 0, nan_guard = 0, bad = 0;
    for (int s = 0; s < sequences; ++s) {
        std::memset(state, 0, sizeof state);
        const std::uint64_t dcb_address = reinterpret_cast<std::uint64_t>(&dcb);
        std::memcpy(state + 8, &dcb_address, 8);
        BbNdraw::RectState mine;
        BbNdraw::RtSetRects rects{};
        const int n = std::uniform_int_distribution<int>(1, 12)(rng);
        for (int c = 0; c < n; ++c) {
            if (c == 0 || std::uniform_int_distribution<int>(0, 3)(rng)) {
                Record(rng, rects); // else the previous rects again, at the other address
            }
            std::uint8_t* record = records[c & 1];
            std::memset(record, 0, sizeof records[0]);
            std::memcpy(record + BbNdraw::RtSetRectsOffset, &rects, sizeof rects);
            dcb.end = reinterpret_cast<std::uint64_t>(buffer + std::size(buffer));
            dcb.cursor = reinterpret_cast<std::uint64_t>(buffer);
            rtset(nullptr, state, record);
            const Writes game = Decode(buffer, (dcb.cursor - reinterpret_cast<std::uint64_t>(buffer)) / 4);
            Writes ours;
            mine.Apply(rects, [&](std::uint32_t reg, std::uint32_t value) { ours.emplace_back(reg, value); });
            ++calls;
            writes += game.size();
            bool vp = false, sc = false;
            for (const auto& [reg, value] : game) {
                vp |= reg == 0x206;
                sc |= reg >= 0x94 && reg < 0x9c;
                nan_guard += (reg == 0x2fa || reg == 0x2fc) && (value & 0x7f800000) == 0x7f800000 && (value & 0x7fffff);
            }
            viewport_calls += vp;
            scissor_calls += sc;
            if (game != ours) {
                if (++bad <= 5) {
                    std::printf("FAIL sequence %d call %d (flags %#x, count %u, size %ux%u): game %zu writes, ours %zu\n",
                                s, c, rects.flags, rects.viewport_count, rects.width, rects.height, game.size(),
                                ours.size());
                    for (std::size_t i = 0; i < std::max(game.size(), ours.size()); ++i) {
                        const auto g = i < game.size() ? game[i] : std::make_pair(0u, 0u);
                        const auto o = i < ours.size() ? ours[i] : std::make_pair(0u, 0u);
                        std::printf("  %s %#05x=%#010x  %#05x=%#010x\n", g == o ? " " : "!", g.first, g.second,
                                    o.first, o.second);
                    }
                }
            }
        }
    }
    std::printf("%s: %llu calls of 0xdc02a0 in %d sequences, %llu register writes (viewports written in %llu "
                "calls, scissors in %llu, NaN guard bands %llu); %llu calls differ\n",
                bad ? "FAILED" : "passed", (unsigned long long)calls, sequences, (unsigned long long)writes,
                (unsigned long long)viewport_calls, (unsigned long long)scissor_calls, (unsigned long long)nan_guard,
                (unsigned long long)bad);
    return bad ? 1 : 0;
}
