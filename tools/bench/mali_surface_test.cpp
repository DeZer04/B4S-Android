// B4S-Android: host test of B4S_MALI_SURFACE (runtime/gpu/shadps4/video_core/renderer_vulkan/b4s_mali_surface.h;
// docs/research/mali-0x88-native-surface-2026-12-09.md): the swapchain size the renderer gives a Mali for the window
// sizes seen in the tester logs, the switch's words, that other GPUs and the A/B setting keep the window's size, and
// that the app's own fixed size (GameActivity.maliFixedSurface, the same arithmetic in Java floats) passes through the
// renderer unchanged. Run mali_surface_test.sh. Build: c++ -std=c++20 -I runtime/gpu/shadps4 tools/bench/mali_surface_test.cpp
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "video_core/renderer_vulkan/b4s_mali_surface.h"

using namespace B4sMaliSurface;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);                             \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

constexpr u32 kArm = 0x13B5, kQualcomm = 0x5143, kSamsung = 0x144D;

static bool Is(Extent e, u32 w, u32 h) {
    return e.width == w && e.height == h;
}

/// GameActivity.maliFixedSurface for the screen's own size: Java's float arithmetic and Math.round.
static Extent JavaFixed(int long_side, int short_side) {
    const int lines = (short_side < 1080 ? short_side : 1080) & ~1;
    const float scaled = static_cast<float>(long_side) * static_cast<float>(lines) / static_cast<float>(short_side);
    const int rounded = static_cast<int>(std::floor(scaled + 0.5f));
    int width = (rounded + 8) / 16 * 16;
    if (width < 16) {
        width = 16;
    }
    return {static_cast<u32>(width), static_cast<u32>(lines)};
}

int main() {
    // The switch's words.
    CHECK(ModeFromValue(nullptr) == Mode::Auto);
    CHECK(ModeFromValue("auto") == Mode::Auto);
    CHECK(ModeFromValue("on") == Mode::Auto);
    CHECK(ModeFromValue("1") == Mode::Auto);
    CHECK(ModeFromValue("native") == Mode::Native);
    CHECK(ModeFromValue("off") == Mode::Native);
    CHECK(ModeFromValue("0") == Mode::Native);
    CHECK(ModeFromValue("mati") == Mode::Native);
    unsetenv("B4S_MALI_SURFACE");
    CHECK(ModeFromEnv() == Mode::Auto);
    setenv("B4S_MALI_SURFACE", "native", 1);
    CHECK(ModeFromEnv() == Mode::Native);
    unsetenv("B4S_MALI_SURFACE");

    // The screen-sized surfaces of the sessions that lost the device (kbase 0x88 or no driver log): 1080 lines.
    CHECK(Is(Fit(2712, 1220, kArm, Mode::Auto), 2400, 1080)); // POCO X7 Pro (Mali-G720), = its 1080p surface
    CHECK(Is(Fit(1220, 2712, kArm, Mode::Auto), 1080, 2400)); // the same, portrait
    CHECK(Is(Fit(2772, 1280, kArm, Mode::Auto), 2336, 1080)); // Xiaomi 2602BPC18G (Mali-G925)
    CHECK(Is(Fit(2466, 1280, kArm, Mode::Auto), 2080, 1080));
    CHECK(Is(Fit(2603, 1105, kArm, Mode::Auto), 2544, 1080)); // Infinix X6876 (Mali-G615)
    // Surfaces of 1080 lines or fewer stay (fixed sizes that played: 1080p, 720p, the game's sizes).
    CHECK(Is(Fit(2400, 1080, kArm, Mode::Auto), 2400, 1080));
    CHECK(Is(Fit(1600, 720, kArm, Mode::Auto), 1600, 720));
    CHECK(Is(Fit(1200, 540, kArm, Mode::Auto), 1200, 540));
    CHECK(Is(Fit(860, 480, kArm, Mode::Auto), 860, 480));
    CHECK(Is(Fit(2582, 1038, kArm, Mode::Auto), 2582, 1038)); // the X7 Pro's window before it went full screen
    // Other GPUs, the A/B setting and empty surfaces: the window's size.
    CHECK(Is(Fit(2712, 1220, kQualcomm, Mode::Auto), 2712, 1220));
    CHECK(Is(Fit(2712, 1220, kSamsung, Mode::Auto), 2712, 1220));
    CHECK(Is(Fit(2712, 1220, kArm, Mode::Native), 2712, 1220));
    CHECK(Is(Fit(0, 0, kArm, Mode::Auto), 0, 0));
    CHECK(Is(Fit(0, 1220, kArm, Mode::Auto), 0, 1220));
    // Square and extreme shapes stay valid (never 0 wide, width a multiple of 16).
    CHECK(Is(Fit(1600, 1600, kArm, Mode::Auto), 1088, 1080));
    CHECK(Is(Fit(1081, 1081, kArm, Mode::Auto), 1088, 1080));
    CHECK(Is(Fit(8000, 1200, kArm, Mode::Auto), 7200, 1080));

    // Every screen from 1081 to 1600 lines and 1.0 to 2.6 times as wide: the renderer's size has 1080 lines and a width
    // that is a multiple of 16 within 8 px of the screen's shape; the app's fixed size (Java) is the same size or one
    // the renderer leaves as it is (so the two never fight).
    int screens = 0, java_same = 0;
    for (u32 s = 1081; s <= 1600; ++s) {
        for (u32 l = s; l <= s * 26 / 10; l += 7) {
            ++screens;
            const Extent e = Fit(l, s, kArm, Mode::Auto);
            CHECK(e.height == 1080 && e.width % 16 == 0 && e.width >= 16);
            const double exact = static_cast<double>(l) * 1080.0 / s;
            CHECK(std::fabs(static_cast<double>(e.width) - exact) <= 8.5);
            const Extent j = JavaFixed(static_cast<int>(l), static_cast<int>(s));
            const Extent jr = Fit(j.width, j.height, kArm, Mode::Auto);
            CHECK(jr.width == j.width && jr.height == j.height);
            if (j.width == e.width && j.height == e.height) {
                ++java_same;
            }
        }
    }
    std::printf("screens checked %d; the app's fixed size equal to the renderer's %d (the rest are left as the app made "
                "them)\n", screens, java_same);
    // Screens of 1080 lines or fewer: the app's fixed size (the screen's lines, width to 16) passes the renderer as is.
    for (u32 s = 480; s <= 1080; s += 4) {
        for (u32 l = s; l <= s * 26 / 10; l += 11) {
            const Extent j = JavaFixed(static_cast<int>(l), static_cast<int>(s));
            const Extent jr = Fit(j.width, j.height, kArm, Mode::Auto);
            CHECK(jr.width == j.width && jr.height == j.height);
        }
    }

    if (failures) {
        std::printf("mali_surface_test: %d FAILED\n", failures);
        return 1;
    }
    std::printf("mali_surface_test: all passed\n");
    return 0;
}
