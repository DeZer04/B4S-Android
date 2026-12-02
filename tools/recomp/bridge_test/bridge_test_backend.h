// tools/recomp/bridge_test: the stand-in for FEX that runtime/b4s/recomp_bridge.cpp is compiled against
// with -DB4S_RECOMP_BRIDGE_TEST (instead of FEXCore's InternalThreadState). test_bridge.cpp implements
// RunCallback (HandleCallback's contract), the FPCR access and the log.
#pragma once
#include <stdint.h>
#include <string.h>

#include "b4s_recomp.h"

struct B4STestThread {
  uint64_t gregs[16];
  uint64_t rip;
  uint32_t mxcsr;
  uint32_t flags; // compacted EFLAGS, as FEX's ReconstructCompactedEFLAGS returns them
  uint64_t fs;
  uint64_t callret_sp;
  B4SVec ymm[16];
};

namespace backend {
using Thread = B4STestThread;
inline uint64_t* Gregs(Thread* T) {
  return T->gregs;
}
inline uint64_t& Rip(Thread* T) {
  return T->rip;
}
inline uint32_t& Mxcsr(Thread* T) {
  return T->mxcsr;
}
inline uint64_t& FsBase(Thread* T) {
  return T->fs;
}
inline uint64_t& CallRetSp(Thread* T) {
  return T->callret_sp;
}
inline uint32_t Flags(Thread* T) {
  return T->flags;
}
inline void SetFlags(Thread* T, uint32_t flags) {
  T->flags = flags;
}
inline void Vectors(Thread* T, B4SVec* ymm) {
  memcpy(ymm, T->ymm, sizeof T->ymm);
}
inline void SetVectors(Thread* T, const B4SVec* ymm) {
  memcpy(T->ymm, ymm, sizeof T->ymm);
}
void RunCallback(Thread* T, uint64_t target); // rsp -= 16, [rsp] = marker, run target until it returns there, rsp += 8
uint64_t ReadFPCR();
void WriteFPCR(uint64_t value);
void Message(int error, const char* text);
} // namespace backend

void b4s_recomp_test_enter(B4STestThread* T, uint32_t k); // what HandleSyscall calls for a trampoline
