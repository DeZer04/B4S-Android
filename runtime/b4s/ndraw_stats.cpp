// B4S nDraw, Phase 1: a shadow decoder of the game's sRender command lists, with statistics
// (docs/research/ndraw-native-feasibility.md, "Phase 1"). Nothing in the game or the renderer changes.
//
// B4S_NDRAW_STATS=1 (needs B4S_RECOMP: the executor must run natively): the command-list executor 0xdbf170
// (sRender*, context) runs through a host wrapper (b4s_recomp_bridge_wrap). Before calling the recompiled
// executor unchanged, the wrapper walks the context's chunk of the frame's list exactly as the executor
// will: the 7 command types, the type-5 merge, nested lists, and the executor's per-context "current state"
// record (which RT set, state set, targets, blend/depth-stencil/raster objects, shaders are bound), so the
// counts are what the executor emits. The three render threads walk their chunks in parallel; each merges
// its results into the frame under one lock. Every 5 s game.log gets "ndraw:" lines (format in the doc):
// commands by type, draws, passes, state switches, pipeline keys, how often the bound resources are the
// same as the previous draw's, and per object class (keyed by guest pointer) the distinct objects per
// frame, how many of them the previous frame used too, and how many live in cDraw's per-frame memory.
// B4S_NDRAW_STATS=2 also logs one line per frame (what tools/ndraw/ndraw_decode.py prints for a dump).
//
// B4S_NDRAW_DUMP=<n> (implies the statistics): captures n consecutive frames (each chunk's list and every
// object the walk reads, CB contents included) into <dir>/ndraw-<date>-<time>.bin for
// tools/ndraw/ndraw_decode.py, which repeats the walk offline. A capture starts when the trigger file
// exists (B4S_NDRAW_DUMP_TRIGGER, default <dir>/ndraw.trigger; checked once a second, deleted when the
// capture starts) and once B4S_NDRAW_DUMP_AT=<s> seconds after the first frame. <dir>: B4S_NDRAW_DUMP_DIR,
// else the folder of B4S_LOG_FILE (the app: /sdcard/B4S/logs), else the working folder. Bytes are copied
// through a pipe (write() fails with EFAULT instead of faulting), so a bad pointer cannot crash a capture.
//
// B4S_NDRAW_PASSES=1 (implies the statistics walk): each distinct shader pass the walk meets is written once
// to <dir>/ndraw-passes-<date>-<time>.bin, flushed per pass, for the offline shader work. Each record holds the
// binding dwords, the InputLayout elements, the Gnmx shader structs, the code through the OrbShdr footer, both
// InputResourceOffsets tables and the fetch shader (format: docs/research/ndraw-native-design.md §14; reader:
// tools/ndraw/ndraw_passes.py). Passes are deduplicated by content, not by pointer.
//
// B4S_NDRAW_NATIVE=1 (design doc §15.4-15.5): runs of post-pass draws get a version-3 marker instead of
// the executor's PM4; the renderer draws them itself (NativeSplit below). B4S_NDRAW_NATIVE=m2 (§16): the same, with
// the renderer binding them in the API-slot layout; a pass it refused (b4s_ndraw_pass_refused) goes to the executor.
// B4S_NDRAW_NATIVE=mesh (§18): runs of post-pass and indexed-mesh draws (gpu/shim/bbport_ndraw_class.h; not with a
// border colour table) are built here, on the render thread, by the renderer's walk (b4s_ndraw_build_run) into a
// ring, and get a version-4 marker pointing at that PM4; the executor runs only for the rest. Version-2 markers (the
// compare) only with B4S_NDRAW_COMPARE=1.
//
// B4S_NDRAW_NATIVE (shadow; docs/research/ndraw-native-design.md): before the executor writes its PM4 for a
// chunk, the wrapper puts a private NOP (payload gpu/shim/bbport_ndraw.h MarkerMagic, version 2: sRender, a
// host copy of the chunk's entries and their count, the context, the frame, the GfxContext) into the context's command buffer
// at the cursor, as the Gnm
// methods do (end at GfxContext +8, cursor +0x10); the renderer compares the PM4 draws that follow with the
// state the chunk's objects imply. A chunk whose buffer has no room for it gets no marker (counted).
//
// Guest layouts (image offsets; "verified" = read in the disassembly, see the doc):
//   sRender +0x1100900 + i*0x20: context i {+8 GfxContext*, +0x10 entries, +0x18 count u32}; +0x678a0:
//     3 pointers to cDraw's per-frame memory (by frame number % 3; bump allocator 0xdc2100, reset by
//     sRender::render, size u32 +0x678bc): commands, RT sets, state sets and bindings live there;
//     +0x8678c0: the flattened lists, 2 x 4 MB (frames alternate).
//   list entry (16 B): +0 sort key, +8 command*. Command: dword +0 bits 16-19 type; +8 RT set*, +0x10 state
//     set*, +0x18 binding*, +0x20 geometry*, +0x28 count, +0x2c first index/vertex, +0x30.. per type.
//   RT set: +0..+0x18 RTV*[4], +0x20 DSV*, +0x28 flags, +0x2c viewports, +0x80 scissors, +0xd4 size.
//   RTV +0x20 sce::Gnm::RenderTarget* (+0 CB_COLOR_BASE, +0x10 CB_COLOR_INFO, +0x14 CB_COLOR_ATTRIB);
//   DSV +0x20 DepthRenderTarget* (+0 DB_Z_INFO, +4 DB_STENCIL_INFO, +0x10 DB_Z_WRITE_BASE).
//   state set: +0 blend colour, +4 stencil ref (byte 0) and raster variant (bit 8), +8 BlendState*,
//     +0x10 DepthStencilState*, +0x18 RasterizerState*; each state object has its id at +0x10.
//   binding: dword +0 bits 21-28 primitive type; +8 pass*; +0x10 resources (8 B each). Pass: +8 binding
//     dwords, +0x10/+0x14/+0x18 VS/PS/GS group counts (bytes: total, samplers, textures, CBs), +0x28 VS
//     object (+0x18 VsShader*, +0x20 EsShader* when a GS is used, +0x28 fetch shader), +0x30 PS object
//     (+0x18 PsShader*), +0x38 GS object (+0x18 GsShader*), +0x58 InputLayout*.
//   geometry: +0..+0x18 VB*[4], +0x20 strides (4 bytes), +0x24 offsets u32[4], +0x38 IB*.
#include "recomp_bridge.h"

#include "b4s_recomp.h"
#include "../gpu/shim/bbport_ndraw_class.h" // B4S_NDRAW_NATIVE: the native classes (not on b4s_core's include path)

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#if defined(__ANDROID__) && !defined(B4S_NDRAW_TEST)
#include <android/log.h>
#endif

// B4S_NDRAW_NATIVE=1: whether the renderer replays native runs (gpu/shim/bbport_ndraw.cpp; absent in tests).
extern "C" int b4s_ndraw_native_ready(void) __attribute__((weak));
// B4S_NDRAW_NATIVE=m2: whether the renderer refused a pass (its draws did not fit the API-slot layout; same file).
extern "C" int b4s_ndraw_pass_refused(uint64_t pass) __attribute__((weak));
// B4S_NDRAW_NATIVE=mesh: a native run built by the renderer's walk on this thread (same file): its draws (0: the run
// goes to the executor) and its PM4 (address, dwords) in the context's ring.
extern "C" int b4s_ndraw_build_run(uint64_t srender, uint64_t gfx, uint64_t entries, uint32_t count, uint32_t context,
                                   uint64_t* stream, uint32_t* dwords) __attribute__((weak));

namespace {

constexpr uint64_t kExecutor = 0xdbf170; // image offset of the sRender command-list executor
constexpr uint64_t kCtxDesc = 0x1100900; // sRender: context descriptors, 0x20 bytes each
constexpr uint64_t kFrameMem = 0x678a0, kFrameMemSize = 0x678bc; // cDraw per-frame memory: 3 bases, size
constexpr uint64_t kListMem = 0x8678c0, kListMemSize = 0x800000; // flattened lists, 2 x 4 MB
constexpr int kMaxDepth = 80;            // the executor's stack of nested lists (inside its state record)
constexpr uint64_t kReportNs = 5000000000ull;

void Message(int error, const char* fmt, va_list args) {
  char text[2048];
  vsnprintf(text, sizeof text, fmt, args);
#if defined(__ANDROID__) && !defined(B4S_NDRAW_TEST)
  __android_log_write(error ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, "B4S/ndraw", text);
#endif
  fprintf(error ? stderr : stdout, "[%s] [ndraw   ] %s\n", error ? "ERROR" : "INFO ", text);
}
void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Log(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  Message(0, fmt, args);
  va_end(args);
}
void Warn(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Warn(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  Message(1, fmt, args);
  va_end(args);
}

uint64_t NowNs() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_nsec);
}

// Guest memory (guest addresses are host addresses). Only fields the executor itself reads are followed.
inline uint64_t R64(uint64_t a) {
  uint64_t v;
  memcpy(&v, reinterpret_cast<const void*>(a), 8);
  return v;
}
inline uint32_t R32(uint64_t a) {
  uint32_t v;
  memcpy(&v, reinterpret_cast<const void*>(a), 4);
  return v;
}
inline uint8_t R8(uint64_t a) {
  return *reinterpret_cast<const uint8_t*>(a);
}

// The key hash for pipeline keys and binding signatures (tools/ndraw/ndraw_decode.py has the same).
inline uint64_t Mix(uint64_t h, uint64_t v) {
  h ^= v;
  h = (h << 27) | (h >> 37);
  return h * 0x9E3779B97F4A7C15ull;
}
constexpr uint64_t kSeed = 0x6E44726177ull; // "nDraw"

