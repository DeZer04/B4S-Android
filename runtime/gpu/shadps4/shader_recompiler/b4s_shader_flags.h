// B4S (LIFT, 2026-12-03): translation toggles for the GCN -> SPIR-V translator.
// They live in Profile::b4s_shader_flags, so the pipeline cache's stored profile includes them. The
// default set (B4sDefaultShaderFlags) uses the plain cache folder <serial>; any other set gets its own
// folder <serial>-sh<flags, 2 hex digits> (video_core/cache_storage.cpp), so switching never mixes
// SPIR-V of two sets. The runtime (vk_pipeline_cache.cpp) and b4s-shaderc both take the set from
// B4sShaderFlagsFromEnv(), so offline output matches the device for the same environment.
#pragma once

#include <algorithm>
#include <atomic>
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
    /// B4S_A2M=1|msaa|dither: GCN alpha-to-mask (DB_ALPHA_TO_MASK) emulated in the pixel shader, from the
    /// state in RuntimeInfo::hw.fs.b4s_a2m (B4sA2mPack below). Without the bit that state is ignored.
    B4sA2m = 1u << 7,
};

/// B4S_A2M: unset/0 = off (the translation as before), 1 = the game's DB_ALPHA_TO_MASK as written,
/// dither = its enable bit with the dithered offsets 3,1,0,2 and OFFSET_ROUND 1 (radeonsi's and RADV's
/// dithered alpha-to-coverage) in place of the game's, msaa = the game's register with as many mask
/// samples as the target has on the PS4 (its 2x MSAA, which BB_NO_MSAA draws with one host sample).
enum class B4sA2mMode : u8 { Off = 0, Game = 1, Dither = 2, Msaa = 3 };
inline B4sA2mMode B4sA2mModeFromEnv() {
    const char* value = std::getenv("B4S_A2M");
    if (!value || !*value || !std::strcmp(value, "0")) {
        return B4sA2mMode::Off;
    }
    return !std::strcmp(value, "dither") ? B4sA2mMode::Dither
           : !std::strcmp(value, "msaa") ? B4sA2mMode::Msaa
                                         : B4sA2mMode::Game;
}

/// RuntimeInfo::hw.fs.b4s_a2m, 0 = off: bits 0-7 ALPHA_TO_MASK_OFFSET0-3, bit 8 OFFSET_ROUND, bits 9-11
/// log2 of the mask's samples (DB_EQAA.ALPHA_TO_MASK_NUM_SAMPLES; with msaa at least the target's; at
/// most 4), bits 12-15 SPI_SHADER_COL_FORMAT.COL0 (the export format MRT0's alpha is read in; never 0
/// when on). `db_alpha_to_mask` is the register's value; the caller has checked its enable bit and
/// DB_SHADER_CONTROL.ALPHA_TO_MASK_DISABLE.
/// The register reference requires a COL0 format with a non-integer alpha: 32_AR (3), FP16_ABGR (4),
/// UNORM16_ABGR (5), SNORM16_ABGR (6) or 32_ABGR (9); with any other there is no alpha-to-mask.
inline u16 B4sA2mPack(B4sA2mMode mode, u32 db_alpha_to_mask, u32 log2_samples, u32 col0_export_format) {
    if (mode == B4sA2mMode::Off || !(col0_export_format == 3 || col0_export_format == 4 ||
                                     col0_export_format == 5 || col0_export_format == 6 ||
                                     col0_export_format == 9)) {
        return 0;
    }
    u32 offsets = (db_alpha_to_mask >> 8) & 0xff;
    u32 round = (db_alpha_to_mask >> 16) & 1;
    if (mode == B4sA2mMode::Dither) {
        offsets = 3u | 1u << 2 | 0u << 4 | 2u << 6;
        round = 1;
    }
    return u16(offsets | round << 8 | std::min(log2_samples, 4u) << 9 | col0_export_format << 12);
}
/// The translated test reads the pixel position unless every quad pixel has the same offset and the mask
/// has one sample.
constexpr bool B4sA2mUsesPosition(u16 a2m) {
    return (a2m & 0xff) != (a2m & 3) * 0x55u || ((a2m >> 9) & 7) != 0;
}

/// Every NaN part: B4S_SHADER_NANSAFE=1 as tested on the Poco (dev8, 2026-12-03; Hanbei's hair fixed).
constexpr u8 B4sNanSafeAll = B4sNanLegacy | B4sNanRsq | B4sNanMinMax | B4sNanClamp | B4sNanCvt;
/// What the runtime and b4s-shaderc use without B4S_SHADER_* variables (and with NANSAFE=1): every part
/// but cvt. Measured with Turnip's ir3 for the Adreno 710 over the PC recipe (docs/research/
/// shader-offline.md): minmax and clamp cost nothing; cvt cannot make a colour NaN and adds 27 % to the
/// three Osaka shaders that convert floats to integers, the largest pixel shader among them.
constexpr u8 B4sDefaultShaderFlags = B4sNanLegacy | B4sNanRsq | B4sNanMinMax | B4sNanClamp;

