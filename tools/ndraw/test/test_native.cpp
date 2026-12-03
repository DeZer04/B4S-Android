// tools/ndraw/test: B4S_NDRAW_NATIVE=1 on the guest side (runtime/b4s/ndraw_stats.cpp NativeSplit), with a fake
// sRender, GfxContext and executor. A chunk of [indexed, post, post, indexed, post with an ES, post] must become
// four runs: the executor on [0, 1) and [3, 5) (the descriptor narrowed, rsp at the entry value with the return
// address still there), version-3 markers for [1, 3) and [5, 6) with copies of their entries, each run's marker
// ahead of its PM4, the CUE's VS and PS marked dirty, and at the end the descriptor as before and rsp popped.
// A chunk without eligible entries and one whose CUE mirrors draws for dispatch go to the executor whole.
// Run with the argument m2 (B4S_NDRAW_NATIVE=m2) the same holds, and a pass the renderer refused
// (b4s_ndraw_pass_refused) goes to the executor; with =1 the refusal is not asked.
#include "recomp_bridge.h"

#include "b4s_recomp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cstdint>
#include <vector>

namespace {
int failures, checks;
#define CHECK(cond)                                                        \
  do {                                                                     \
    ++checks;                                                              \
    if (!(cond)) {                                                         \
      ++failures;                                                          \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
    }                                                                      \
  } while (0)

void W64(std::uint64_t a, std::uint64_t v) {
  memcpy(reinterpret_cast<void*>(a), &v, 8);
}
void W32(std::uint64_t a, std::uint32_t v) {
  memcpy(reinterpret_cast<void*>(a), &v, 4);
}
std::uint64_t R64(std::uint64_t a) {
  std::uint64_t v;
  memcpy(&v, reinterpret_cast<const void*>(a), 8);
  return v;
}
std::uint32_t R32(std::uint64_t a) {
  std::uint32_t v;
  memcpy(&v, reinterpret_cast<const void*>(a), 4);
  return v;
}

B4SRecompFn g_wrapper;
std::uint64_t g_sr, g_gfx;
constexpr std::uint64_t kReturn = 0x1234567890ull;
std::uint64_t g_rsp0;
struct Call {
  std::uint64_t entries;
  std::uint32_t count;
  bool rsp_ok;
};
std::vector<Call> g_calls;

// The executor: checks its entry state, writes one dword of "PM4" (0xE0E0 + call index), returns (pops rsp).
void Original(B4SRecompCtx* c) {
  const std::uint64_t desc = g_sr + 0x1100900;
  const std::uint64_t rsp = c->gpr[B4S_RSP];
  g_calls.push_back({R64(desc + 0x10), R32(desc + 0x18),
                     rsp == g_rsp0 && R64(rsp) == kReturn && c->gpr[B4S_RDI] == g_sr && c->gpr[B4S_RSI] == 0});
  const std::uint64_t cursor = R64(g_gfx + 0x10);
  W32(cursor, 0xE0E0u + std::uint32_t(g_calls.size() - 1));
  W64(g_gfx + 0x10, cursor + 4);
  c->gpr[B4S_RSP] = rsp + 8;
  c->gpr[B4S_RDI] = 0xdead; // caller-saved: clobbered
  c->gpr[B4S_RSI] = 0xdead;
}
} // namespace

extern "C" int b4s_recomp_bridge_wrap(std::uint64_t image_offset, void (*wrapper)(B4SRecompCtx*),
                                      void (**original)(B4SRecompCtx*)) {
  if (image_offset != 0xdbf170) {
    return -1;
  }
  g_wrapper = wrapper;
  *original = Original;
  return 2;
}
extern "C" int b4s_ndraw_native_ready(void) {
  return 1;
}
std::uint64_t g_refused_pass; // the pass the "renderer" refused (0: none)
extern "C" int b4s_ndraw_pass_refused(std::uint64_t pass) {
  return pass && pass == g_refused_pass;
}

