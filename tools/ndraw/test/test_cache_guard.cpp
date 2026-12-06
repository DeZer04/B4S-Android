// tools/ndraw/test: runtime/gpu/shim/bbport_cache_guard.h, the shader cache's start-up guard, in a scratch
// directory: a clean start (no marker) keeps the cache; a start after one that died in the warm-up sets the archive
// folder and pipeline.bin aside as *.bad (one kept: an older .bad is replaced) and starts empty; End removes the
// marker; a marker naming a folder outside the cache directory sets aside the current archive only.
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

  std::printf("%s: cache guard, %d checks, %d failures\n", failures ? "FAILED" : "passed", checks, failures);
  fs::remove_all(root.parent_path(), ec);
  return failures ? 1 : 0;
}