// Per-frame counters (sums over the frame's chunks). The names are the keys of the per-frame line.
enum Stat : int {
  kEntries, kChunks, kType0, kType1, kType2, kType3, kType4, kType5, kType6, kTypeOther,
  kDraws, kDrawAuto, kDrawIndexed, kDrawInstanced, kDrawInstIndexed, kDrawClear, kDrawRef, kRefMerged, kNested,
  kRtSwitch, kPassChange, kClearDepth, kClearStencil, kClearAtPassStart,
  kStateSwitch, kBlendWrite, kDssWrite, kRsWrite, kVsChange, kPsChange, kGsDraws, kPrimChange,
  kPipeChange, kSigSame, kTexSame, kCbSame, kVtxSame,
  kTexBinds, kRtTexBinds, kSmpBinds, kCbBinds, kCbBytes, kVbElems, kInstances, kElements,
  kDrawsCtx0, kDrawsCtx1, kDrawsCtx2, kDrawsCtx3,
  kWalkNs, kMergeNs, kNumStats
};
const char* const kStatName[kNumStats] = {
  "entries", "chunks", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "tx",
  "draws", "auto", "indexed", "instanced", "inst_indexed", "clear", "ref", "ref_merged", "nested",
  "rt_switch", "pass_change", "clear_depth", "clear_stencil", "clear_at_pass_start",
  "state_switch", "blend_write", "dss_write", "rs_write", "vs_change", "ps_change", "gs_draws", "prim_change",
  "pipe_change", "sig_same", "tex_same", "cb_same", "vtx_same",
  "tex_binds", "rt_tex_binds", "smp_binds", "cb_binds", "cb_bytes", "vb_elems", "instances", "elements",
  "draws_ctx0", "draws_ctx1", "draws_ctx2", "draws_ctx3",
  "walk_ns", "merge_ns"};

// Object classes, keyed by guest pointer (pipelines and binding signatures by hash, CBs by address).
enum Cat : int {
  kCmd, kRtSet, kStateSet, kBinding, kGeom, kProg, kVs, kPs, kGs, kTex, kSmp, kCb, kVb, kIb, kRtv, kDsv,
  kLayout, kBlend, kDss, kRs, kPipe, kSig, kNumCats
};
const char* const kCatName[kNumCats] = {
  "cmds", "rtsets", "statesets", "bindings", "geoms", "progs", "vs", "ps", "gs", "textures", "samplers", "cbufs",
  "vbs", "ibs", "rtvs", "dsvs", "layouts", "blends", "dss", "raster", "pipelines", "bindsigs"};

struct Record {
  uint64_t key;
  uint32_t cat;
};
struct Range {
  uint64_t addr, size;
};

// One chunk's walk (thread-local, reused).
struct Chunk {
  uint64_t stats[kNumStats];
  uint64_t uses[kNumCats];
  std::vector<Record> records;
  std::vector<Range> ranges;   // capture: what the walk read
  std::vector<uint8_t> bytes;  // capture: 'CHNK' and 'MEM ' records of this chunk
  uint64_t srender, entries, gfx;
  uint64_t frame_mem[3];      // cDraw's per-frame memory blocks
  uint32_t frame_mem_size;    // their size (sRender::render lowers it by 128 KB while it runs)
  uint32_t ctx, count;
  int buf;    // which half of the list memory (frames alternate), -1 unknown
  bool dumped;
};

// The executor's per-context "current state" record (0x2278 bytes, cleared at its entry), as far as it
// decides what is emitted, plus what the statistics compare between draws.
struct Bound {
  uint64_t rtset, stateset, binding;      // record +0x10, +0x18, +0x20
  uint64_t rtv[4], dsv;                    // +0x128..+0x140, +0x148
  uint64_t surf[5], fmt[5];                // bound colour/depth surface bases and format words
  uint64_t blend, dss, rs;                 // +0x30, +0x40, +0x38
  uint64_t state_key;                      // blend/depth/raster registers that go into a pipeline
  uint64_t vs, ps, gs, fetch, layout;      // layout: record +0x58
  uint32_t strides;
  uint64_t pipe, tex_sig, cb_sig, vtx_sig; // this draw's
  uint64_t last_tex, last_cb, last_vtx;    // the previous draw's
  uint32_t draws_in_pass;
};

// B4S_NDRAW_PASSES (below).
struct PassDump;
PassDump* g_pass_dump;
void NotePass(uint64_t pass, uint64_t srender);

template <bool kCapture>
struct Walker {
  Chunk& out;
  Bound b {};
  uint64_t last[kNumCats] {};

  explicit Walker(Chunk& chunk) : out(chunk) {}

  void Note(uint64_t a, uint64_t n) {
    if constexpr (kCapture) {
      if (a && n) {
        out.ranges.push_back({a, n});
      }
    }
  }
  void Use(int c, uint64_t key) {
    if (!key) {
      return;
    }
    ++out.uses[c];
    if (key != last[c]) {
      last[c] = key;
      out.records.push_back({key, uint32_t(c)});
    }
  }
  void Count(int s, uint64_t n = 1) {
    out.stats[s] += n;
  }

  // 0xdc1060: shaders, then per stage the samplers, textures and CBs of the binding's resource array.
  void Binding(uint64_t B) {
    if (!B) {
      return;
    }
    const uint64_t P = R64(B + 8);
    const uint64_t vso = R64(P + 0x28), pso = R64(P + 0x30), es = R64(vso + 0x20);
    Note(B, 0x10);
    Note(P, 0x60);
    Note(vso, 0x110);
    Note(pso, 0x100);
    uint64_t vs = es, gs = 0;
    if (es) { // ES + GS + copy VS: the GS object is read only then
      const uint64_t gso = R64(P + 0x38);
      Note(gso, 0x100);
      gs = R64(gso + 0x18);
      Count(kGsDraws);
    } else {
      vs = R64(vso + 0x18);
    }
    const uint64_t ps = R64(pso + 0x18);
    Note(vs, 0x100);
    Note(ps, 0x100);
    Note(gs, 0x100);
    if (vs != b.vs || !b.binding) {
      Count(kVsChange);
    }
    if (ps != b.ps || !b.binding) {
      Count(kPsChange);
    }
    b.vs = vs;
    b.ps = ps;
    b.gs = gs;
    b.fetch = R64(vso + 0x28);
    b.layout = R64(P + 0x58);
    Use(kBinding, B);
    Use(kProg, P);
    Use(kVs, vs);
    Use(kPs, ps);
    Use(kGs, gs);
    Use(kLayout, b.layout);
    if (g_pass_dump) {
      NotePass(P, out.srender);
    }

    const uint64_t list = R64(P + 8);
    const uint32_t g0 = R32(P + 0x10), g1 = R32(P + 0x14), g2 = R32(P + 0x18);
    const struct {
      uint32_t stage, base, groups;
    } stages[3] = {{es ? 4u : 2u, 0, g0}, {1, g0 & 0xff, g1}, {3, (g0 & 0xff) + (g1 & 0xff), g2}};
    uint64_t tex = kSeed, cb = kSeed;
    uint32_t resources = 0; // highest resource index + 1
    for (const auto& s : stages) {
      const uint32_t ns = (s.groups >> 8) & 0xff, nt = (s.groups >> 16) & 0xff, nc = s.groups >> 24;
      uint32_t k = s.base;
      Note(list + 4ull * k, 4ull * (ns + nt + nc));
      const auto resource = [&](uint32_t w) {
        const uint32_t index = (w >> 6) & 0x3ff;
        resources = std::max(resources, index + 1);
        return R64(B + 0x10 + 8ull * index);
      };
      for (uint32_t i = 0; i < ns; ++i) {
        const uint32_t w = R32(list + 4ull * k++);
        const uint64_t smp = resource(w);
        Note(smp, 0x60);
        Use(kSmp, smp);
        Count(kSmpBinds);
        tex = Mix(Mix(tex, s.stage << 8 | (w & 0x3f)), smp);
      }
      for (uint32_t i = 0; i < nt; ++i) {
        const uint32_t w = R32(list + 4ull * k++);
        const uint64_t t = resource(w);
        const uint32_t type = R32(t + 0x14);
        if constexpr (kCapture) {
          Note(t, 0x90);
          Note(R64(t + 0x40), 0x20); // the T#
        }
        if (type == 2 || type == 5) { // a colour (2) or depth (5) target read as a texture: the executor flushes it
          Count(kRtTexBinds);
          if constexpr (kCapture) {
            const uint64_t views = R64(t + (type == 5 ? 0x58 : 0x50));
            const uint32_t n = R32(t + 0x60);
            Note(views, 8ull * n);
            for (uint32_t j = 0; j < n; ++j) {
              const uint64_t view = R64(views + 8ull * j);
              Note(view, 0x88);
              Note(R64(view + 0x20), 0x40);
            }
          }
        }
        Use(kTex, t);
        Count(kTexBinds);
        tex = Mix(Mix(tex, 1u << 16 | s.stage << 8 | (w & 0x3f)), t);
      }
      for (uint32_t i = 0; i < nc; ++i) {
        const uint32_t w = R32(list + 4ull * k++);
        const uint64_t address = resource(w) & ~uint64_t(0xf), size = w >> 16;
        Note(address, size);
        Use(kCb, address);
        Count(kCbBinds);
        Count(kCbBytes, size);
        cb = Mix(Mix(cb, s.stage << 8 | (w & 0x3f)), address ^ size << 48);
      }
    }
    Note(B + 0x10, 8ull * resources);
    b.tex_sig = tex;
    b.cb_sig = cb;
    // VGT_PRIMITIVE_TYPE: written when the header's bits 21..28 differ from the previous binding's
    if (!b.binding || ((R32(b.binding) ^ R32(B)) & 0x1fe00000)) {
      Count(kPrimChange);
    }
    b.binding = B;
  }

  // 0xdc02a0: render targets (a null RTV keeps the slot's target bound; the DSV is replaced, null too).
  void RtSet(uint64_t R) {
    if (R == b.rtset || !R) {
      return;
    }
    Note(R, 0xd8);
    Count(kRtSwitch);
    Use(kRtSet, R);
    uint64_t before[5];
    memcpy(before, b.surf, sizeof before);
    for (int i = 0; i < 4; ++i) {
      const uint64_t v = R64(R + 8 * i);
      Use(kRtv, v);
      if (v && v != b.rtv[i]) {
        const uint64_t rt = R64(v + 0x20);
        Note(v, 0x70);
        Note(rt, 0x40);
        b.rtv[i] = v;
        b.surf[i] = R32(rt);
        b.fmt[i] = R32(rt + 0x10) | uint64_t(R32(rt + 0x14)) << 32;
      }
    }
    const uint64_t d = R64(R + 0x20);
    Use(kDsv, d);
    if (d != b.dsv) {
      b.dsv = d;
      b.surf[4] = b.fmt[4] = 0;
      if (d) {
        const uint64_t drt = R64(d + 0x20);
        Note(d, 0x88);
        Note(drt, 0x40);
        b.surf[4] = R32(drt + 0x10);
        b.fmt[4] = R32(drt) | uint64_t(R32(drt + 4)) << 32;
      }
    }
    if (memcmp(before, b.surf, sizeof before)) {
      Count(kPassChange);
      b.draws_in_pass = 0;
    }
    b.rtset = R;
  }

