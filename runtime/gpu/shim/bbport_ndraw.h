// B4S nDraw native front end, renderer side (docs/research/ndraw-native-design.md). B4S_NDRAW_NATIVE:
//   unset/0  off: nothing here runs;
//   shadow   M1 step 1: the game's executor 0xdbf170 still writes its PM4, but the wrapper (b4s/ndraw_stats.cpp)
//            first puts a marker NOP (MarkerMagic) for its chunk into the context's command buffer. At the
//            marker this walks the chunk the way the executor will and records, per draw, the state the PM4
//            path must end up with (registers from the nDraw state objects, draw parameters, shader addresses,
//            the T#/S#/CB V# the draw binds, the target size hints). Every following PM4 draw is compared with it
//            (Rasterizer::Draw): register by register, and after pipeline selection the descriptors the shaders
//            read. Counts and the first differences go to the stats window ("Native shadow:" line,
//            videoout/driver.cpp). Nothing is drawn natively; zero visual risk.
//   1        M1 (design doc §15.5): runs of post-pass draws drawn from their objects, bound the PM4 way;
//   m2       as 1, with the native draws in LIFT's API-slot layout (design doc §16): set 0 (sampled images and
//            samplers) from the descriptor-set cache (bbport_desc_cache.h), set 1 (buffers) pushed. A draw whose
//            pass does not fit goes the M1 way and its pass is refused: the guest side makes it PM4 from then on.
//   mesh     §18: runs of post-pass and indexed-mesh draws built from their objects on the game's render threads
//            (b4s_ndraw_build_run, version-4 markers) in the game's own packet forms; the decoder and the
//            draw-preparation workers apply them in place of the marker, so prepared draws stay valid; the native
//            draws bind in the API-slot layout as with m2 (B4S_NDRAW_SLOT=0: the PM4 way). No compare unless
//            B4S_NDRAW_COMPARE=1 (then the executor's runs are compared as with shadow).
// The GPU command thread calls all of this (the draw pipe off; with it on the compare is skipped).
#pragma once
#include <cstdint>
#include <span>
#include <vector>

#include "shader_recompiler/slot_layout.h"

namespace AmdGpu {
union Regs;
}
namespace Vulkan {
class GraphicsPipeline;
}

