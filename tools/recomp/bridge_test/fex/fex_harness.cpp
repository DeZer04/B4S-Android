// tools/recomp/bridge_test/fex: the bridge with the real FEX. runtime/b4s/cpu_fex.cpp + recomp_bridge.cpp +
// FEXCore (the app build's prebuilt libraries) + fex_module.c, linked as a static arm64 Android binary and run
// under qemu-aarch64 on the build machine (run_fex.sh). The guest image is fex_guest.S assembled for x86-64.
//
//   fex_harness <guest.bin> check            correctness: every bridge path once, through FEX
//   fex_harness <guest.bin> <scenario> <n>   one scenario n times (instruction counts per crossing)
// Scenarios: fexnative (FEX calls a native function), fexguest (FEX calls a guest function: the baseline),
// nativefex (native code calls guest code), hle (native code calls an HLE import), dispatch (native code
// calls native code through b4s_recomp_call), direct (the same as a direct C call: the baseline).
// B4S, 2026-12-06 (docs/research/crash-evm014.md): cave (FEX calls cave_fn n times, a recompiled function whose
// patched bytes jump into a code cave; the harness reports the patch writes as the loader does, so the bridge
// leaves it to FEX) and cave-old (no patch writes reported: the bridge runs the lift, and every call strands a
// native activation; with n > 2048 the bridge stops at its nesting limit, as on the tester's phone). Both load
// the module with sizes and hashes (b4s_recomp_src) computed from the image.
// B4S, 2026-12-08 (docs/research/crash-decodeproc-2026-12-08.md): inbody (FEX calls jt_fn n times, a recompiled
// function whose lift takes an in-body jump-table dispatch for a tail call; the bridge runs the rest of it as an
// escape) and inbody-old (B4S_RECOMP_INBODY=0, the handoff before the fix: every call strands a native
// activation, and with n > 2048 the bridge stops at its nesting limit, as decodeProc did on the testers' phones).
#include "b4s_cpu.h"
#include "b4s_recomp.h"
#include "recomp_bridge.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

extern "C" const B4SRecompEntry b4s_recomp_table[];
extern "C" const unsigned b4s_recomp_abi;

namespace {
constexpr uint64_t kBase = B4S_RECOMP_IMAGE_BASE;
constexpr uint64_t kImageSize = 0x10000;
int failures;

void Check(bool ok, const char* what, uint64_t got, uint64_t want) {
  printf("%s %-46s got 0x%llx, want 0x%llx\n", ok ? "ok  " : "FAIL", what, (unsigned long long)got, (unsigned long long)want);
  failures += !ok;
}
} // namespace

