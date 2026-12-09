// B4S-Android: host test of B4S_NAN_EXPORT (runtime/gpu/shadps4/shader_recompiler/b4s_shader_flags.h;
// docs/research/effect-flood-2026-12-09.md): which GPUs and settings turn NaN in fixed-point colour exports into 0,
// which export targets count as fixed-point, the cache folder suffix (unchanged while the switch is off), and a
// model of the colour buffer's blend with and without the conversion on the Mali video's numbers. Run
// nan_export_test.sh. Build: c++ -std=c++20 -I runtime/gpu/shadps4 tools/bench/nan_export_test.cpp
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include "shader_recompiler/b4s_shader_flags.h"

using namespace Shader;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);                             \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

constexpr u32 kArm = 0x13B5, kQualcomm = 0x5143, kSamsung = 0x144D, kImagination = 0x1010;

static B4sNanExportMode ModeFor(const char* value) {
    if (value) {
        setenv("B4S_NAN_EXPORT", value, 1);
    } else {
        unsetenv("B4S_NAN_EXPORT");
    }
    return B4sNanExportModeFromEnv();
}

// The enum block of `name` in pixel_format.h holds "entry," (checks the numbers B4sNanExportFixedPoint uses).
static bool EnumHas(const std::string& header, const std::string& name, const std::string& entry) {
    const size_t at = header.find("enum class " + name + " ");
    if (at == std::string::npos) {
        return false;
    }
    const size_t end = header.find("};", at);
    return header.substr(at, end - at).find(entry) != std::string::npos;
}

// One 8-bit channel through GCN's colour buffer: the export converted to UNORM with NaN -> 0 and clamped, then the
// SRC_ALPHA / ONE_MINUS_SRC_ALPHA blend at the target's precision. nan_as stands for what a NaN becomes before the
// blend: 0 on GCN (and Adreno), 1 in the suspected Mali behaviour.
static int Blend8(float src, float dst8, float k, float nan_as) {
    const float s = std::isnan(src) ? nan_as : std::fmin(std::fmax(src, 0.f), 1.f);
    return static_cast<int>(std::lround((s * k + dst8 / 255.f * (1.f - k)) * 255.f));
}

