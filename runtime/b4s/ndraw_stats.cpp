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
// B4S_NDRAW_NATIVE (shadow; docs/research/ndraw-native-design.md): before the executor writes its PM4 for a
// chunk, the wrapper puts a private NOP (payload gpu/shim/bbport_ndraw.h MarkerMagic: sRender, the chunk's
// entries and count, the context, the frame) into the context's command buffer at the cursor, as the Gnm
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
#include <mutex>
#include <string>
#include <vector>

#if defined(__ANDROID__) && !defined(B4S_NDRAW_TEST)
#include <android/log.h>
#endif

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
  bool markers = false; // B4S_NDRAW_NATIVE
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
void WriteMarker(uint64_t srender, uint32_t ctx) {
  const uint64_t desc = srender + kCtxDesc + 0x20ull * ctx;
  const uint64_t gfx = R64(desc + 8); // the GfxContext; its command buffer at +0: end +8, cursor +0x10
  if (!gfx) {
    return;
  }
  const uint64_t cursor = R64(gfx + 0x10), end = R64(gfx + 8);
  constexpr uint32_t kDwords = 10; // header + MarkerDwords (bbport_ndraw.h)
  if (cursor > end || (end - cursor) / 4 <= kDwords) {
    if (!g_markers_skipped.fetch_add(1, std::memory_order_relaxed)) {
      Warn("ndraw: no room for a marker in a command buffer (the chunk is not compared; counted, first only)");
    }
    return;
  }
  const uint64_t entries = R64(desc + 0x10);
  const uint32_t packet[kDwords] = {
    0xC0001000u | ((kDwords - 2) << 16), // type-3 NOP
    0x4E445257u, 1u, uint32_t(srender), uint32_t(srender >> 32), uint32_t(entries), uint32_t(entries >> 32),
    R32(desc + 0x18), ctx, R32(srender + 0x6789c)};
  memcpy(reinterpret_cast<void*>(cursor), packet, sizeof packet);
  const uint64_t next = cursor + sizeof packet;
  memcpy(reinterpret_cast<void*>(gfx + 0x10), &next, 8);
}

void Executor(B4SRecompCtx* c) {
  const uint64_t srender = c->gpr[B4S_RDI];
  const uint32_t ctx = uint32_t(c->gpr[B4S_RSI]);
  if (g->level > 0) {
    Observe(srender, ctx);
  }
  if (g->markers) {
    WriteMarker(srender, ctx);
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
  const bool markers = native && *native && native[0] != '0';
  if (level <= 0 && frames <= 0 && !markers) {
    return;
  }
  auto* s = new State;
  s->level = level > 0 || frames > 0 ? std::max(level, 1) : 0;
  s->markers = markers;
  if (frames > 0) {
    s->dump_frames = uint32_t(std::min(frames, 1000L));
    if (const char* dir = getenv("B4S_NDRAW_DUMP_DIR"); dir && *dir) {
      s->dump_dir = dir;
    } else if (const char* log = getenv("B4S_LOG_FILE"); log && strrchr(log, '/')) {
      s->dump_dir.assign(log, strrchr(log, '/'));
    } else {
      s->dump_dir = ".";
    }
    const char* trigger = getenv("B4S_NDRAW_DUMP_TRIGGER");
    s->trigger = trigger && *trigger ? trigger : s->dump_dir + "/ndraw.trigger";
    if (const char* at = getenv("B4S_NDRAW_DUMP_AT"); at && *at) {
      s->dump_at = atof(at);
    }
  }
  g = s;
  if (b4s_recomp_bridge_wrap(kExecutor, Executor, &s->original) < 0) {
    Warn("ndraw: B4S_NDRAW_STATS/B4S_NDRAW_DUMP/B4S_NDRAW_NATIVE need B4S_RECOMP with the executor 0x%llx in the "
         "module: off",
         (unsigned long long)kExecutor);
    g = nullptr;
    delete s;
    return;
  }
  if (s->markers) {
    Log("ndraw: B4S_NDRAW_NATIVE=%s: a marker ahead of each chunk of the executor 0x%llx (the renderer compares "
        "the draws after it)",
        native, (unsigned long long)kExecutor);
  }
  if (s->level > 0) {
    Log("ndraw: statistics on (B4S_NDRAW_STATS=%d): the executor 0x%llx is walked before it runs; a summary every 5 "
        "s%s",
        s->level, (unsigned long long)kExecutor, s->level >= 2 ? " and a line per frame" : "");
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