  // 0xdc0b10: blend, depth-stencil and raster registers; pointer compares, then the objects' ids.
  void StateSet(uint64_t S) {
    if (S == b.stateset || !S) {
      return;
    }
    const uint64_t prev = b.stateset;
    const uint64_t bl = R64(S + 8), ds = R64(S + 0x10), rs = R64(S + 0x18);
    Note(S, 0x20);
    Note(bl, 0x30);
    Note(ds, 0x28);
    Note(rs, 0x68);
    Count(kStateSwitch);
    Use(kStateSet, S);
    Use(kBlend, bl);
    Use(kDss, ds);
    Use(kRs, rs);
    if (bl != b.blend) {
      if (!prev || !b.blend || R32(b.blend + 0x10) != R32(bl + 0x10)) {
        Count(kBlendWrite);
      }
      b.blend = bl;
    }
    const bool ref_differs = prev && R8(S + 4) != R8(prev + 4);
    if (ds != b.dss || ref_differs) {
      if (!prev || !b.dss || ref_differs || R32(b.dss + 0x10) != R32(ds + 0x10)) {
        Count(kDssWrite);
      }
      b.dss = ds;
    }
    const bool variant_differs = prev && ((R32(S + 4) ^ R32(prev + 4)) & 0x100);
    if (rs != b.rs || variant_differs) {
      if (!prev || !b.rs || variant_differs || R32(b.rs + 0x10) != R32(rs + 0x10)) {
        Count(kRsWrite);
      }
      b.rs = rs;
    }
    const uint64_t v = rs + ((R32(S + 4) >> 8) & 1) * 0x20; // the raster variant's 32 bytes
    uint64_t key = Mix(Mix(Mix(kSeed, R32(bl + 0x24)), R32(bl + 0x28)), R32(bl + 0x2c));
    key = Mix(Mix(key, R32(ds + 0x1c)), R32(ds + 0x24));
    b.state_key = Mix(Mix(Mix(key, R32(v + 0x24)), R32(v + 0x28)), R32(v + 0x2c));
    b.stateset = S;
  }

  // 0xdc0dd0 (no early-out: it rebuilds the V#s every draw): index buffer, vertex buffers, input layout.
  void Geometry(uint64_t G, uint32_t step) {
    if (!G) {
      return;
    }
    Note(G, 0x40);
    Use(kGeom, G);
    const uint64_t ib = R64(G + 0x38);
    Note(ib, 0x38);
    Use(kIb, ib);
    uint64_t vtx = Mix(Mix(kSeed, ib), step);
    for (int s = 0; s < 4; ++s) {
      const uint64_t vb = R64(G + 8 * s);
      Note(vb, 0x38);
      Use(kVb, vb);
      vtx = Mix(Mix(vtx, vb), R32(G + 0x24 + 4 * s));
    }
    b.strides = R32(G + 0x20);
    b.vtx_sig = Mix(vtx, b.strides);
    if (const uint64_t layout = b.layout) {
      const uint32_t n = R32(layout);
      Note(layout, 0x10);
      Note(R64(layout + 8), 16ull * n);
      Count(kVbElems, n);
    }
  }

  // One draw packet: the executor calls the binding, RT set, state set and geometry helpers in this order.
  void Draw(uint64_t c, int kind, uint32_t step, uint32_t count, uint32_t clear_flags) {
    Binding(R64(c + 0x18));
    RtSet(R64(c + 8));
    StateSet(R64(c + 0x10));
    Geometry(R64(c + 0x20), step);
    if (clear_flags & 0x10) {
      Count(kClearDepth);
    }
    if (clear_flags & 0x20) {
      Count(kClearStencil);
    }
    if ((clear_flags & 0x30) && !b.draws_in_pass) {
      Count(kClearAtPassStart);
    }
    Count(kDraws);
    Count(kind);
    Count(kDrawsCtx0 + std::min<uint32_t>(out.ctx, 3));
    Count(kElements, count);
    ++b.draws_in_pass;
    uint64_t pipe = Mix(Mix(Mix(Mix(kSeed, b.vs), b.ps), b.gs), b.fetch);
    pipe = Mix(Mix(Mix(Mix(pipe, b.layout), b.strides), b.state_key), b.binding ? (R32(b.binding) >> 21) & 0xff : 0);
    for (const uint64_t f : b.fmt) {
      pipe = Mix(pipe, f);
    }
    pipe = pipe ? pipe : 1;
    if (pipe != b.pipe) {
      Count(kPipeChange);
    }
    b.pipe = pipe;
    Use(kPipe, pipe);
    const bool tex = b.tex_sig == b.last_tex, cb = b.cb_sig == b.last_cb, vtx = b.vtx_sig == b.last_vtx;
    Count(kTexSame, tex);
    Count(kCbSame, cb);
    Count(kVtxSame, vtx);
    Count(kSigSame, tex && cb && vtx);
    const uint64_t sig = Mix(Mix(Mix(kSeed, b.tex_sig), b.cb_sig), b.vtx_sig);
    Use(kSig, sig ? sig : 1);
    b.last_tex = b.tex_sig;
    b.last_cb = b.cb_sig;
    b.last_vtx = b.vtx_sig;
  }

  // 0xdbf170's loop over the chunk: entries in order, nested lists (type 6) on a stack.
  void Run(uint64_t entries, uint32_t count) {
    struct {
      uint64_t cur, end;
    } st[kMaxDepth];
    int d = 0;
    st[0] = {entries, entries + 16ull * count};
    Note(entries, 16ull * count);
    for (;;) {
      uint64_t e = st[d].cur;
      st[d].cur += 16;
      if (e >= st[d].end) {
        for (;;) {
          if (d <= 0) {
            return;
          }
          --d;
          e = st[d].cur;
          if (e < st[d].end) {
            st[d].cur = e + 16;
            break;
          }
        }
      }
      const uint64_t cmd = R64(e + 8);
      Note(cmd, 0x40);
      const uint32_t type = (R32(cmd) >> 16) & 0xf;
      Count(kEntries);
      Count(kType0 + std::min<uint32_t>(type, 7));
      Use(kCmd, cmd);
      switch (type) {
      case 0: Draw(cmd, kDrawAuto, 0, R32(cmd + 0x28), 0); break;
      case 1: Draw(cmd, kDrawIndexed, 0, R32(cmd + 0x28), 0); break;
      case 2:
        Count(kInstances, R32(cmd + 0x30));
        Draw(cmd, kDrawInstanced, R32(cmd + 0x34), R32(cmd + 0x28), 0);
        break;
      case 3:
        Count(kInstances, R32(cmd + 0x34));
        Draw(cmd, kDrawInstIndexed, R32(cmd + 0x38), R32(cmd + 0x28), 0);
        break;
      case 4: { // depth/stencil clear: a full-screen draw of the inner command with DB_RENDER_CONTROL clear bits
        const uint64_t inner = R64(cmd + 0x20);
        Note(inner, 0x40);
        Draw(inner, kDrawClear, 0, R32(inner + 0x28), R32(cmd + 4));
        break;
      }
      case 5: { // draws the command at +0x30; a following type-5 entry with the same fields is skipped
        const uint64_t ref = R64(cmd + 0x30);
        Note(ref, 0x40);
        if (st[d].cur < st[d].end) {
          const uint64_t next = R64(st[d].cur + 8);
          Note(next, 0x40);
          if ((R32(next) & 0xf0000) == 0x50000 && R64(next + 0x28) == R64(cmd + 0x28) && R32(next + 0x14) == R32(cmd + 0x14) &&
              R32(next + 0x20) == R32(cmd + 0x20) && R32(next + 0x1c) == R32(cmd + 0x1c) && R32(next + 0x18) == R32(cmd + 0x18) &&
              R32(next + 0x24) == R32(cmd + 0x24) && R64(next + 8) == R64(cmd + 8)) {
            st[d].cur += 16;
            Count(kEntries);
            Count(kType5);
            Count(kRefMerged);
            Use(kCmd, next);
          }
        }
        Draw(ref, kDrawRef, 0, R32(ref + 0x28), 0);
        break;
      }
      case 6: // nested list (0xdbcfb0 normally flattens them before the executor runs)
        if (d + 1 < kMaxDepth) {
          const uint64_t list = R64(cmd + 0x10);
          const uint32_t n = R32(cmd + 0x18);
          ++d;
          st[d] = {list, list + 16ull * n};
          Note(list, 16ull * n);
          Count(kNested);
        }
        break;
      default: break; // the executor skips types 7..15
      }
    }
  }
};

// Distinct objects per frame: per class an open-addressing table of guest pointers with the last frame
// that used each.
struct Seen {
  struct Slot {
    uint64_t key;
    uint32_t frame;
  };
  std::vector<Slot> slots = std::vector<Slot>(4096);
  size_t used = 0;

  // 0: used in this frame already; 1: first use in this frame, used in the previous frame too; 2: new.
  int Touch(uint64_t key, uint32_t frame) {
    if ((used + 1) * 2 > slots.size()) {
      Rebuild(frame);
    }
    const size_t mask = slots.size() - 1;
    for (size_t i = (key * 0x9E3779B97F4A7C15ull) >> 40 & mask;; i = (i + 1) & mask) {
      Slot& s = slots[i];
      if (!s.key) {
        s = {key, frame};
        ++used;
        return 2;
      }
      if (s.key == key) {
        const uint32_t last = s.frame;
        s.frame = frame;
        return last == frame ? 0 : last + 1 == frame ? 1 : 2;
      }
    }
  }
  // Keeps the objects of this frame and the previous one; doubles while they fill a quarter or more.
  void Rebuild(uint32_t frame) {
    std::vector<Slot> old;
    old.swap(slots);
    size_t live = 0;
    for (const Slot& s : old) {
      live += s.key && s.frame + 1 >= frame;
    }
    size_t size = 4096;
    while (size < live * 4) {
      size *= 2;
    }
    slots.assign(size, Slot {0, 0});
    used = 0;
    const size_t mask = size - 1;
    for (const Slot& s : old) {
      if (s.key && s.frame + 1 >= frame) {
        size_t i = (s.key * 0x9E3779B97F4A7C15ull) >> 40 & mask;
        while (slots[i].key) {
          i = (i + 1) & mask;
        }
        slots[i] = s;
        ++used;
      }
    }
  }
};

