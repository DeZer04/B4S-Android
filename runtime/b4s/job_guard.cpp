// B4S, 2026-12-10 (agent JOBCRASH, docs/research/jobcrash-2026-12-10.md): guards for the two guest functions in
// which the game's job threads crashed on 1.1.0 (SIGSEGV in JobThread, both after long battles with the cheats on).
//
// Both crashes read a field through a pointer the game took from a character that was not (or no longer) in the
// state the code expects. The recompiled code does what the x86 code does, and the same read faults under FEX
// too:
//   0x71bd0  (rdi sPlCtrl, esi player index i) -> rdi = [rdi + i*32 + 0xd0], then 0x1acf60(rdi, 1) or eax = 0.
//            1.1.0 (up-062505): i = -1, the index of a playable character's object (+0x181c) before
//            cCharaStatus 0x1b18a0 sets it, reached from 0x29efa0 through 0x61800 (where clang inlined it):
//            address sPlCtrl + 0x1f'ffff'ffe0 + 0xd0, outside the guest window.
//   0x179f90 (rdi object, esi mask) -> al = ([rdi + 0x22b0] & esi) != 0.
//            1.1.0 (up-141620): rdi = 0, the owner 0x1acf60(status, 1) returned for a status whose flags
//            (+0x148 bit 3) say it has one, called from 0x6c4510.
// A guard runs the function as usual unless its read would leave the guest window; then it returns what the
// function returns for "no object" (0x71bd0: the empty slot's eax = 0; 0x179f90: al = 0, no flag set), so the
// caller goes on as the game does in that case instead of the process dying. Nothing else changes: an address
// inside the window is read as before (a fault there is still a fault).
//
// B4S_JOB_GUARD=0 turns the guards off (default on). They need the module (B4S_RECOMP) with both functions;
// direct calls inside the module are redirected (b4s_recomp_bridge_wrap), so a call site where clang inlined the
// function is not guarded: build the module with tools/recomp/build_module.sh NOINLINE="0x71bd0 0x179f90" (the
// 1.1.0 module 838971e3 has 0x71bd0 inlined into 0x61800, the first crash site). Every guarded read is logged
// (the first 16 per function in detail: thread, arguments, caller), so a log shows how often a session would
// have crashed.
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

#include "b4s_recomp.h"
#include "recomp_bridge.h"