namespace BbNdraw {

/// Shadow: compare only. Native (B4S_NDRAW_NATIVE=1, m2 or mesh): runs drawn from their objects, the rest compared
/// (mesh: compared with B4S_NDRAW_COMPARE=1). Compare: as Shadow for now (the image compare is a TODO, §15.4).
enum class Mode : int { Off = 0, Shadow = 1, Native = 2, Compare = 3 };
Mode GetMode();
/// B4S, 2026-12-10 (round 3, bbport_ndraw_gate.h): the GPU's Vulkan vendor, noted by the Instance as soon as the
/// physical device is known (before anything asks GetMode): the native modes stay off on an Arm Mali unless
/// B4S_NDRAW_MALI=1.
void NoteGpuVendor(std::uint32_t vendor_id);
inline bool Active() {
    return GetMode() != Mode::Off;
}

/// The marker's first payload dword (PM4 NOP), then: version, sRender (2 dwords), a host copy of the chunk's list
/// entries (2; the game rewrites the list itself while the command buffer may still be decoded), their count, the
/// context index, the frame number, the GfxContext (2). Written by b4s/ndraw_stats.cpp. Version 4 carries the
/// run's PM4 (2: its address, 1: its dwords) in place of the entries and their count.
constexpr std::uint32_t MarkerMagic = 0x4E445257u;
constexpr std::uint32_t MarkerDwords = 11;
constexpr std::uint32_t MarkerVersion = 2;       // a run the executor writes PM4 for
constexpr std::uint32_t MarkerNativeVersion = 3; // a run drawn from its objects (B4S_NDRAW_NATIVE=1, m2)
constexpr std::uint32_t MarkerMeshVersion = 4;   // a run built on the render thread (B4S_NDRAW_NATIVE=mesh)
/// The first data dword of a version-4 run's private NOP ahead of each native draw ('NDSL', Walk::kSlotNopMagic).
constexpr std::uint32_t kSlotNopMagic = 0x4E44534Cu;

/// The decoder reached a marker: `payload` = the NOP's data block, `dwords` long. For a native run (version 3), the
/// PM4 the executor would have written for it (registers, user data, NUM_INSTANCES, DRAW_INDEX_AUTO per draw): the
/// decoder applies it through its own register path and draws (liverpool.cpp). Else null.
const std::vector<std::uint32_t>* OnMarker(const std::uint32_t* payload, std::uint32_t dwords);
/// A PM4 draw packet, before the renderer filters it: compares the registers and draw parameters with the
/// next expected draw of the current chunk.
void OnDraw(const AmdGpu::Regs& regs, bool indexed, std::uint32_t index_offset);
/// Its pipeline (after GetGraphicsPipeline): compares the descriptors the stages fetch.
void OnPipeline(const Vulkan::GraphicsPipeline* pipeline);
/// Where the decoder keeps the target size hints (Liverpool::last_cb_extent[8], last_db_extent): OnDraw compares
/// them. The GPU command thread, before OnMarker.
void SetExtentSource(const std::uint32_t* cb_extents, const std::uint32_t* db_extent);

/// B4S_NDRAW_NATIVE=mesh (Mode::Native as well).
bool Mesh();
/// Whether the executor's runs are compared (shadow, 1, m2; mesh with B4S_NDRAW_COMPARE=1).
bool Comparing();
/// A version-4 marker's run: its PM4 (in the building context's ring, checked), else empty. Any thread: the decoder,
/// and the draw-preparation scanner and workers, which apply the same packets in the marker's place.
std::span<const std::uint32_t> NativeStream(const std::uint32_t* payload, std::uint32_t dwords);
/// The decoder inside a version-4 run: a private NOP of the stream (the next draw's pass and InputResourceOffsets
/// copies, for the slot layout), and the brackets around each draw.
void NativeSlot(const std::uint32_t* data, std::uint32_t dwords);
void BeginNativeDraw();
void EndNativeDraw();
/// A version-4 run done: its draws, how many had a prepared state ready, the GPU command thread's time for it.
void NativeRunDone(std::uint32_t draws, std::uint32_t prepared, std::uint64_t ns);

/// B4S_NDRAW_NATIVE=m2, or mesh with the slot layout (the default; B4S_NDRAW_SLOT=0 binds the PM4 way).
bool M2();
/// A native draw of =m2 or =mesh: its pass, and the slot layout of each stage from the game's InputResourceOffsets
/// tables.
struct SlotDraw {
    std::uint64_t pass;            ///< the game's pass object (binding +8): what a fallback refuses
    Shader::SlotLayout layouts[2]; ///< by slot stage: 0 the VS object's table (+0x34), 1 the PS object's (+0x20)
    /// =mesh (design doc §19): where the draw's 'NDSL' NOP is in its stream ring. Each native draw has its own, so
    /// the draw-preparation workers and the GPU command thread recognise the same draw by it (PreparedDraw::slot_tag).
    std::uint64_t tag = 0;
    /// Neither stage's InputResourceOffsets has the global-table pointer (+0xc = 0xff): every pointer the stages'
    /// SRT walk follows is a table of the run, in ring memory that does not change before the ring comes back
    /// (§19.2), so the flattened user data is a function of the user-data registers alone (§19.4).
    bool ring_only = false;
};
/// Reads an 'NDSL' NOP of a version-4 run (the decoder, and the draw-preparation workers with their own `draw`):
/// true and `draw` updated (its layouts rebuilt only when the pass or its tables change) when it is one with both
/// InputResourceOffsets copies in a ring; false otherwise.
bool ReadSlotNop(const std::uint32_t* data, std::uint32_t dwords, SlotDraw& draw);
/// Whether a native draw of =mesh with this 'NDSL' binds in the slot layout (=mesh without B4S_NDRAW_SLOT=0, and
/// its pass not refused). Any thread.
bool SlotWanted(const SlotDraw& draw);
/// The GPU command thread inside a version-4 run: the current draw's 'NDSL' (whatever the layout), else null.
const SlotDraw* CurrentNativeSlot();
/// The GPU command thread: inside a draw of a version-4 run.
bool InNativeDraw();
/// B4S_NDRAW_FAST (design doc §19; default on with =mesh, =0 off): the identity fast paths for native draws.
bool FastPaths();

/// §19.5: how a native draw went through Rasterizer::Draw (the stats line "Native draw paths"), and its time.
enum NativePath : int {
    PathIdentity,     ///< prepared pipeline, flattened user data taken from the worker (ring-only, §19.4)
    PathPrepared,     ///< prepared pipeline, flattened user data walked and compared as in the PM4 path
    PathUnprepared,   ///< selected on the GPU command thread (RefreshGraphicsKey)
    PathSkipped,      ///< FilterDraw took it, or no pipeline
    PathMemo,         ///< B4S_SELECT_MEMO: no prepared pipeline, the pipeline from the selection memo
    NumNativePaths
};
/// Why a native draw had no prepared state to use.
enum NativePrepMiss : int { MissNone, MissPending, MissUnavailable, MissChecksum, MissSlot, MissVerify, NumPrepMiss };
void CountNativeDraw(NativePath path, std::uint64_t ns, bool slot_layout, NativePrepMiss miss);
/// §19.6: a texture set from the memo in the slot layout (BindTexturesFromSet with serials), or not.
void CountSlotTextureSet(bool hit);
/// §19.7: stream copies the native runs reused (and their bytes), and those they made (the GPU command thread, per
/// submission).
void AddStreamReuse(std::uint64_t reused, std::uint64_t bytes, std::uint64_t copied);

/// §20.2 B4S_NDRAW_PHASES=1 (with =mesh): where an identity-path native draw's time goes in Rasterizer::Draw and
/// DrawRecord, from marks taken with the generic timer's raw count (no conversion per mark).
enum NativePhase : int {
    PhaseStart,       ///< Rasterizer::Draw entered
    PhaseSelect,      ///< FilterDraw, the pipeline (TryPreparedPipeline)
    PhaseTargets,     ///< DrawRecord's head, PrepareRenderState
    PhaseBind,        ///< BindResources (buffers, textures, samplers), PrepareSlotSets
    PhaseBegin,       ///< BeginRendering
    PhaseInputs,      ///< vertex and index buffers (resolve, emit), barriers
    PhaseDescriptors, ///< set 0 (AcquireSlotSet0), Pipeline::BindResources (push constants, set 1)
    PhaseDynamic,     ///< UpdateDynamicState
    PhaseRecord,      ///< the pass (MarkPass, BeginRendering on the scheduler), the draw's closure
    PhaseKick,        ///< ResetBindings, KickRecording
    NumPhases
};
bool Phases();
inline std::uint64_t PhaseTicks() {
#if defined(__aarch64__)
    std::uint64_t t;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t));
    return t;
#else
    return std::uint64_t(__builtin_ia32_rdtsc());
#endif
}
/// One identity-path draw's marks (0: not reached); each part is the time since the previous mark reached.
void AddPhases(const std::uint64_t* ticks);
/// The current draw's (after OnDraw), when it is a native draw of =m2/=mesh whose pass has not been refused; else
/// null.
const SlotDraw* CurrentSlotDraw();
/// Why a native draw of =m2/=mesh did not bind in the slot layout (the stats line).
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
