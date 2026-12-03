// B4S (LIFT, 2026-12-03): translation toggles for the GCN -> SPIR-V translator.
// They live in Profile::b4s_shader_flags, so the pipeline cache's stored profile includes them. The
// default set (B4sDefaultShaderFlags) uses the plain cache folder <serial>; any other set gets its own
// folder <serial>-sh<flags, 2 hex digits> (video_core/cache_storage.cpp), so switching never mixes
// SPIR-V of two sets. The runtime (vk_pipeline_cache.cpp) and b4s-shaderc both take the set from
// B4sShaderFlagsFromEnv(), so offline output matches the device for the same environment.
#pragma once

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "common/types.h"

namespace Shader {

enum B4sShaderFlag : u8 {
    /// v_mac/v_mad_legacy_f32 multiply as v_mul_legacy (0 * x = 0, also for x = Inf or NaN).
    B4sNanLegacy = 1u << 0,
    /// B4S_SHADER_NANVIS=1 (diagnostic): a pixel shader writes magenta to MRT0 when any float colour
    /// export is NaN or Inf.
    B4sNanVis = 1u << 1,
    /// B4S_SHADER_INVARIANT=1: the vertex position output is decorated Invariant, and the position
    /// fix-ups the translator appends (depth range, clip space) get NoContraction like all translated
    /// arithmetic already has.
    B4sInvariant = 1u << 2,
    /// v_min/v_max/v_min3/v_max3/v_med3 return the operand that is not NaN (GCN with IEEE_MODE 0, set
    /// in every shader of the Osaka pass dump): NMin/NMax instead of FMin/FMax.
    B4sNanMinMax = 1u << 3,
    /// The clamp output modifier (and the translator's other float clamps) map NaN to the lower bound,
    /// 0 for the modifier (GCN with DX10_CLAMP, also set in every dumped shader).
    B4sNanClamp = 1u << 4,
    /// f32 -> i32/u32 conversions give 0 for NaN and saturate, as GCN does.
    B4sNanCvt = 1u << 5,
    /// v_rsq/v_rcp/v_log _clamp give ±max_float instead of ±Inf (v_rsq_clamp(0) is max_float, so a
    /// normalized zero vector stays 0); v_rsq/v_rcp _legacy give ±0. NaN stays NaN.
    B4sNanRsq = 1u << 6,
};

/// Every NaN part: B4S_SHADER_NANSAFE=1 as tested on the Poco (dev8, 2026-12-03; Hanbei's hair fixed).
constexpr u8 B4sNanSafeAll = B4sNanLegacy | B4sNanRsq | B4sNanMinMax | B4sNanClamp | B4sNanCvt;
/// What the runtime and b4s-shaderc use without B4S_SHADER_* variables (and with NANSAFE=1): every part
/// but cvt. Measured with Turnip's ir3 for the Adreno 710 over the PC recipe (docs/research/
/// shader-offline.md): minmax and clamp cost nothing; cvt cannot make a colour NaN and adds 27 % to the
/// three Osaka shaders that convert floats to integers, the largest pixel shader among them.
constexpr u8 B4sDefaultShaderFlags = B4sNanLegacy | B4sNanRsq | B4sNanMinMax | B4sNanClamp;

/// The set from the environment. B4S_SHADER_NANSAFE: unset or 1 = the default parts, 0 = none, all = every
/// part, or a comma list of legacy, rsq, minmax, clamp, cvt (e.g. "rsq,minmax,clamp"). B4S_SHADER_NANVIS=1 and
/// B4S_SHADER_INVARIANT=1 add the diagnostic and the position invariance.
inline u8 B4sShaderFlagsFromEnv() {
    const auto on = [](const char* name) {
        const char* value = std::getenv(name);
        return value && value[0] == '1';
    };
    u8 flags = B4sDefaultShaderFlags & B4sNanSafeAll;
    if (const char* nan = std::getenv("B4S_SHADER_NANSAFE"); nan && *nan) {
        if (!std::strcmp(nan, "0")) {
            flags = 0;
        } else if (!std::strcmp(nan, "all")) {
            flags = B4sNanSafeAll;
        } else if (std::strcmp(nan, "1")) {
            flags = 0;
            const std::string list{nan};
            for (size_t at = 0; at <= list.size();) {
                const size_t end = std::min(list.find(',', at), list.size());
                const std::string part = list.substr(at, end - at);
                flags |= part == "legacy"   ? B4sNanLegacy
                         : part == "rsq"    ? B4sNanRsq
                         : part == "minmax" ? B4sNanMinMax
                         : part == "clamp"  ? B4sNanClamp
                         : part == "cvt"    ? B4sNanCvt
                                            : 0;
                at = end + 1;
            }
        }
    }
    return u8(flags | (on("B4S_SHADER_NANVIS") ? B4sNanVis : 0) |
              (on("B4S_SHADER_INVARIANT") ? B4sInvariant : 0));
}

/// The pipeline cache folder's suffix for a set: none for the default set.
inline std::string B4sShaderCacheSuffix(u8 flags) {
    if (flags == B4sDefaultShaderFlags) {
        return {};
    }
    char suffix[8];
    std::snprintf(suffix, sizeof(suffix), "-sh%02x", unsigned{flags});
    return suffix;
}

} // namespace Shader
