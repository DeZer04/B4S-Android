// SPDX-License-Identifier: GPL-2.0-or-later
// B4S (docs/research/cpu-per-draw-plan.md §3.1): build with clang++ -O2 -std=c++20 on any host and run.
// Host model of B4S_STREAM_REUSE_SLOTS: the slot functions (copied from buffer_cache.h) and the B4S_CRUMB_EVERY rule.
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>
using u64 = uint64_t; using u32 = uint32_t;
static size_t SlotOld(u64 a, u32 s) { return ((a >> 4) ^ (a >> 13) ^ (u64(s) << 3)) % 256; }
static size_t SlotNew(u64 a, u32 s, u64 mask) { return size_t(((a ^ (u64(s) << 44)) * 0x9E3779B97F4A7C15ull) >> 40) & mask; }
static bool Wanted(u32 id, bool after, u32 every) { if (every <= 1) return true; const u32 at = (id - 1) % every; return after ? at == every - 1 : at == 0; }
struct E { u64 a = 0; u32 s = 0; u64 ep = 0; };
// A window: D draws, each binds B ranges; a share of them repeats ranges bound earlier in the window
// (shared constants), the rest are new per-draw ranges allocated sequentially from a ring.
static void Run(u32 slots, int draws, int per_draw, double repeat, unsigned seed, u64& made, u64& reused, u64& lost) {
    std::mt19937_64 rng(seed);
    std::vector<E> memo(slots); const u64 mask = slots - 1; u64 ep = 1; u64 ring = 0x1f4000000ull;
    std::vector<std::pair<u64,u32>> seen;
    std::uniform_real_distribution<double> uni(0, 1);
    const u32 sizes[] = {64, 128, 192, 256, 512, 864, 1024, 2048};
    for (int d = 0; d < draws; ++d) for (int b = 0; b < per_draw; ++b) {
        u64 a; u32 s;
        if (!seen.empty() && uni(rng) < repeat) { auto& p = seen[rng() % seen.size()]; a = p.first; s = p.second; }
        else { s = sizes[rng() % 8]; a = ring; ring += (s + 255) & ~255ull; seen.push_back({a, s}); }
        E& e = memo[slots == 256 ? SlotOld(a, s) : SlotNew(a, s, mask)];
        if (e.ep == ep && e.a == a && e.s == s) { ++reused; continue; }
        if (e.ep == ep) ++lost;
        e = {a, s, ep}; ++made;
    }
}
int main() {
    for (u32 slots : {256u, 1024u, 2048u, 4096u}) {
        u64 made = 0, reused = 0, lost = 0;
        for (unsigned w = 0; w < 200; ++w) Run(slots, 60, 13, 0.72, w, made, reused, lost);
        std::printf("slots %4u: made %6llu reused %6llu (%.1f %%) lost-to-another-range %6llu\n", slots,
                    (unsigned long long)made, (unsigned long long)reused, 100.0 * reused / (made + reused), (unsigned long long)lost);
    }
    int ok = 1; for (u32 every : {1u, 16u}) for (u32 id = 1; id <= 64; ++id) {
        const bool b = Wanted(id, false, every), a = Wanted(id, true, every);
        if (every == 1 && !(a && b)) ok = 0;
        if (every == 16 && (b != ((id - 1) % 16 == 0) || a != ((id - 1) % 16 == 15))) ok = 0;
    }
    std::printf("crumb rule %s\n", ok ? "ok" : "BROKEN");
}
