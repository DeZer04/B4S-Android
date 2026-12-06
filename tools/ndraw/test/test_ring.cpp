// tools/ndraw/test: NativeRing (runtime/gpu/shim/bbport_ndraw_walk.h) as B4S_NDRAW_NATIVE=mesh sizes its rings
// (design doc §19.2): a ring that would wrap less than grow_frames frames after its previous wrap doubles instead,
// so once grown no memory comes back within grow_frames frames (and none within kEarlyWrapFrames: early_wraps 0);
// allocations never overlap memory handed out in the last grow_frames frames; with the reserve used up it wraps and
// counts the early wraps; a ring without a reserve (B4S_NDRAW_NATIVE=1) wraps as before.
#include "bbport_ndraw_walk.h"

#include <cstdio>
#include <deque>
#include <random>
#include <vector>

namespace {
int failures, checks;
#define CHECK(cond)                                                        \
  do {                                                                     \
    ++checks;                                                              \
    if (!(cond)) {                                                         \
      ++failures;                                                          \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
    }                                                                      \
  } while (0)

struct Span {
  std::size_t begin, end;
  std::uint32_t frame;
};

// Frames of random runs (per frame `per_frame` dwords on average, runs of up to 1/16 of the start size). Checks
// that nothing handed out within `protect` frames is handed out again. Returns the ring.
BbNdraw::NativeRing Run(std::vector<std::uint32_t>& memory, std::size_t start, std::size_t reserve,
                        std::uint32_t grow_frames, std::size_t per_frame, std::uint32_t frames,
                        std::uint32_t protect, int& overlaps) {
  BbNdraw::NativeRing ring;
  ring.base = memory.data();
  ring.dwords = start;
  ring.reserve = reserve;
  ring.grow_frames = grow_frames;
  std::mt19937 rng(7);
  std::deque<Span> live;
  overlaps = 0;
  for (std::uint32_t frame = 100; frame < 100 + frames; ++frame) {
    ring.frame = frame;
    while (!live.empty() && frame - live.front().frame >= protect) {
      live.pop_front();
    }
    for (std::size_t used = 0; used < per_frame;) {
      const std::size_t n = 4 + rng() % (start / 16);
      std::uint32_t* p = ring.Alloc(n);
      if (!p) {
        break;
      }
      const std::size_t b = std::size_t(p - memory.data()), e = b + ((n + 3) & ~std::size_t(3));
      for (const Span& s : live) {
        overlaps += b < s.end && s.begin < e;
      }
      live.push_back({b, e, frame});
      used += n;
    }
  }
  return ring;
}
} // namespace

int main() {
  std::vector<std::uint32_t> memory(1u << 20);
  int overlaps = 0;
  // 1. A context using 3 times the start size per frame: grows to >= 8 frames' worth, then wraps every >= 8 frames.
  {
    const auto ring = Run(memory, 1u << 12, 1u << 20, 8, 3u << 12, 400, 8, overlaps);
    CHECK(ring.grows >= 4);
    CHECK(ring.dwords >= 8 * (3u << 12));
    CHECK(ring.wraps > 0);
    CHECK(ring.early_wraps == 0);
    CHECK(ring.last_gap >= 8);
    CHECK(overlaps == 0);
    std::printf("grown ring: %zu dwords after %u grows, %u wraps (last gap %u frames), %u early, %d overlaps\n",
                ring.dwords, ring.grows, ring.wraps, ring.last_gap, ring.early_wraps, overlaps);
  }
  // 2. The reserve is too small for 8 frames: it grows to the reserve, then wraps early (counted).
  {
    const auto ring = Run(memory, 1u << 12, 1u << 14, 8, 3u << 12, 200, 1, overlaps);
    CHECK(ring.dwords == (1u << 14));
    CHECK(ring.early_wraps > 0);
    CHECK(overlaps == 0); // within a frame still none (a frame fits in the ring)
  }
  // 3. No reserve (B4S_NDRAW_NATIVE=1's ring): wraps as before, no growth.
  {
    const auto ring = Run(memory, 1u << 12, 0, 0, 3u << 12, 50, 1, overlaps);
    CHECK(ring.grows == 0 && ring.dwords == (1u << 12));
    CHECK(ring.wraps > 0);
  }
  // 4. A run larger than an eighth of the ring: refused.
  {
    BbNdraw::NativeRing ring;
    ring.base = memory.data();
    ring.dwords = 1u << 12;
    CHECK(ring.Alloc((1u << 12) / 8 + 8) == nullptr);
    CHECK(ring.Alloc(16) == memory.data());
  }
  std::printf("%s: %d checks, %d failed (NativeRing growth)\n", failures ? "FAILED" : "passed", checks, failures);
  return failures ? 1 : 0;
}
