// B4S nDraw native front end, renderer side: the shadow compare, the native runs of B4S_NDRAW_NATIVE=1/m2 and the
// render-thread builds of B4S_NDRAW_NATIVE=mesh (bbport_ndraw.h, docs/research/ndraw-native-design.md §7.1, §15-§18).
//
// The walk of a chunk (the executor's state record and the state each draw implies: registers, user data, tables,
// size hints, draw parameters, and for native runs the PM4) is bbport_ndraw_walk.h, which also lists what it models
// and how each part was verified. Here:
//   - OnMarker / OnDraw / OnPipeline: the compare of the executor's PM4 draws with the walk's expectations (GPU
//     command thread), and the version-3 runs of =1/=m2;
//   - b4s_ndraw_build_run: a native run of =mesh built on the game's render thread that is about to skip the
//     executor (b4s/ndraw_stats.cpp NativeSplit), in the game's own packet forms (Walk::game_form), into a ring of
//     the context; the version-4 marker points at it (NativeStream);
//   - NativeSlot / Begin- / EndNativeDraw / NativeRunDone: the decoder's replay of a version-4 run (liverpool.cpp);
//   - the M2 hooks (CurrentSlotDraw, the fallbacks and the descriptor-set cache's counts) and the stats line.
#include "bbport_ndraw.h"
#include "bbport_ndraw_gate.h"
#include "bbport_threads.h"
#include "bbport_ndraw_walk.h"
#include "bbport_toggles.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#if defined(__linux__) || defined(__ANDROID__)
#include <sys/mman.h>
#endif

#include "common/types.h"
#include "video_core/amdgpu/regs.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"

