// tools/ndraw/test: runtime/gpu/shim/bbport_cache_guard.h, the shader cache's start-up guard, in a scratch
// directory: a clean start (no marker) keeps the cache; a start after one that died in the warm-up sets the archive
// folder and pipeline.bin aside as *.bad (one kept: an older .bad is replaced) and starts empty; End removes the
// marker; a marker naming a folder outside the cache directory sets aside the current archive only. Round 2
// (2026-12-10): a clean exit during the loading (CleanExit) keeps the cache while the loading made progress, and
// leaves it to be set aside when it had stopped moving (a hang); a real death still sets it aside.
#include "bbport_cache_guard.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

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

namespace fs = std::filesystem;

void Touch(const fs::path& path, const char* text) {
  std::ofstream file{path, std::ios::trunc};
  file << text;
}
std::string Read(const fs::path& path) {
  std::ifstream file{path};
  std::string s;
  std::getline(file, s);
  return s;
}
} // namespace

int main(int argc, char** argv) {
  // A scratch directory of its own under argv[1] (removed at the end).
  const fs::path root = fs::path{argc > 1 ? argv[1] : "/tmp"} / "cache-guard" / "cache";
  std::error_code ec;
  fs::remove_all(root.parent_path(), ec);
  fs::create_directories(root);
  const fs::path archive = root / "CUSA01159", bin = root / "pipeline.bin";
  fs::create_directories(archive);
  Touch(archive / "a.key", "key");
  Touch(bin, "driver");

  // 1. A clean start: nothing set aside, the marker written, the cache untouched; End removes the marker.
  std::string aside;
  CHECK(!BbCacheGuard::Begin(root, archive, bin, &aside));
  CHECK(aside.empty());
  CHECK(fs::exists(root / BbCacheGuard::kMarkerName));
  CHECK(Read(root / BbCacheGuard::kMarkerName) == archive.string());
  CHECK(fs::exists(archive / "a.key") && fs::exists(bin));
  BbCacheGuard::End(root);
  CHECK(!fs::exists(root / BbCacheGuard::kMarkerName));

  // 2. The next start dies in the warm-up (Begin without End); the start after it sets both aside.
  CHECK(!BbCacheGuard::Begin(root, archive, bin, &aside));
  CHECK(BbCacheGuard::Begin(root, archive, bin, &aside));
  CHECK(aside == "CUSA01159, pipeline.bin -> *.bad");
  CHECK(!fs::exists(archive) && !fs::exists(bin));
  CHECK(fs::exists(root / "CUSA01159.bad" / "a.key"));
  CHECK(Read(root / "pipeline.bin.bad") == "driver");
  CHECK(fs::exists(root / BbCacheGuard::kMarkerName)); // this start's marker
  BbCacheGuard::End(root);

  // 3. Rebuilt, then another death: the older .bad is replaced (one kept).
  fs::create_directories(archive);
  Touch(archive / "b.key", "key2");
  Touch(bin, "driver2");
  CHECK(!BbCacheGuard::Begin(root, archive, bin, &aside));
  CHECK(BbCacheGuard::Begin(root, archive, bin, &aside));
  CHECK(fs::exists(root / "CUSA01159.bad" / "b.key"));
  CHECK(!fs::exists(root / "CUSA01159.bad" / "a.key"));
  CHECK(Read(root / "pipeline.bin.bad") == "driver2");
  BbCacheGuard::End(root);

  // 4. The dying start used another shader set's folder (named in the marker): that folder goes, not this one's.
  const fs::path other = root / "CUSA01159_nansafe";
  fs::create_directories(other);
  fs::create_directories(archive);
  Touch(other / "c.key", "key3");
  Touch(archive / "d.key", "key4");
  CHECK(!BbCacheGuard::Begin(root, other, bin, &aside));
  CHECK(BbCacheGuard::Begin(root, archive, bin, &aside));
  CHECK(aside == "CUSA01159_nansafe -> *.bad"); // pipeline.bin was not there
  CHECK(fs::exists(root / "CUSA01159_nansafe.bad" / "c.key"));
  CHECK(fs::exists(archive / "d.key"));
  BbCacheGuard::End(root);

  // 5. A marker that names a path outside the cache directory: only the current archive is set aside.
  const fs::path outside = root.parent_path() / "elsewhere";
  fs::create_directories(outside);
  Touch(outside / "keep", "x");
  Touch(root / BbCacheGuard::kMarkerName, (outside.string() + "\n").c_str());
  CHECK(BbCacheGuard::Begin(root, archive, bin, &aside));
  CHECK(fs::exists(outside / "keep"));
  CHECK(!fs::exists(archive) && fs::exists(root / "CUSA01159.bad" / "d.key"));
  BbCacheGuard::End(root);

  // 6. An empty marker (cut short): the current archive.
  fs::create_directories(archive);
  Touch(archive / "e.key", "key5");
  Touch(root / BbCacheGuard::kMarkerName, "");
  CHECK(BbCacheGuard::Begin(root, archive, bin, &aside));
  CHECK(fs::exists(root / "CUSA01159.bad" / "e.key"));
  BbCacheGuard::End(root);

  // 7. (2026-12-10, round 2) The game ends cleanly (SDL's quit event) during the loading, which was making progress:
  //    the marker goes, the next start keeps the cache.
  using BbCacheGuard::Exit;
  fs::create_directories(archive);
  Touch(archive / "f.key", "key6");
  Touch(bin, "driver3");
  CHECK(BbCacheGuard::CleanExit() == Exit::NotLoading); // nothing loading (End ran above)
  CHECK(!BbCacheGuard::Begin(root, archive, bin, &aside));
  BbCacheGuard::Progress(1'000'000'000ull);              // a pipeline made at t = 1 s
  double idle = -1.0;
  CHECK(BbCacheGuard::CleanExit(&idle, BbCacheGuard::kStuckNs, 3'000'000'000ull) == Exit::Kept); // quit at 3 s
  CHECK(idle > 1.99 && idle < 2.01);
  CHECK(!fs::exists(root / BbCacheGuard::kMarkerName));
  CHECK(BbCacheGuard::CleanExit() == Exit::NotLoading); // once only
  aside.clear();
  CHECK(!BbCacheGuard::Begin(root, archive, bin, &aside)); // the next start: not a death
  CHECK(aside.empty() && fs::exists(archive / "f.key") && Read(bin) == "driver3");
  BbCacheGuard::End(root);

  // 8. The same exit while the loading had not moved for kStuckNs (a driver call that hangs on a cache entry): the
  //    marker stays and the next start sets the cache aside, as after a crash.
  CHECK(!BbCacheGuard::Begin(root, archive, bin, &aside));
  BbCacheGuard::Progress(1'000'000'000ull);
  CHECK(BbCacheGuard::CleanExit(&idle, BbCacheGuard::kStuckNs, 1'000'000'000ull + BbCacheGuard::kStuckNs) ==
        Exit::Stuck);
  CHECK(fs::exists(root / BbCacheGuard::kMarkerName));
  CHECK(BbCacheGuard::Begin(root, archive, bin, &aside)); // the next start: set aside
  CHECK(aside == "CUSA01159, pipeline.bin -> *.bad");
  CHECK(fs::exists(root / "CUSA01159.bad" / "f.key"));
  BbCacheGuard::End(root);

  // 9. A real death (no CleanExit) during the loading still sets the cache aside; a clean exit after End does nothing.
  fs::create_directories(archive);
  Touch(archive / "g.key", "key7");
  CHECK(!BbCacheGuard::Begin(root, archive, bin, &aside));
  CHECK(BbCacheGuard::Begin(root, archive, bin, &aside)); // the process died between Begin and End
  CHECK(fs::exists(root / "CUSA01159.bad" / "g.key"));
  BbCacheGuard::End(root);
  CHECK(BbCacheGuard::CleanExit() == Exit::NotLoading);
  CHECK(!fs::exists(root / BbCacheGuard::kMarkerName));

  std::printf("%s: cache guard, %d checks, %d failures\n", failures ? "FAILED" : "passed", checks, failures);
  fs::remove_all(root.parent_path(), ec);
  return failures ? 1 : 0;
}