/// The set from the environment. B4S_SHADER_NANSAFE: unset or 1 = the default parts, 0 = none, all = every
/// part, or a comma list of legacy, rsq, minmax, clamp, cvt (e.g. "rsq,minmax,clamp"). B4S_SHADER_NANVIS=1 and
/// B4S_SHADER_INVARIANT=1 add the diagnostic and the position invariance, B4S_A2M=1|msaa|dither the
/// alpha-to-mask test (its own cache folder, shared by the three modes: the offsets and sample count are part
/// of each permutation's state).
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
              (on("B4S_SHADER_INVARIANT") ? B4sInvariant : 0) |
              (B4sA2mModeFromEnv() != B4sA2mMode::Off ? B4sA2m : 0));
}

/// B4S, 2026-12-07 (docs/research/adreno6xx-menu-hang.md): pixel shaders without subgroup operations.
/// The s_wqm_b64 emulation (Translator::S_WQM_B64) turns into Ballot, InverseBallot and the lane id. An
/// Adreno 6xx before gen4 has no getfiberid, so Turnip offers subgroup operations in compute shaders only
/// (subgroupSupportedStages), yet ir3 still emits getfiberid for a pixel shader's lane id; the a618 lost the
/// device at the first draw with one. Without them s_wqm_b64 is the identity: in Vulkan every running
/// fragment invocation, helpers included, is already in its quad's WQM set, so each lane's bit is the same,
/// and InverseBallot(Ballot(x)) folds to x.
/// B4S_FRAG_SUBGROUP: "auto" (default) = without on a device whose subgroupSupportedStages lacks the fragment
/// stage; "off" = without on any GPU; "on" = with on any GPU (the old translation; a test). Not part of the
/// Profile (it has no spare byte): the renderer sets it before the shader cache opens, and the cache folder
/// gets "-nfsg" with it, so SPIR-V of the two translations never mixes.
enum class B4sFragSubgroupMode : u8 { Auto, Off, On };

inline B4sFragSubgroupMode B4sFragSubgroupModeFromEnv() {
    const char* value = std::getenv("B4S_FRAG_SUBGROUP");
    if (value && !std::strcmp(value, "off")) {
        return B4sFragSubgroupMode::Off;
    }
    if (value && !std::strcmp(value, "on")) {
        return B4sFragSubgroupMode::On;
    }
    return B4sFragSubgroupMode::Auto;
}

inline std::atomic<bool> b4s_no_frag_subgroups{false};

/// True when pixel shaders are translated without subgroup operations (set once, before translation).
inline bool B4sNoFragSubgroups() {
    return b4s_no_frag_subgroups.load(std::memory_order_relaxed);
}

/// Decides the mode from B4S_FRAG_SUBGROUP and whether the device has subgroup operations in fragment
/// shaders; returns it. Call before the shader cache opens (B4sShaderCacheSuffix depends on it).
inline bool B4sSetNoFragSubgroups(bool device_has_fragment_subgroups) {
    const auto mode = B4sFragSubgroupModeFromEnv();
    const bool without = mode == B4sFragSubgroupMode::Off ||
                         (mode == B4sFragSubgroupMode::Auto && !device_has_fragment_subgroups);
    b4s_no_frag_subgroups.store(without, std::memory_order_relaxed);
    return without;
}

/// B4S, 2026-12-09 (docs/research/effect-flood-2026-12-09.md): NaN in a colour export to a fixed-point target.
/// GCN's colour buffer converts what a pixel shader exports to a UNORM, SNORM or SRGB target with NaN -> 0 (the
/// D3D rule) before it blends, so a NaN channel ends dark on the PS4; on Adreno NaN shows black too (the hair spots
/// of shader-offline.md). Vulkan leaves a NaN there undefined. Suspected, not yet seen with B4S_SHADER_NANVIS: a
/// Mali blends it as 1.0, which fits Oda Nobunaga's Basara attack flooding the blue channel only (a Mali-G610
/// video, PanVK) where the PS4 shows dark red, and the pink areas a Mali-G925 tester saw.
/// With the switch on, Translator::ExportRenderTarget does GCN's conversion itself: each component exported to
/// such a target is 0 where it is NaN (an IsNan and a select; any other value as before, Vulkan clamps it).
/// B4S_NAN_EXPORT: "auto" (default) = on where the GPU is an Arm Mali (Vulkan vendor 0x13B5), unless
/// B4S_SHADER_NANVIS=1 asks to see the raw exports; "on" (1) = on any GPU; "off" (0) = the translation as before.
/// Not part of the Profile (it has no spare byte): set before the shader cache opens, the cache folder gets "-nx"
/// with it, so SPIR-V of the two translations never mixes; with it off nothing changes, folder included.
enum class B4sNanExportMode : u8 { Auto, Off, On };