namespace BbNdraw {
namespace {

static_assert(kCtx == AmdGpu::Regs::ContextRegWordOffset && kSh == AmdGpu::Regs::ShRegWordOffset &&
                  kUc == AmdGpu::Regs::UconfigRegWordOffset,
              "bbport_ndraw_walk.h register word offsets");
static_assert(kSlotNopMagic == Walk::kSlotNopMagic, "the 'NDSL' NOP");
static_assert(sizeof(AmdGpu::Image) == 32 && sizeof(AmdGpu::Sampler) == 16 && sizeof(AmdGpu::Buffer) == 16,
              "T#, S#, V# sizes");
constexpr u32 Ctx = kCtx, Sh = kSh, Uc = kUc;

std::atomic<u64> walks_invalid; // chunks whose objects the model could not follow (Walk::Invalid)
std::atomic<u64> walks_faulted; // walks a fault on a stale object pointer ended (OnMarker)

// The current chunk's expected draws (GPU command thread).
std::vector<Expected> g_draws;
std::vector<RegCheck> g_checks;
std::vector<Sharp> g_sharps;
std::vector<std::pair<u64, u64>> g_vbs;
std::vector<UserData> g_user_data;
std::vector<u32> g_arena;
std::vector<u8> g_arena_written;
std::vector<TableCopy> g_tables;
// B4S_NDRAW_NATIVE=1: the current native run's PM4 and table addresses (GPU command thread), and the host memory
// those tables live in: a ring of 4 MB, used again only many frames later (the renderer reads the sharps through
// the user data when it draws).
std::vector<u32> g_native_stream;
std::vector<u64> g_table_addresses;
std::unique_ptr<u32[]> g_native_ring_memory;
NativeRing g_native_ring;
constexpr std::size_t kNativeRingDwords = 1u << 20;
std::atomic<u64> native_runs, native_draws;
// B4S_NDRAW_NATIVE=m2: the current native run's passes (Expected::slot) and their slot layouts, and the window's
// counts.
std::vector<SlotRef> g_slot_refs;
std::vector<SlotDraw> g_slot_draws;
std::atomic<u64> slot_draws_bound, fallbacks[int(Fallback::Count)];
std::atomic<u64> cache_counts[8]; // CacheCounts, in order (alive: the latest value)
// The passes refused (CountFallback): written by the GPU command thread, read by the game's render threads
// (b4s_ndraw_pass_refused). Open addressing over the pass pointer, never emptied: a pass refused once stays PM4
// (a freed pass whose pointer comes back for another one is refused too, which only costs that one the M2 way).
// A full table takes no more passes; their draws keep falling back one by one.
constexpr std::size_t kRefusedSlots = 4096;
std::atomic<u64> g_refused[kRefusedSlots];
std::atomic<u32> g_refused_count;
std::size_t RefusedHome(u64 pass) {
    return std::size_t(((pass >> 3) * 0x9E3779B97F4A7C15ull) >> 52) % kRefusedSlots;
}
bool Refused(u64 pass) {
    if (!pass || !g_refused_count.load(std::memory_order_acquire)) {
        return false;
    }
    for (std::size_t i = 0, at = RefusedHome(pass); i < 32; ++i, at = (at + 1) % kRefusedSlots) {
        const u64 v = g_refused[at].load(std::memory_order_acquire);
        if (v == pass) {
            return true;
        }
        if (!v) {
            return false;
        }
    }
    return false;
}
void Refuse(u64 pass) {
    if (!pass || Refused(pass)) {
        return;
    }
    for (std::size_t i = 0, at = RefusedHome(pass); i < 32; ++i, at = (at + 1) % kRefusedSlots) {
        if (!g_refused[at].load(std::memory_order_relaxed)) { // one writer: no race on the slot
            g_refused[at].store(pass, std::memory_order_release);
            g_refused_count.fetch_add(1, std::memory_order_release);
            return;
        }
    }
}

// B4S_NDRAW_NATIVE=mesh: per context (the render thread that builds its runs) a ring for the runs' PM4 and one for
// their tables and InputResourceOffsets copies. A run is read until its command buffer has been decoded (the game
// keeps one frame in flight; the draw-preparation workers read it before the GPU command thread does), so its
// memory must not come back within a few frames. Measured 2026-12-06 (Poco X6, Osaka): with 4 MB rings 23-28 wraps
// per 5 s, some within 4 frames of each other. Now each ring starts at 4 MB inside a 64 MB reservation (pages are
// only committed when written) and doubles whenever it would wrap less than kGrowFrames frames after its previous
// wrap (NativeRing): it settles at the size of kGrowFrames frames or more of its context's use. A run that does not
// fit in an eighth of a ring goes to the executor.
constexpr std::size_t kMeshRingDwords = 1u << 20;          // 4 MB to start with
constexpr std::size_t kMeshRingReserveDwords = 16u << 20; // 64 MB reserved per ring
constexpr u32 kGrowFrames = 8;
constexpr u32 kMinWrapFrames = NativeRing::kEarlyWrapFrames;
struct MeshRings {
    std::once_flag once;
    NativeRing stream, tables;
    u32 wraps_seen = 0, early_seen = 0, grows_seen = 0; // the rings' counts already added to the stats
};
MeshRings g_mesh[4];
// The rings' bounds (their whole reservations), set once per context before its first marker: NativeStream (any
// thread) checks a marker's pointer against them; NativeSlot its InputResourceOffsets copies.
std::atomic<u64> g_mesh_stream_lo[4], g_mesh_stream_hi[4], g_mesh_table_lo[4], g_mesh_table_hi[4];
// The rings' sizes now (bytes, both rings of a context) and the fewest frames between two wraps of a ring in the
// stats window (~0: none), for the stats line.
std::atomic<u64> g_mesh_ring_bytes[4];
std::atomic<u32> g_mesh_min_gap{~0u};
u32* ReserveRing() {
#if defined(__linux__) || defined(__ANDROID__)
    void* p = mmap(nullptr, 4 * kMeshRingReserveDwords, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p != MAP_FAILED) {
        return static_cast<u32*>(p);
    }
#endif
    return new u32[kMeshRingReserveDwords]; // never freed (as the mapping): the rings live until exit
}
MeshRings& MeshRingsFor(u32 context) {
    MeshRings& r = g_mesh[context & 3];
    std::call_once(r.once, [&] {
        for (NativeRing* ring : {&r.stream, &r.tables}) {
            ring->base = ReserveRing();
            ring->dwords = kMeshRingDwords;
            ring->reserve = kMeshRingReserveDwords;
            ring->grow_frames = kGrowFrames;
        }
        const u64 s = reinterpret_cast<u64>(r.stream.base), t = reinterpret_cast<u64>(r.tables.base);
        g_mesh_stream_hi[context & 3].store(s + 4 * kMeshRingReserveDwords, std::memory_order_relaxed);
        g_mesh_stream_lo[context & 3].store(s, std::memory_order_release);
        g_mesh_table_hi[context & 3].store(t + 4 * kMeshRingReserveDwords, std::memory_order_relaxed);
        g_mesh_table_lo[context & 3].store(t, std::memory_order_release);
        g_mesh_ring_bytes[context & 3].store(8 * kMeshRingDwords, std::memory_order_relaxed);
    });
    return r;
}
bool InMeshTables(u64 address, u64 bytes) {
    for (u32 c = 0; c < 4; ++c) {
        const u64 lo = g_mesh_table_lo[c].load(std::memory_order_acquire);
        if (lo && address >= lo && address + bytes <= g_mesh_table_hi[c].load(std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}
// The render threads' builds (b4s_ndraw_build_run) and the decoder's replays: counts for the stats line.
std::atomic<u64> mesh_built_runs, mesh_built_post, mesh_built_mesh, mesh_build_ns, mesh_build_failed,
    mesh_build_failed_draws, mesh_replayed_runs, mesh_replayed_draws, mesh_prepared, mesh_replay_ns, mesh_bad_markers,
    mesh_ring_wraps, mesh_ring_early_wraps, mesh_ring_grows;
// §19.5: native draws by path through Rasterizer::Draw (count, time), why they had no prepared state, how many bound
// in the slot layout; §19.6: texture sets from the memo in the slot layout (0 missed, 1 hit).
std::atomic<u64> native_path_draws[NumNativePaths], native_path_ns[NumNativePaths], native_prep_miss[NumPrepMiss],
    native_slot_layout_draws, slot_texture_sets[2];
// §19.7: stream copies of the native runs: reused, their bytes, made.
std::atomic<u64> stream_reused, stream_reused_bytes, stream_copied;
// §20.2: the identity-path draws' parts (raw timer ticks) and how many draws were timed.
std::atomic<u64> phase_ticks[NumPhases], phase_draws;
// The replay of a version-4 run (GPU command thread): inside a draw, and the draw's pass for the slot layout.
bool g_in_native;
SlotDraw g_native_slot{};
bool g_native_slot_set;
// The decoder's target size hints (SetExtentSource).
const u32* g_cb_extent;
const u32* g_db_extent;

std::size_t g_next = 0;
const Expected* g_current = nullptr;

// Counts for the report (the presenter thread reads them).
std::atomic<u64> markers, compared[NumClasses], matched[NumClasses], unexpected_draws, missed_draws,
    field_mismatch[NumFields], fetched[3], unexplained[3], skipped_pipe;
std::mutex examples_mutex;
std::vector<std::string> examples; // the first differences of the window
std::array<u32, NumFields> example_count{};

void Example(u8 field, const char* what, u32 reg, u64 want, u64 got, const Expected& e) {
    std::scoped_lock lk{examples_mutex};
    if (examples.size() >= 12 || example_count[field] >= 2) {
        return;
    }
    ++example_count[field];
    char text[200];
    std::snprintf(text, sizeof text, "%s%s%s reg %#x: expected %#llx, got %#llx (type %u, %s)", kFieldName[field],
                  what[0] ? " " : "", what, reg, static_cast<unsigned long long>(want),
                  static_cast<unsigned long long>(got), e.type, kClassName[e.cls]);
    examples.emplace_back(text);
}

const char* NativeEnv() {
    const char* env = std::getenv("B4S_NDRAW_NATIVE");
    return env ? env : "";
}
bool EnvOn(const char* name, bool fallback) {
    const char* env = std::getenv(name);
    return env && *env ? env[0] != '0' : fallback;
}

} // namespace

} // namespace BbNdraw

/// B4S_NDRAW_NATIVE=mesh: the guest side's counts for the stats line (b4s/ndraw_stats.cpp; absent without it).
extern "C" void b4s_ndraw_guest_counts(std::uint64_t out[6]) __attribute__((weak));

/// B4S_NDRAW_NATIVE=1: whether the renderer draws native runs (b4s/ndraw_stats.cpp asks before it skips the
/// executor). Not with the draw pipe (BB_DRAW_PIPE=1): its registers run ahead of the decoder.
extern "C" int b4s_ndraw_native_ready(void) {
    static const bool ready = [] {
        const char* pipe = std::getenv("BB_DRAW_PIPE");
        const bool on = BbNdraw::GetMode() == BbNdraw::Mode::Native && !(pipe && pipe[0] && pipe[0] != '0');
        if (BbNdraw::GetMode() == BbNdraw::Mode::Native && !on) {
            std::printf("GPU: B4S_NDRAW_NATIVE=%s needs the draw pipe off (BB_DRAW_PIPE): shadow compare only\n",
                        BbNdraw::NativeEnv());
        }
        return on;
    }();
    return ready ? 1 : 0;
}

/// B4S_NDRAW_NATIVE=m2/mesh: whether the renderer refused a pass (b4s/ndraw_stats.cpp NativeEligible asks: its draws
/// then go to the executor). Any thread.
extern "C" int b4s_ndraw_pass_refused(std::uint64_t pass) {
    return BbNdraw::Refused(pass) ? 1 : 0;
}

/// B4S_NDRAW_NATIVE=mesh: a run of post-pass and indexed-mesh draws, built on the game's render thread that is about
/// to skip the executor for it (b4s/ndraw_stats.cpp NativeSplit): the walk in the game's packet forms, into the
/// context's ring. Returns the run's draws and sets its PM4 (address, dwords), or 0: the run goes to the executor
/// (something the walk does not model, a fault on an object pointer, a ring the run does not fit).
extern "C" int b4s_ndraw_build_run(std::uint64_t srender, std::uint64_t gfx, std::uint64_t entries, std::uint32_t count,
                                   std::uint32_t context, std::uint64_t* stream_out, std::uint32_t* dwords_out) {
    using namespace BbNdraw;
    if (!Mesh() || !gfx || !entries || !count) {
        return 0;
    }
    const auto start = std::chrono::steady_clock::now();
    MeshRings& rings = MeshRingsFor(context);
    rings.stream.frame = rings.tables.frame = Rd<u32>(srender + 0x6789c); // sRender's frame number
    struct Buffers {
        std::vector<Expected> draws;
        std::vector<RegCheck> checks;
        std::vector<Sharp> sharps;
        std::vector<std::pair<u64, u64>> vbs;
        std::vector<UserData> user_data;
        std::vector<u32> arena;
        std::vector<u8> arena_written;
        std::vector<TableCopy> tables;
        std::vector<u32> stream;
        std::vector<u64> table_addresses;
        std::vector<SlotRef> slots;
    };
    thread_local Buffers b;
    b.draws.clear(), b.stream.clear(), b.table_addresses.clear(), b.slots.clear();
    const std::unique_ptr<Walk> walk(new Walk{b.draws, b.checks, b.sharps, b.vbs, b.user_data, b.arena,
                                              b.arena_written, b.tables, gfx + 0x2c8});
    walk->record = false;
    walk->stream = &b.stream;
    walk->table_addresses = &b.table_addresses;
    walk->table_ring = &rings.tables;
    walk->game_form = true;
    walk->invalid_counter = &walks_invalid;
    walk->srender = srender;
    walk->context = context;
    // Every native draw gets its 'NDSL' NOP (its pass and InputResourceOffsets copies), also with B4S_NDRAW_SLOT=0:
    // the identity fast paths read it (§19.4), the slot layout only when M2().
    walk->slot_refs = &b.slots;
    // The objects are the ones the executor would read right now; a fault ends the build (the run goes to it).
    sigjmp_buf recover;
    sigjmp_buf* const outer = runtime_fault_recover;
    volatile bool faulted = false;
    if (sigsetjmp(recover, 0)) {
        faulted = true;
    } else {
        runtime_fault_recover = &recover;
        walk->Run(entries, count);
    }
    runtime_fault_recover = outer;
    u32* out = nullptr;
    if (!faulted && !walk->invalid && !walk->unsupported && b.draws.size() == count) {
        out = rings.stream.Alloc(b.stream.size());
    }
    if (!out) {
        mesh_build_failed.fetch_add(1, std::memory_order_relaxed);
        mesh_build_failed_draws.fetch_add(count, std::memory_order_relaxed);
        return 0;
    }
    std::memcpy(out, b.stream.data(), 4 * b.stream.size());
    // The rings' own counts (NativeRing: per ring, a wrap within kMinWrapFrames of that ring's previous one is early).
    if (const u32 wraps = rings.stream.wraps + rings.tables.wraps,
        early = rings.stream.early_wraps + rings.tables.early_wraps, grows = rings.stream.grows + rings.tables.grows;
        wraps != rings.wraps_seen || early != rings.early_seen || grows != rings.grows_seen) {
        mesh_ring_wraps.fetch_add(wraps - rings.wraps_seen, std::memory_order_relaxed);
        mesh_ring_early_wraps.fetch_add(early - rings.early_seen, std::memory_order_relaxed);
        mesh_ring_grows.fetch_add(grows - rings.grows_seen, std::memory_order_relaxed);
        if (wraps != rings.wraps_seen) {
            const u32 gap = std::min(rings.stream.wraps ? rings.stream.last_gap : ~0u,
                                     rings.tables.wraps ? rings.tables.last_gap : ~0u);
            for (u32 seen = g_mesh_min_gap.load(std::memory_order_relaxed);
                 gap < seen && !g_mesh_min_gap.compare_exchange_weak(seen, gap, std::memory_order_relaxed);) {
            }
        }
        rings.wraps_seen = wraps;
        rings.early_seen = early;
        rings.grows_seen = grows;
        g_mesh_ring_bytes[context & 3].store(4 * u64(rings.stream.dwords + rings.tables.dwords),
                                             std::memory_order_relaxed);
    }
    *stream_out = reinterpret_cast<std::uint64_t>(out);
    *dwords_out = std::uint32_t(b.stream.size());
    u64 post = 0;
    for (const Expected& e : b.draws) {
        post += e.cls == ClassPost;
    }
    mesh_built_runs.fetch_add(1, std::memory_order_relaxed);
    mesh_built_post.fetch_add(post, std::memory_order_relaxed);
    mesh_built_mesh.fetch_add(b.draws.size() - post, std::memory_order_relaxed);
    mesh_build_ns.fetch_add(u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now() - start)
                                    .count()),
                            std::memory_order_relaxed);
    return int(b.draws.size());
}

namespace BbNdraw {

namespace {
std::atomic<std::uint32_t> g_gpu_vendor{0}; // B4S round 3: NoteGpuVendor (0: not known yet)
} // namespace

void NoteGpuVendor(std::uint32_t vendor_id) {
    std::uint32_t none = 0;
    g_gpu_vendor.compare_exchange_strong(none, vendor_id, std::memory_order_relaxed); // the first device's
}

Mode GetMode() {
    static const Mode mode = [] {
        const char* env = std::getenv("B4S_NDRAW_NATIVE");
        if (!env || !*env || env[0] == '0') {
            return Mode::Off;
        }
        const bool m2 = std::strcmp(env, "m2") == 0, mesh = std::strcmp(env, "mesh") == 0;
        const Mode m = std::strcmp(env, "1") == 0 || m2 || mesh ? Mode::Native
                       : std::strcmp(env, "compare") == 0       ? Mode::Compare
                                                                : Mode::Shadow;
        // B4S, 2026-12-10 (rounds 3 and 4, bbport_ndraw_gate.h): not on an Arm Mali, and not without the
        // draw-preparation workers, unless asked for
        if (m == Mode::Native) {
            const unsigned workers = BbNdrawGate::PrepWorkers(std::getenv("BB_PREP_WORKERS"), BbThreads::Available());
            const auto gate =
                BbNdrawGate::Check(g_gpu_vendor.load(std::memory_order_relaxed), EnvOn("B4S_NDRAW_MALI", false),
                                   workers, EnvOn("B4S_NDRAW_NO_WORKERS", false));
            if (gate == BbNdrawGate::Gate::Mali) {
                std::printf("GPU: nDraw native front end (B4S_NDRAW_NATIVE=%s) left off on this Arm Mali GPU: on a "
                            "Mali-G57 with PanVK it ran 30 %% slower with more visual errors "
                            "(docs/research/native-engine-2026-12-10.md §10); every draw goes through PM4 as without it. "
                            "B4S_NDRAW_MALI=1 turns it on for a test\n",
                            env);
                std::fflush(stdout);
                return Mode::Off;
            }
            if (gate == BbNdrawGate::Gate::NoWorkers) {
                std::printf("GPU: nDraw native front end (B4S_NDRAW_NATIVE=%s) left off: the draw-preparation workers "
                            "are off (BB_PREP_WORKERS=0: the light presets and phones with two fast cores), and without "
                            "them every native draw takes the slowest path (a POCO X3 NFC: 17.2 against 20.0 fps; "
                            "docs/research/native-engine-2026-12-10.md §11); every draw goes through PM4 as without it. "
                            "B4S_NDRAW_NO_WORKERS=1 turns it on for a test\n",
                            env);
                std::fflush(stdout);
                return Mode::Off;
            }
            if (g_gpu_vendor.load(std::memory_order_relaxed) == BbNdrawGate::kVendorArm) {
                std::printf("GPU: nDraw native front end on an Arm Mali GPU (B4S_NDRAW_MALI=1: a test)\n");
            }
            if (workers == 0) {
                std::printf("GPU: nDraw native front end without draw-preparation workers (B4S_NDRAW_NO_WORKERS=1: a "
                            "test)\n");
            }
        }
        std::printf("GPU: nDraw native front end (B4S_NDRAW_NATIVE=%s): %s\n", env,
                    mesh ? "runs of post-pass and indexed-mesh draws built from their objects on the game's render "
                           "threads (no executor PM4), applied by the decoder and the draw-preparation workers in the "
                           "marker's place (design doc §18)"
                    : m2 ? "runs of post-pass draws drawn from their objects (no executor PM4) in the API-slot layout, "
                           "set 0 from the descriptor-set cache (M2; a pass that does not fit goes back to PM4); each "
                           "draw the executor writes is compared with the state its nDraw objects imply"
                    : m == Mode::Native ? "runs of post-pass draws drawn from their objects (no executor PM4); each "
                                          "draw the executor writes is compared with the state its nDraw objects imply"
                    : m == Mode::Compare
                        ? "the image compare is not built yet (TODO, design doc §15.4): shadow compare only"
                        : "shadow compare: each draw the executor writes is compared with the state its nDraw objects "
                          "imply");
        if (mesh) {
            std::printf("GPU: B4S_NDRAW_NATIVE=mesh: native draws bound %s; the executor's runs %s\n",
                        EnvOn("B4S_NDRAW_SLOT", true) ? "in the API-slot layout (M2; B4S_NDRAW_SLOT=0: the PM4 way)"
                                                      : "the PM4 way (B4S_NDRAW_SLOT=0)",
                        EnvOn("B4S_NDRAW_COMPARE", false) ? "compared (B4S_NDRAW_COMPARE=1)"
                                                          : "not compared (B4S_NDRAW_COMPARE=1 to compare them)");
        }
        return m;
    }();
    return mode;
}

bool Mesh() {
    static const bool mesh = std::strcmp(NativeEnv(), "mesh") == 0 && GetMode() == Mode::Native;
    return mesh;
}

bool Comparing() {
    static const bool comparing = !Mesh() || EnvOn("B4S_NDRAW_COMPARE", false);
    return comparing;
}

bool M2() {
    static const bool m2 = (std::strcmp(NativeEnv(), "m2") == 0 && GetMode() == Mode::Native) ||
                           (Mesh() && EnvOn("B4S_NDRAW_SLOT", true));
    return m2;
}

void SetExtentSource(const u32* cb_extents, const u32* db_extent) {
    g_cb_extent = cb_extents;
    g_db_extent = db_extent;
}

std::span<const u32> NativeStream(const u32* payload, u32 dwords) {
    if (dwords < MarkerDwords || payload[0] != MarkerMagic || payload[1] != MarkerMeshVersion) {
        return {};
    }
    const u64 address = payload[4] | u64(payload[5]) << 32;
    const u32 n = payload[6], context = payload[7] & 3;
    const u64 lo = g_mesh_stream_lo[context].load(std::memory_order_acquire);
    if (!lo || !n || (address & 3) || address < lo ||
        address + 4ull * n > g_mesh_stream_hi[context].load(std::memory_order_relaxed)) {
        return {}; // counted by OnMarker (the GPU command thread)
    }
    return {reinterpret_cast<const u32*>(address), n};
}

bool ReadSlotNop(const u32* data, u32 dwords, SlotDraw& draw) {
    constexpr u32 bytes = Shader::SlotLayout::IroBytes;
    if (dwords < Walk::kSlotNopDwords - 1 || data[0] != Walk::kSlotNopMagic) {
        return false;
    }
    const u64 pass = data[1] | u64(data[2]) << 32;
    const u64 iro[2] = {data[3] | u64(data[4]) << 32, data[5] | u64(data[6]) << 32};
    if (!InMeshTables(iro[0], bytes) || !InMeshTables(iro[1], bytes)) {
        return false;
    }
    // Runs repeat their pass: the layouts are built again only when the pass or its tables change.
    if (draw.pass != pass ||
        std::memcmp(draw.layouts[0].iro.data(), reinterpret_cast<const void*>(iro[0]), bytes) ||
        std::memcmp(draw.layouts[1].iro.data(), reinterpret_cast<const void*>(iro[1]), bytes)) {
        draw.pass = pass;
        for (u32 stage = 0; stage < 2; ++stage) { // Shader::SlotStage: 0 the VS object, 1 PS
            draw.layouts[stage].Set(reinterpret_cast<const u8*>(iro[stage]), bytes, stage);
        }
    }
    // The walk's flag (Walk::Emit, kSlotRingOnly): no global-table pointer in either stage's IRO (+0xc), and no PS
    // left bound from before the run.
    draw.ring_only = (data[7] & Walk::kSlotRingOnly) != 0;
    draw.tag = reinterpret_cast<u64>(data);
    return true;
}

bool SlotWanted(const SlotDraw& draw) {
    return M2() && !Refused(draw.pass);
}

const SlotDraw* CurrentNativeSlot() {
    return g_in_native && g_native_slot_set ? &g_native_slot : nullptr;
}

bool InNativeDraw() {
    return g_in_native;
}

bool FastPaths() {
    static const bool on = [] {
        const bool fast = Mesh() && EnvOn("B4S_NDRAW_FAST", true);
        if (Mesh()) {
            std::printf("GPU: B4S_NDRAW_NATIVE=mesh: identity fast paths for native draws %s (design doc §19)\n",
                        fast ? "on (B4S_NDRAW_FAST=0: off)" : "off (B4S_NDRAW_FAST=0)");
        }
        return fast;
    }();
    return on;
}

void CountNativeDraw(NativePath path, u64 ns, bool slot_layout, NativePrepMiss miss) {
    native_path_draws[path].fetch_add(1, std::memory_order_relaxed);
    native_path_ns[path].fetch_add(ns, std::memory_order_relaxed);
    native_slot_layout_draws.fetch_add(slot_layout, std::memory_order_relaxed);
    if (path == PathUnprepared) {
        native_prep_miss[miss].fetch_add(1, std::memory_order_relaxed);
    }
}

void CountSlotTextureSet(bool hit) {
    slot_texture_sets[hit ? 1 : 0].fetch_add(1, std::memory_order_relaxed);
}

bool Phases() {
    static const bool on = Mesh() && EnvOn("B4S_NDRAW_PHASES", false);
    return on;
}

void AddPhases(const u64* ticks) {
    u64 previous = ticks[PhaseStart];
    if (!previous) {
        return;
    }
    for (int p = PhaseStart + 1; p < NumPhases; ++p) {
        if (ticks[p]) {
            phase_ticks[p].fetch_add(ticks[p] - previous, std::memory_order_relaxed);
            previous = ticks[p];
        }
    }
    phase_draws.fetch_add(1, std::memory_order_relaxed);
}

void AddStreamReuse(u64 reused, u64 bytes, u64 copied) {
    stream_reused.fetch_add(reused, std::memory_order_relaxed);
    stream_reused_bytes.fetch_add(bytes, std::memory_order_relaxed);
    stream_copied.fetch_add(copied, std::memory_order_relaxed);
}

void NativeSlot(const u32* data, u32 dwords) {
    if (dwords >= Walk::kSlotNopDwords - 1 && data[0] == Walk::kSlotNopMagic) { // other NOPs (size hints) leave it
        g_native_slot_set = ReadSlotNop(data, dwords, g_native_slot);
    }
}

void BeginNativeDraw() {
    g_in_native = true;
}

void EndNativeDraw() {
    g_in_native = false;
    g_native_slot_set = false;
}

void NativeRunDone(u32 draws, u32 prepared, u64 ns) {
    mesh_replayed_runs.fetch_add(1, std::memory_order_relaxed);
    mesh_replayed_draws.fetch_add(draws, std::memory_order_relaxed);
    mesh_prepared.fetch_add(prepared, std::memory_order_relaxed);
    mesh_replay_ns.fetch_add(ns, std::memory_order_relaxed);
}

const SlotDraw* CurrentSlotDraw() {
    if (Mesh()) {
        if (!g_in_native || !g_native_slot_set) {
            return nullptr;
        }
        if (Refused(g_native_slot.pass)) {
            fallbacks[int(Fallback::Refused)].fetch_add(1, std::memory_order_relaxed);
            return nullptr;
        }
        return &g_native_slot;
    }
    if (!g_current || g_current->slot < 0 || std::size_t(g_current->slot) >= g_slot_draws.size()) {
        return nullptr;
    }
    const SlotDraw& draw = g_slot_draws[g_current->slot];
    if (Refused(draw.pass)) {
        fallbacks[int(Fallback::Refused)].fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }
    return &draw;
}

void CountFallback(u64 pass, Fallback why) {
    fallbacks[int(why)].fetch_add(1, std::memory_order_relaxed);
    if (why == Fallback::StageFailed || why == Fallback::Unsupported || why == Fallback::Bind) {
        Refuse(pass);
    }
}

void CountSlotDraw() {
    slot_draws_bound.fetch_add(1, std::memory_order_relaxed);
}

void AddCacheCounts(const CacheCounts& c) {
    const u64 values[8] = {c.hits, c.misses, c.one_shots, c.touches, c.alive, c.allocated, c.reused, c.retired};
    for (int i = 0; i < 8; ++i) {
        if (i == 4) {
            cache_counts[i].store(values[i], std::memory_order_relaxed);
        } else {
            cache_counts[i].fetch_add(values[i], std::memory_order_relaxed);
        }
    }
}

const std::vector<u32>* OnMarker(const u32* payload, u32 dwords) {
    if (dwords >= MarkerDwords && payload[0] == MarkerMagic && payload[1] == MarkerMeshVersion) {
        mesh_bad_markers.fetch_add(1, std::memory_order_relaxed); // NativeStream did not take it: its run is lost
        return nullptr;
    }
    const bool native = dwords >= MarkerDwords && payload[1] == MarkerNativeVersion;
    if (dwords < MarkerDwords || payload[0] != MarkerMagic || (payload[1] != MarkerVersion && !native)) {
        return nullptr;
    }
    markers.fetch_add(1, std::memory_order_relaxed);
    if (g_next < g_draws.size()) {
        missed_draws.fetch_add(g_draws.size() - g_next, std::memory_order_relaxed);
    }
    g_draws.clear();
    g_checks.clear();
    g_sharps.clear();
    g_vbs.clear();
    g_user_data.clear();
    g_arena.clear();
    g_arena_written.clear();
    g_tables.clear();
    g_next = 0;
    g_current = nullptr;
    const u64 entries = payload[4] | u64(payload[5]) << 32;
    const u32 count = payload[6];
    if (!entries || count > 0x40000) {
        return nullptr;
    }
    const u64 gfx = payload[9] | u64(payload[10]) << 32;
    const std::unique_ptr<Walk> walk(new Walk{g_draws, g_checks, g_sharps, g_vbs, g_user_data, g_arena,
                                              g_arena_written, g_tables, gfx ? gfx + 0x2c8 : 0});
    walk->invalid_counter = &walks_invalid;
    walk->srender = payload[2] | u64(payload[3]) << 32;
    walk->context = payload[7];
    g_slot_refs.clear();
    g_slot_draws.clear();
    if (native) { // the guest skipped the executor for this run (b4s/ndraw_stats.cpp NativeSplit): draw it here
        g_native_stream.clear();
        g_table_addresses.clear();
        if (!g_native_ring_memory) {
            g_native_ring_memory.reset(new u32[kNativeRingDwords]);
            g_native_ring = {g_native_ring_memory.get(), kNativeRingDwords, 0};
        }
        walk->stream = &g_native_stream;
        walk->table_addresses = &g_table_addresses;
        walk->table_ring = &g_native_ring;
        if (M2()) {
            walk->slot_refs = &g_slot_refs;
        }
    }
    // The walk reads the game's objects when the decoder reaches the marker. A pointer there can be stale: an
    // object freed or reused by then (phone, 2026-12-03, battle start after the scene load: an RT set whose RTV
    // pointer was 0x176fa). A fault in the walk returns here (runtime_fault_recover, as the draw-preparation
    // workers do); the chunk keeps the draws walked so far, the rest are not compared (or not drawn, in a native
    // run: the guest side does not make runs native right after a long pause, see b4s/ndraw_stats.cpp).
    // =m2: the slot layouts of the run's passes, from their objects' InputResourceOffsets tables (0xdc bytes each),
    // under the same fault recovery (a fault leaves the later draws without one: those go the M1 way).
    constexpr u32 bytes = Shader::SlotLayout::IroBytes;
    sigjmp_buf recover;
    if (sigsetjmp(recover, 0)) {
        runtime_fault_recover = nullptr;
        walks_faulted.fetch_add(1, std::memory_order_relaxed);
    } else {
        runtime_fault_recover = &recover;
        walk->Run(entries, count);
        for (const SlotRef& ref : g_slot_refs) {
            SlotDraw& d = g_slot_draws.emplace_back();
            d.pass = ref.pass;
            d.layouts[0].Set(reinterpret_cast<const u8*>(ref.vso + 0x34), bytes, 0);
            d.layouts[1].Set(reinterpret_cast<const u8*>(ref.pso + 0x20), bytes, 1);
        }
        runtime_fault_recover = nullptr;
    }
    if (!native) {
        return nullptr;
    }
    native_runs.fetch_add(1, std::memory_order_relaxed);
    native_draws.fetch_add(g_draws.size(), std::memory_order_relaxed);
    return &g_native_stream;
}

void OnDraw(const AmdGpu::Regs& regs, bool indexed, u32 index_offset) {
    g_current = nullptr;
    if (g_in_native || !Comparing()) { // a draw of a version-4 run, or =mesh without the compare
        return;
    }
    if (g_next >= g_draws.size()) {
        unexpected_draws.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const Expected& e = g_draws[g_next++];
    g_current = &e;
    compared[e.cls].fetch_add(1, std::memory_order_relaxed);
    bool ok = true;
    const auto mismatch = [&](u8 field, const char* what, u32 reg, u64 want, u64 got) {
        ok = false;
        field_mismatch[field].fetch_add(1, std::memory_order_relaxed);
        Example(field, what, reg, want, got, e);
    };
    if (indexed != e.indexed) {
        mismatch(FKind, "indexed", 0, e.indexed, indexed);
    }
    if (regs.num_indices != e.count) {
        mismatch(FCount, "", 0, e.count, regs.num_indices);
    }
    if (e.indexed && indexed) {
        if (index_offset != e.start) {
            mismatch(FStart, "", 0, e.start, index_offset);
        }
        if (e.index_base && (regs.index_base_address.Address<u64>() & ~u64(1)) != (e.index_base & ~u64(1))) {
            mismatch(FIndexBase, "", 0, e.index_base, regs.index_base_address.Address<u64>());
        }
        if (regs.index_buffer_type.index_type != AmdGpu::IndexType::Index16) {
            mismatch(FIndexType, "16-bit", 0, 0, u64(regs.index_buffer_type.index_type));
        }
        if (regs.max_index_size != e.count) { // DRAW_INDEX_OFFSET_2's max size: the count (0xee8310)
            mismatch(FCount, "max index size", 0, e.count, regs.max_index_size);
        }
    }
    if (e.instances_known && regs.num_instances.NumInstances() != e.instances) {
        mismatch(FInstances, "", 0, e.instances, regs.num_instances.NumInstances());
    }
    for (u32 i = e.checks_begin; i < e.checks_end; ++i) {
        const RegCheck& c = g_checks[i];
        const u32 got = regs.reg_array[c.index];
        if ((got & c.mask) != (c.value & c.mask)) {
            const u32 reg = c.index >= Uc ? c.index - Uc : c.index >= Ctx ? c.index - Ctx : c.index - Sh;
            mismatch(c.field, c.index >= Uc ? "uconfig" : c.index >= Ctx ? "" : "sh", reg, c.value & c.mask,
                     got & c.mask);
        }
    }
    // The target size hints the decoder took from the target packets (liverpool.cpp SetContextReg): the texture cache
    // sizes render targets by them.
    for (u32 i = 0; g_cb_extent && g_db_extent && i < 5; ++i) {
        if (e.extent_known & (1u << i)) {
            const u32 got = i < 4 ? g_cb_extent[i] : *g_db_extent;
            if (got != e.extent[i]) {
                mismatch(FExtent, i < 4 ? "CB size hint" : "DB size hint", i, e.extent[i], got);
            }
        }
    }
    if (e.user_data >= 0) { // the CUE's user data: dwords by value, table pointers by the tables' content
        const UserData& ud = g_user_data[e.user_data];
        for (u32 st = 0; st < 2; ++st) {
            const u32 base = Sh + (st ? 0x4c : 0x0c);
            for (u32 i = 0; i < 16; ++i) {
                const UserDataSlot& slot = ud.slot[st][i];
                const u32 got = regs.reg_array[base + i];
                if (slot.kind == 1 && got != slot.value) {
                    mismatch(FUserData, st ? "VS" : "PS", (st ? 0x4c : 0x0c) + i, slot.value, got);
                } else if (slot.kind == 2 && i + 1 < 16 && ud.slot[st][i + 1].kind == 3) {
                    const u64 pointer = got | u64(regs.reg_array[base + i + 1]) << 32;
                    const TableCopy& t = g_tables[slot.value];
                    for (u32 d = slot.offset; d < t.count; ++d) {
                        if (!g_arena_written[t.begin + d]) {
                            continue;
                        }
                        const u32 actual = pointer ? Rd<u32>(pointer + 4ull * (d - slot.offset)) : 0;
                        if (actual != g_arena[t.begin + d]) {
                            mismatch(FTable, st ? "VS table dword" : "PS table dword", d, g_arena[t.begin + d], actual);
                            break;
                        }
                    }
                }
            }
        }
    }
    if (ok) {
        matched[e.cls].fetch_add(1, std::memory_order_relaxed);
    }
}

void OnPipeline(const Vulkan::GraphicsPipeline* pipeline) {
    if (!g_current || !pipeline) {
        return;
    }
    const Expected& e = *g_current;
    g_current = nullptr;
    const auto explained = [&](u8 kind, const u32* w, u32 dwords) {
        for (u32 i = e.sharps_begin; i < e.sharps_end; ++i) {
            const Sharp& s = g_sharps[i];
            if (s.kind == kind && !std::memcmp(s.w, w, 4 * dwords)) {
                return true;
            }
        }
        return false;
    };
    for (const Shader::Info* info : pipeline->GetStages()) {
        if (!info) {
            continue;
        }
        const u32* flat = info->FlatUserData().data();
        for (const auto& image : info->images) {
            AmdGpu::Image sharp{};
            if (!image.Fetch(flat, &sharp)) {
                continue;
            }
            fetched[0].fetch_add(1, std::memory_order_relaxed);
            u32 w[8];
            std::memcpy(w, &sharp, sizeof w);
            if (!explained(0, w, image.is_r128 ? 4 : 8)) {
                unexplained[0].fetch_add(1, std::memory_order_relaxed);
                field_mismatch[FTex].fetch_add(1, std::memory_order_relaxed);
                Example(FTex, "T# dw0", 0, 0, w[0], e);
            }
        }
        for (const auto& sampler : info->samplers) {
            AmdGpu::Sampler sharp{};
            if (!sampler.sharp_fetch.Fetch(flat, &sharp)) {
                continue;
            }
            fetched[1].fetch_add(1, std::memory_order_relaxed);
            u32 w[4];
            std::memcpy(w, &sharp, sizeof w);
            if (!explained(1, w, 4)) {
                unexplained[1].fetch_add(1, std::memory_order_relaxed);
                field_mismatch[FSmp].fetch_add(1, std::memory_order_relaxed);
                Example(FSmp, "S# dw0", 0, 0, w[0], e);
            }
        }
        for (const auto& buffer : info->buffers) {
            if (buffer.IsSpecial() || buffer.post_op == Shader::SharpFetchPostOp::OffsetByProgramBase) {
                continue; // the renderer's own buffers, constants embedded in the shader
            }
            AmdGpu::Buffer sharp{};
            if (!buffer.sharp_fetch.Fetch(flat, &sharp)) {
                continue;
            }
            fetched[2].fetch_add(1, std::memory_order_relaxed);
            u32 w[4];
            std::memcpy(w, &sharp, sizeof w);
            if (explained(2, w, 4)) {
                continue;
            }
            const u64 base = sharp.base_address;
            bool vertex = false;
            for (u32 i = e.vb_begin; i < e.vb_end && !vertex; ++i) {
                vertex = base >= g_vbs[i].first && base < g_vbs[i].second;
            }
            if (!vertex) {
                unexplained[2].fetch_add(1, std::memory_order_relaxed);
                field_mismatch[FBuf].fetch_add(1, std::memory_order_relaxed);
                Example(FBuf, "V# base", 0, 0, base, e);
            }
        }
    }
}

void Report(double frames, double seconds) {
    if (!Active() || frames <= 0) {
        return;
    }
    (void)seconds;
    u64 all = 0, ok = 0;
    std::string classes;
    for (int c = 0; c < NumClasses; ++c) {
        const u64 n = compared[c].exchange(0), m = matched[c].exchange(0);
        all += n;
        ok += m;
        char item[64];
        std::snprintf(item, sizeof item, "%s%s %.0f/frame (%.1f %% matched)", c ? ", " : "", kClassName[c], n / frames,
                      n ? 100.0 * double(m) / double(n) : 0.0);
        classes += item;
    }
    std::string fields;
    for (int f = 0; f < NumFields; ++f) {
        if (const u64 n = field_mismatch[f].exchange(0)) {
            char item[48];
            std::snprintf(item, sizeof item, " %s=%.1f", kFieldName[f], n / frames);
            fields += item;
        }
    }
    const double tex = fetched[0].exchange(0) / frames, smp = fetched[1].exchange(0) / frames,
                 buf = fetched[2].exchange(0) / frames;
    const double runs = native_runs.exchange(0) / frames, drawn = native_draws.exchange(0) / frames;
    if (const u64 n = walks_faulted.exchange(0)) {
        std::printf("Native shadow: %llu chunk walks ended by a fault on a stale object pointer (the rest of those "
                    "chunks not compared)\n",
                    static_cast<unsigned long long>(n));
    }
    if (const u64 n = walks_invalid.exchange(0)) {
        std::printf("Native shadow: %llu chunk walks stopped at a null pass, shader or state object (the rest of "
                    "those chunks not compared or built)\n",
                    static_cast<unsigned long long>(n));
    }
    if (Mesh()) {
        const u64 built = mesh_built_runs.exchange(0), post = mesh_built_post.exchange(0),
                  mesh = mesh_built_mesh.exchange(0), build_ns = mesh_build_ns.exchange(0);
        const u64 replayed = mesh_replayed_draws.exchange(0), prepared = mesh_prepared.exchange(0),
                  replay_ns = mesh_replay_ns.exchange(0);
        double ring_mb = 0;
        for (const auto& bytes : g_mesh_ring_bytes) {
            ring_mb += double(bytes.load(std::memory_order_relaxed)) / (1 << 20);
        }
        char gap_text[24] = "-";
        if (const u32 gap = g_mesh_min_gap.exchange(~0u); gap != ~0u) {
            std::snprintf(gap_text, sizeof gap_text, "%u", gap);
        }
        u64 guest[6] = {}; // b4s/ndraw_stats.cpp: native runs, draws; executor runs, draws; border-colour entries
        if (b4s_ndraw_guest_counts) {
            b4s_ndraw_guest_counts(guest);
        }
        std::printf("Native mesh (B4S_NDRAW_NATIVE=mesh): built on the render threads %.1f runs/frame, %.1f draws/frame "
                    "(post %.1f, mesh %.1f), %.2f us/draw (%.2f ms a frame); left to the executor: %.1f runs/frame "
                    "(%.1f draws), of them %.1f runs (%.1f draws) the walk did not build, and %.1f entries/frame with a "
                    "border colour table; GPU thread: %.1f runs/frame, %.1f draws/frame replayed, %.1f %% with a "
                    "prepared pipeline ready, %.2f us/draw (the draws included); %llu bad markers; rings %.1f MB (grew "
                    "%llu times), wrapped %llu times (%llu within %u frames of that ring's previous wrap: memory reused "
                    "too early; fewest frames between two wraps of a ring %s)\n",
                    built / frames, (post + mesh) / frames, post / frames, mesh / frames,
                    post + mesh ? 1e-3 * double(build_ns) / double(post + mesh) : 0.0, 1e-6 * double(build_ns) / frames,
                    guest[2] / frames, guest[3] / frames, mesh_build_failed.exchange(0) / frames,
                    mesh_build_failed_draws.exchange(0) / frames, guest[4] / frames,
                    mesh_replayed_runs.exchange(0) / frames, replayed / frames,
                    replayed ? 100.0 * double(prepared) / double(replayed) : 0.0,
                    replayed ? 1e-3 * double(replay_ns) / double(replayed) : 0.0,
                    static_cast<unsigned long long>(mesh_bad_markers.exchange(0)), ring_mb,
                    static_cast<unsigned long long>(mesh_ring_grows.exchange(0)),
                    static_cast<unsigned long long>(mesh_ring_wraps.exchange(0)),
                    static_cast<unsigned long long>(mesh_ring_early_wraps.exchange(0)), kMinWrapFrames, gap_text);
        u64 n[NumNativePaths], t[NumNativePaths], miss[NumPrepMiss];
        u64 all = 0;
        for (int i = 0; i < NumNativePaths; ++i) {
            n[i] = native_path_draws[i].exchange(0);
            t[i] = native_path_ns[i].exchange(0);
            all += n[i];
        }
        for (int i = 0; i < NumPrepMiss; ++i) {
            miss[i] = native_prep_miss[i].exchange(0);
        }
        const auto us = [&](int i) { return n[i] ? 1e-3 * double(t[i]) / double(n[i]) : 0.0; };
        const u64 sets_hit = slot_texture_sets[1].exchange(0), sets_missed = slot_texture_sets[0].exchange(0);
        std::printf("Native draw paths (B4S_NDRAW_FAST%s): per frame %.1f draws, %.1f in the slot layout; identity "
                    "(prepared, user data from the worker) %.1f at %.2f us/draw; prepared %.1f at %.2f us/draw; not "
                    "prepared %.1f at %.2f us/draw; skipped %.1f; Rasterizer::Draw %.2f us/draw over all; no prepared "
                    "state: no prepared draw %.1f, worker not there yet %.1f, unavailable %.1f, registers differ %.1f, other layout "
                    "%.1f, user data, program or pipeline differ %.1f; slot-layout texture sets from the memo %.1f of %.1f; "
                    "stream copies in the runs: %.1f reused (%.1f KB), %.1f made\n",
                    FastPaths() ? "" : "=0", all / frames, native_slot_layout_draws.exchange(0) / frames,
                    n[PathIdentity] / frames, us(PathIdentity), n[PathPrepared] / frames, us(PathPrepared),
                    n[PathUnprepared] / frames, us(PathUnprepared), n[PathSkipped] / frames,
                    all ? 1e-3 * double(t[0] + t[1] + t[2] + t[3] + t[PathMemo]) / double(all) : 0.0,
                    miss[MissNone] / frames,
                    miss[MissPending] / frames, miss[MissUnavailable] / frames, miss[MissChecksum] / frames,
                    miss[MissSlot] / frames, miss[MissVerify] / frames, sets_hit / frames,
                    (sets_hit + sets_missed) / frames, stream_reused.exchange(0) / frames,
                    stream_reused_bytes.exchange(0) / frames / 1024.0, stream_copied.exchange(0) / frames);
        if (n[PathMemo]) { // B4S B4S_SELECT_MEMO (docs/research/native-engine-2026-12-10.md §6): only with the memo on
            std::printf("Native draw paths: of these draws, %.1f a frame had their pipeline from the selection memo "
                        "(B4S_SELECT_MEMO) at %.2f us/draw (not in identity, prepared or not prepared above)\n",
                        n[PathMemo] / frames, us(PathMemo));
        }
        if (Phases()) {
#if defined(__aarch64__)
            u64 frequency;
            __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
            const double ticks_per_us = double(frequency) / 1e6;
#else
            const double ticks_per_us = 1000.0; // not measured off arm64
#endif
            static const char* const kPhaseName[NumPhases] = {
                "", "select", "targets", "bind", "begin", "inputs", "descriptors", "dynamic", "record", "kick"};
            const u64 timed = phase_draws.exchange(0);
            std::string parts;
            double total = 0;
            for (int p = PhaseStart + 1; p < NumPhases; ++p) {
                const double us = timed ? double(phase_ticks[p].exchange(0)) / ticks_per_us / double(timed) : 0.0;
                total += us;
                char item[48];
                std::snprintf(item, sizeof item, "%s%s %.2f", p > PhaseStart + 1 ? ", " : "", kPhaseName[p], us);
                parts += item;
            }
            std::printf("Identity draw parts (B4S_NDRAW_PHASES, us per draw, %.1f draws/frame timed): %s; sum %.2f\n",
                        timed / frames, parts.c_str(), total);
        }
    } else if (GetMode() == Mode::Native) {
        std::printf("Native runs (B4S_NDRAW_NATIVE=%s): %.1f runs/frame, %.1f draws/frame drawn from their objects "
                    "(compared below with the rest)\n",
                    M2() ? "m2" : "1", runs, drawn);
    }
    if (M2()) {
        u64 c[8], f[int(Fallback::Count)];
        for (int i = 0; i < 8; ++i) {
            c[i] = i == 4 ? cache_counts[i].load() : cache_counts[i].exchange(0);
        }
        for (int i = 0; i < int(Fallback::Count); ++i) {
            f[i] = fallbacks[i].exchange(0);
        }
        const auto ull = [](u64 v) { return static_cast<unsigned long long>(v); };
        std::printf("M2 (B4S_NDRAW_NATIVE=%s): %.1f draws/frame in the slot layout; set 0 per frame: %.1f cache hits, "
                    "%.1f misses, %.1f one-shots, %.1f rebinds of the previous draw's; sets: %llu allocated, %llu "
                    "reused, %llu retired, %llu alive; fallbacks per frame: refused pass %.1f, no pipeline yet %.1f, "
                    "stage does not fit %.1f, unsupported table %.1f, bind %.1f (dropped), set 0 from the heap %.1f; "
                    "%u passes refused\n",
                    Mesh() ? "mesh" : "m2", slot_draws_bound.exchange(0) / frames, c[0] / frames, c[1] / frames,
                    c[2] / frames, c[3] / frames, ull(c[5]), ull(c[6]), ull(c[7]), ull(c[4]),
                    f[int(Fallback::Refused)] / frames, f[int(Fallback::NoPipeline)] / frames,
                    f[int(Fallback::StageFailed)] / frames, f[int(Fallback::Unsupported)] / frames,
                    f[int(Fallback::Bind)] / frames, f[int(Fallback::HeapSet0)] / frames, g_refused_count.load());
    }
    if (!Comparing()) {
        markers.exchange(0);
        return;
    }
    std::printf("Native shadow (B4S_NDRAW_NATIVE): %.1f markers/frame; draws compared %.0f/frame, %.1f %% fully matched "
                "(%s); PM4 draws without a marker %.1f/frame, expected draws not seen %.1f/frame; mismatches per "
                "frame by field:%s; descriptors read per frame: T# %.0f (%.1f unexplained), S# %.0f (%.1f), "
                "buffers %.0f (%.1f)\n",
                markers.exchange(0) / frames, all / frames, all ? 100.0 * double(ok) / double(all) : 0.0, classes.c_str(),
                unexpected_draws.exchange(0) / frames, missed_draws.exchange(0) / frames,
                fields.empty() ? " none" : fields.c_str(), tex, unexplained[0].exchange(0) / frames, smp,
                unexplained[1].exchange(0) / frames, buf, unexplained[2].exchange(0) / frames);
    std::scoped_lock lk{examples_mutex};
    for (const std::string& example : examples) {
        std::printf("Native shadow: first difference: %s\n", example.c_str());
    }
    examples.clear();
    example_count.fill(0);
}

} // namespace BbNdraw