struct FrameSums {
  uint64_t stats[kNumStats];
  uint64_t distinct[kNumCats], prev[kNumCats], transient[kNumCats], uses[kNumCats];
};

struct State {
  std::mutex mutex;
  B4SRecompFn original = nullptr;
  int level = 0; // B4S_NDRAW_STATS: 1 summaries, 2 also a line per frame (0: no walk, markers only)
  bool markers = false; // B4S_NDRAW_NATIVE: version-2 markers ahead of the executor's runs (the compare)
  bool native = false;  // B4S_NDRAW_NATIVE=1, m2 or mesh: runs drawn by the renderer (NativeSplit)
  bool m2 = false;      // B4S_NDRAW_NATIVE=m2: passes the renderer refused stay with the executor
  bool mesh = false;    // B4S_NDRAW_NATIVE=mesh: post-pass and indexed-mesh runs built here (b4s_ndraw_build_run)
  Seen seen[kNumCats];
  // the open frame
  bool open = false;
  int buf = -1;
  uint32_t ctx_mask = 0, frame = 0, frame_mem_size = 0;
  uint64_t srender = 0;
  FrameSums cur {};
  // the 5 s window
  uint64_t window_start = 0, frames = 0, max_draws = 0, max_cost_ns = 0, first_frame_ns = 0;
  FrameSums sum {};
  // captures (B4S_NDRAW_DUMP)
  uint32_t dump_frames = 0, capture_left = 0, captures = 0;
  double dump_at = -1;
  bool dump_at_done = false, frame_captured = false;
  uint64_t trigger_checked = 0;
  std::string dump_dir, trigger;
  std::vector<uint8_t> capture;
  size_t frame_offset = 0;
} * g;
std::atomic<bool> g_capturing {false};
std::atomic<uint64_t> g_native_runs {0}, g_native_draws {0}, g_pm4_runs {0}; // B4S_NDRAW_NATIVE=1 (NativeSplit)
// B4S_NDRAW_NATIVE=mesh (NativeSplit): draws the executor drew, entries left to it for a border colour table, runs
// the renderer's walk did not build (b4s_ndraw_guest_counts gives them to the renderer's stats line).
std::atomic<uint64_t> g_pm4_draws {0}, g_border_entries {0}, g_build_failed {0};
thread_local Chunk* tl_chunk;
thread_local int tl_pipe[2] = {-1, -1};

void Put(std::vector<uint8_t>& out, const void* data, size_t n) {
  const auto* p = static_cast<const uint8_t*>(data);
  out.insert(out.end(), p, p + n);
}
// A capture record: tag, 4 reserved bytes, payload size (u64), payload.
void PutRecord(std::vector<uint8_t>& out, const char tag[4], const void* head, size_t head_size, uint64_t payload_size) {
  const uint32_t reserved = 0;
  const uint64_t size = head_size + payload_size;
  Put(out, tag, 4);
  Put(out, &reserved, 4);
  Put(out, &size, 8);
  Put(out, head, head_size);
}

