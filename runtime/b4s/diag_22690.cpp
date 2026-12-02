// B4S, 2026-12-03: B4S_DIAG_22690=1, near-miss telemetry for the all7d battle crash (agent LIFT; the crash
// analysis is in ~/ag/recomp/lift/STATUS.txt on the build host and in LIFT's report of 2026-12-03).
//
// The crash: g_22690 (unit id -> table entry) read image+0x13fd850 + r12*16 with r12 = id/100 - 1 = -1, which
// happens when the category lookup g_22400 returns 0x32 for an id below 100 (guest 0x2287d..0x228c1; the x86
// code reads the same address on that path). Two host wrappers (b4s_recomp_bridge_wrap) watch it without a
// module rebuild:
//   0x22690: counts calls and ids below 100 (esi, signed), remembers the id, the caller's unit (rbx: the
//            unit struct when called from 0x4706a0, id at +0x6e8) and the return address for the call below;
//   0x22400: inside a 0x22690 call, a result of 0x32 is counted, and with an id below 100 it is the crash's
//            precondition (a "near miss" that the next instructions turn into the fault): logged with the
//            thread, the time, the caller, the id, g_22400's argument and 64 bytes of the unit at +0x6c8.
// A summary line every 5 s while something was seen; at most 64 detailed lines. Unreadable guest memory is
// read with process_vm_readv (an error, not a fault). Off unless B4S_DIAG_22690=1; needs B4S_RECOMP with both
// functions in the module.
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include <atomic>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

#include "b4s_recomp.h"
#include "recomp_bridge.h"

namespace {

constexpr uint64_t kUnitEntry = 0x22690;  // g_22690(rdi manager, esi id, rdx, rcx)
constexpr uint64_t kCategory = 0x22400;   // g_22400(rdi manager, esi id or id + 1000) -> eax category
constexpr uint64_t kImageBase = B4S_RECOMP_IMAGE_BASE;
constexpr int kRax = 0, kRbx = 3, kRsp = 4, kRsi = 6;
constexpr unsigned kMaxDetails = 64;

using Fn = void (*)(B4SRecompCtx*);
Fn g_unit_entry, g_category;

std::atomic<uint64_t> n_calls, n_small, n_cat32, n_near, n_details, last_report_ns;

struct Call {
  int depth = 0;
  uint32_t id = 0;
  uint64_t unit = 0, caller = 0;
};
thread_local Call t_call;

uint64_t NowNs() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_nsec);
}

void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Log(const char* fmt, ...) {
  char text[1024];
  va_list args;
  va_start(args, fmt);
  vsnprintf(text, sizeof text, fmt, args);
  va_end(args);
#if defined(__ANDROID__)
  __android_log_write(ANDROID_LOG_INFO, "B4S/diag", text);
#endif
  fprintf(stdout, "[INFO ] [diag    ] %s\n", text);
  fflush(stdout);
}

// Guest memory without the risk of a fault: 0 on success.
int SafeRead(uint64_t address, void* out, size_t size) {
  iovec local{out, size}, remote{reinterpret_cast<void*>(address), size};
  return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == ssize_t(size) ? 0 : -1;
}

void Report(uint64_t now) {
  uint64_t last = last_report_ns.load(std::memory_order_relaxed);
  if (now - last < 5000000000ull || !last_report_ns.compare_exchange_strong(last, now)) {
    return;
  }
  Log("diag 22690: %llu calls, %llu with an id below 100, %llu category-0x32 lookups inside it, %llu near misses "
      "(id below 100 and category 0x32: the all7d crash's precondition)",
      (unsigned long long)n_calls.load(), (unsigned long long)n_small.load(), (unsigned long long)n_cat32.load(),
      (unsigned long long)n_near.load());
}

void UnitEntry(B4SRecompCtx* c) {
  n_calls.fetch_add(1, std::memory_order_relaxed);
  Call saved = t_call;
  t_call.depth = saved.depth + 1;
  t_call.id = uint32_t(c->gpr[kRsi]);
  t_call.unit = c->gpr[kRbx];
  memcpy(&t_call.caller, reinterpret_cast<const void*>(c->gpr[kRsp]), 8); // the return address: the guest stack
  if (int32_t(t_call.id) < 100) {
    n_small.fetch_add(1, std::memory_order_relaxed);
  }
  g_unit_entry(c);
  t_call = saved;
  Report(NowNs());
}

void Category(B4SRecompCtx* c) {
  const uint32_t arg = uint32_t(c->gpr[kRsi]);
  g_category(c);
  if (t_call.depth == 0 || uint32_t(c->gpr[kRax]) != 0x32) {
    return;
  }
  n_cat32.fetch_add(1, std::memory_order_relaxed);
  if (int32_t(t_call.id) >= 100) {
    return;
  }
  n_near.fetch_add(1, std::memory_order_relaxed);
  if (n_details.fetch_add(1, std::memory_order_relaxed) >= kMaxDetails) {
    return;
  }
  uint8_t unit[64];
  char hex[64 * 3 + 1] = "unreadable";
  if (SafeRead(t_call.unit + 0x6c8, unit, sizeof unit) == 0) {
    for (size_t i = 0; i < sizeof unit; ++i) {
      snprintf(hex + 3 * i, 4, "%02x ", unit[i]);
    }
  }
  const uint64_t caller = t_call.caller;
  Log("diag 22690: NEAR MISS tid %ld t %.3f s: id %d, g_22400(esi %u) = 0x32, caller %s0x%llx, unit 0x%llx "
      "(+0x6c8: %s)",
      long(syscall(SYS_gettid)), double(NowNs()) / 1e9, int32_t(t_call.id), arg,
      caller >= kImageBase ? "image+" : "", (unsigned long long)(caller >= kImageBase ? caller - kImageBase : caller),
      (unsigned long long)t_call.unit, hex);
}

} // namespace

extern "C" void b4s_diag_init(void) {
  const char* env = getenv("B4S_DIAG_22690");
  if (!env || env[0] != '1') {
    return;
  }
  void (*unit_entry)(B4SRecompCtx*) = nullptr;
  void (*category)(B4SRecompCtx*) = nullptr;
  const int a = b4s_recomp_bridge_wrap(kUnitEntry, UnitEntry, &unit_entry);
  const int b = a < 0 ? -1 : b4s_recomp_bridge_wrap(kCategory, Category, &category);
  if (a < 0 || b < 0) {
    Log("diag 22690: B4S_DIAG_22690 needs B4S_RECOMP with 0x22690 and 0x22400 in the module: off");
    return;
  }
  g_unit_entry = unit_entry;
  g_category = category;
  Log("diag 22690: on (wrapped 0x22690: %d direct call sites, 0x22400: %d); a summary every 5 s, near misses "
      "in detail (at most %u)",
      a, b, kMaxDetails);
}
