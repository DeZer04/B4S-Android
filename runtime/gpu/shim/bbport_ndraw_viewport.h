// B4S nDraw native front end: the viewport and scissor registers the game's RT-set helper writes
// (docs/research/ndraw-native-design.md §12). Header-only and free of renderer types, so that
// tools/ndraw/test/test_viewport.cpp can check it against the game's own x86 code (rtset_emu.py runs
// 0xdc02a0 in unicorn and records the registers it emits).
//
// 0xdc02a0, after the render target and depth slots (verified in the disassembly):
//   - The rects come from the RT-set record. If flags (+0x28) bit 9 is set, there is one viewport rect (+0x70)
//     and one scissor rect (+0xc4), and the viewport count is 1. Otherwise there are four of each (+0x2c and
//     +0x80), and the viewport count is +0x6c. Rects are int x0, y0, x1, y1. The target size is +0xd4 (u16 w, h).
//   - Each of the four viewport rects is clamped to [0, w] x [0, h]. An inverted axis becomes 0, 0. The rect
//     is then compared with the state record's copy (+0xa8 + 16i). The copy is updated for all four, but only a
//     change below the count makes the viewports dirty.
//   - When dirty, 0xdc0870 writes viewports 0 .. count-1 (viewport 0 even when the count is 0):
//     PA_SC_VPORT_ZMIN/ZMAX 0xb4 + 2i = 0, 1 and PA_CL_VPORT_* 0x10f + 6i = w/2, x0 + w/2, -h/2, y0 + h/2, 1, 0
//     (0xee91b0). It then writes PA_CL_VTE_CNTL 0x206 = 0x43f (0xeeaab0/0xeeaac0, 0xee9390) and
//     PA_SU_HARDWARE_SCREEN_OFFSET 0x8d from viewport 0's centre in 16-pixel units (0xee7ca0). Next come the
//     guard band PA_CL_GB_VERT/HORZ_CLIP_ADJ 0x2fa/0x2fc (0xee7d20) and DISC_ADJ 0x2fb/0x2fd = 1 (0xee7da0).
//   - Each scissor rect is intersected with viewport rect i from the state record. An inverted axis becomes
//     0, 0, and an empty result (equal to the zero rect at 0x1519000) means the whole viewport rect. The rect is
//     written only when it differs from the state record's copy (+0xe8 + 16i): PA_SC_VPORT_SCISSOR_i_TL/BR
//     0x94 + 2i, 15-bit fields, TL bit 31 (window offset disable) set (0xee92a0 with 0 as its last argument).
// The float math is in the x86 code's order, one rounding per operation (no contraction), so the values
// are bit-exact.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace BbNdraw {

// The RT-set record from +0x28 to +0xd8.
struct RtSetRects {
    std::uint32_t flags;             // +0x28: bit 9: one viewport and one scissor rect
    std::int32_t viewports[4][4];    // +0x2c
    std::uint32_t viewport_count;    // +0x6c
    std::int32_t viewport[4];        // +0x70
    std::int32_t scissors[4][4];     // +0x80
    std::uint32_t scissor_count;     // +0xc0 (not read by 0xdc02a0)
    std::int32_t scissor[4];         // +0xc4
    std::uint16_t width, height;     // +0xd4
};
static_assert(sizeof(RtSetRects) == 0xb0, "RT-set record +0x28..+0xd8");
constexpr std::uint32_t RtSetRectsOffset = 0x28;

// The state record's rect copies (zero at the start of each chunk, like the rest of the record).
struct RectState {
    std::int32_t viewport[4][4] = {}; // +0xa8: the clamped viewport rects
    std::int32_t scissor[4][4] = {};  // +0xe8: the scissor rects last written