// Copies guest memory without faulting: write() into a pipe fails with EFAULT on an unmapped address.
// Returns the bytes copied (the rest of out stays zero).
size_t SafeCopy(uint8_t* out, uint64_t addr, size_t n) {
  if (tl_pipe[0] < 0) {
    if (pipe2(tl_pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
      return 0;
    }
#ifdef F_SETPIPE_SZ
    fcntl(tl_pipe[1], F_SETPIPE_SZ, 1 << 20);
#endif
  }
  size_t done = 0;
  while (done < n) {
    const ssize_t w = write(tl_pipe[1], reinterpret_cast<const void*>(addr + done), n - done);
    if (w <= 0) {
      break;
    }
    for (ssize_t got = 0; got < w;) {
      const ssize_t r = read(tl_pipe[0], out + done + got, size_t(w - got));
      if (r <= 0) {
        return done;
      }
      got += r;
    }
    done += size_t(w);
  }
  return done;
}

// The chunk's capture records: its descriptor, then the memory the walk read (ranges merged).
void CaptureChunk(Chunk& c) {
  c.bytes.clear();
  const struct {
    uint32_t ctx, count;
    uint64_t entries, gfx, srender;
  } head = {c.ctx, c.count, c.entries, c.gfx, c.srender};
  PutRecord(c.bytes, "CHNK", &head, sizeof head, 0);
  c.ranges.push_back({c.srender + kCtxDesc, 0x80});   // the context descriptors
  c.ranges.push_back({c.srender + kFrameMem, 0x20}); // cDraw's per-frame memory: bases and size
  std::sort(c.ranges.begin(), c.ranges.end(), [](const Range& a, const Range& b) { return a.addr < b.addr; });
  std::vector<Range> merged;
  for (const Range& r : c.ranges) {
    if (!merged.empty() && r.addr <= merged.back().addr + merged.back().size + 64) {
      merged.back().size = std::max(merged.back().size, r.addr + r.size - merged.back().addr);
    } else {
      merged.push_back(r);
    }
  }
  for (const Range& r : merged) {
    const uint64_t size = std::min<uint64_t>(r.size, 1u << 24);
    PutRecord(c.bytes, "MEM ", &r.addr, 8, size);
    const size_t at = c.bytes.size();
    c.bytes.resize(at + size);
    const size_t got = SafeCopy(c.bytes.data() + at, r.addr, size);
    if (got < size) { // the unreadable tail, so the decoder knows it is not zeros
      const uint64_t miss[2] = {r.addr + got, size - got};
      PutRecord(c.bytes, "MISS", miss, sizeof miss, 0);
    }
  }
  c.ranges.clear();
}

// B4S_NDRAW_PASSES: the distinct shader passes, once each, with what the offline shader work keys on
// (code hash + stage + InputLayout elements + InputResourceOffsets) and the bytes to check it.
struct PassDump {
  std::mutex mutex;
  FILE* file = nullptr;
  std::string path;
  std::unordered_set<uint64_t> keys; // content keys written
  std::atomic<uint64_t> looked {0}, written {0}, bytes {0}, incomplete {0};
};
thread_local std::unordered_set<uint64_t>* tl_passes; // the (pass, shaders, layout, fetch) pointers looked at

uint64_t HashBytes(uint64_t h, const void* data, size_t n) {
  const auto* p = static_cast<const uint8_t*>(data);
  for (; n >= 8; p += 8, n -= 8) {
    uint64_t v;
    memcpy(&v, p, 8);
    h = Mix(h, v);
  }
  uint64_t tail = 0;
  memcpy(&tail, p, n);
  return Mix(h, tail ^ uint64_t(n) << 56);
}

// A shader's code through its OrbShdr footer, found as the renderer finds it (AmdGpu::SearchBinaryInfo):
// after `s_mov_b32 vcc_hi, <n>` at (n + 1) * 8 bytes, else by a search of the first 0x4000 dwords.
// The footer: +8 length (bits 8-31), +0x10 shader_hash (u64); 28 bytes are dumped.
enum : uint32_t { kCodeByToken = 1, kCodeBySearch = 2, kCodeMissing = 4 };
constexpr uint8_t kOrbShdr[7] = {'O', 'r', 'b', 'S', 'h', 'd', 'r'};
constexpr size_t kFooterBytes = 28;
uint32_t ShaderCode(uint64_t address, std::vector<uint8_t>& code, uint64_t& hash, uint32_t& length) {
  code.clear();
  hash = 0;
  length = 0;
  uint32_t head[2] = {};
  size_t footer = 0;
  uint32_t how = 0;
  if (address && SafeCopy(reinterpret_cast<uint8_t*>(head), address, 8) == 8 && head[0] == 0xBEEB03FFu) {
    const uint64_t at = (uint64_t(head[1]) + 1) * 8;
    uint8_t sig[7];
    if (at < (1u << 20) && SafeCopy(sig, address + at, 7) == 7 && !memcmp(sig, kOrbShdr, 7)) {
      footer = at;
      how = kCodeByToken;
    }
  }
  if (!how && address) {
    std::vector<uint8_t> scan(0x10000);
    const size_t got = SafeCopy(scan.data(), address, scan.size());
    for (size_t i = 0; i + kFooterBytes <= got; i += 4) {
      if (!memcmp(scan.data() + i, kOrbShdr, 7)) {
        footer = i;
        how = kCodeBySearch;
        break;
      }
    }
  }
  if (!how) {
    return kCodeMissing;
  }
  code.resize(footer + kFooterBytes);
  if (SafeCopy(code.data(), address, code.size()) < code.size()) {
    code.clear();
    return how | kCodeMissing;
  }
  uint32_t bits;
  memcpy(&bits, code.data() + footer + 8, 4);
  memcpy(&hash, code.data() + footer + 16, 8);
  length = bits >> 8;
  return how;
}

// The fetch shader's size: gfx7 instruction lengths through s_setpc_b64. 0 when an instruction is not one
// the length rules know or no s_setpc_b64 comes within `n` bytes.
size_t FetchShaderBytes(const uint8_t* p, size_t n) {
  for (size_t at = 0; at + 4 <= n;) {
    uint32_t w;
    memcpy(&w, p + at, 4);
    size_t size = 4;
    bool end = false;
    if (!(w >> 31)) { // VOP2, VOPC, VOP1: a literal when src0 = 0xff
      size += (w & 0x1ff) == 0xff ? 4 : 0;
    } else if (w >> 23 == 0x17d) { // SOP1
      size += (w & 0xff) == 0xff ? 4 : 0;
      end = ((w >> 8) & 0xff) == 0x20; // s_setpc_b64
    } else if (w >> 23 == 0x17e) { // SOPC
      size += (w & 0xff) == 0xff || ((w >> 8) & 0xff) == 0xff ? 4 : 0;
    } else if (w >> 23 == 0x17f || w >> 28 == 0xb) { // SOPP, SOPK
    } else if (w >> 30 == 2) { // SOP2
      size += (w & 0xff) == 0xff || ((w >> 8) & 0xff) == 0xff ? 4 : 0;
    } else if (w >> 27 == 0x18) { // SMRD: a literal offset when imm = 0 and offset = 0xff
      size += !(w & 0x100) && (w & 0xff) == 0xff ? 4 : 0;
    } else if (w >> 26 == 0x32) { // VINTRP
    } else if (w >> 26 == 0x34 || w >> 26 == 0x36 || w >> 26 == 0x37 || w >> 26 == 0x38 || w >> 26 == 0x3a ||
               w >> 26 == 0x3c || w >> 26 == 0x3e) { // VOP3, DS, FLAT, MUBUF, MTBUF, MIMG, EXP
      size = 8;
    } else {
      return 0;
    }
    at += size;
    if (end) {
      return at <= n ? at : 0;
    }
  }
  return 0;
}

// One record per pass: 'PASS' (its payload holds the rest), then 'BIND', 'ILAY', per shader 'SHDR', per
// shader object 'IRO ', and 'FTCH'.
void NotePass(uint64_t P, uint64_t srender) {
  PassDump& d = *g_pass_dump;
  if (!tl_passes) {
    tl_passes = new std::unordered_set<uint64_t>;
  }
  const uint64_t vso = R64(P + 0x28), pso = R64(P + 0x30), es = R64(vso + 0x20);
  const uint64_t gso = es ? R64(P + 0x38) : 0, layout = R64(P + 0x58), fetch = R64(vso + 0x28);
  const struct {
    uint32_t stage; // 0 the VS object's VS, 1 PS, 2 GS, 3 the VS object's ES
    uint64_t shader;
  } shaders[4] = {{0, R64(vso + 0x18)}, {3, es}, {1, R64(pso + 0x18)}, {2, gso ? R64(gso + 0x18) : 0}};
  uint64_t pointers = Mix(Mix(Mix(kSeed, P), layout), fetch);
  for (const auto& sh : shaders) {
    pointers = Mix(pointers, sh.shader);
  }
  if (!tl_passes->insert(pointers).second) {
    return;
  }
  d.looked.fetch_add(1, std::memory_order_relaxed);
  std::vector<uint8_t> body;
  uint64_t key = kSeed;
  bool complete = true;
  // the binding dwords (bits 0-5 API slot, 6-15 resource index, 16-31 CB size) and the per-stage group counts
  {
    const uint32_t g0 = R32(P + 0x10), g1 = R32(P + 0x14), g2 = R32(P + 0x18);
    const struct {
      uint32_t groups[3], count;
    } head = {{g0, g1, g2}, (g0 & 0xff) + (g1 & 0xff) + (g2 & 0xff)};
    std::vector<uint8_t> words(4ull * head.count);
    complete &= SafeCopy(words.data(), R64(P + 8), words.size()) == words.size();
    PutRecord(body, "BIND", &head, sizeof head, words.size());
    Put(body, words.data(), words.size());
    key = HashBytes(HashBytes(key, &head, sizeof head), words.data(), words.size());
  }
  // the InputLayout: +0 count, +8 elements of 16 B (+0 stream, +4 offset, +8 per-instance byte, +0xc format)
  {
    const struct {
      uint64_t layout;
      uint32_t count, reserved;
    } head = {layout, layout ? std::min<uint32_t>(R32(layout), 32) : 0, 0};
    std::vector<uint8_t> elements(16ull * head.count);
    complete &= SafeCopy(elements.data(), head.count ? R64(layout + 8) : 0, elements.size()) == elements.size();
    PutRecord(body, "ILAY", &head, sizeof head, elements.size());
    Put(body, elements.data(), elements.size());
    key = HashBytes(HashBytes(key, &head.count, 4), elements.data(), elements.size());
  }
  // the shaders: the Gnmx struct's first 0x40 bytes (registers from +8; the struct may be shorter), the code
  std::vector<uint8_t> code;
  for (const auto& sh : shaders) {
    if (!sh.shader) {
      continue;
    }
    struct {
      uint32_t stage, flags;
      uint64_t shader, address, hash;
      uint32_t length, struct_bytes, code_bytes, reserved;
    } head = {sh.stage, 0, sh.shader, uint64_t(R32(sh.shader + 8)) << 8 | uint64_t(R32(sh.shader + 0xc) & 0xff) << 40,
              0, 0, 0x40, 0, 0};
    uint8_t gnmx[0x40] = {};
    SafeCopy(gnmx, sh.shader, sizeof gnmx);
    head.flags = ShaderCode(head.address, code, head.hash, head.length);
    head.code_bytes = uint32_t(code.size());
    complete &= !(head.flags & kCodeMissing);
    PutRecord(body, "SHDR", &head, sizeof head, sizeof gnmx + code.size());
    Put(body, gnmx, sizeof gnmx);
    Put(body, code.data(), code.size());
    key = Mix(Mix(key, sh.stage), head.hash ? head.hash : HashBytes(kSeed, code.data(), code.size()));
  }
  // the InputResourceOffsets tables, embedded at VS object +0x34, PS and GS object +0x20 (0xdc bytes each;
  // the LCUE reads fields up to +0xca, the size is not verified)
  const struct {
    uint32_t object;
    uint64_t address;
  } tables[3] = {{0, vso + 0x34}, {1, pso + 0x20}, {2, gso ? gso + 0x20 : 0}};
  for (const auto& t : tables) {
    if (!t.address) {
      continue;
    }
    const struct {
      uint32_t object, bytes;
      uint64_t address;
    } head = {t.object, 0xdc, t.address};
    uint8_t iro[0xdc] = {};
    complete &= SafeCopy(iro, t.address, sizeof iro) == sizeof iro;
    PutRecord(body, "IRO ", &head, sizeof head, sizeof iro);
    Put(body, iro, sizeof iro);
    key = HashBytes(Mix(key, t.object), iro, sizeof iro);
  }
  // the fetch shader (Gnmx generates one per VS and InputLayout) through s_setpc_b64, the VS object's modifier
  {
    std::vector<uint8_t> bytes(0x400);
    bytes.resize(fetch ? SafeCopy(bytes.data(), fetch, bytes.size()) : 0);
    const size_t used = FetchShaderBytes(bytes.data(), bytes.size());
    const struct {
      uint64_t address;
      uint32_t modifier, bytes, ended, reserved;
    } head = {fetch, R32(vso + 0x30), uint32_t(used ? used : bytes.size()), used != 0, 0};
    complete &= !fetch || used;
    PutRecord(body, "FTCH", &head, sizeof head, head.bytes);
    Put(body, bytes.data(), head.bytes);
    key = HashBytes(Mix(key, head.modifier), bytes.data(), head.bytes);
  }
  const struct {
    uint64_t pass, vs_object, ps_object, gs_object, key;
    uint32_t frame, flags; // flags: bit 0 ES + GS, bit 1 something could not be read
  } head = {P, vso, pso, gso, key, R32(srender + 0x6789c), (es ? 1u : 0u) | (complete ? 0u : 2u)};
  std::vector<uint8_t> record;
  PutRecord(record, "PASS", &head, sizeof head, body.size());
  Put(record, body.data(), body.size());
  std::lock_guard lock(d.mutex);
  if (!d.file || !d.keys.insert(key).second) {
    return;
  }
  if (fwrite(record.data(), 1, record.size(), d.file) != record.size() || fflush(d.file) != 0) {
    Warn("ndraw: cannot write %s (%s): the pass dump stops", d.path.c_str(), strerror(errno));
    fclose(d.file);
    d.file = nullptr;
    return;
  }
  d.written.fetch_add(1, std::memory_order_relaxed);
  d.bytes.fetch_add(record.size(), std::memory_order_relaxed);
  d.incomplete.fetch_add(complete ? 0 : 1, std::memory_order_relaxed);
}

std::string Percent(uint64_t part, uint64_t whole) {
  char text[16];
  snprintf(text, sizeof text, "%.0f %%", whole ? 100.0 * double(part) / double(whole) : 0.0);
  return text;
}

void Report(State& s, double seconds) {
  const double n = double(s.frames);
  const auto avg = [&](int k) { return double(s.sum.stats[k]) / n; };
  const uint64_t* t = s.sum.stats;
  Log("ndraw: in %.1f s: %llu frames; per frame: %.0f list entries in %.1f chunks (draws per context %.0f/%.0f/%.0f/%.0f); "
      "commands t0 %.0f t1 %.0f t2 %.0f t3 %.0f t4 %.0f t5 %.0f t6 %.0f other %.0f; %.0f draws (max %llu): %.0f auto, %.0f "
      "indexed, %.0f instanced, %.0f instanced indexed, %.0f clears, %.0f type-5 refs (+%.0f merged); %.0f indices/vertices, "
      "%.0f instances",
      seconds, (unsigned long long)s.frames, avg(kEntries), avg(kChunks), avg(kDrawsCtx0), avg(kDrawsCtx1), avg(kDrawsCtx2),
      avg(kDrawsCtx3), avg(kType0), avg(kType1), avg(kType2), avg(kType3), avg(kType4), avg(kType5), avg(kType6),
      avg(kTypeOther), avg(kDraws), (unsigned long long)s.max_draws, avg(kDrawAuto), avg(kDrawIndexed), avg(kDrawInstanced),
      avg(kDrawInstIndexed), avg(kDrawClear), avg(kDrawRef), avg(kRefMerged), avg(kElements), avg(kInstances));
  Log("ndraw: per frame: %.1f passes (target changes; %.1f RT-set switches, %.1f draws per pass); clears: %.1f depth, %.1f "
      "stencil, %.1f of them first in their pass; %.0f state-set switches (register writes: blend %.0f, depth-stencil %.0f, "
      "raster %.0f); shader changes VS %.0f PS %.0f; %.0f GS draws; %.0f primitive-type changes",
      avg(kPassChange), avg(kRtSwitch), t[kPassChange] ? double(t[kDraws]) / double(t[kPassChange]) : 0.0, avg(kClearDepth),
      avg(kClearStencil), avg(kClearAtPassStart), avg(kStateSwitch), avg(kBlendWrite), avg(kDssWrite), avg(kRsWrite),
      avg(kVsChange), avg(kPsChange), avg(kGsDraws), avg(kPrimChange));
  Log("ndraw: per frame: %.0f distinct pipeline keys (%s also in the previous frame; the key changes in %s of draws); same as "
      "the previous draw: all bindings %s, textures+samplers %s, CBs %s, vertex+index %s; binds: %.0f textures (%.0f "
      "render targets), %.0f samplers, %.0f CBs (%.0f KB), %.0f vertex elements",
      double(s.sum.distinct[kPipe]) / n, Percent(s.sum.prev[kPipe], s.sum.distinct[kPipe]).c_str(),
      Percent(t[kPipeChange], t[kDraws]).c_str(), Percent(t[kSigSame], t[kDraws]).c_str(), Percent(t[kTexSame], t[kDraws]).c_str(),
      Percent(t[kCbSame], t[kDraws]).c_str(), Percent(t[kVtxSame], t[kDraws]).c_str(), avg(kTexBinds), avg(kRtTexBinds),
      avg(kSmpBinds), avg(kCbBinds), avg(kCbBytes) / 1024.0, avg(kVbElems));
  std::string line = "ndraw: distinct per frame (also in the previous frame / in cDraw frame memory; uses):";
  for (int c = 0; c < kNumCats; ++c) {
    char item[128];
    const uint64_t d = s.sum.distinct[c];
    snprintf(item, sizeof item, " %s %.0f (%s / %s; %.0f)", kCatName[c], double(d) / n, Percent(s.sum.prev[c], d).c_str(),
             c == kPipe || c == kSig ? "-" : Percent(s.sum.transient[c], d).c_str(), double(s.sum.uses[c]) / n);
    line += item;
  }
  Log("%s", line.c_str());
  Log("ndraw: cost: walk %.2f us/draw, merge %.2f us/draw (%.2f ms a frame on the render threads, the worst frame %.2f ms)",
      t[kDraws] ? double(t[kWalkNs]) / 1000.0 / double(t[kDraws]) : 0.0,
      t[kDraws] ? double(t[kMergeNs]) / 1000.0 / double(t[kDraws]) : 0.0, double(t[kWalkNs] + t[kMergeNs]) / 1e6 / n,
      double(s.max_cost_ns) / 1e6);
  if (s.native && !s.mesh) {
    Log("ndraw: B4S_NDRAW_NATIVE=1: %.1f native runs/frame (%.1f draws), %.1f executor runs/frame",
        double(g_native_runs.exchange(0)) / n, double(g_native_draws.exchange(0)) / n, double(g_pm4_runs.exchange(0)) / n);
  }
  if (g_pass_dump) {
    const PassDump& d = *g_pass_dump;
    Log("ndraw: passes: %llu distinct written (%llu KB, %llu with something unreadable) to %s; %llu pass pointers looked at",
        (unsigned long long)d.written.load(), (unsigned long long)d.bytes.load() / 1024,
        (unsigned long long)d.incomplete.load(), d.path.c_str(), (unsigned long long)d.looked.load());
  }
}

// The per-frame line (B4S_NDRAW_STATS=2; tools/ndraw/ndraw_decode.py prints the same for a capture).
void FrameLine(const State& s, const FrameSums& f) {
  std::string line = "ndraw-frame " + std::to_string(s.frame) + ":";
  for (int k = 0; k < kWalkNs; ++k) {
    line += ' ';
    line += kStatName[k];
    line += '=';
    line += std::to_string(f.stats[k]);
  }
  line += " |";
  for (int c = 0; c < kNumCats; ++c) {
    char item[96];
    snprintf(item, sizeof item, " %s=%llu/%llu/%llu/%llu", kCatName[c], (unsigned long long)f.distinct[c],
             (unsigned long long)f.prev[c], (unsigned long long)f.transient[c], (unsigned long long)f.uses[c]);
    line += item;
  }
  Log("%s", line.c_str());
}

void WriteCapture(State& s) {
  char name[64];
  const time_t now = time(nullptr);
  struct tm tm {};
  localtime_r(&now, &tm);
  strftime(name, sizeof name, "ndraw-%Y%m%d-%H%M%S", &tm);
  const std::string path = s.dump_dir + "/" + name + "-" + std::to_string(s.captures) + ".bin";
  FILE* f = fopen(path.c_str(), "wb");
  const bool ok = f && fwrite(s.capture.data(), 1, s.capture.size(), f) == s.capture.size();
  if (f && fclose(f) != 0) {
    Warn("ndraw: cannot write %s (%s)", path.c_str(), strerror(errno));
  } else if (!ok) {
    Warn("ndraw: cannot write %s (%s)", path.c_str(), strerror(errno));
  } else {
    Log("ndraw: captured %u frames (%zu bytes) to %s (tools/ndraw/ndraw_decode.py)", s.dump_frames, s.capture.size(), path.c_str());
  }
  s.capture.clear();
  s.capture.shrink_to_fit();
}

// The open frame is complete: into the window; the report every 5 s; a capture's frame record.
void EndFrame(State& s, uint64_t now) {
  FrameSums& f = s.cur;
  if (s.level >= 2) {
    FrameLine(s, f);
  }
  for (int k = 0; k < kNumStats; ++k) {
    s.sum.stats[k] += f.stats[k];
  }
  for (int c = 0; c < kNumCats; ++c) {
    s.sum.distinct[c] += f.distinct[c];
    s.sum.prev[c] += f.prev[c];
    s.sum.transient[c] += f.transient[c];
    s.sum.uses[c] += f.uses[c];
  }
  ++s.frames;
  s.max_draws = std::max(s.max_draws, f.stats[kDraws]);
  s.max_cost_ns = std::max(s.max_cost_ns, f.stats[kWalkNs] + f.stats[kMergeNs]);
  if (s.frame_captured) {
    PutRecord(s.capture, "FEND", &s.frame, 4, 0);
    s.frame_captured = false;
    if (!--s.capture_left) {
      WriteCapture(s);
      g_capturing.store(false, std::memory_order_relaxed);
    }
  }
  s.open = false;
  if (now - s.window_start >= kReportNs) {
    Report(s, double(now - s.window_start) / 1e9);
    s.window_start = now;
    s.frames = s.max_draws = s.max_cost_ns = 0;
    s.sum = {};
  }
}

// Captures: the trigger file once a second, B4S_NDRAW_DUMP_AT once.
void CheckCapture(State& s, uint64_t now) {
  if (!s.dump_frames || s.capture_left) {
    return;
  }
  bool start = false;
  if (s.dump_at >= 0 && !s.dump_at_done && double(now - s.first_frame_ns) / 1e9 >= s.dump_at) {
    s.dump_at_done = start = true;
  }
  if (!start && now - s.trigger_checked >= 1000000000ull) {
    s.trigger_checked = now;
    if (access(s.trigger.c_str(), F_OK) == 0) {
      unlink(s.trigger.c_str());
      start = true;
    }
  }
  if (start) {
    s.capture_left = s.dump_frames;
    ++s.captures;
    s.capture.clear();
    const struct {
      char magic[8];
      uint32_t version, reserved;
      uint64_t image_base;
    } head = {{'B', '4', 'S', 'N', 'D', 'R', 'W', '1'}, 1, 0, B4S_RECOMP_IMAGE_BASE};
    Put(s.capture, &head, sizeof head);
    g_capturing.store(true, std::memory_order_relaxed); // from the next chunk on: a frame is captured whole or not at all
    Log("ndraw: capture %u: the next %u complete frames", s.captures, s.dump_frames);
  }
}

// Merges a walked chunk into its frame. A new frame starts when the chunk's list lies in the other half
// of the list memory (frames alternate) or its context was seen in the open frame already.
void Merge(State& s, Chunk& c) {
  const uint64_t start = NowNs();
  std::lock_guard lock(s.mutex);
  if (s.open && (c.buf != s.buf || (s.ctx_mask >> std::min<uint32_t>(c.ctx, 31) & 1))) {
    EndFrame(s, start);
  }
  if (!s.open) {
    s.open = true;
    s.buf = c.buf;
    s.ctx_mask = 0;
    s.srender = c.srender;
    s.cur = {};
    ++s.frame;
    if (!s.window_start) {
      s.window_start = s.first_frame_ns = start;
    }
    CheckCapture(s, start);
    if (s.capture_left && c.dumped) {
      s.frame_captured = true;
      s.frame_offset = s.capture.size();
      const uint64_t head[2] = {s.frame, c.srender};
      PutRecord(s.capture, "FRAM", head, sizeof head, 0);
    }
  }
  s.ctx_mask |= 1u << std::min<uint32_t>(c.ctx, 31);
  FrameSums& f = s.cur;
  for (int k = 0; k < kNumStats; ++k) {
    f.stats[k] += c.stats[k];
  }
  ++f.stats[kChunks];
  s.frame_mem_size = std::max(s.frame_mem_size, c.frame_mem_size);
  const auto transient = [&](uint64_t key) {
    for (const uint64_t base : c.frame_mem) {
      if (base && key - base < s.frame_mem_size) {
        return true;
      }
    }
    return false;
  };
  for (int k = 0; k < kNumCats; ++k) {
    f.uses[k] += c.uses[k];
  }
  for (const Record& r : c.records) {
    const int seen = s.seen[r.cat].Touch(r.key, s.frame);
    if (seen) {
      ++f.distinct[r.cat];
      f.prev[r.cat] += seen == 1;
      f.transient[r.cat] += r.cat != kPipe && r.cat != kSig && transient(r.key);
    }
  }
  if (s.frame_captured) {
    if (c.dumped) {
      Put(s.capture, c.bytes.data(), c.bytes.size());
    } else { // walked before the capture began: the frame is dropped from it
      s.capture.resize(s.frame_offset);
      s.frame_captured = false;
    }
  }
  f.stats[kMergeNs] += NowNs() - start;
}

void Observe(uint64_t srender, uint32_t ctx) {
  State& s = *g;
  if (!tl_chunk) {
    tl_chunk = new Chunk {};
    tl_chunk->records.reserve(1 << 15);
  }
  Chunk& c = *tl_chunk;
  const uint64_t start = NowNs();
  const uint64_t desc = srender + kCtxDesc + 0x20ull * ctx;
  memset(c.stats, 0, sizeof c.stats);
  memset(c.uses, 0, sizeof c.uses);
  c.records.clear();
  c.srender = srender;
  c.ctx = ctx;
  c.gfx = R64(desc + 8);
  c.entries = R64(desc + 0x10);
  c.count = R32(desc + 0x18);
  for (int k = 0; k < 3; ++k) {
    c.frame_mem[k] = R64(srender + kFrameMem + 8 * k);
  }
  c.frame_mem_size = R32(srender + kFrameMemSize);
  const uint64_t lists = srender + kListMem;
  c.buf = c.entries >= lists && c.entries < lists + kListMemSize ? int((c.entries - lists) >> 22) : -1;
  c.dumped = g_capturing.load(std::memory_order_relaxed);
  if (c.dumped) {
    c.ranges.clear();
    Walker<true>(c).Run(c.entries, c.count);
    CaptureChunk(c);
  } else {
    Walker<false>(c).Run(c.entries, c.count);
  }
  c.stats[kWalkNs] = NowNs() - start;
  Merge(s, c);
}

// The wrapper of 0xdbf170 (rdi = sRender*, esi = context index): the walk, then the executor unchanged.
// B4S_NDRAW_NATIVE: the marker NOP ahead of the executor's own packets for this chunk.
std::atomic<uint64_t> g_markers_skipped {0};
// Per context (one render thread each at a time): a ring the copies of the entries go to. 4 MB holds hundreds
// of chunks; the renderer needs one only until the command buffer's label, a few iterations later.
constexpr uint64_t kEntryRing = 4u << 20;
struct EntryRing {
  std::unique_ptr<uint8_t[]> bytes;
  uint64_t at = 0;
};
EntryRing g_entry_rings[4];
// The marker for `count` entries from `list` (a host copy goes into the marker): version 2 for a run the
// executor writes PM4 for (the renderer compares), 3 for a run the renderer draws itself (B4S_NDRAW_NATIVE=1).
// False when the command buffer has no room or the run is too long to copy: no marker.
bool WriteMarker(uint64_t srender, uint32_t ctx, uint64_t list, uint32_t count, uint32_t version) {
  const uint64_t desc = srender + kCtxDesc + 0x20ull * ctx;
  const uint64_t gfx = R64(desc + 8); // the GfxContext; its command buffer at +0: end +8, cursor +0x10
  if (!gfx) {
    return false;
  }
  const uint64_t cursor = R64(gfx + 0x10), end = R64(gfx + 8);
  constexpr uint32_t kDwords = 12; // header + MarkerDwords (bbport_ndraw.h)
  if (cursor > end || (end - cursor) / 4 <= kDwords) {
    if (!g_markers_skipped.fetch_add(1, std::memory_order_relaxed)) {
      Warn("ndraw: no room for a marker in a command buffer (the chunk is not compared; counted, first only)");
    }
    return false;
  }
  // The run's list entries, copied: the half of the flattened list the executor reads now is rewritten by
  // sRender::render two iterations later, while the GPU command thread may still be decoding this command
  // buffer (its objects in cDraw's block stay until its own label: feasibility doc §12.9). The commands too
  // (0x40 bytes each, a type-4 clear's inner command and a type-5 reference's target with them, the copies'
  // pointers redirected): the shadow run (2026-12-03) found type-5 targets whose fields had changed by the time
  // the GPU command thread read them (a shared draw updated in place, inferred).
  const uint64_t bytes = 16ull * count + 0x80ull * count;
  EntryRing& ring = g_entry_rings[ctx & 3];
  if (!ring.bytes) {
    ring.bytes.reset(new uint8_t[kEntryRing]);
  }
  if (bytes > kEntryRing / 4) {
    if (!g_markers_skipped.fetch_add(1, std::memory_order_relaxed)) {
      Warn("ndraw: a chunk of %u entries is too long to copy for its marker (not compared; counted, first only)", count);
    }
    return false;
  }
  if (ring.at + bytes > kEntryRing) {
    ring.at = 0;
  }
  uint8_t* copy = ring.bytes.get() + ring.at;
  ring.at += (bytes + 15) & ~uint64_t(15);
  memcpy(copy, reinterpret_cast<const void*>(list), 16ull * count);
  uint8_t* objects = copy + 16ull * count;
  const auto copy_command = [&](uint64_t command) {
    uint8_t* c = objects;
    memcpy(c, reinterpret_cast<const void*>(command), 0x40);
    objects += 0x40;
    return c;
  };
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t command = R64(list + 16ull * i + 8);
    if (!command) {
      continue;
    }
    uint8_t* c = copy_command(command);
    const uint32_t type = (R32(command) >> 16) & 0xf;
    const uint32_t field = type == 4 ? 0x20 : type == 5 ? 0x30 : 0; // the inner command / the reference's target
    if (field && R64(command + field)) {
      const uint64_t inner = reinterpret_cast<uint64_t>(copy_command(R64(command + field)));
      memcpy(c + field, &inner, 8);
    }
    const uint64_t at = reinterpret_cast<uint64_t>(c);
    memcpy(copy + 16ull * i + 8, &at, 8);
  }
  const uint64_t entries = reinterpret_cast<uint64_t>(copy);
  const uint32_t packet[kDwords] = {
    0xC0001000u | ((kDwords - 2) << 16), // type-3 NOP
    0x4E445257u, version, uint32_t(srender), uint32_t(srender >> 32), uint32_t(entries), uint32_t(entries >> 32),
    count, ctx, R32(srender + 0x6789c), uint32_t(gfx), uint32_t(gfx >> 32)};
  memcpy(reinterpret_cast<void*>(cursor), packet, sizeof packet);
  const uint64_t next = cursor + sizeof packet;
  memcpy(reinterpret_cast<void*>(gfx + 0x10), &next, 8);
  return true;
}