inline B4sNanExportMode B4sNanExportModeFromEnv() {
    const char* value = std::getenv("B4S_NAN_EXPORT");
    if (value && (!std::strcmp(value, "off") || !std::strcmp(value, "0") || !std::strcmp(value, "mati"))) {
        return B4sNanExportMode::Off;
    }
    if (value && (!std::strcmp(value, "on") || !std::strcmp(value, "1") || !std::strcmp(value, "nyala"))) {
        return B4sNanExportMode::On;
    }
    return B4sNanExportMode::Auto;
}

/// The Vulkan vendor ID of Arm (Mali GPUs, with Arm's driver or Mesa's PanVK).
constexpr u32 B4sVendorArm = 0x13B5;

/// Whether B4S_NAN_EXPORT turns the conversion on for this mode, GPU vendor and NANVIS setting (pure: the host test).
constexpr bool B4sNanExportWanted(B4sNanExportMode mode, u32 vendor_id, bool nan_visible) {
    return mode == B4sNanExportMode::On ||
           (mode == B4sNanExportMode::Auto && vendor_id == B4sVendorArm && !nan_visible);
}

/// Whether an export to a target of this GCN number format (AmdGpu::NumberFormat: Unorm 0, Snorm 1, Srgb 9) and
/// conversion (AmdGpu::NumberConversion, None 0) is fixed-point, where GCN turns NaN into 0. Float, integer and
/// converted (Uint32ToUnorm, ...) exports keep their bits.
constexpr bool B4sNanExportFixedPoint(u32 num_format, u32 num_conversion) {
    return num_conversion == 0 && (num_format == 0 || num_format == 1 || num_format == 9);
}

inline std::atomic<bool> b4s_nan_export{false};

/// True when fixed-point colour exports turn NaN into 0 (set once, before translation).
inline bool B4sNanExport() {
    return b4s_nan_export.load(std::memory_order_relaxed);
}

/// Decides the mode from B4S_NAN_EXPORT, the GPU's vendor and B4S_SHADER_NANVIS; returns it. Call before the
/// shader cache opens (B4sShaderCacheSuffix depends on it).
inline bool B4sSetNanExport(u32 vendor_id) {
    const char* vis = std::getenv("B4S_SHADER_NANVIS");
    const bool on = B4sNanExportWanted(B4sNanExportModeFromEnv(), vendor_id, vis && vis[0] == '1');
    b4s_nan_export.store(on, std::memory_order_relaxed);
    return on;
}

/// B4S, 2026-12-07 (docs/research/shader-precision.md): float precision of pixel shaders, all off by default (the
/// translation as before, byte for byte). Like B4S_FRAG_SUBGROUP not part of the Profile (it has no spare byte):
/// read once from the environment, by the runtime and b4s-shaderc alike, and each switch adds its own suffix to the
/// cache folder (B4sShaderCacheSuffix), so SPIR-V of two settings never mixes. Vertex, geometry and compute shaders
/// are never changed (the game's packages hold no compute shader).
enum B4sPrecisionFlag : u8 {
    /// B4S_FS_CONTRACT=1: pixel shader arithmetic without NoContraction, so the driver may fuse a multiply into an
    /// add and reassociate (Mesa turns NoContraction into nir_fp_exact: no contraction, no reassociation, no
    /// real-number transforms). Kept: the arithmetic a depth, stencil or coverage export, a discard, a branch or a
    /// memory write depends on (a depth pre-pass and the colour pass must agree), and the sums directly under a
    /// sqrt, rsq, rcp, log, pow or a divisor (a fused 1 - x*x - y*y can go below 0 where GCN gives 0).
    /// Suffix -fsc.
    B4sFsContract = 1u << 0,
    /// B4S_FS_CONTRACT=all: every pixel shader instruction without NoContraction, like shadPS4's fast_shader_math
    /// for the fragment stage (#5455). Suffix -fsca.
    B4sFsContractAll = 1u << 1,
    /// B4S_FS_RELAXED=1 (experiment): RelaxedPrecision (16-bit ALU on Turnip, ignored by PanVK) on pixel shader
    /// add, sub, mul, fma, min, max, clamp, abs and neg whose every use is such an instruction or the colour export
    /// of a target with at most 10-bit unorm/snorm/srgb or 16-bit float channels (or a pack to 16 bits). Never on
    /// depth, texture coordinate, address, comparison or transcendental math. Suffix -fsr.
    B4sFsRelaxed = 1u << 2,
};