    // set(context register offset, value) for each register write, in the game's order.
    template <typename Set>
    void Apply(const RtSetRects& r, Set&& set) {
        std::int32_t vp[4][4] = {}, sc[4][4] = {};
        std::uint32_t count = 1;
        if (r.flags & 0x200) {
            std::memcpy(vp[0], r.viewport, 16);
            std::memcpy(sc[0], r.scissor, 16);
        } else {
            std::memcpy(vp, r.viewports, sizeof vp);
            std::memcpy(sc, r.scissors, sizeof sc);
            count = r.viewport_count;
        }
        bool dirty = false;
        for (std::uint32_t i = 0; i < 4; ++i) {
            std::int32_t* v = vp[i];
            v[0] = std::max(v[0], 0);
            v[1] = std::max(v[1], 0);
            v[2] = std::min<std::int32_t>(v[2], r.width);
            v[3] = std::min<std::int32_t>(v[3], r.height);
            if (v[0] > v[2]) {
                v[0] = v[2] = 0;
            }
            if (v[1] > v[3]) {
                v[1] = v[3] = 0;
            }
            if (std::memcmp(v, viewport[i], 16)) {
                std::memcpy(viewport[i], v, 16);
                dirty |= i < count;
            }
        }
        if (dirty) {
            Viewports(vp, count, set);
        }
        for (std::uint32_t i = 0; i < 4; ++i) {
            const std::int32_t* v = viewport[i];
            std::int32_t s[4] = {std::max(sc[i][0], v[0]), std::max(sc[i][1], v[1]), std::min(sc[i][2], v[2]),
                                 std::min(sc[i][3], v[3])};
            if (s[0] > s[2]) {
                s[0] = s[2] = 0;
            }
            if (s[1] > s[3]) {
                s[1] = s[3] = 0;
            }
            if (!(s[0] | s[1] | s[2] | s[3])) {
                std::memcpy(s, v, 16);
            }
            if (std::memcmp(s, scissor[i], 16)) {
                std::memcpy(scissor[i], s, 16);
                set(0x94 + 2 * i, std::uint32_t(s[0] & 0x7fff) | (std::uint32_t(s[1] & 0x7fff) << 16) | 0x80000000u);
                set(0x95 + 2 * i, std::uint32_t(s[2] & 0x7fff) | (std::uint32_t(s[3] & 0x7fff) << 16));
            }
        }
    }

private:
    static std::uint32_t Bits(float f) {
        std::uint32_t u;
        std::memcpy(&u, &f, 4);
        return u;
    }

    // 0xdc0870.
    template <typename Set>
    static void Viewports(const std::int32_t (*vp)[4], std::uint32_t count, Set&& set) {
#pragma clang fp contract(off)
        float scale[2] = {}, offset[2] = {}; // viewport 0's, for the screen offset and the guard band
        // Counts above 4 would read past the game's rect array (the record never has one, inferred)
        const std::uint32_t n = std::min<std::uint32_t>(std::max<std::uint32_t>(count, 1), 4);
        for (std::uint32_t i = 0; i < n; ++i) {
            const float w = float(vp[i][2] - vp[i][0]);
            const float h = float(vp[i][3] - vp[i][1]);
            const float xs = w * 0.5f;
            const float ys = h * -0.5f;
            const float hh = h * 0.5f;
            const float xo = float(vp[i][0]) + xs;
            const float yo = float(vp[i][1]) + hh;
            if (i == 0) {
                scale[0] = xs, scale[1] = ys, offset[0] = xo, offset[1] = yo;
            }
            set(0xb4 + 2 * i, Bits(0.0f));
            set(0xb5 + 2 * i, Bits(1.0f));
            set(0x10f + 6 * i, Bits(xs));
            set(0x110 + 6 * i, Bits(xo));
            set(0x111 + 6 * i, Bits(ys));
            set(0x112 + 6 * i, Bits(yo));
            set(0x113 + 6 * i, Bits(1.0f));
            set(0x114 + 6 * i, Bits(0.0f));
        }
        set(0x206, 0x43fu);
        std::int32_t hw[2];
        for (int a = 0; a < 2; ++a) {
            float t = 0.0625f * offset[a];
            t = t + 0.5f;
            hw[a] = std::int32_t(std::floor(t));
        }
        set(0x8d, (std::uint32_t(hw[0]) & 0x1fc) | ((std::uint32_t(hw[1]) << 16) & 0x1fc0000));
        float adjust[2];
        for (int a = 0; a < 2; ++a) {
            const float s = std::fabs(scale[a]);
            const float screen = float(std::int32_t(std::uint32_t(hw[a]) << 4));
            float hi = 32767.99609375f - s; // 0x46fffffe
            hi = hi - offset[a];
            hi = screen + hi;
            float lo = offset[a] - s;
            lo = lo - screen;
            lo = lo + 32768.0f;
            adjust[a] = (lo < hi ? lo : hi) / s;
        }
        set(0x2fa, Bits(adjust[1]));
        set(0x2fc, Bits(adjust[0]));
        set(0x2fb, Bits(1.0f));
        set(0x2fd, Bits(1.0f));
    }
};

} // namespace BbNdraw