extern "C" uintptr_t runtime_probe_image(uint64_t* size) {
  *size = kImageSize;
  return kBase;
}
extern "C" void* runtime_low_map(size_t size, int prot) {
  static uint64_t next = kBase + 0x100000;
  void* p = mmap(reinterpret_cast<void*>(next), size, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  next += (size + 0xFFFF) & ~uint64_t(0xFFFF);
  return p == MAP_FAILED ? nullptr : p;
}
// liblog has no static library: the log goes to stderr.
extern "C" int __android_log_write(int, const char*, const char* text) {
  fprintf(stderr, "%s\n", text);
  return 0;
}
extern "C" int __android_log_print(int, const char*, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vfprintf(stderr, fmt, args);
  va_end(args);
  fputc('\n', stderr);
  return 0;
}
extern "C" int __android_log_vprint(int, const char*, const char* fmt, va_list args) {
  vfprintf(stderr, fmt, args);
  fputc('\n', stderr);
  return 0;
}
extern "C" void __android_log_assert(const char*, const char*, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vfprintf(stderr, fmt, args);
  va_end(args);
  abort();
}

extern "C" uint64_t HostInc(uint64_t x) {
  return x + 1;
}

// What the loader reports of its --patches writes (b4s/loader.c runtime_patch_writes): fex_guest.S's cave_fn
// hook (0x500b, 5 bytes) and its cave (0x5400, 9 bytes), in the "cave" scenario only.
bool g_report_writes;
extern "C" size_t runtime_patch_writes(const uint64_t (**writes)[2]) {
  static const uint64_t cave_writes[2][2] = {{0x500b, 5}, {0x5400, 9}};
  *writes = cave_writes;
  return g_report_writes ? 2 : 0;
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 3) {
    fprintf(stderr, "usage: fex_harness <guest.bin> check | <scenario> <n>\n");
    return 2;
  }
  auto* image = static_cast<uint8_t*>(mmap(reinterpret_cast<void*>(kBase), kImageSize, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0));
  const int fd = open(argv[1], O_RDONLY);
  if (image != reinterpret_cast<uint8_t*>(kBase) || fd < 0 || read(fd, image, kImageSize) <= 0) {
    fprintf(stderr, "cannot map the image or read %s\n", argv[1]);
    return 2;
  }
  close(fd);
  if (b4s_cpu_init()) {
    fprintf(stderr, "b4s_cpu_init failed\n");
    return 2;
  }
  const uint64_t stub = b4s_host_stub(reinterpret_cast<const void*>(HostInc), "HostInc");
  const char* mode = argv[2];
  // The cave scenarios load the module with sizes (each function up to the next one, at most 0x100 bytes) and
  // hashes of the image, as a lifted module carries them: the bridge needs the sizes to tell a jump out of a
  // function from one inside it.
  const bool cave = !strcmp(mode, "cave") || !strcmp(mode, "cave-old");
  const bool inbody = !strcmp(mode, "inbody") || !strcmp(mode, "inbody-old");
  g_report_writes = !strcmp(mode, "cave");
  if (!strcmp(mode, "inbody-old")) {
    setenv("B4S_RECOMP_INBODY", "0", 1);
  }
  B4SRecompSrcInfo src[16] = {};
  for (int k = 0; (cave || inbody) && b4s_recomp_table[k].fn && k < 16; ++k) {
    const uint64_t at = b4s_recomp_table[k].image_offset;
    const uint64_t next = b4s_recomp_table[k + 1].fn ? b4s_recomp_table[k + 1].image_offset : kImageSize;
    src[k].size = uint32_t(next - at < 0x100 ? next - at : 0x100);
    uint32_t h = 0x811C9DC5u;
    for (uint32_t i = 0; i < src[k].size; ++i) {
      h = (h ^ image[at + i]) * 0x01000193u;
    }
    src[k].fnv1a = h;
  }
  if (b4s_recomp_bridge_load_table(b4s_recomp_table, b4s_recomp_abi, cave || inbody ? src : nullptr, nullptr, nullptr,
                                   "fex harness module")) {
    return 2;
  }
  b4s_cpu_set_guest_stack(nullptr, 1 << 20);

  if (!strcmp(mode, "check")) {
    Check(B4S_GUEST_CALL1(kBase + 0x2000, 10) == 10, "FEX -> native (patched entry) x10", B4S_GUEST_CALL1(kBase + 0x2000, 10), 10);
    Check(B4S_GUEST_CALL1(kBase + 0x2100, 10) == 10, "FEX -> guest x10 (no bridge)", B4S_GUEST_CALL1(kBase + 0x2100, 10), 10);
    uint64_t r = B4S_GUEST_CALL1(kBase + 0x4000, 10);
    Check(r == 10, "native -> FEX x10", r, 10);
    r = B4S_GUEST_CALL2(kBase + 0x4100, 10, stub);
    Check(r == 10, "native -> HLE x10", r, 10);
    r = B4S_GUEST_CALL1(kBase + 0x4200, 10);
    Check(r == 10, "native -> native through b4s_recomp_call x10", r, 10);
    r = B4S_GUEST_CALL1(kBase + 0x4300, 10);
    Check(r == 10, "native -> native direct x10", r, 10);
    r = B4S_GUEST_CALL1(kBase + 0x1100, 3);
    Check(r == 1006, "escape from an entry from FEX", r, 1006);
    r = B4S_GUEST_CALL1(kBase + 0x4500, 3);
    Check(r == 1007, "escape in a dispatched native call", r, 1007);
    double out = 0;
    r = B4S_GUEST_CALL1(kBase + 0x3100, &out);
    Check(r == 0x8000000000000000ull, "x87: FEX's st(0) = 1.0 in the context", r, 0x8000000000000000ull);
    uint64_t bits;
    memcpy(&bits, &out, 8);
    Check(out == 2.0, "x87: the native st(0) = 2.0 back in FEX", bits, 0x4000000000000000ull);
    alignas(32) uint64_t v[13] = {0x1111, 0x2222, 0x3333, 0x0123456789ABCDEFull, 0x3F80}; // ymm3, then mxcsr (round down)
    r = B4S_GUEST_CALL1(kBase + 0x3200, v);
    Check(r == 0x0123456789ABCDEFull, "ymm3's upper half from FEX", r, 0x0123456789ABCDEFull);
    Check(v[8] == 0x3F80, "FEX's mxcsr (ldmxcsr) in the context", v[8], 0x3F80);
    Check(v[9] == 0x4444444444444445ull && v[11] == 0x4444444444444447ull, "native ymm4 (all 256 bits) back in FEX", v[11],
          0x4444444444444447ull);
    Check(uint32_t(v[12]) == 0x1F80, "native mxcsr back in FEX (stmxcsr)", uint32_t(v[12]), 0x1F80);
    printf("%s: %d failed\n", failures ? "FAILED" : "passed", failures);
    return failures ? 1 : 0;
  }
  const uint64_t n = argc > 3 ? strtoull(argv[3], nullptr, 0) : 1;
  uint64_t r = 0, want = n;
  if (!strcmp(mode, "fexnative")) {
    r = B4S_GUEST_CALL1(kBase + 0x2000, n);
  } else if (!strcmp(mode, "fexguest")) {
    r = B4S_GUEST_CALL1(kBase + 0x2100, n);
  } else if (!strcmp(mode, "nativefex")) {
    r = B4S_GUEST_CALL1(kBase + 0x4000, n);
  } else if (!strcmp(mode, "hle")) {
    r = B4S_GUEST_CALL2(kBase + 0x4100, n, stub);
  } else if (!strcmp(mode, "dispatch")) {
    r = B4S_GUEST_CALL1(kBase + 0x4200, n);
  } else if (!strcmp(mode, "direct")) {
    r = B4S_GUEST_CALL1(kBase + 0x4300, n);
  } else if (cave) {
    r = B4S_GUEST_CALL1(kBase + 0x5100, n);
    want = 101 * n;
  } else if (inbody) {
    r = B4S_GUEST_CALL1(kBase + 0x6200, n);
    want = 0;
    for (uint64_t i = 0; i < n; ++i) {
      want += 10 * ((want & 3) + 1) + 1;
    }
  } else {
    fprintf(stderr, "unknown scenario %s\n", mode);
    return 2;
  }
  printf("%s %llu: result %llu (%s)\n", mode, (unsigned long long)n, (unsigned long long)r, r == want ? "ok" : "WRONG");
  return r == want ? 0 : 1;
}
