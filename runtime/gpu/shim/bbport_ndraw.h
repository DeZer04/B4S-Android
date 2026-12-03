// B4S nDraw native front end, renderer side (docs/research/ndraw-native-design.md). B4S_NDRAW_NATIVE:
//   unset/0  off: nothing here runs;
//   shadow   M1 step 1: the game's executor 0xdbf170 still writes its PM4, but the wrapper (b4s/ndraw_stats.cpp)
//            first puts a marker NOP (MarkerMagic) for its chunk into the context's command buffer. At the
//            marker this walks the chunk the way the executor will and records, per draw, the state the PM4
//            path must end up with (registers from the nDraw state objects, draw parameters, shader addresses,
//            the T#/S#/CB V# the draw binds). Every following PM4 draw is compared with it (Rasterizer::Draw):
//            register by register, and after pipeline selection the descriptors the shaders read. Counts and
//            the first differences go to the stats window ("Native shadow:" line, videoout/driver.cpp). Nothing
//            is drawn natively; zero visual risk.
//   1        M1 (design doc §15.5): runs of post-pass draws drawn from their objects, bound the PM4 way;
//   m2       as 1, with the native draws in LIFT's API-slot layout (design doc §16): set 0 (sampled images and
//            samplers) from the descriptor-set cache (bbport_desc_cache.h), set 1 (buffers) pushed. A draw whose
//            pass does not fit goes the M1 way and its pass is refused: the guest side makes it PM4 from then on.
// The GPU command thread calls all of this (the draw pipe off; with it on the compare is skipped).
#pragma once
#include <cstdint>
#include <vector>

#include "shader_recompiler/slot_layout.h"

namespace AmdGpu {
union Regs;
}
namespace Vulkan {
class GraphicsPipeline;
}

namespace BbNdraw {

/// Shadow: compare only. Native (B4S_NDRAW_NATIVE=1 or m2): runs of post-pass draws drawn from their objects
/// (version-3 markers), the rest compared. Compare: as Shadow for now (the image compare is a TODO, design doc §15.4).
enum class Mode : int { Off = 0, Shadow = 1, Native = 2, Compare = 3 };
Mode GetMode();
inline bool Active() {
    return GetMode() != Mode::Off;
}

/// The marker's first payload dword (PM4 NOP), then: version (2), sRender (2 dwords), a host copy of the chunk's
/// list entries (2; the game rewrites the list itself while the command buffer may still be decoded), their
/// count, the context index, the frame number, the GfxContext (2). Written by b4s/ndraw_stats.cpp.
constexpr std::uint32_t MarkerMagic = 0x4E445257u;
constexpr std::uint32_t MarkerDwords = 11;
constexpr std::uint32_t MarkerVersion = 2;       // a run the executor writes PM4 for
constexpr std::uint32_t MarkerNativeVersion = 3; // a run drawn from its objects (B4S_NDRAW_NATIVE=1)

/// The decoder reached a marker: `payload` = the NOP's data block, `dwords` long. For a native run, the PM4 the
/// executor would have written for it (registers, user data, NUM_INSTANCES, DRAW_INDEX_AUTO per draw): the
/// decoder applies it through its own register path and draws (liverpool.cpp). Else null.
const std::vector<std::uint32_t>* OnMarker(const std::uint32_t* payload, std::uint32_t dwords);
/// A PM4 draw packet, before the renderer filters it: compares the registers and draw parameters with the
/// next expected draw of the current chunk.
void OnDraw(const AmdGpu::Regs& regs, bool indexed, std::uint32_t index_offset);
/// Its pipeline (after GetGraphicsPipeline): compares the descriptors the stages fetch.
void OnPipeline(const Vulkan::GraphicsPipeline* pipeline);

/// B4S_NDRAW_NATIVE=m2 (Mode::Native as well).
bool M2();
/// A native draw of =m2: its pass, and the slot layout of each stage from the game's InputResourceOffsets tables.
struct SlotDraw {
    std::uint64_t pass;            ///< the game's pass object (binding +8): what a fallback refuses
    Shader::SlotLayout layouts[2]; ///< by slot stage: 0 the VS object's table (+0x34), 1 the PS object's (+0x20)
};
/// The current draw's (after OnDraw), when it is a native draw of =m2 whose pass has not been refused; else null.
const SlotDraw* CurrentSlotDraw();
/// Why a native draw of =m2 did not bind in the slot layout (the stats line).
enum class Fallback : int {
    Refused,     ///< its pass was refused before (a draw already on its way when the guest side learned it)
    NoPipeline,  ///< no slot-layout pipeline (yet: compiling, or not built): the M1 way for this draw
    StageFailed, ///< a stage does not fit the slot layout (LIFT's slot_layout_failed): refused
    Unsupported, ///< a binding table the binder does not handle (descriptor arrays, mixed stages): refused
    Bind,        ///< the draw's descriptors did not match its table: dropped, refused
    HeapSet0,    ///< the cache could not allocate: set 0 written from the descriptor heap (the draw is drawn)
    Count
};
/// Counts a fallback; StageFailed, Unsupported and Bind also refuse `pass` (b4s_ndraw_pass_refused).
void CountFallback(std::uint64_t pass, Fallback why);
/// A draw bound in the slot layout.
void CountSlotDraw();
/// The descriptor-set cache's counts since the last call (the GPU command thread, once per submission).
struct CacheCounts {
    std::uint64_t hits, misses, one_shots, touches, alive, allocated, reused, retired;
};
void AddCacheCounts(const CacheCounts& counts);

/// The stats window's line.
void Report(double frames, double seconds);

} // namespace BbNdraw
