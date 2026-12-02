// tools/recomp/difftest/dt_bridge.cpp: the glue for difftest's bridge mode (run.sh with DT_BRIDGE=1, README.md).
//
// runtime/b4s/recomp_bridge.cpp is compiled for the x86-64 host against tools/recomp/bridge_test's FEX
// stand-in (-DB4S_RECOMP_BRIDGE_TEST, bridge_test_backend.h) and runs the generated side:
//   - the generated function is entered the way FEX enters a patched function: the trampoline's pushes
//     (rax, rcx, r11), mov eax, tag | k, syscall (rcx = next rip, r11 = rflags), then
//     b4s_recomp_test_enter (= b4s_recomp_enter_from_fex), then the trampoline's ret;
//   - its b4s_recomp_call goes through the bridge: table lookup, PLT stub following, the HLE call path
//     (every import trap of the harness counts as a resolved HLE stub; the host function logs the call as
//     difftest's native import emulation does and returns zeros in x0, x1, q0, q1) and the FEX callback
//     path, where the "FEX" behind backend::RunCallback is the real x86 code run natively by difftest.
// So the bridge's state conversions (registers, compacted flags, ymm, MXCSR, rsp bookkeeping, HLE argument
// and return marshalling) are checked against native execution on the game's own functions.
// The bridge's escape (Fatal, then abort) is caught in Message and ends the case as an escape.
#include "b4s_recomp.h"
#include "bridge_test_backend.h"
#include "recomp_bridge.h"

#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

extern "C" {
// difftest.c (DT_BRIDGE builds)
void dt_bridge_run_native(uint64_t gpr[16], uint64_t* rflags, uint32_t* mxcsr, B4SVec ymm[16], uint64_t target);
void dt_bridge_import(uint32_t index, const uint64_t gpr[8], const void* vec, uint64_t rsp);
int dt_bridge_trap_index(uint64_t address);
const char* dt_bridge_import_name(int index);
uint64_t dt_bridge_image_size(void);
uint64_t dt_bridge_enter(uint32_t k, uint64_t gpr[16], uint64_t* rflags, uint32_t* mxcsr, B4SVec ymm[16]);
[[noreturn]] void dt_bridge_escape(uint64_t rip);
}

namespace {
uint64_t g_fpcr;
uint32_t g_hle_index;
uint64_t g_low_next;
void HleStub() {}
} // namespace

extern "C" int b4s_cpu_hle_stub_info(uint64_t address, uint32_t* index, const void** fn, const char** name) {
  const int i = dt_bridge_trap_index(address);
  if (i < 0) {
    return 0;
  }
  *index = uint32_t(i);
  *fn = reinterpret_cast<const void*>(HleStub);
  *name = dt_bridge_import_name(i);
  return 1;
}
extern "C" void b4s_cpu_hle_begin(uint32_t index, uint64_t, B4SHleScope* scope) {
  g_hle_index = index;
  scope->index = index;
}
extern "C" void b4s_cpu_hle_end(const B4SHleScope*) {}
// The bridge's host-libc routes (natively linked libc functions run as host functions) stay off in the
// tests (difftest sets B4S_RECOMP_HOST_LIBC=0): the native side runs the guest's libc, whose register
// leftovers a host function would not reproduce. No stub to hand out.
extern "C" uint64_t b4s_host_stub(const void*, const char*) {
  return 0;
}
// recomp_bridge.S's job on arm64; CallHle passes the stack arguments from rsp + 24.
extern "C" void b4s_recomp_host_call(const void*, const uint64_t gpr[8], const void* vec, const uint64_t* stack, uint64_t,
                                     uint64_t ret[6]) {
  dt_bridge_import(g_hle_index, gpr, vec, reinterpret_cast<uint64_t>(stack) - 24);
  memset(ret, 0, 6 * sizeof *ret);
}
extern "C" uintptr_t runtime_probe_image(uint64_t* size) {
  *size = dt_bridge_image_size();
  return B4S_RECOMP_IMAGE_BASE;
}
// Trampolines within jmp rel32 reach of the image, as the runtime's guest-window allocator provides.
extern "C" void* runtime_low_map(size_t size, int prot) {
  if (!g_low_next) {
    g_low_next = (B4S_RECOMP_IMAGE_BASE + dt_bridge_image_size() + (64ull << 20)) & ~((16ull << 20) - 1);
  }
  void* p = mmap(reinterpret_cast<void*>(g_low_next), size, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  if (p == MAP_FAILED) {
    return nullptr;
  }
  g_low_next += (size + 0xFFFF) & ~uint64_t(0xFFFF);
  return p;
}

namespace backend {
uint64_t ReadFPCR() {
  return g_fpcr;
}
void WriteFPCR(uint64_t value) {
  g_fpcr = value;
}
void Message(int error, const char* text) {
  // b4s_recomp_escape's Fatal: the case ends as an escape (difftest decides: misaligned input or not)
  // instead of the abort that follows.
  unsigned long long rip;
  if (error && sscanf(text, "recomp: escape at guest 0x%llx", &rip) == 1) {
    dt_bridge_escape(rip);
  }
  fprintf(stderr, "[bridge%s] %s\n", error ? " ERROR" : "", text);
}
void RunCallback(Thread* T, uint64_t target) { // FEX's HandleCallback / CallbackReturn
  T->gregs[B4S_RSP] -= 16;
  uint64_t rflags = T->flags;
  uint32_t mxcsr = T->mxcsr;
  dt_bridge_run_native(T->gregs, &rflags, &mxcsr, T->ymm, target); // [rsp] = the marker; rsp after the ret
  T->flags = uint32_t(rflags);
  T->mxcsr = mxcsr;
  T->gregs[B4S_RSP] += 8;
}
} // namespace backend

// Enters table function k as FEX does through its patched entry; returns where its ret went.
extern "C" uint64_t dt_bridge_enter(uint32_t k, uint64_t gpr[16], uint64_t* rflags, uint32_t* mxcsr, B4SVec ymm[16]) {
  B4STestThread T;
  memset(&T, 0, sizeof T);
  const uint64_t entry_sp = gpr[B4S_RSP];
  auto* pushed = reinterpret_cast<uint64_t*>(entry_sp - 24);
  pushed[2] = gpr[B4S_RAX]; // push rax
  pushed[1] = gpr[B4S_RCX]; // push rcx
  pushed[0] = gpr[B4S_R11]; // push r11
  memcpy(T.gregs, gpr, sizeof T.gregs);
  T.gregs[B4S_RSP] = entry_sp - 24;
  T.gregs[B4S_RAX] = B4S_RECOMP_ENTRY_TAG | k; // mov eax, tag | k
  T.gregs[B4S_RCX] = 0;                        // syscall: the trampoline's ret address (the bridge ignores it)
  T.gregs[B4S_R11] = *rflags;                  // syscall: r11 = rflags
  T.flags = uint32_t(*rflags);
  T.mxcsr = *mxcsr;
  memcpy(T.ymm, ymm, sizeof T.ymm);
  b4s_recomp_test_enter(&T, k);
  const uint64_t return_address = *reinterpret_cast<const uint64_t*>(entry_sp);
  uint64_t rip = T.rip;
  if (rip != return_address && T.gregs[B4S_RSP] == entry_sp) { // the trampoline's ret
    rip = return_address;
    T.gregs[B4S_RSP] += 8;
  }
  memcpy(gpr, T.gregs, sizeof T.gregs);
  *rflags = T.flags;
  *mxcsr = T.mxcsr;
  memcpy(ymm, T.ymm, sizeof T.ymm);
  return rip;
}