namespace {

constexpr uint64_t kSlotObject = 0x71bd0; // sPlCtrl's per-player object, [rdi + esi*32 + 0xd0]
constexpr uint64_t kTestFlags = 0x179f90; // test dword [rdi + 0x22b0], esi; setne al
constexpr uint64_t kImageBase = B4S_RECOMP_IMAGE_BASE;
// pcport/runtime_memory.c reserves the guest address window [32, 128) GiB before anything else maps there: the
// image at 32 GiB, the game's memory from 64 GiB. An address outside it is never guest memory.
constexpr uint64_t kGuestLo = uint64_t(32) << 30, kGuestHi = uint64_t(128) << 30;
// x86 RFLAGS bits the generated code keeps (b4s_recomp.h): CF PF AF ZF SF OF; a zero result sets PF and ZF.
constexpr uint64_t kArithFlags = 0x8d5, kZeroResult = 0x44;
constexpr unsigned kDetails = 16;

using Fn = void (*)(B4SRecompCtx*);
Fn g_slot_object, g_test_flags;
std::atomic<uint64_t> g_slot_hits, g_test_hits;

bool InWindow(uint64_t address, uint64_t size) {
  return address >= kGuestLo && address < kGuestHi && size <= kGuestHi - address;
}

void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Log(const char* fmt, ...) {
  char text[768];
  va_list args;
  va_start(args, fmt);
  vsnprintf(text, sizeof text, fmt, args);
  va_end(args);
#if defined(__ANDROID__)
  __android_log_write(ANDROID_LOG_WARN, "B4S/jobguard", text);
#endif
  fprintf(stdout, "[WARN ] [jobguard] %s\n", text);
  fflush(stdout);
}

// The guarded function returns: the return address the caller pushed is popped, as `ret` does.
void Return(B4SRecompCtx* c) {
  c->gpr[B4S_RSP] += 8;
}

// The caller: the return address at [rsp] (the guest stack, always mapped), as an image offset when it is one.
uint64_t Caller(const B4SRecompCtx* c) {
  uint64_t ret = 0;
  memcpy(&ret, reinterpret_cast<const void*>(c->gpr[B4S_RSP]), sizeof ret);
  return ret >= kImageBase ? ret - kImageBase : ret;
}

void Report(const char* what, std::atomic<uint64_t>& hits, const B4SRecompCtx* c, const char* detail) {
  const uint64_t n = hits.fetch_add(1, std::memory_order_relaxed) + 1;
  if (n <= kDetails) {
    char thread[32] = "?";
    pthread_getname_np(pthread_self(), thread, sizeof thread);
    Log("job guard %llu: %s in thread %s, called from image offset 0x%llx: %s; the game goes on as for no object "
        "(this read faults under FEX too)",
        (unsigned long long)n, what, thread, (unsigned long long)Caller(c), detail);
  } else if ((n & (n - 1)) == 0) {
    Log("job guard: %s guarded %llu times so far", what, (unsigned long long)n);
  }
}

// 0x71bd0: mov eax, esi; shl rax, 5; mov rdi, [rdi + rax + 0xd0]; test rdi, rdi; je -> xor eax, eax; ret.
void SlotObject(B4SRecompCtx* c) {
  const uint64_t base = c->gpr[B4S_RDI], index = uint32_t(c->gpr[B4S_RSI]);
  const uint64_t address = base + (index << 5) + 0xd0;
  if (InWindow(address, 8)) {
    g_slot_object(c);
    return;
  }
  char detail[160];
  snprintf(detail, sizeof detail, "sPlCtrl 0x%llx, player index %d (slot address 0x%llx)", (unsigned long long)base,
           int32_t(index), (unsigned long long)address);
  Report("0x71bd0 (sPlCtrl player slot)", g_slot_hits, c, detail);
  c->gpr[B4S_RDI] = 0; // the empty slot's path: rdi = 0, eax = 0, the flags of xor eax, eax
  c->gpr[B4S_RAX] = 0;
  c->rflags = (c->rflags & ~kArithFlags) | kZeroResult;
  Return(c);
}

// 0x179f90: test dword [rdi + 0x22b0], esi; setne al; ret.
void TestFlags(B4SRecompCtx* c) {
  const uint64_t object = c->gpr[B4S_RDI];
  if (InWindow(object + 0x22b0, 4)) {
    g_test_flags(c);
    return;
  }
  char detail[160];
  snprintf(detail, sizeof detail, "object 0x%llx, mask 0x%x", (unsigned long long)object, uint32_t(c->gpr[B4S_RSI]));
  Report("0x179f90 (flags at +0x22b0)", g_test_hits, c, detail);
  c->gpr[B4S_RAX] &= ~uint64_t(0xff); // setne al with nothing set: al = 0; test's flags for a zero result
  c->rflags = (c->rflags & ~kArithFlags) | kZeroResult;
  Return(c);
}

} // namespace

extern "C" void b4s_job_guard_init(void) {
  const char* env = getenv("B4S_JOB_GUARD");
  if (env && env[0] == '0') {
    Log("job guard: off (B4S_JOB_GUARD=0)");
    return;
  }
  Fn slot = nullptr, test = nullptr;
  const int a = b4s_recomp_bridge_wrap(kSlotObject, SlotObject, &slot);
  if (a >= 0) {
    g_slot_object = slot;
  }
  const int b = b4s_recomp_bridge_wrap(kTestFlags, TestFlags, &test);
  if (b >= 0) {
    g_test_flags = test;
  }
  if (a < 0 && b < 0) {
    return; // no module (FEX only) or neither function in it: the bridge logged why
  }
  // B4S, 2026-12-11 (JOBGUARD): -1 is any refused wrap, not only a function missing from the module: the Poco X6
  // logs' "0x179f90: -1" (2026-12-10/11) was the bridge finding no veneer page in reach (recomp_bridge.cpp
  // VeneerPage), which its own line just above says.
  Log("job guard: on (0x71bd0: %d direct call sites, 0x179f90: %d; %s); a read outside the guest window returns "
      "\"no object\" instead of a SIGSEGV, B4S_JOB_GUARD=0 turns it off",
      a, b, a < 0 || b < 0 ? "one of them is not wrapped, the recomp line above says why" : "both wrapped");
}
