// tools/ndraw/test: B4S_NDRAW_NATIVE's marker (runtime/b4s/ndraw_stats.cpp WriteMarker) on a fake sRender and
// GfxContexts with command buffers in host memory: the NOP lands at each context's cursor with the chunk's
// descriptor, the cursor moves past it, the executor still runs after it, and a buffer without room gets none.
#include "recomp_bridge.h"

#include "b4s_recomp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cstdint>

namespace {
B4SRecompFn g_wrapper;
int g_original_calls;
std::uint64_t g_cursor_at_original[3];
std::uint64_t g_sr;
int failures, checks;
#define CHECK(cond)                                                        \
  do {                                                                     \
    ++checks;                                                              \
    if (!(cond)) {                                                         \
      ++failures;                                                          \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
    }                                                                      \
  } while (0)
std::uint64_t R64(std::uint64_t a) {
  std::uint64_t v;
  memcpy(&v, reinterpret_cast<const void*>(a), 8);
  return v;
}
void W64(std::uint64_t a, std::uint64_t v) {
  memcpy(reinterpret_cast<void*>(a), &v, 8);
}
void W32(std::uint64_t a, std::uint32_t v) {
  memcpy(reinterpret_cast<void*>(a), &v, 4);
}
void Original(B4SRecompCtx* c) {
  ++g_original_calls;
  const std::uint32_t ctx = std::uint32_t(c->gpr[B4S_RSI]);
  const std::uint64_t gfx = R64(g_sr + 0x1100900 + 0x20 * ctx + 8);
  g_cursor_at_original[ctx] = R64(gfx + 0x10);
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

int main() {
  setenv("B4S_NDRAW_NATIVE", "shadow", 1);
  unsetenv("B4S_NDRAW_STATS");
  unsetenv("B4S_NDRAW_DUMP");
  b4s_ndraw_init();
  CHECK(g_wrapper != nullptr);
  auto* sr_mem = static_cast<std::uint8_t*>(calloc(1, 0x1101000));
  g_sr = reinterpret_cast<std::uint64_t>(sr_mem);
  W32(g_sr + 0x6789c, 1234); // the frame number
  static std::uint8_t gfx_mem[3][0x100];
  static std::uint32_t dcb[3][64];
  static std::uint64_t entries[3][2 * 42];
  for (int ctx = 0; ctx < 3; ++ctx) {
    const std::uint64_t gfx = reinterpret_cast<std::uint64_t>(gfx_mem[ctx]);
    const std::uint64_t begin = reinterpret_cast<std::uint64_t>(dcb[ctx]);
    const std::uint64_t desc = g_sr + 0x1100900 + 0x20 * ctx;
    W64(desc + 8, gfx);
    W64(desc + 0x10, reinterpret_cast<std::uint64_t>(entries[ctx])); // the list entries: copied for the marker
    W32(desc + 0x18, 40 + ctx);
    for (int i = 0; i < 2 * (40 + ctx); ++i) {
      entries[ctx][i] = i & 1 ? 0 : 0x1000u * ctx + i; // sort keys; null commands (not copied)
    }
    W64(gfx + 0, begin);
    // context 2's buffer has only 10 dwords left: no room (the Gnm methods need more than the packet)
    W64(gfx + 8, begin + (ctx == 2 ? 4 * 12 : sizeof dcb[ctx]));
    W64(gfx + 0x10, begin + 8); // two dwords already written
  }
  for (int ctx = 0; ctx < 3; ++ctx) {
    B4SRecompCtx c {};
    c.gpr[B4S_RDI] = g_sr;
    c.gpr[B4S_RSI] = std::uint64_t(ctx);
    g_wrapper(&c);
  }
  CHECK(g_original_calls == 3);
  for (int ctx = 0; ctx < 2; ++ctx) {
    const std::uint32_t* p = dcb[ctx] + 2;
    CHECK(p[0] == (0xC0001000u | (10u << 16))); // type-3 NOP, 11 payload dwords
    CHECK(p[1] == 0x4E445257u);
    CHECK(p[2] == 2);
    CHECK((p[3] | std::uint64_t(p[4]) << 32) == g_sr);
    const std::uint64_t copy = p[5] | std::uint64_t(p[6]) << 32; // a host copy of the entries, not the list
    CHECK(copy != reinterpret_cast<std::uint64_t>(entries[ctx]));
    CHECK(copy && !memcmp(reinterpret_cast<const void*>(copy), entries[ctx], 16 * (40 + ctx)));
    CHECK(p[7] == 40u + ctx);
    CHECK(p[8] == std::uint32_t(ctx));
    CHECK(p[9] == 1234);
    CHECK((p[10] | std::uint64_t(p[11]) << 32) == reinterpret_cast<std::uint64_t>(gfx_mem[ctx]));
    // the executor starts writing right after the marker
    CHECK(g_cursor_at_original[ctx] == reinterpret_cast<std::uint64_t>(dcb[ctx]) + 8 + 48);
  }
  CHECK(dcb[2][2] == 0); // no room: nothing written
  CHECK(g_cursor_at_original[2] == reinterpret_cast<std::uint64_t>(dcb[2]) + 8);
  printf("%s: %d checks, %d failed (B4S_NDRAW_NATIVE marker)\n", failures ? "FAILED" : "passed", checks, failures);
  return failures ? 1 : 0;
}