// B4S_NDRAW_NATIVE=1: whether a top-level entry is one the renderer draws itself (the post-pass class: an auto
// draw of at most 6 vertices without an index buffer, with an RT set, a state set and a VS + PS pass; ES/GS
// pipelines are not modelled). gpu/shim/bbport_ndraw.cpp replays such runs from their marker. With =m2 not a pass the
// renderer refused. With =mesh the post-pass and indexed-mesh classes (gpu/shim/bbport_ndraw_class.h), not a pass
// the renderer refused, and no sampler with a border colour table (TA_BC_BASE_ADDR: not modelled).
bool NativeEligible(uint64_t entry) {
  const uint64_t cmd = R64(entry + 8);
  if (g->mesh) {
    if (BbNdraw::ClassOf(cmd) == BbNdraw::NativeClass::None) {
      return false;
    }
    const uint64_t binding = R64(cmd + 0x18);
    if (BbNdraw::UsesBorderColorTable(binding)) {
      g_border_entries.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    return !(b4s_ndraw_pass_refused && b4s_ndraw_pass_refused(R64(binding + 8)));
  }
  if (!cmd || ((R32(cmd) >> 16) & 0xf) != 0 || R32(cmd + 0x28) > 6) {
    return false;
  }
  const uint64_t binding = R64(cmd + 0x18), geometry = R64(cmd + 0x20);
  if (!R64(cmd + 8) || !R64(cmd + 0x10) || !binding || (geometry && R64(geometry + 0x38))) {
    return false;
  }
  const uint64_t pass = R64(binding + 8);
  const uint64_t vso = pass ? R64(pass + 0x28) : 0;
  return vso && !R64(vso + 0x20) && R64(pass + 0x30) &&
         !(g->m2 && b4s_ndraw_pass_refused && b4s_ndraw_pass_refused(pass));
}

// B4S_NDRAW_NATIVE=mesh: the version-4 marker of a run the renderer's walk built (its PM4 at `stream`, `dwords`
// long, in the context's ring): the same 12 dwords as WriteMarker's, the PM4's address and size in place of the
// entries' copy and count. False when the command buffer has no room.
bool WriteMeshMarker(uint64_t srender, uint32_t ctx, uint64_t stream, uint32_t dwords) {
  const uint64_t gfx = R64(srender + kCtxDesc + 0x20ull * ctx + 8);
  if (!gfx) {
    return false;
  }
  const uint64_t cursor = R64(gfx + 0x10), end = R64(gfx + 8);
  constexpr uint32_t kDwords = 12; // header + MarkerDwords (bbport_ndraw.h)
  if (cursor > end || (end - cursor) / 4 <= kDwords) {
    if (!g_markers_skipped.fetch_add(1, std::memory_order_relaxed)) {
      Warn("ndraw: no room for a marker in a command buffer (the run goes to the executor; counted, first only)");
    }
    return false;
  }
  const uint32_t packet[kDwords] = {
    0xC0001000u | ((kDwords - 2) << 16), // type-3 NOP
    0x4E445257u, 4u, uint32_t(srender), uint32_t(srender >> 32), uint32_t(stream), uint32_t(stream >> 32),
    dwords, ctx, R32(srender + 0x6789c), uint32_t(gfx), uint32_t(gfx >> 32)};
  memcpy(reinterpret_cast<void*>(cursor), packet, sizeof packet);
  const uint64_t next = cursor + sizeof packet;
  memcpy(reinterpret_cast<void*>(gfx + 0x10), &next, 8);
  return true;
}

// B4S_NDRAW_NATIVE=1: the chunk split into runs. A run of eligible entries gets a version-3 marker and no PM4;
// every other run gets its version-2 marker and the executor, on that part of the list (the descriptor's entries
// and count narrowed: the executor reads them at its entry and clears its state record per call). The executor's
// `ret` pops the return address, so each further call starts again from the entry rsp (the address is still
// there) with rdi and rsi set again. After a native run the CUE (GfxContext +0x2c8) gets its VS and PS marked
// dirty (+0xc19a, +0xc199): the next preDraw sets the shaders again, so the renderer's registers and the CUE agree.
// =mesh: a native run is built by the renderer's walk here (b4s_ndraw_build_run) and gets a version-4 marker; a run
// it did not build goes to the executor. Version-2 markers only with the compare (g->markers).
// Each entry's eligibility is decided once per chunk (the renderer may refuse a pass meanwhile).
// False (nothing done) when no entry is eligible, or the CUE mirrors draws for dispatch (+0xc58c: not modelled).
bool NativeSplit(B4SRecompCtx* c, uint64_t srender, uint32_t ctx) {
  // Not across a scene change: after a pause of the executor over 250 ms (loading), the next 60 chunks of the
  // context go to the executor whole. The renderer reads a native run's objects only when it decodes the marker,
  // and around a scene load objects are freed and reused (phone, 2026-12-03: a stale RT set at the battle start).
  static uint64_t last_ns[4];
  static uint32_t cooldown[4];
  const uint64_t now = NowNs();
  const uint32_t slot = ctx & 3;
  if (last_ns[slot] && now - last_ns[slot] > 250000000ull) {
    cooldown[slot] = 60;
  }
  last_ns[slot] = now;
  if (cooldown[slot]) {
    --cooldown[slot];
    return false;
  }
  const uint64_t desc = srender + kCtxDesc + 0x20ull * ctx;
  const uint64_t gfx = R64(desc + 8), entries = R64(desc + 0x10);
  const uint32_t count = R32(desc + 0x18);
  if (!gfx || !entries || R8(gfx + 0x2c8 + 0xc58c)) {
    return false;
  }
  thread_local std::vector<uint8_t> eligible;
  eligible.resize(count);
  bool any = false;
  for (uint32_t i = 0; i < count; ++i) {
    eligible[i] = NativeEligible(entries + 16ull * i);
    any |= eligible[i] != 0;
  }
  if (!any) {
    return false;
  }
  const uint64_t rsp = c->gpr[B4S_RSP];
  for (uint32_t a = 0; a < count;) {
    const bool native = eligible[a] != 0;
    uint32_t b = a + 1;
    while (b < count && (eligible[b] != 0) == native) {
      ++b;
    }
    const uint64_t list = entries + 16ull * a;
    bool drawn = false;
    if (native && g->mesh) {
      uint64_t stream = 0;
      uint32_t dwords = 0;
      drawn = b4s_ndraw_build_run && b4s_ndraw_build_run(srender, gfx, list, b - a, ctx, &stream, &dwords) > 0 &&
              WriteMeshMarker(srender, ctx, stream, dwords);
      if (!drawn) {
        g_build_failed.fetch_add(1, std::memory_order_relaxed);
      }
    } else if (native) {
      drawn = WriteMarker(srender, ctx, list, b - a, 3);
    }
    if (drawn) {
      const uint8_t dirty = 1;
      memcpy(reinterpret_cast<void*>(gfx + 0x2c8 + 0xc199), &dirty, 1);
      memcpy(reinterpret_cast<void*>(gfx + 0x2c8 + 0xc19a), &dirty, 1);
      g_native_runs.fetch_add(1, std::memory_order_relaxed);
      g_native_draws.fetch_add(b - a, std::memory_order_relaxed);
    } else {
      if (g->markers) {
        WriteMarker(srender, ctx, list, b - a, 2);
      }
      memcpy(reinterpret_cast<void*>(desc + 0x10), &list, 8);
      const uint32_t n = b - a;
      memcpy(reinterpret_cast<void*>(desc + 0x18), &n, 4);
      c->gpr[B4S_RSP] = rsp;
      c->gpr[B4S_RDI] = srender;
      c->gpr[B4S_RSI] = ctx;
      g->original(c);
      g_pm4_runs.fetch_add(1, std::memory_order_relaxed);
      g_pm4_draws.fetch_add(n, std::memory_order_relaxed);
    }
    a = b;
  }
  memcpy(reinterpret_cast<void*>(desc + 0x10), &entries, 8); // the descriptor as the game left it
  memcpy(reinterpret_cast<void*>(desc + 0x18), &count, 4);
  c->gpr[B4S_RSP] = rsp + 8; // returned, as the executor's own `ret` would have
  return true;
}

void Executor(B4SRecompCtx* c) {
  const uint64_t srender = c->gpr[B4S_RDI];
  const uint32_t ctx = uint32_t(c->gpr[B4S_RSI]);
  if (g->level > 0) {
    Observe(srender, ctx);
  }
  if (g->native && b4s_ndraw_native_ready && b4s_ndraw_native_ready() && NativeSplit(c, srender, ctx)) {
    return;
  }
  if (g->markers) {
    const uint64_t desc = srender + kCtxDesc + 0x20ull * ctx;
    WriteMarker(srender, ctx, R64(desc + 0x10), R32(desc + 0x18), 2);
  }
  g->original(c);
}

} // namespace

