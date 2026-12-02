// tools/ndraw/test: runtime/b4s/ndraw_stats.cpp on a synthetic sRender frame, on the build machine (no game,
// no FEX). Builds the objects the executor 0xdbf170 reads (docs/research/ndraw-native-feasibility.md, Phase 1)
// in host memory, every command type included, runs the wrapper for three contexts over four frames with
// B4S_NDRAW_STATS=2 and a capture of two frames, and prints what the walk must count. run.sh compares the
// runtime's per-frame lines with tools/ndraw/ndraw_decode.py's for the capture, and the B4S_NDRAW_PASSES dump
// (tools/ndraw/ndraw_passes.py) with the "expect pass" lines.
// NDRAW_BENCH=<k>: the frame's entries k times over, 60 frames, B4S_NDRAW_STATS=1 without a capture: the
// cost line of the report (walk and merge per draw) for a frame of 11k draws.
#include "recomp_bridge.h"

#include "b4s_recomp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <initializer_list>
#include <vector>

extern "C" void b4s_ndraw_test_flush(void);

namespace {
B4SRecompFn g_wrapper;
int g_original_calls;
void Original(B4SRecompCtx*) {
  ++g_original_calls;
}

void W64(uint64_t a, uint64_t v) {
  memcpy(reinterpret_cast<void*>(a), &v, 8);
}
void W32(uint64_t a, uint32_t v) {
  memcpy(reinterpret_cast<void*>(a), &v, 4);
}

struct Arena {
  uint64_t at = 0, end = 0;
  void Reset(uint64_t base, uint64_t size) {
    at = base;
    end = base + size;
  }
  uint64_t Alloc(uint64_t n) {
    const uint64_t a = (at + 15) & ~uint64_t(15);
    at = a + n;
    if (at > end) {
      printf("arena full\n");
      exit(2);
    }
    memset(reinterpret_cast<void*>(a), 0, n);
    return a;
  }
};
} // namespace

extern "C" int b4s_recomp_bridge_wrap(uint64_t image_offset, void (*wrapper)(B4SRecompCtx*), void (**original)(B4SRecompCtx*)) {
  if (image_offset != 0xdbf170) {
    return -1;
  }
  g_wrapper = wrapper;
  *original = Original;
  return 2;
}

