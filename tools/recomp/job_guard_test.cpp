// Host test of runtime/b4s/job_guard.cpp (B4S_JOB_GUARD, docs/research/jobcrash-2026-12-10.md) against a stand-in
// for the bridge's b4s_recomp_bridge_wrap: the wrappers must call the recompiled function for an address inside the
// guest window and otherwise return as the guest function does for "no object" (registers, flags, the popped
// return address). No game code: the "recompiled functions" are stand-ins that record the call.
//
//   clang++ -std=c++20 -O1 -Wall -Wextra -Iruntime/recomp/include -Iruntime/b4s -Iruntime/pcport \
//       tools/recomp/job_guard_test.cpp runtime/b4s/job_guard.cpp -o job_guard_test && ./job_guard_test
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "b4s_recomp.h"
#include "recomp_bridge.h"

extern "C" void b4s_job_guard_init(void);

namespace {
using Fn = void (*)(B4SRecompCtx*);
Fn wrapped_slot, wrapped_test;
int slot_calls, test_calls, failures;

void FakeSlot(B4SRecompCtx* c) { ++slot_calls; c->gpr[B4S_RAX] = 0x1234; c->gpr[B4S_RSP] += 8; }
void FakeTest(B4SRecompCtx* c) { ++test_calls; c->gpr[B4S_RAX] = (c->gpr[B4S_RAX] & ~0xffull) | 1; c->gpr[B4S_RSP] += 8; }

void Check(bool ok, const char* what) {
  printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
  failures += !ok;
}

uint64_t stack[4];
B4SRecompCtx Ctx(uint64_t rdi, uint64_t rsi) {
  B4SRecompCtx c;
  memset(&c, 0, sizeof c);
  stack[1] = B4S_RECOMP_IMAGE_BASE + 0x61a78; // the return address the caller pushed
  c.gpr[B4S_RSP] = uint64_t(uintptr_t(&stack[1]));
  c.gpr[B4S_RDI] = rdi;
  c.gpr[B4S_RSI] = rsi;
  c.gpr[B4S_RAX] = 0xaaaaaaaaaaaaaaaaull;
  c.rflags = 0x202 | 0x8d5; // every arithmetic flag set, IF and bit 1
  return c;
}
} // namespace

extern "C" int b4s_recomp_bridge_wrap(uint64_t image_offset, void (*wrapper)(B4SRecompCtx*), void (**original)(B4SRecompCtx*)) {
  if (image_offset == 0x71bd0) { wrapped_slot = wrapper; *original = FakeSlot; return 7; }
  if (image_offset == 0x179f90) { wrapped_test = wrapper; *original = FakeTest; return 9; }
  return -1;
}

int main() {
  b4s_job_guard_init();
  Check(wrapped_slot && wrapped_test, "both functions wrapped");
  if (!wrapped_slot || !wrapped_test) return 1;
  const uint64_t heap = uint64_t(0x101b9cbf60); // a sPlCtrl in the game's memory (64 GiB and up)

  B4SRecompCtx c = Ctx(heap, 1);
  wrapped_slot(&c);
  Check(slot_calls == 1 && c.gpr[B4S_RAX] == 0x1234, "0x71bd0, index 1: the recompiled function runs");

  c = Ctx(heap, 0xffffffffull); // the crash: index -1 -> heap + 0x1f'ffff'ffe0 + 0xd0 = 0x301b9cc010
  const uint64_t rsp = c.gpr[B4S_RSP];
  wrapped_slot(&c);
  Check(slot_calls == 1, "0x71bd0, index -1: not run");
  Check(c.gpr[B4S_RAX] == 0 && c.gpr[B4S_RDI] == 0, "0x71bd0, index -1: eax = 0, rdi = 0 (the empty slot)");
  Check(c.gpr[B4S_RSP] == rsp + 8, "0x71bd0, index -1: return address popped");
  Check((c.rflags & 0x8d5) == 0x44 && (c.rflags & 0x202) == 0x202, "0x71bd0, index -1: flags of xor eax, eax");
  Check(c.gpr[B4S_RSI] == 0xffffffffull, "0x71bd0, index -1: rsi kept");

  c = Ctx(0, 0x40000); // the crash: a null owner
  wrapped_test(&c);
  Check(test_calls == 0, "0x179f90, null object: not run");
  Check(c.gpr[B4S_RAX] == 0xaaaaaaaaaaaaaa00ull, "0x179f90, null object: al = 0, the rest of rax kept");
  Check(c.gpr[B4S_RSP] == rsp + 8 && (c.rflags & 0x8d5) == 0x44, "0x179f90, null object: popped, flags of a zero test");

  c = Ctx(heap, 0x40000);
  wrapped_test(&c);
  Check(test_calls == 1 && (c.gpr[B4S_RAX] & 0xff) == 1, "0x179f90, object in the window: the recompiled function runs");

  c = Ctx(uint64_t(128) << 30, 1); // the window's end
  wrapped_test(&c);
  Check(test_calls == 1, "0x179f90, object at 128 GiB: guarded");
  c = Ctx(uint64_t(32) << 30, 1); // the image's start
  wrapped_test(&c);
  Check(test_calls == 2, "0x179f90, object at 32 GiB: runs");

  setenv("B4S_JOB_GUARD", "0", 1);
  wrapped_slot = wrapped_test = nullptr;
  b4s_job_guard_init();
  Check(!wrapped_slot && !wrapped_test, "B4S_JOB_GUARD=0: nothing wrapped");

  printf("%s (%d failures)\n", failures ? "FAILED" : "all passed", failures);
  return failures != 0;
}
