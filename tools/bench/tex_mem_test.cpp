// B4S-Android: host test of the B4S_TEX_MEM policy and level mapping (runtime/gpu/shadps4/video_core/
// texture_cache/tex_mem.h; docs/research/mali-texture-memory.md): which levels a texture leaves out, and how a
// view or barrier range in guest levels lands on the levels the Vulkan image keeps. Run tex_mem_test.sh.
// Build: c++ -std=c++20 -I runtime/gpu/shadps4 tools/bench/tex_mem_test.cpp
#include <cstdio>
#include <cstdlib>
#include "video_core/texture_cache/tex_mem.h"

using namespace VideoCore::TexMem;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);                             \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static u32 MipSide(u32 side, u32 level) {
    return std::max(side >> level, 1u);
}

int main() {
    // The default policy (MIN 1024, CAP 1024) on the sizes in the Mali tester's log.
    CHECK(SkipLevels(512, 512, 10, 1024, 1024) == 0);
    CHECK(SkipLevels(1024, 1024, 1, 1024, 1024) == 0);   // no mip chain: nothing to drop
    CHECK(SkipLevels(4096, 2048, 1, 1024, 1024) == 0);   // single-level BC3 atlases stay
    CHECK(SkipLevels(1024, 1024, 8, 1024, 1024) == 1);   // BC7 1024 m8 -> 512
    CHECK(SkipLevels(1024, 1024, 10, 1024, 1024) == 1);  // BC1/BC5 1024 m10 -> 512
    CHECK(SkipLevels(1024, 512, 10, 1024, 1024) == 1);   // BC5 1024x512 -> 512x256
    CHECK(SkipLevels(2048, 2048, 11, 1024, 1024) == 1);  // -> 1024
    CHECK(SkipLevels(2048, 1024, 8, 1024, 1024) == 1);   // -> 1024x512
    CHECK(SkipLevels(4096, 4096, 12, 1024, 1024) == 2);  // -> 1024
    CHECK(SkipLevels(4096, 1024, 13, 1024, 1024) == 2);  // -> 1024x256
    CHECK(SkipLevels(1024, 1024, 2, 1024, 1024) == 1);   // keeps one level
    CHECK(SkipLevels(4096, 4096, 2, 1024, 1024) == 1);   // keeps one level, whatever CAP says
    CHECK(SkipLevels(4096, 4096, 3, 1024, 1024) == 2);
    CHECK(SkipLevels(4096, 4096, 12, 1024, 2048) == 1);  // B4S_TEX_MEM_CAP=2048: one level only
    CHECK(SkipLevels(1024, 1024, 10, 2048, 2048) == 0);  // B4S_TEX_MEM_MIN=2048
    CHECK(SkipLevels(2048, 2048, 11, 1024, 512) == 2);   // B4S_TEX_MEM_CAP=512
    CHECK(SkipLevels(1000, 600, 10, 1000, 1024) == 1);   // not a power of two
    CHECK(SkipLevels(1024, 1024, 10, 0, 1024) == 0);

    // Every skip leaves at least one level, and the kept levels have the guest's sizes:
    // host level h of a top level of side >> s is guest level s + h.
    for (u32 side : {1000u, 1024u, 1500u, 2048u, 4096u, 8192u}) {
        for (u32 levels = 1; levels <= 14; ++levels) {
            for (u32 cap : {256u, 512u, 1024u, 2048u}) {
                const u32 s = SkipLevels(side, side / 2, levels, 1024, cap);
                CHECK(s < levels || levels == 0);
                const u32 host_side = std::max(side >> s, 1u);
                for (u32 h = 0; h + s < levels; ++h) {
                    CHECK(MipSide(host_side, h) == MipSide(side, s + h));
                }
            }
        }
    }

    // View / barrier ranges: guest [base, base + count) -> host, skip 1 of 10 levels (9 left).
    auto eq = [](LevelRange r, u32 base, u32 count) { return r.base == base && r.count == count; };
    CHECK(eq(HostLevelRange(0, 10, 1, 9), 0, 9));  // the whole chain
    CHECK(eq(HostLevelRange(0, 1, 1, 9), 0, 1));   // level 0 alone: the largest kept (guest 1)
    CHECK(eq(HostLevelRange(1, 1, 1, 9), 0, 1));   // guest level 1 = host 0
    CHECK(eq(HostLevelRange(2, 3, 1, 9), 1, 3));   // guest 2..4 = host 1..3
    CHECK(eq(HostLevelRange(0, 3, 1, 9), 0, 2));   // guest 0..2 = host 0..1
    CHECK(eq(HostLevelRange(9, 1, 1, 9), 8, 1));   // the last level
    CHECK(eq(HostLevelRange(9, 5, 1, 9), 8, 1));   // a range past the end is clamped
    CHECK(eq(HostLevelRange(12, 1, 1, 9), 8, 1));
    CHECK(eq(HostLevelRange(0, 0, 1, 9), 0, 1));   // a zero count reads as one level
    // skip 2 of 12 (4096 -> 1024): 10 left.
    CHECK(eq(HostLevelRange(0, 12, 2, 10), 0, 10));
    CHECK(eq(HostLevelRange(1, 1, 2, 10), 0, 1));
    CHECK(eq(HostLevelRange(1, 4, 2, 10), 0, 3));  // guest 1..4 = host 0..2
    CHECK(eq(HostLevelRange(3, 9, 2, 10), 1, 9));
    // skip 0 is the identity within the image.
    for (u32 base = 0; base < 10; ++base) {
        for (u32 count = 1; base + count <= 10; ++count) {
            CHECK(eq(HostLevelRange(base, count, 0, 10), base, count));
        }
    }
    // Every mapped range lies inside the host image.
    for (u32 skip = 1; skip < 4; ++skip) {
        const u32 host_levels = 12 - skip;
        for (u32 base = 0; base < 16; ++base) {
            for (u32 count = 0; count < 16; ++count) {
                const auto r = HostLevelRange(base, count, skip, host_levels);
                CHECK(r.count >= 1 && r.base + r.count <= host_levels);
            }
        }
    }

    // Minimum LOD (absolute levels): never below 0, one level lower per level left out.
    CHECK(HostMinLod(0.0f, 1) == 0.0f);
    CHECK(HostMinLod(0.5f, 1) == 0.0f);
    CHECK(HostMinLod(2.5f, 1) == 1.5f);
    CHECK(HostMinLod(3.0f, 2) == 1.0f);

    if (failures == 0) {
        std::printf("tex_mem: all checks passed\n");
    }
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