int main(int argc, char** argv) {
  const bool m2 = argc > 1 && !strcmp(argv[1], "m2");
  setenv("B4S_NDRAW_NATIVE", m2 ? "m2" : "1", 1);
  unsetenv("B4S_NDRAW_STATS");
  unsetenv("B4S_NDRAW_DUMP");
  unsetenv("B4S_NDRAW_PASSES");
  b4s_ndraw_init();
  CHECK(g_wrapper != nullptr);
  auto* sr_mem = static_cast<std::uint8_t*>(calloc(1, 0x1101000));
  g_sr = reinterpret_cast<std::uint64_t>(sr_mem);
  W32(g_sr + 0x6789c, 77);
  auto* gfx_mem = static_cast<std::uint8_t*>(calloc(1, 0x10000)); // the GfxContext, its CUE at +0x2c8
  g_gfx = reinterpret_cast<std::uint64_t>(gfx_mem);
  static std::uint32_t dcb[256];
  const std::uint64_t desc = g_sr + 0x1100900;
  W64(desc + 8, g_gfx);
  auto* heap = static_cast<std::uint8_t*>(calloc(1, 0x10000));
  std::uint64_t at = reinterpret_cast<std::uint64_t>(heap);
  const auto alloc = [&](std::uint64_t n) {
    const std::uint64_t a = at;
    at += (n + 15) & ~15ull;
    return a;
  };
  // objects: an RT set, a state set, passes (VS + PS; the second one's VS object has an ES), geometry with an IB
  const std::uint64_t rtset = alloc(0xd8), stateset = alloc(0x20);
  const std::uint64_t vso = alloc(0x110), vso_es = alloc(0x110), pso = alloc(0x100);
  W64(vso_es + 0x20, alloc(0x100));
  const std::uint64_t pass = alloc(0x60), pass_es = alloc(0x60), pass2 = alloc(0x60);
  W64(pass + 0x28, vso), W64(pass + 0x30, pso);
  W64(pass_es + 0x28, vso_es), W64(pass_es + 0x30, pso);
  W64(pass2 + 0x28, vso), W64(pass2 + 0x30, pso);
  const std::uint64_t binding = alloc(0x20), binding_es = alloc(0x20), binding2 = alloc(0x20);
  W64(binding + 8, pass), W64(binding_es + 8, pass_es), W64(binding2 + 8, pass2);
  const std::uint64_t geometry_ib = alloc(0x40);
  W64(geometry_ib + 0x38, alloc(0x38));
  const auto command = [&](std::uint32_t type, std::uint64_t b, std::uint64_t g, std::uint32_t count) {
    const std::uint64_t c = alloc(0x40);
    W32(c, type << 16);
    W64(c + 8, rtset), W64(c + 0x10, stateset), W64(c + 0x18, b), W64(c + 0x20, g);
    W32(c + 0x28, count);
    return c;
  };
  const std::uint64_t cmds[6] = {command(1, binding, geometry_ib, 300), command(0, binding, 0, 3),
                                 command(0, binding, 0, 6),             command(1, binding, geometry_ib, 30),
                                 command(0, binding_es, 0, 3),          command(0, binding, 0, 4)};
  const std::uint64_t list = alloc(16 * 8);
  for (int i = 0; i < 6; ++i) {
    W64(list + 16 * i, i), W64(list + 16 * i + 8, cmds[i]);
  }
  static std::uint64_t stack[64];
  const auto run = [&](std::uint64_t entries, std::uint32_t count) {
    W64(desc + 0x10, entries), W32(desc + 0x18, count);
    memset(dcb, 0, sizeof dcb);
    W64(g_gfx, reinterpret_cast<std::uint64_t>(dcb));
    W64(g_gfx + 8, reinterpret_cast<std::uint64_t>(dcb + 256));
    W64(g_gfx + 0x10, reinterpret_cast<std::uint64_t>(dcb));
    g_rsp0 = reinterpret_cast<std::uint64_t>(&stack[32]);
    stack[32] = kReturn;
    g_calls.clear();
    B4SRecompCtx c {};
    c.gpr[B4S_RDI] = g_sr;
    c.gpr[B4S_RSI] = 0;
    c.gpr[B4S_RSP] = g_rsp0;
    g_wrapper(&c);
    return c.gpr[B4S_RSP];
  };

  // The mixed chunk: four runs.
  CHECK(run(list, 6) == g_rsp0 + 8);
  CHECK(g_calls.size() == 2);
  if (g_calls.size() == 2) {
    CHECK(g_calls[0].entries == list && g_calls[0].count == 1 && g_calls[0].rsp_ok);
    CHECK(g_calls[1].entries == list + 16 * 3 && g_calls[1].count == 2 && g_calls[1].rsp_ok);
  }
  CHECK(R64(desc + 0x10) == list && R32(desc + 0x18) == 6); // the descriptor as before
  CHECK(gfx_mem[0x2c8 + 0xc199] == 1 && gfx_mem[0x2c8 + 0xc19a] == 1); // the CUE's PS and VS dirty
  // the command buffer: marker v2 [0,1), PM4 0, marker v3 [1,3), marker v2 [3,5), PM4 1, marker v3 [5,6)
  struct Expect {
    std::uint32_t version, first, count;
  };
  const Expect expect[4] = {{2, 0, 1}, {3, 1, 2}, {2, 3, 2}, {3, 5, 1}};
  std::uint32_t* p = dcb;
  std::uint32_t pm4 = 0;
  for (const Expect& e : expect) {
    CHECK(p[0] == (0xC0001000u | (10u << 16)) && p[1] == 0x4E445257u && p[2] == e.version);
    const std::uint64_t copy = p[5] | std::uint64_t(p[6]) << 32;
    CHECK(p[7] == e.count && p[8] == 0 && p[9] == 77);
    CHECK((p[10] | std::uint64_t(p[11]) << 32) == g_gfx);
    CHECK(copy && copy != list + 16 * e.first);
    for (std::uint32_t i = 0; copy && i < e.count; ++i) { // the keys, and copies of the commands
      const std::uint64_t entry = list + 16 * (e.first + i), copied = copy + 16 * i;
      const std::uint64_t command = R64(entry + 8), copied_command = R64(copied + 8);
      CHECK(R64(copied) == R64(entry) && copied_command != command &&
            !memcmp(reinterpret_cast<const void*>(copied_command), reinterpret_cast<const void*>(command), 0x40));
    }
    p += 12;
    if (e.version == 2) {
      CHECK(*p == 0xE0E0u + pm4); // the run's PM4 right after its marker
      ++p, ++pm4;
    }
  }
  CHECK(*p == 0); // nothing else

  // No eligible entry: the executor once, on the whole chunk, after a version-2 marker.
  gfx_mem[0x2c8 + 0xc199] = gfx_mem[0x2c8 + 0xc19a] = 0;
  const std::uint64_t list2 = alloc(16 * 2);
  W64(list2 + 8, cmds[0]), W64(list2 + 24, cmds[4]);
  CHECK(run(list2, 2) == g_rsp0 + 8);
  CHECK(g_calls.size() == 1 && g_calls[0].entries == list2 && g_calls[0].count == 2 && g_calls[0].rsp_ok);
  CHECK(dcb[2] == 2 && dcb[7] == 2 && dcb[12] == 0xE0E0u);
  CHECK(gfx_mem[0x2c8 + 0xc199] == 0);

  // [post, post with another pass], the first pass refused by the renderer: with =m2 the executor takes the first
  // entry (version-2 marker, its PM4), the second is a native run; with =1 the refusal is not asked (one run).
  g_refused_pass = pass;
  const std::uint64_t list3 = alloc(16 * 2);
  W64(list3 + 8, cmds[1]), W64(list3 + 24, command(0, binding2, 0, 3));
  CHECK(run(list3, 2) == g_rsp0 + 8);
  if (m2) {
    CHECK(g_calls.size() == 1 && g_calls[0].entries == list3 && g_calls[0].count == 1 && g_calls[0].rsp_ok);
    CHECK(dcb[2] == 2 && dcb[7] == 1 && dcb[12] == 0xE0E0u && dcb[15] == 3 && dcb[20] == 1);
  } else {
    CHECK(g_calls.empty() && dcb[2] == 3 && dcb[7] == 2 && dcb[12] == 0);
  }
  g_refused_pass = 0;

  // The CUE mirrors draws for dispatch: not modelled, the executor whole.
  gfx_mem[0x2c8 + 0xc58c] = 1;
  CHECK(run(list, 6) == g_rsp0 + 8);
  CHECK(g_calls.size() == 1 && g_calls[0].entries == list && g_calls[0].count == 6);
  printf("%s: %d checks, %d failed (B4S_NDRAW_NATIVE=%s run splitting)\n", failures ? "FAILED" : "passed", checks,
         failures, m2 ? "m2" : "1");
  return failures ? 1 : 0;
}