int main() {
    const char* src = std::getenv("SRC");
    const std::string root = src ? src : ".";

    // Env values: the app's env.txt words (Indonesian too); anything else is auto.
    CHECK(ModeFor(nullptr) == B4sNanExportMode::Auto);
    CHECK(ModeFor("auto") == B4sNanExportMode::Auto);
    CHECK(ModeFor("otomatis") == B4sNanExportMode::Auto);
    CHECK(ModeFor("off") == B4sNanExportMode::Off);
    CHECK(ModeFor("0") == B4sNanExportMode::Off);
    CHECK(ModeFor("mati") == B4sNanExportMode::Off);
    CHECK(ModeFor("on") == B4sNanExportMode::On);
    CHECK(ModeFor("1") == B4sNanExportMode::On);
    CHECK(ModeFor("nyala") == B4sNanExportMode::On);

    // auto: Arm only, and not while B4S_SHADER_NANVIS=1 wants the raw exports; on/off: every GPU.
    CHECK(B4sNanExportWanted(B4sNanExportMode::Auto, kArm, false));
    CHECK(!B4sNanExportWanted(B4sNanExportMode::Auto, kArm, true));
    CHECK(!B4sNanExportWanted(B4sNanExportMode::Auto, kQualcomm, false));
    CHECK(!B4sNanExportWanted(B4sNanExportMode::Auto, kSamsung, false));
    CHECK(!B4sNanExportWanted(B4sNanExportMode::Auto, kImagination, false));
    for (const u32 vendor : {kArm, kQualcomm, kSamsung}) {
        CHECK(B4sNanExportWanted(B4sNanExportMode::On, vendor, false));
        CHECK(B4sNanExportWanted(B4sNanExportMode::On, vendor, true));
        CHECK(!B4sNanExportWanted(B4sNanExportMode::Off, vendor, false));
    }

    // Fixed-point targets: UNORM, SNORM, SRGB without a number conversion. Float, integer, scaled and converted
    // exports (Uint32ToUnorm for 32-bit UNORM targets) keep their bits.
    CHECK(B4sNanExportFixedPoint(0, 0));  // Unorm
    CHECK(B4sNanExportFixedPoint(1, 0));  // Snorm
    CHECK(B4sNanExportFixedPoint(9, 0));  // Srgb
    for (const u32 other : {2u, 3u, 4u, 5u, 6u, 7u, 10u, 11u, 12u, 13u}) {
        CHECK(!B4sNanExportFixedPoint(other, 0));
    }
    for (const u32 conversion : {1u, 2u, 3u, 4u, 5u, 6u, 7u}) {
        CHECK(!B4sNanExportFixedPoint(0, conversion));
    }
    // ... with the numbers of the renderer's enums.
    std::ifstream file(root + "/runtime/gpu/shadps4/video_core/amdgpu/pixel_format.h");
    std::stringstream text;
    text << file.rdbuf();
    const std::string header = text.str();
    CHECK(!header.empty());
    CHECK(EnumHas(header, "NumberFormat", "Unorm = 0,"));
    CHECK(EnumHas(header, "NumberFormat", "Snorm = 1,"));
    CHECK(EnumHas(header, "NumberFormat", "Srgb = 9,"));
    CHECK(EnumHas(header, "NumberConversion", "None = 0,"));

    // The switch sets the cache folder: no suffix of its own while off (Adreno, Xclipse: their caches stay), "-nx"
    // while on, after the other parts.
    unsetenv("B4S_SHADER_NANVIS");
    unsetenv("B4S_FS_CONTRACT");
    unsetenv("B4S_FS_RELAXED");
    unsetenv("B4S_FRAG_SUBGROUP");
    ModeFor(nullptr);
    B4sSetNoFragSubgroups(true);
    CHECK(!B4sSetNanExport(kQualcomm));
    CHECK(!B4sNanExport());
    CHECK(B4sShaderCacheSuffix(B4sDefaultShaderFlags).empty());
    CHECK(B4sSetNanExport(kArm));
    CHECK(B4sNanExport());
    CHECK(B4sShaderCacheSuffix(B4sDefaultShaderFlags) == "-nx");
    B4sSetNoFragSubgroups(false);  // a Mali: no fragment subgroups by the app's choice
    CHECK(B4sShaderCacheSuffix(B4sDefaultShaderFlags) == "-nfsg-nx");
    setenv("B4S_SHADER_NANVIS", "1", 1);  // the diagnostic sees the raw exports
    CHECK(!B4sSetNanExport(kArm));
    CHECK(B4sShaderCacheSuffix(B4sDefaultShaderFlags) == "-nfsg");
    ModeFor("on");
    CHECK(B4sSetNanExport(kArm));  // on wins over NANVIS
    ModeFor("off");
    unsetenv("B4S_SHADER_NANVIS");
    CHECK(!B4sSetNanExport(kArm));
    CHECK(B4sShaderCacheSuffix(B4sDefaultShaderFlags) == "-nfsg");

    // The video's blue channel (Mali-G610, 4.30-4.50 s): the scene's B about 66/255 under a fading effect. With a
    // NaN blue blended as 1.0 the channel climbs to 255 as the fade k does (measured 66, 103, 133, 180, 248); GCN's
    // conversion (NaN -> 0) darkens it instead, which is what the export does with the switch on.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float fades[] = {0.f, 0.2f, 0.35f, 0.6f, 1.f};
    int prev_mali = -1, prev_gcn = 256;
    for (const float k : fades) {
        const int mali = Blend8(nan, 66.f, k, 1.f);
        const int gcn = Blend8(nan, 66.f, k, 0.f);
        const int fixed = Blend8(std::isnan(nan) ? 0.f : nan, 66.f, k, 1.f);  // the export's select, then the Mali
        CHECK(mali >= prev_mali && gcn <= prev_gcn);
        CHECK(fixed == gcn);
        prev_mali = mali;
        prev_gcn = gcn;
    }
    CHECK(prev_mali == 255 && prev_gcn == 0);
    // Any other value is untouched by the select (the target clamps as before).
    for (const float v : {-1.f, 0.f, 0.25f, 1.f, 7.f, std::numeric_limits<float>::infinity()}) {
        CHECK(Blend8(v, 66.f, 0.5f, 1.f) == Blend8(v, 66.f, 0.5f, 0.f));
    }

    if (failures == 0) {
        std::printf("nan_export_test: all checks passed\n");
    }
    return failures == 0 ? 0 : 1;
}
