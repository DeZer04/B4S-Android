// tools/ndraw/test: runtime/gpu/shim/bbport_slot_cache.h, the records that bring slot-layout pipelines back from the
// shader cache (design doc §21.1): encode / decode round trip; every cut-short, damaged or foreign blob rejected;
// a pipeline-key blob of any version never taken for a record; the name independent of the session's stage indices
// and dependent on everything else; the content-named files.
#include "bbport_slot_cache.h"

#include <cstdio>
#include <random>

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
} // namespace

int main() {
  using namespace BbSlotCache;
  std::mt19937 rng(5);
  constexpr std::size_t kKey = 512, kStageHashes = 6 * 8;
  Record r;
  r.key.resize(kKey);
  for (auto& b : r.key) {
    b = std::uint8_t(rng());
  }
  r.sdata.resize(301);
  for (auto& b : r.sdata) {
    b = std::uint8_t(rng());
  }
  r.num_stages = 6;
  r.stages[0] = {0x1111222233334444ull, 0xaaaabbbbccccddddull};
  r.stages[4] = {0x5555666677778888ull, 0x9999000011112222ull};

  // 1. Round trip.
  const auto blob = Encode(r);
  CHECK(IsRecord(blob));
  Record back;
  CHECK(Decode(blob, back, kKey));
  CHECK(back.key == r.key && back.sdata == r.sdata && back.num_stages == 6);
  CHECK(back.stages[0].pgm_hash == r.stages[0].pgm_hash && back.stages[0].content == r.stages[0].content);
  CHECK(back.stages[4].content == r.stages[4].content && back.stages[1].pgm_hash == 0);

  // 2. Rejected: every cut-short length, every single flipped byte, another key size, trailing bytes.
  int accepted = 0;
  for (std::size_t n = 0; n < blob.size(); ++n) {
    accepted += Decode(std::span(blob.data(), n), back);
  }
  CHECK(accepted == 0);
  accepted = 0;
  for (std::size_t i = 0; i < blob.size(); ++i) {
    auto bad = blob;
    bad[i] ^= 0x40;
    accepted += Decode(bad, back);
  }
  CHECK(accepted == 0);
  CHECK(!Decode(blob, back, kKey + 8));
  auto longer = blob;
  longer.push_back(0);
  CHECK(!Decode(longer, back));

  // 3. A pipeline-key blob (version 7, the regular format) is never a record, whatever follows.
  std::vector<std::uint8_t> key_blob(600, 0);
  key_blob[0] = 7;
  CHECK(!IsRecord(key_blob) && !Decode(key_blob, back));

  // 4. The name: the same for other stage indices (the key's stage hashes), different for any other change.
  const std::uint64_t name = NameHash(r.key, kStageHashes, r);
  Record other = r;
  for (std::size_t i = 0; i < kStageHashes; ++i) {
    other.key[i] ^= 0x5a;
  }
  CHECK(NameHash(other.key, kStageHashes, other) == name);
  other = r;
  other.key[kStageHashes + 3] ^= 1;
  CHECK(NameHash(other.key, kStageHashes, other) != name);
  other = r;
  other.stages[4].content ^= 1;
  CHECK(NameHash(other.key, kStageHashes, other) != name);
  CHECK(RecordName(name).rfind("slotpipe_", 0) == 0 && RecordName(name).size() == 9 + 16);

  // 5. Content-named files: never the sequential names ("0x<hash>" metas, "0x<hash>_<index>_v<n>" binaries).
  const std::string meta = MetaName(0x1234, 0xabcd), bin = BinaryName(0x1234, 0xabcd, 9);
  CHECK(meta == "slot_0000000000001234_000000000000abcd");
  CHECK(bin == "slot_0000000000001234_000000000000abcd_v9");
  CHECK(meta.rfind("0x", 0) != 0 && bin.rfind("0x", 0) != 0);

  std::printf("%s: %d checks, %d failed (slot-layout pipeline records)\n", failures ? "FAILED" : "passed", checks,
              failures);
  return failures ? 1 : 0;
}