int main(int argc, char** argv) {
  const char* out = argc > 1 ? argv[1] : ".";
  const int repeat = getenv("NDRAW_BENCH") ? atoi(getenv("NDRAW_BENCH")) : 0;
  setenv("B4S_NDRAW_STATS", repeat ? "1" : "2", 1);
  if (!repeat) {
    setenv("B4S_NDRAW_DUMP", "2", 1);
    setenv("B4S_NDRAW_DUMP_AT", "0", 1);
    setenv("B4S_NDRAW_DUMP_DIR", out, 1);
    setenv("B4S_NDRAW_PASSES", "1", 1);
  }
  setvbuf(stdout, nullptr, _IOLBF, 0);
  b4s_ndraw_init();
  if (!g_wrapper) {
    printf("FAIL: no wrapper\n");
    return 1;
  }

  // sRender (0x11009b8 bytes): context descriptors, cDraw command memory and list memory, 2 x 4 MB each
  auto* srender_mem = static_cast<uint8_t*>(aligned_alloc(4096, 0x1101000));
  memset(srender_mem, 0, 0x1101000);
  const uint64_t sr = reinterpret_cast<uint64_t>(srender_mem);
  // cDraw's per-frame memory (sRender +0x678a0: 3 bases, +0x678bc: size): two blocks here, frames alternate
  W64(sr + 0x678a0, sr + 0x678c0);
  W64(sr + 0x678a8, sr + 0x678c0 + 0x400000);
  W32(sr + 0x678bc, 0x400000);
  Arena heap;
  static uint8_t heap_mem[1 << 20];
  heap.Reset(reinterpret_cast<uint64_t>(heap_mem), sizeof heap_mem);

  // Persistent objects (the game's heap).
  const auto rt = [&](uint32_t base, uint32_t info) {
    const uint64_t r = heap.Alloc(0x40);
    W32(r, base);
    W32(r + 0x10, info);
    W32(r + 0x14, 0);
    return r;
  };
  const auto view = [&](uint64_t target, uint64_t size) {
    const uint64_t v = heap.Alloc(size);
    W64(v + 0x20, target);
    return v;
  };
  const uint64_t rtvA = view(rt(0x1000, 0x48), 0x70), rtvB = view(rt(0x2000, 0x4c), 0x70);
  const uint64_t drt = heap.Alloc(0x40);
  W32(drt, 3);
  W32(drt + 4, 1);
  W32(drt + 0x10, 0x3000);
  const uint64_t dsv = view(drt, 0x88);
  const auto state_object = [&](uint64_t size, uint32_t id, std::initializer_list<std::pair<uint32_t, uint32_t>> regs) {
    const uint64_t o = heap.Alloc(size);
    W32(o + 0x10, id);
    for (const auto& [off, v] : regs) {
      W32(o + off, v);
    }
    return o;
  };
  const uint64_t bl1 = state_object(0x30, 1, {{0x24, 0x20010001}, {0x28, 0xf}, {0x2c, 0}});
  const uint64_t bl2 = state_object(0x30, 2, {{0x24, 0x20010002}, {0x28, 0xff}, {0x2c, 0}});
  const uint64_t bl3 = state_object(0x30, 1, {{0x24, 0x20010001}, {0x28, 0xf}, {0x2c, 0}}); // same id as bl1
  const uint64_t ds1 = state_object(0x28, 1, {{0x1c, 0x70}, {0x24, 0}});
  const uint64_t ds2 = state_object(0x28, 2, {{0x1c, 0x72}, {0x24, 0}});
  const uint64_t rs1 = state_object(0x68, 1, {{0x24, 0x240}, {0x28, 0}, {0x2c, 0}, {0x44, 0x241}, {0x48, 0}, {0x4c, 0}});
  const uint64_t smp1 = heap.Alloc(0x60), smp2 = heap.Alloc(0x60);
  const auto texture = [&](uint32_t type) {
    const uint64_t t = heap.Alloc(0x90);
    W32(t + 0x14, type);
    W64(t + 0x40, heap.Alloc(0x20));
    if (type == 2) {
      const uint64_t views = heap.Alloc(8);
      W64(views, rtvB);
      W64(t + 0x50, views);
      W32(t + 0x60, 1);
    }
    return t;
  };
  const uint64_t tex1 = texture(0), tex2 = texture(0), texRT = texture(2);
  const auto buffer = [&](uint32_t size, uint64_t address) {
    const uint64_t b = heap.Alloc(0x38);
    W32(b + 0x18, size);
    W64(b + 0x20, address);
    return b;
  };
  const uint64_t vb1 = buffer(0x1000, 0x10000), vb2 = buffer(0x800, 0x20000), ib1 = buffer(0x600, 0x30000);
  const uint64_t il = heap.Alloc(0x10), elements = heap.Alloc(32);
  W32(il, 2);
  W64(il + 8, elements);
  W32(elements + 16, 1); // the second element: stream 1, per instance
  *reinterpret_cast<uint8_t*>(elements + 16 + 8) = 1;
  const uint64_t vsA = heap.Alloc(0x100), psA = heap.Alloc(0x100), psB = heap.Alloc(0x100), esA = heap.Alloc(0x100),
                 gsA = heap.Alloc(0x100);
  // B4S_NDRAW_PASSES: code (s_nop) with an OrbShdr footer, after `s_mov_b32 vcc_hi, n` or found by the search;
  // a fetch shader (s_load_dwordx4, buffer_load_format_xyzw, s_waitcnt, v_mov_b32 with a literal, s_setpc_b64)
  const auto code = [&](uint64_t shader, uint32_t dwords, uint64_t hash, bool token) {
    const uint64_t c = (heap.Alloc(4 * dwords + 0x120) + 255) & ~uint64_t(255);
    for (uint32_t i = 0; i < dwords; ++i) {
      W32(c + 4 * i, 0xBF800000);
    }
    if (token) {
      W32(c, 0xBEEB03FF);
      W32(c + 4, dwords / 2 - 1);
    }
    const uint64_t f = c + 4ull * dwords;
    memcpy(reinterpret_cast<void*>(f), "OrbShdr\x01", 8);
    W32(f + 8, 4 * dwords << 8);
    W64(f + 16, hash);
    W32(shader + 8, uint32_t(c >> 8));
    W32(shader + 0xc, uint32_t(c >> 40));
  };
  code(vsA, 16, 0x1111000000000001, true);
  code(psA, 24, 0x2222000000000002, true);
  code(psB, 10, 0x3333000000000003, false);
  code(esA, 8, 0x4444000000000004, true);
  code(gsA, 12, 0x5555000000000005, true);
  const uint64_t fetch = heap.Alloc(32);
  const uint32_t fetch_code[8] = {0xC0840300, 0xE00C2000, 0x80020400, 0xBF8C0F70, 0x7E0002FF, 0x3F800000, 0xBE802000, 0xDEADBEEF};
  memcpy(reinterpret_cast<void*>(fetch), fetch_code, sizeof fetch_code);
  const auto shader_object = [&](uint64_t size, uint64_t shader, uint64_t es) {
    const uint64_t o = heap.Alloc(size);
    W64(o + 0x18, shader);
    W64(o + 0x20, es);
    W64(o + 0x28, fetch);
    for (uint32_t i = 0; i < 0xdc; ++i) { // the InputResourceOffsets table (VS object +0x34, others +0x20)
      *reinterpret_cast<uint8_t*>(o + (size == 0x110 ? 0x34 : 0x20) + i) = uint8_t(i ^ size);
    }
    return o;
  };
  const uint64_t vsoA = shader_object(0x110, vsA, 0), vsoG = shader_object(0x110, 0, esA), psoA = shader_object(0x100, psA, 0),
                 psoB = shader_object(0x100, psB, 0), gso = shader_object(0x100, gsA, 0);
  W32(vsoA + 0x30, 0x1234); // the fetch shader modifier
  // pass 1: VS 1 sampler, 1 texture, 1 CB; PS 1 sampler, 2 textures (one a render target), 2 CBs
  const uint64_t P1 = heap.Alloc(0x60), list1 = heap.Alloc(4 * 8);
  W64(P1 + 8, list1);
  W32(P1 + 0x10, 3 | 1 << 8 | 1 << 16 | 1u << 24);
  W32(P1 + 0x14, 5 | 1 << 8 | 2 << 16 | 2u << 24);
  W64(P1 + 0x28, vsoA);
  W64(P1 + 0x30, psoA);
  W64(P1 + 0x58, il);
  const uint32_t dwords1[8] = {0 | 0 << 6, 0 | 1 << 6, 0 | 2 << 6 | 256u << 16, 0 | 3 << 6, 0 | 4 << 6, 1 | 5 << 6,
                               0 | 6 << 6 | 128u << 16, 1 | 7 << 6 | 64u << 16};
  memcpy(reinterpret_cast<void*>(list1), dwords1, sizeof dwords1);
  // pass 2: ES + GS; PS 1 texture
  const uint64_t P2 = heap.Alloc(0x60), list2 = heap.Alloc(4);
  W64(P2 + 8, list2);
  W32(P2 + 0x10, 0);
  W32(P2 + 0x14, 1 | 1 << 16);
  W64(P2 + 0x28, vsoG);
  W64(P2 + 0x30, psoB);
  W64(P2 + 0x38, gso);
  W64(P2 + 0x58, il);
  W32(list2, 2 | 1 << 6);
  const uint64_t cbmem = heap.Alloc(0x1000);

  const int kFrames = repeat ? 60 : 4;
  int expect_draws = 0;
  for (int frame = 0; frame < kFrames; ++frame) {
    const int buf = frame & 1;
    Arena cmds;
    cmds.Reset(sr + 0x678c0 + uint64_t(buf) * 0x400000, 0x400000);
    const auto rtset = [&](std::initializer_list<uint64_t> rtvs, uint64_t depth) {
      const uint64_t R = cmds.Alloc(0xd8);
      int i = 0;
      for (const uint64_t v : rtvs) {
        W64(R + 8 * i++, v);
      }
      W64(R + 0x20, depth);
      W32(R + 0xd4, 1280 | 720u << 16);
      return R;
    };
    const uint64_t R1 = rtset({rtvA}, dsv), R2 = rtset({rtvB}, dsv), R3 = rtset({0}, 0); // R3 keeps rtvB bound
    const auto stateset = [&](uint64_t bl, uint64_t ds, uint64_t rs, uint32_t word) {
      const uint64_t S = cmds.Alloc(0x20);
      W32(S + 4, word);
      W64(S + 8, bl);
      W64(S + 0x10, ds);
      W64(S + 0x18, rs);
      return S;
    };
    const uint64_t S1 = stateset(bl1, ds1, rs1, 0), S2 = stateset(bl2, ds2, rs1, 0x100), S3 = stateset(bl3, ds1, rs1, 5);
    const auto binding = [&](uint64_t pass, uint32_t prim, uint32_t cb) {
      const uint64_t B = cmds.Alloc(0x10 + 8 * 8);
      W32(B, prim << 21);
      W64(B + 8, pass);
      const uint64_t res[8] = {smp1, tex1, cbmem + cb, smp2, tex2, texRT, (cbmem + 0x200) | 3, cbmem + 0x300};
      memcpy(reinterpret_cast<void*>(B + 0x10), res, sizeof res);
      return B;
    };
    const uint64_t Ba = binding(P1, 3, 0x100), Bb = binding(P1, 3, 0x100), Bc = binding(P1, 4, 0x180), Bg = binding(P2, 3, 0);
    const auto geometry = [&](uint64_t ib) {
      const uint64_t G = cmds.Alloc(0x40);
      W64(G, vb1);
      W64(G + 8, vb2);
      W32(G + 0x20, 16 | 8 << 8);
      W64(G + 0x38, ib);
      return G;
    };
    const uint64_t G1 = geometry(ib1), G2 = geometry(0);
    const auto command = [&](uint32_t type, uint64_t R, uint64_t S, uint64_t B, uint64_t G, uint32_t n) {
      const uint64_t c = cmds.Alloc(0x40);
      W32(c, type << 16);
      W64(c + 8, R);
      W64(c + 0x10, S);
      W64(c + 0x18, B);
      W64(c + 0x20, G);
      W32(c + 0x28, n);
      return c;
    };
    std::vector<uint64_t> entries;
    const uint64_t inner = command(0, R1, S1, Ba, G2, 3);
    const uint64_t clear = command(4, 0, 0, 0, inner, 0);
    W32(clear + 4, 0x30);
    entries.push_back(clear);                                // 0 clear (first in its pass)
    entries.push_back(command(1, R1, S1, Ba, G1, 300));      // 1 indexed
    entries.push_back(command(1, R1, S2, Bb, G1, 600));      // 2 indexed, another state set
    entries.push_back(command(0, R3, S3, Bc, G2, 30));       // 3 auto: R3 keeps rtvA, drops the depth target
    const uint64_t inst = command(2, R2, S3, Bc, G2, 36);    // 4 instanced (4 x, step 1)
    W32(inst + 0x30, 4);
    W32(inst + 0x34, 1);
    entries.push_back(inst);
    const uint64_t inst_idx = command(3, R2, S3, Bc, G1, 90); // 5 instanced indexed (2 x)
    W32(inst_idx + 0x34, 2);
    entries.push_back(inst_idx);
    const uint64_t target = command(0, R2, S1, Ba, G2, 6);
    const uint64_t ref1 = command(5, 0, 0, 0, 0, 0), ref2 = command(5, 0, 0, 0, 0, 0);
    W64(ref1 + 0x30, target);
    W64(ref2 + 0x30, target);
    entries.push_back(ref1);                                 // 6 type 5 ...
    entries.push_back(ref2);                                 // 7 ... and its duplicate, merged
    const uint64_t nested_list = cmds.Alloc(32);
    W64(nested_list + 8, command(1, R2, S1, Ba, G1, 120));
    W64(nested_list + 24, command(1, R2, S1, Bb, G1, 120));
    const uint64_t nested = command(6, 0, 0, 0, 0, 0);
    W64(nested + 0x10, nested_list);
    W32(nested + 0x18, 2);
    entries.push_back(nested);                               // 8 nested list of 2 indexed draws
    entries.push_back(command(1, R2, S2, Bg, G1, 60));       // 9 GS draw
    entries.push_back(command(9, 0, 0, 0, 0, 0));            // 10 type 9: skipped
    entries.push_back(command(1, R2, S2, Bg, G1, 60));       // 11 the same bindings again
    const int draws = 1 + 2 + 1 + 1 + 1 + 1 + 2 + 1 + 1;
    expect_draws += draws * std::max(repeat, 1);
    const std::vector<uint64_t> once(entries);
    for (int k = 1; k < repeat; ++k) {
      entries.insert(entries.end(), once.begin(), once.end());
    }
    // the flattened list and its split into three chunks (sRender +0x1100900 + i * 0x20)
    const uint64_t list = sr + 0x8678c0 + uint64_t(buf) * 0x400000;
    for (size_t i = 0; i < entries.size(); ++i) {
      W64(list + 16 * i, i);
      W64(list + 16 * i + 8, entries[i]);
    }
    const uint32_t third = repeat ? uint32_t(repeat / 3 * 12) : 4;
    const uint32_t split[4] = {0, third, 2 * third, uint32_t(entries.size())};
    for (int ctx = 0; ctx < 3; ++ctx) {
      const uint64_t desc = sr + 0x1100900 + 0x20 * ctx;
      W64(desc + 8, 0xC0FFEE00 + ctx);
      W64(desc + 0x10, list + 16 * split[ctx]);
      W32(desc + 0x18, split[ctx + 1] - split[ctx]);
    }
    for (const int ctx : {1, 0, 2}) { // the render threads finish in any order
      B4SRecompCtx c {};
      c.gpr[B4S_RDI] = sr;
      c.gpr[B4S_RSI] = uint64_t(ctx);
      g_wrapper(&c);
    }
    if (repeat) {
      continue;
    }
    printf("expect frame %d: draws=%d entries=14 t0=1 t1=6 t2=1 t3=1 t4=1 t5=2 t6=1 tx=1 ref_merged=1 nested=1 clear=1 "
           "clear_at_pass_start=1 gs_draws=2 instances=6\n",
           frame + 1, draws);
  }
  b4s_ndraw_test_flush();
  if (!repeat) { // tools/ndraw/ndraw_passes.py's lines without "pass <n>: key=<k> "
    printf("expect pass: flags=0 frame=0 bind=0x1010103,0x2020105,0x0/8 layout=2 shaders=0:0x1111000000000001:92:token,"
           "1:0x2222000000000002:124:token iro=0,1 fetch=28:1:0x1234\n");
    printf("expect pass: flags=1 frame=0 bind=0x0,0x10001,0x0/1 layout=2 shaders=3:0x4444000000000004:60:token,"
           "1:0x3333000000000003:68:search,2:0x5555000000000005:76:token iro=0,1,2 fetch=28:1:0x0\n");
  }
  printf("%s: %d executor calls (expected %d), %d draws in %d frames\n", g_original_calls == 3 * kFrames ? "passed" : "FAILED",
         g_original_calls, 3 * kFrames, expect_draws, kFrames);
  return g_original_calls == 3 * kFrames ? 0 : 1;
}