extern "C" void b4s_ndraw_init(void) {
  const char* stats = getenv("B4S_NDRAW_STATS");
  const char* dump = getenv("B4S_NDRAW_DUMP");
  const char* native = getenv("B4S_NDRAW_NATIVE");
  const int level = stats ? atoi(stats) : 0;
  const long frames = dump ? atol(dump) : 0;
  const char* passes = getenv("B4S_NDRAW_PASSES");
  const bool markers = native && *native && native[0] != '0';
  const bool pass_dump = passes && *passes && passes[0] != '0';
  if (level <= 0 && frames <= 0 && !markers && !pass_dump) {
    return;
  }
  auto* s = new State;
  s->level = level > 0 || frames > 0 || pass_dump ? std::max(level, 1) : 0;
  s->markers = markers;
  s->native = markers && (strcmp(native, "1") == 0 || strcmp(native, "m2") == 0 || strcmp(native, "mesh") == 0);
  s->m2 = markers && strcmp(native, "m2") == 0;
  s->mesh = markers && strcmp(native, "mesh") == 0;
  if (s->mesh) { // no version-2 markers (the compare) unless asked for
    const char* compare = getenv("B4S_NDRAW_COMPARE");
    s->markers = compare && *compare && compare[0] != '0';
  }
  if (const char* dir = getenv("B4S_NDRAW_DUMP_DIR"); dir && *dir) {
    s->dump_dir = dir;
  } else if (const char* log = getenv("B4S_LOG_FILE"); log && strrchr(log, '/')) {
    s->dump_dir.assign(log, strrchr(log, '/'));
  } else {
    s->dump_dir = ".";
  }
  if (frames > 0) {
    s->dump_frames = uint32_t(std::min(frames, 1000L));
    const char* trigger = getenv("B4S_NDRAW_DUMP_TRIGGER");
    s->trigger = trigger && *trigger ? trigger : s->dump_dir + "/ndraw.trigger";
    if (const char* at = getenv("B4S_NDRAW_DUMP_AT"); at && *at) {
      s->dump_at = atof(at);
    }
  }
  if (pass_dump) {
    auto* d = new PassDump;
    char name[64];
    const time_t now = time(nullptr);
    struct tm tm {};
    localtime_r(&now, &tm);
    strftime(name, sizeof name, "ndraw-passes-%Y%m%d-%H%M%S.bin", &tm);
    d->path = s->dump_dir + "/" + name;
    d->file = fopen(d->path.c_str(), "wb");
    const struct {
      char magic[8];
      uint32_t version, reserved;
      uint64_t image_base;
    } head = {{'B', '4', 'S', 'P', 'A', 'S', 'S', '1'}, 1, 0, B4S_RECOMP_IMAGE_BASE};
    if (!d->file || fwrite(&head, sizeof head, 1, d->file) != 1 || fflush(d->file) != 0) {
      Warn("ndraw: B4S_NDRAW_PASSES: cannot write %s (%s): off", d->path.c_str(), strerror(errno));
      if (d->file) {
        fclose(d->file);
      }
      delete d;
    } else {
      g_pass_dump = d;
    }
  }
  g = s;
  if (b4s_recomp_bridge_wrap(kExecutor, Executor, &s->original) < 0) {
    Warn("ndraw: B4S_NDRAW_STATS/B4S_NDRAW_DUMP/B4S_NDRAW_NATIVE/B4S_NDRAW_PASSES need B4S_RECOMP with the executor "
         "0x%llx in the module: off",
         (unsigned long long)kExecutor);
    g = nullptr;
    if (g_pass_dump) {
      fclose(g_pass_dump->file);
      delete g_pass_dump;
      g_pass_dump = nullptr;
    }
    delete s;
    return;
  }
  if (s->mesh) {
    Log("ndraw: B4S_NDRAW_NATIVE=mesh: runs of post-pass and indexed-mesh draws built by the renderer's walk on the "
        "render threads instead of the executor 0x%llx (version-4 markers), once the renderer reports it is ready; "
        "the executor's runs %s",
        (unsigned long long)kExecutor,
        s->markers ? "get a marker for the compare (B4S_NDRAW_COMPARE=1)" : "are not compared");
  } else if (s->markers) {
    Log("ndraw: B4S_NDRAW_NATIVE=%s: a marker ahead of each chunk of the executor 0x%llx (the renderer compares "
        "the draws after it)%s%s",
        native, (unsigned long long)kExecutor,
        s->native ? "; runs of post-pass draws (auto, at most 6 vertices, no index buffer) drawn by the renderer "
                    "instead of the executor, once the renderer reports it is ready" : "",
        s->m2 ? " (M2: in the API-slot layout; passes the renderer refuses stay with the executor)" : "");
  }
  if (s->level > 0) {
    Log("ndraw: statistics on (B4S_NDRAW_STATS=%d): the executor 0x%llx is walked before it runs; a summary every 5 "
        "s%s",
        s->level, (unsigned long long)kExecutor, s->level >= 2 ? " and a line per frame" : "");
  }
  if (g_pass_dump) {
    Log("ndraw: B4S_NDRAW_PASSES: each distinct shader pass once to %s (tools/ndraw/ndraw_passes.py)",
        g_pass_dump->path.c_str());
  }
  if (s->dump_frames) {
    char at[64] = "";
    if (s->dump_at >= 0) {
      snprintf(at, sizeof at, ", and %g s after the first frame", s->dump_at);
    }
    Log("ndraw: captures of %u frames to %s/ndraw-*.bin when %s exists%s", s->dump_frames, s->dump_dir.c_str(),
        s->trigger.c_str(), at);
  }
}

/// B4S_NDRAW_NATIVE=mesh: the guest side's counts since the last call, for the renderer's stats line
/// (gpu/shim/bbport_ndraw.cpp Report): native runs and their draws, executor runs and their draws, entries left to
/// the executor for a border colour table, runs the renderer's walk did not build.
extern "C" void b4s_ndraw_guest_counts(uint64_t out[6]) {
  out[0] = g_native_runs.exchange(0), out[1] = g_native_draws.exchange(0);
  out[2] = g_pm4_runs.exchange(0), out[3] = g_pm4_draws.exchange(0);
  out[4] = g_border_entries.exchange(0), out[5] = g_build_failed.exchange(0);
}

#ifdef B4S_NDRAW_TEST
// tools/ndraw/test: ends the open frame and prints the window's report.
extern "C" void b4s_ndraw_test_flush(void) {
  State& s = *g;
  std::lock_guard lock(s.mutex);
  if (s.open) {
    EndFrame(s, s.window_start + kReportNs);
  } else if (s.frames) {
    Report(s, 5.0);
  }
}
#endif
