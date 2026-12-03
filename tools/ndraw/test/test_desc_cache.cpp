// tools/ndraw/test: runtime/gpu/shim/bbport_desc_cache.cpp (B4S M2) with a fake Backend: hits and misses by key
// (binding, serial, image layout), one-shots for serial 0, Touch, retirement by the record tick (never before the
// tick completed; cached sets after keep_ticks), reuse of retired sets, pool blocks per layout, and the counts of the
// stats line (B4S_NDRAW_NATIVE=m2: sets allocated, reused, retired).
#include "bbport_desc_cache.h"

#include <cstdio>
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

struct Fake : BbDescCache::Backend {
  std::uint64_t next = 0x1000;
  std::vector<std::uint32_t> pool_left; // sets left per pool (index = handle - 1)
  int pools = 0, allocated = 0, writes = 0, destroyed = 0;
  VkDescriptorPool CreatePool(std::uint32_t sets, std::uint32_t, std::uint32_t) override {
    pool_left.push_back(sets);
    ++pools;
    return reinterpret_cast<VkDescriptorPool>(std::uintptr_t(pool_left.size()));
  }
  VkDescriptorSet Allocate(VkDescriptorPool pool, VkDescriptorSetLayout) override {
    std::uint32_t& left = pool_left[reinterpret_cast<std::uintptr_t>(pool) - 1];
    if (!left) {
      return VK_NULL_HANDLE;
    }
    --left;
    ++allocated;
    return reinterpret_cast<VkDescriptorSet>(std::uintptr_t(next++));
  }
  void Write(VkDescriptorSet, std::span<const BbDescCache::ImageSlot>, std::span<const BbDescCache::SamplerSlot>) override {
    ++writes;
  }
  void DestroyPool(VkDescriptorPool) override {
    ++destroyed;
  }
};
} // namespace

int main() {
  using namespace BbDescCache;
  Fake fake;
  {
    Cache cache(fake);
    const auto layout = reinterpret_cast<VkDescriptorSetLayout>(std::uintptr_t(0x77));
    const auto other_layout = reinterpret_cast<VkDescriptorSetLayout>(std::uintptr_t(0x78));
    CHECK(!cache.Get(layout, {}, {}, 1).set); // not registered
    cache.RegisterLayout(layout, 2, 1, 2);    // blocks of 2 sets
    const std::uint64_t view_a = NextSerial(), view_b = NextSerial(), smp = NextSerial();
    const ImageSlot images[2] = {{0, VkImageView(0), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, view_a},
                                 {1, VkImageView(0), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, view_b}};
    const SamplerSlot samplers[1] = {{32, VkSampler(0), smp}};
    const Handle h1 = cache.Get(layout, images, samplers, 10);
    CHECK(h1.set && fake.writes == 1);
    const Handle h2 = cache.Get(layout, images, samplers, 11); // the same key: a hit, no write
    CHECK(h2.set == h1.set && h2.entry == h1.entry && fake.writes == 1);
    ImageSlot other_layout_images[2] = {images[0], images[1]};
    other_layout_images[1].layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL; // the image layout is in the key
    const Handle h3 = cache.Get(layout, other_layout_images, samplers, 12);
    CHECK(h3.set && h3.set != h1.set && fake.writes == 2);
    ImageSlot one_shot[2] = {images[0], images[1]};
    one_shot[0].serial = 0; // an untracked view: a one-shot, never a hit
    const Handle h4 = cache.Get(layout, one_shot, samplers, 12);
    const Handle h5 = cache.Get(layout, one_shot, samplers, 12);
    CHECK(h4.set && h5.set && h4.set != h5.set && fake.writes == 4);
    CHECK(fake.pools == 2); // 4 sets in blocks of 2
    CHECK(!cache.Get(other_layout, images, samplers, 12).set); // another, unregistered layout
    cache.Touch(h1, 20); // h1 bound again at tick 20
    Cache::Stats st = cache.TakeStats();
    CHECK(st.hits == 1 && st.misses == 2 && st.one_shots == 2 && st.touches == 1 && st.alive == 4 && st.written == 4);
    CHECK(st.allocated == 4 && st.reused == 0 && st.retired == 0);
    // Nothing completed yet: nothing retired, even with keep_ticks 0.
    cache.Retire(11, 0);
    st = cache.TakeStats();
    CHECK(st.alive == 4 && st.retired == 0);
    // Tick 12 completed: the one-shots go at once; h3 (cached, last use 12) stays for keep_ticks.
    cache.Retire(12, 64);
    st = cache.TakeStats();
    CHECK(st.alive == 2 && st.retired == 2);
    // h1 was touched at 20: kept until 20 completed and keep_ticks passed; h3 goes at 12 + 64.
    cache.Retire(76, 64);
    st = cache.TakeStats();
    CHECK(st.alive == 1 && st.retired == 1);
    CHECK(cache.Get(layout, images, samplers, 80).set == h1.set); // still cached
    cache.Retire(200, 64);
    st = cache.TakeStats();
    CHECK(st.alive == 0 && st.retired == 1 && st.hits == 1);
    // Retired sets are reused before any new allocation; the old key misses.
    const int allocated = fake.allocated;
    const Handle again = cache.Get(layout, images, samplers, 300);
    CHECK(again.set && fake.allocated == allocated);
    st = cache.TakeStats();
    CHECK(st.misses == 1 && st.hits == 0 && st.reused == 1 && st.allocated == 0);
  }
  CHECK(fake.destroyed == fake.pools); // the pools go with the cache
  std::printf("%s: %d checks, %d failed (bbport_desc_cache)\n", failures ? "FAILED" : "passed", checks, failures);
  return failures ? 1 : 0;
}