/// The precision switches from B4S_FS_CONTRACT (unset/0 = off, 1, all) and B4S_FS_RELAXED (unset/0 = off, 1).
inline u8 B4sPrecisionFlagsFromEnv() {
    u8 flags = 0;
    if (const char* value = std::getenv("B4S_FS_CONTRACT"); value && *value && std::strcmp(value, "0")) {
        flags |= !std::strcmp(value, "all") ? B4sFsContractAll : B4sFsContract;
    }
    if (const char* value = std::getenv("B4S_FS_RELAXED"); value && value[0] == '1') {
        flags |= B4sFsRelaxed;
    }
    return flags;
}

inline std::atomic<int> b4s_precision_flags{-1};

/// The precision switches, read from the environment at the first call (the renderer's first is the cache folder's
/// name, before any translation). Logs one line when any is on.
inline u8 B4sPrecisionFlags() {
    int flags = b4s_precision_flags.load(std::memory_order_relaxed);
    if (flags < 0) {
        int expected = -1;
        const int read = B4sPrecisionFlagsFromEnv();
        if (b4s_precision_flags.compare_exchange_strong(expected, read, std::memory_order_relaxed)) {
            if (read != 0) {
                std::printf("Shaders: pixel shader precision B4S_FS_CONTRACT=%s B4S_FS_RELAXED=%d (own cache folder; "
                            "docs/research/shader-precision.md)\n",
                            (read & B4sFsContractAll) ? "all" : (read & B4sFsContract) ? "1" : "0",
                            (read & B4sFsRelaxed) ? 1 : 0);
                std::fflush(stdout);
            }
            flags = read;
        } else {
            flags = expected;
        }
    }
    return u8(flags);
}

/// B4S, 2026-12-10 (round 3, docs/research/native-engine-2026-12-10.md §10): B4S_SLOT_CB_CHECK=0 (default: the
/// check) leaves out the slot layout's own bounds check on constant-buffer reads (EmitReadConstBuffer: OpArrayLength,
/// a compare and two selects on every read), for an A/B of what it costs a weak GPU (a Mali-G57 ran B4S_NDRAW_NATIVE=mesh
/// with ~40 % more GPU time a frame). A read past the bound range is then the driver's: zero with VK_EXT_robustness2
/// (the slot layout binds exact ranges), unspecified without it. Only slot-layout stages (B4S_NDRAW_NATIVE=m2/mesh)
/// translate differently; the cache folder gets "-ncb" with it, so SPIR-V of the two never mixes.
inline std::atomic<bool> b4s_slot_cb_unchecked{false};

/// True when slot-layout constant-buffer reads go without the shader's bounds check (set once, before translation).
inline bool B4sSlotCbUnchecked() {
    return b4s_slot_cb_unchecked.load(std::memory_order_relaxed);
}

/// Reads B4S_SLOT_CB_CHECK ("0" or "off": no check) and returns it. Call before the shader cache opens.
inline bool B4sSetSlotCbUnchecked() {
    const char* value = std::getenv("B4S_SLOT_CB_CHECK");
    const bool off = value && (value[0] == '0' || !std::strcmp(value, "off"));
    b4s_slot_cb_unchecked.store(off, std::memory_order_relaxed);
    return off;
}

/// The pipeline cache folder's suffix for a set: none for the default set; "-nfsg" added for pixel shaders
/// without subgroup operations (B4sNoFragSubgroups); "-fsc" / "-fsca" and "-fsr" for the precision switches
/// (B4sPrecisionFlags); "-nx" for fixed-point exports without NaN (B4sNanExport).
inline std::string B4sShaderCacheSuffix(u8 flags) {
    std::string suffix;
    if (flags != B4sDefaultShaderFlags) {
        char set[8];
        std::snprintf(set, sizeof(set), "-sh%02x", unsigned{flags});
        suffix = set;
    }
    if (B4sNoFragSubgroups()) {
        suffix += "-nfsg";
    }
    const u8 precision = B4sPrecisionFlags();
    if (precision & B4sFsContractAll) {
        suffix += "-fsca";
    } else if (precision & B4sFsContract) {
        suffix += "-fsc";
    }
    if (precision & B4sFsRelaxed) {
        suffix += "-fsr";
    }
    if (B4sNanExport()) {
        suffix += "-nx";
    }
    if (B4sSlotCbUnchecked()) {
        suffix += "-ncb";
    }
    return suffix;
}

} // namespace Shader
