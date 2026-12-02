// B4S (LIFT, 2026-12-03): translation toggles for the GCN -> SPIR-V translator, all off by default.
// They live in Profile::b4s_shader_flags, so the pipeline cache's stored profile includes them, and
// the cache directory gets a "-sf<flags>" suffix when any is set (video_core/cache_storage.cpp): each
// combination keeps its own cache, and the default one is never touched.
#pragma once

#include <cstdlib>
#include "common/types.h"

namespace Shader {

enum B4sShaderFlag : u8 {
    /// B4S_SHADER_NANSAFE=1: GCN's NaN/Inf rules where SPIR-V leaves them undefined or differs. The
    /// clamp output modifier maps NaN to 0 (DX10_CLAMP, set in every shader of the Osaka pass dump);
    /// v_min/v_max/v_min3/v_max3/v_med3 return the non-NaN operand (IEEE_MODE 0); v_mac/v_mad_legacy
    /// multiply as v_mul_legacy (0 * x = 0); v_rcp/v_rsq/v_log _clamp give ±max_float instead of ±inf,
    /// v_rcp/v_rsq _legacy ±0; float -> int conversions give 0 for NaN and saturate.
    B4sNanSafe = 1u << 0,
    /// B4S_SHADER_NANVIS=1 (diagnostic): a pixel shader writes magenta to MRT0 when any float colour
    /// export is NaN or Inf.
    B4sNanVis = 1u << 1,
    /// B4S_SHADER_INVARIANT=1: the vertex position output is decorated Invariant, and the position
    /// fix-ups the translator appends (depth range, clip space) get NoContraction like all translated
    /// arithmetic already has.
    B4sInvariant = 1u << 2,
};

/// The toggles from the environment (read where the renderer builds its Profile and opens its cache).
inline u8 B4sShaderFlagsFromEnv() {
    const auto on = [](const char* name) {
        const char* value = std::getenv(name);
        return value && value[0] == '1';
    };
    return u8((on("B4S_SHADER_NANSAFE") ? B4sNanSafe : 0) | (on("B4S_SHADER_NANVIS") ? B4sNanVis : 0) |
              (on("B4S_SHADER_INVARIANT") ? B4sInvariant : 0));
}

} // namespace Shader
