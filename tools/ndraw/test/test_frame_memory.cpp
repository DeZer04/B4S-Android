// tools/ndraw/test: runtime/gpu/shim/bbport_frame_memory.cpp (BB_EARLY_LABEL) on a fake image and sRender in
// host memory: the regions it reads, the classification of copy sources, the frame label and the report.
#include "bbport_frame_memory.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cstdint>

namespace {
std::uint8_t* g_image;
constexpr std::uint64_t kImageSize = 0x1600000;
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
} // namespace

extern "C" std::uintptr_t runtime_probe_image(std::uint64_t* size) {
  *size = kImageSize;
  return reinterpret_cast<std::uintptr_t>(g_image);
}

int main() {
  setenv("BB_EARLY_LABEL", "1", 1);
  g_image = static_cast<std::uint8_t*>(calloc(1, kImageSize));
  using namespace BbFrameMemory;
  CHECK(GetMode() == Mode::Early);
  // Before the game made sRender: nothing rotates, every end-of-pipe write counts as the frame label.
  Refresh();
  CHECK(Classify(0x1000, 16) == Fixed);
  CHECK(IsFrameLabel(0x1234));

  auto* srender_mem = static_cast<std::uint8_t*>(calloc(1, 0x1101000));
  const std::uint64_t sr = reinterpret_cast<std::uint64_t>(srender_mem);
  W64(reinterpret_cast<std::uint64_t>(g_image) + 0x1521d10, sr);
  auto* arena = static_cast<std::uint8_t*>(calloc(1, 0x1000000));
  const std::uint64_t a = reinterpret_cast<std::uint64_t>(arena);
  for (int k = 0; k < 3; ++k) {
    W64(sr + 0x678a0 + 8 * k, a + 0x100000 * k); // cDraw blocks of 0xe0000 (the size read while render runs)
  }
  W32(sr + 0x678bc, 0xe0000);
  for (int k = 0; k < 6; ++k) { // 3 dynamic VBs, 3 dynamic IBs: objects with GPU address +0x20 and size +0x18
    const std::uint64_t object = a + 0x800000 + 0x100 * k;
    W64(object + 0x20, a + 0x400000 + 0x80000 * k);
    W32(object + 0x18, 0x40000);
    W64(sr + (k < 3 ? 0x10678e0 + 8 * k : 0x10678f8 + 8 * (k - 3)), object);
  }
  W64(sr + 0x11008c8, a + 0x900000); // the frame label
  Refresh();
  CHECK(Classify(a + 0x10, 0x100) == CDrawFrame);
  CHECK(Classify(a + 0x200000 + 0xdff00, 0x100) == CDrawFrame);  // the end of block 2
  CHECK(Classify(a + 0x200000 + 0xdff00, 0x101) == Fixed);       // past it
  CHECK(Classify(a + 0xe0000, 0x10) == Fixed);                   // between blocks
  W32(sr + 0x678bc, 0x100000); // render done: the full size; the largest seen counts
  Refresh();
  CHECK(Classify(a + 0xe0000, 0x10) == CDrawFrame);
  W32(sr + 0x678bc, 0xe0000); // lowered again: still the largest
  Refresh();
  CHECK(Classify(a + 0xe0000, 0x10) == CDrawFrame);
  CHECK(Classify(a + 0x400000, 0x40000) == DynamicVertices);
  CHECK(Classify(a + 0x400000 + 0x80000 * 2 + 0x3fff0, 0x10) == DynamicVertices);
  CHECK(Classify(a + 0x400000 + 0x80000 * 2 + 0x3fff0, 0x20) == Fixed); // straddles the end
  CHECK(Classify(a + 0x400000 + 0x80000 * 3, 0x100) == DynamicIndices);
  CHECK(Classify(a + 0x400000 + 0x80000 * 5 + 0x100, 0x100) == DynamicIndices);
  CHECK(Classify(a + 0x400000 + 0x80000 * 6, 0x100) == Fixed);
  CHECK(Classify(0x1000, 16) == Fixed);
  CHECK(IsFrameLabel(a + 0x900000));
  CHECK(!IsFrameLabel(a + 0x900008));

  // Counting and the report (two frames).
  for (int frame = 0; frame < 2; ++frame) {
    NoteSource(CDrawFrame, a, 1024);
    NoteSource(DynamicVertices, a + 0x400000, 2048);
    NoteSource(Fixed, 0x7000000000, 4096);
    NoteSource(Fixed, 0x7000100000, 512);
    NoteLabel(Label::Early, 100, true);
    NoteLabel(Label::Early, 5, false);
    NoteLabel(Label::Clean, 0, false);
    const std::uint64_t start = Ticks();
    NoteSnapshot(256, Ticks() - start + 1);
  }
  CHECK(Ticks() >= Ticks() - 1000000); // a clock that runs
  Report(2, 5.0);
  Report(2, 5.0); // counts were reset: zeros
  printf("%s: %d checks, %d failed\n", failures ? "FAILED" : "passed", checks, failures);
  return failures ? 1 : 0;
}
