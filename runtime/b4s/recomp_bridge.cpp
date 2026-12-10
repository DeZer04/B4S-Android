// B4S static recompilation: the runtime side of a recompiled module (docs/research/recomp-bridge.md;
// the generated code's contract is runtime/recomp/include/b4s_recomp.h).
//
// B4S_RECOMP=<module .so> (tools/recomp/build_module.sh builds it from the lifter's C; unset: nothing in
// this file runs and the game is unchanged). At the first guest call, before any guest code has run, the
// module is loaded, its ABI checked, and every recompiled function chosen by B4S_RECOMP_FUNCS (all, none,
// or a file of image offsets) gets its guest entry overwritten with `jmp rel32` (5 bytes) to a
// trampoline in guest memory next to the image:
//     push rax ; push rcx ; push r11 ; mov eax, 0x40000000 | k ; syscall ; ret ; int3 x4     (16 bytes)
// FEX runs the trampoline like any guest code; the syscall reaches cpu_fex.cpp HandleSyscall, which hands
// tagged numbers to b4s_recomp_enter_from_fex. That builds a B4SRecompCtx on the host stack from the FEX
// state (rax, rcx, r11 from the pushes, rflags from r11 as `syscall` leaves it, rsp as at the function's
// entry, xmm/ymm, mxcsr, fs base), runs the generated function, copies the state back and lets FEX resume
// at the trampoline's `ret`, which pops the return address the function was called with, so FEX's call-ret
// stack stays balanced and the return is predicted.
//
// Generated code leaves through b4s_recomp_call(c, target) (the caller has pushed the return address):
//   - another recompiled function: a direct C call;
//   - an HLE import, by its stub or by a PLT stub (`jmp [rip+slot]`) whose slot leads to one: the host
//     function with the SysV arguments from c (rdi..r9, xmm0-7, the stack), rax/rdx/xmm0/xmm1 set from its
//     results, the return address popped (b4s_cpu_hle_begin/end do the syscall path's bookkeeping);
//   - anything else: FEX runs the guest code until it returns. c goes into the FEX state, the pushed return
//     address is temporarily the callback-return marker (HandleCallback's own push lands exactly on it),
//     and afterwards the state comes back into c with rsp as x86 leaves it after `ret`;
//   - B4S, 2026-12-08: an address inside a recompiled function other than its entry (a jump the module took for
//     a tail call, e.g. an unresolved jump table): FEX runs the rest of that function as an escape (JumpIntoBody).
// Nesting (native -> FEX -> native -> ...) works because every native activation has its own context on
// the host stack and the FEX state is only read at entries and written at exits, in LIFO order.
//
// Escapes (b4s_recomp_escape(c, rip), ABI 3): the generated code reached something it cannot run, with
// every register and flag written back to c and c->escape_rsp = the escaping function's entry rsp (its
// return address at [escape_rsp]). FEX runs from rip with c's state until the function returns, i.e. pops
// the callback-return marker put in place of that return address; c then holds the state after the return
// and the generated function returns to its native caller, which goes on natively. Modules before ABI 3
// set no escape_rsp: their escapes stop the game, as does B4S_RECOMP_ESCAPE=fatal.
//
// Contexts from ABI 2 on carry the x87 state; it is copied to and from FEX's (80-bit registers, FCW, FSW, tags)
// at every transition, the registers only while the stack holds something.
//
// B4S_RECOMP_STATS=1 adds per-function entry counts, the guest targets native code calls into FEX for and
// the escape addresses to the 10 s report line.
//
// b4s_recomp_bridge_wrap puts a host function in place of a recompiled one at load time (its entry from FEX,
// the lookup table, and on arm64 the module's direct bl/b to it through a veneer page); B4S_NDRAW_STATS
// (b4s/ndraw_stats.cpp) wraps the renderer's command-list executor that way. No wrap: nothing changes.
#include "recomp_bridge.h"

#include "b4s_cpu.h"
#include "b4s_recomp.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__aarch64__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef B4S_RECOMP_BRIDGE_TEST
#include "bridge_test_backend.h" // tools/recomp/bridge_test: a stand-in for FEX
#else
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <android/dlext.h>
#include <android/log.h>
#endif

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000 // Linux 4.17; older kernels take the address as a hint
#endif

extern "C" __attribute__((weak)) uintptr_t runtime_probe_image(uint64_t* size); // b4s/loader.c: the guest image
extern "C" __attribute__((weak)) void* runtime_low_map(size_t size, int prot);  // pcport/runtime_memory.c
extern "C" __attribute__((weak)) const char* runtime_symbol(const char* nid);  // pcport/runtime.c: NID -> name
extern "C" __attribute__((weak)) size_t runtime_patch_writes(const uint64_t (**writes)[2]); // b4s/loader.c: --patches

__thread uint64_t b4s_recomp_native_fn;

#ifndef B4S_RECOMP_BRIDGE_TEST
// The guest state as FEX keeps it (FEX's public API; nothing in third_party/FEX is changed).
namespace backend {
using Thread = FEXCore::Core::InternalThreadState;
inline FEXCore::Core::CPUState& State(Thread* T) {
  return T->CurrentFrame->State;
}
inline uint64_t* Gregs(Thread* T) {
  return State(T).gregs;
}
inline uint64_t& Rip(Thread* T) {
  return State(T).rip;
}
inline uint32_t& Mxcsr(Thread* T) {
  return State(T).mxcsr;
}
inline uint64_t& FsBase(Thread* T) {
  return State(T).fs_cached;
}
inline uint64_t& CallRetSp(Thread* T) {
  return State(T).callret_sp;
}
// Flags: FEX's ReconstructCompactedEFLAGS / SetFlagsFromCompactedEFLAGS (Core.cpp) loop over 32 bits through a
// switch: ~500 arm64 instructions per set, half of a FEX -> native -> FEX round trip (tools/recomp/bridge_test/
// fex profile). The same conversion inline: bytes flags[i] for the plain bits, CF ZF SF OF packed into the
// 32-bit NZCV word at flags[24] (CF inverted), PF and AF in pf_raw / af_raw, DF as 0xff / 1. The NZCV bit
// positions are FEX-internal (IndexNZCV): ProbeFlags finds them with the accessors at the first entry and
// checks the inline versions against them; any difference keeps the accessors.
inline int g_flags_inline = -1; // -1 not probed, 0 accessors, 1 inline
inline uint32_t g_nzcv_of, g_nzcv_cf, g_nzcv_zf, g_nzcv_sf;
// The bytes FEX reads (and the probe compares): 1 (reserved), 3, 5, 8 (TF), 9 (IF), 10 (DF), 12..23 (IOPL..ID,
// for pushf/popf), the NZCV word 24..27, pf_raw, af_raw. Set's other bytes (0 2 4 6 7 11: not written by FEX's
// own Set either; 28..31) are never read.
inline void SetFlagsInline(Thread* T, uint32_t e) {
  auto& S = State(T);
  uint8_t* f = S.flags;
  f[1] = 1;
  f[3] = (e >> 3) & 1;
  f[5] = (e >> 5) & 1;
  f[8] = (e >> 8) & 1;
  f[9] = 1;
  f[10] = (e & (1u << 10)) ? 0xff : 1;
  uint64_t mid; // bytes 12..19 from bits 12..19, 20..23 from 20..23
  const uint64_t spread = 0x0002040810204081ull;
  mid = (((e >> 12) & 0x7F) * spread & 0x0101010101010101ull) | (uint64_t((e >> 19) & 1) << 56);
  memcpy(&f[12], &mid, 8);
  f[20] = (e >> 20) & 1;
  f[21] = (e >> 21) & 1;
  f[22] = (e >> 22) & 1;
  f[23] = (e >> 23) & 1;
  S.af_raw = (e & (1u << 4)) ? 1u << 4 : 0;
  S.pf_raw = (e & (1u << 2)) ? 0 : 1;
  const uint32_t nzcv = ((e & (1u << 11)) ? g_nzcv_of : 0) | ((e & 1u) ? 0 : g_nzcv_cf) | ((e & (1u << 6)) ? g_nzcv_zf : 0) |
                        ((e & (1u << 7)) ? g_nzcv_sf : 0);
  memcpy(&f[24], &nzcv, 4);
}
inline uint32_t FlagsInline(Thread* T) {
  const auto& S = State(T);
  const uint8_t* f = S.flags;
  uint64_t mid; // bytes 12..19: the low bit of each into bits 12..19
  memcpy(&mid, &f[12], 8);
  uint32_t e = uint32_t(((mid & 0x0101010101010101ull) * 0x0102040810204080ull) >> 56) << 12;
  e |= uint32_t(f[1]) << 1 | uint32_t(f[3]) << 3 | uint32_t(f[5]) << 5 | uint32_t(f[8] & 1) << 8 | uint32_t(f[9]) << 9 |
       uint32_t(f[20]) << 20 | uint32_t(f[21]) << 21 | uint32_t(f[22]) << 22 | uint32_t(f[23]) << 23;
  uint32_t nzcv;
  memcpy(&nzcv, &f[24], 4);
  e |= (nzcv & g_nzcv_of) ? 1u << 11 : 0;
  e |= (nzcv & g_nzcv_cf) ? 0 : 1u;
  e |= (nzcv & g_nzcv_zf) ? 1u << 6 : 0;
  e |= (nzcv & g_nzcv_sf) ? 1u << 7 : 0;
  const uint32_t pf = S.pf_raw & 0xff;
  e |= uint32_t(__builtin_popcount(pf ^ 1) & 1) << 2;
  e |= ((S.af_raw ^ pf) & (1u << 4)) ? 1u << 4 : 0;
  e |= (f[10] & 0x80) ? 1u << 10 : 0;
  return e;
}
inline uint32_t Flags(Thread* T) {
  if (g_flags_inline == 1) [[likely]] {
    return FlagsInline(T);
  }
  return T->CTX->ReconstructCompactedEFLAGS(T, false, nullptr, 0);
}
inline void SetFlags(Thread* T, uint32_t flags) {
  if (g_flags_inline == 1) [[likely]] {
    SetFlagsInline(T, flags);
    return;
  }
  T->CTX->SetFlagsFromCompactedEFLAGS(T, flags);
}
// Run once on a thread whose state is spilled (an entry from FEX); leaves its flags as they were.
inline void ProbeFlags(Thread* T) {
  auto& S = State(T);
  const auto save = [&](uint8_t* out) {
    memcpy(out, S.flags, sizeof S.flags);
    memcpy(out + sizeof S.flags, &S.pf_raw, 4);
    memcpy(out + sizeof S.flags + 4, &S.af_raw, 4);
  };
  const auto load = [&](const uint8_t* in) {
    memcpy(S.flags, in, sizeof S.flags);
    memcpy(&S.pf_raw, in + sizeof S.flags, 4);
    memcpy(&S.af_raw, in + sizeof S.flags + 4, 4);
  };
  uint8_t saved[sizeof S.flags + 8], a[sizeof S.flags + 8], b[sizeof S.flags + 8];
  save(saved);
  // what FEX reads: flag bytes 1 3 5 8 9 10 12..27, then pf_raw and af_raw (after the 48 flag bytes)
  static const uint8_t kCompared[] = {1, 3, 5, 8, 9, 10, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27,
                                      48, 49, 50, 51, 52, 53, 54, 55};
  const auto same = [&] {
    for (const uint8_t i : kCompared) {
      if (a[i] != b[i]) {
        return false;
      }
    }
    return true;
  };
  const auto nzcv_for = [&](uint32_t e) {
    T->CTX->SetFlagsFromCompactedEFLAGS(T, e);
    uint32_t w;
    memcpy(&w, &S.flags[24], 4);
    return w;
  };
  const uint32_t none = nzcv_for(0x202);
  g_nzcv_of = none ^ nzcv_for(0x202 | 1u << 11);
  g_nzcv_cf = none ^ nzcv_for(0x202 | 1u);
  g_nzcv_zf = none ^ nzcv_for(0x202 | 1u << 6);
  g_nzcv_sf = none ^ nzcv_for(0x202 | 1u << 7);
  bool ok = __builtin_popcount(g_nzcv_of) == 1 && __builtin_popcount(g_nzcv_cf) == 1 && __builtin_popcount(g_nzcv_zf) == 1 &&
            __builtin_popcount(g_nzcv_sf) == 1;
  // Every combination of CF PF AF ZF SF OF, with and without DF and TF, and a few other bits.
  for (uint32_t m = 0; ok && m < 256; ++m) {
    const uint32_t e = 0x202 | (m & 1) | (m & 2) << 1 | (m & 4) << 2 | (m & 8) << 3 | (m & 16) << 3 | (m & 32) << 6 |
                       (m & 64) << 4 | (m & 128) << 1 | ((m & 3) == 3 ? 0x240000u : 0) | ((m & 12) == 12 ? 0x9000u : 0);
    load(saved);
    T->CTX->SetFlagsFromCompactedEFLAGS(T, e);
    save(a);
    const uint32_t ga = T->CTX->ReconstructCompactedEFLAGS(T, false, nullptr, 0);
    load(saved);
    SetFlagsInline(T, e);
    save(b);
    ok = same() && (FlagsInline(T) & 0xFFFFFF) == (ga & 0xFFFFFF) && (ga & 0xDD5) == (e & 0xDD5);
  }
  load(saved);
  g_flags_inline = ok ? 1 : 0;
}
// ymm: FEX keeps them in xmm.sse.data (low halves) + avx_high (upper halves) on hosts without 256-bit SVE,
// in xmm.avx.data otherwise. VectorLayout() finds out once through FEX's own accessors (a pattern set with
// SetXMMRegistersFromState, looked for in the state, the registers put back); then the copies are plain
// 512-byte copies instead of the virtual accessors with temporary arrays. 0 = unknown: the accessors.
inline int g_vector_layout = -1; // -1 not probed, 0 accessors, 1 sse + avx_high, 2 avx
inline void VectorsSlow(Thread* T, B4SVec* ymm) {
  __uint128_t low[16] = {}, high[16] = {};
  T->CTX->ReconstructXMMRegisters(T, low, high);
  for (int i = 0; i < 16; ++i) {
    memcpy(ymm[i].u8, &low[i], 16);
    memcpy(ymm[i].u8 + 16, &high[i], 16);
  }
}
inline void SetVectorsSlow(Thread* T, const B4SVec* ymm) {
  __uint128_t low[16], high[16];
  for (int i = 0; i < 16; ++i) {
    memcpy(&low[i], ymm[i].u8, 16);
    memcpy(&high[i], ymm[i].u8 + 16, 16);
  }
  T->CTX->SetXMMRegistersFromState(T, low, high);
}
inline void ProbeVectorLayout(Thread* T) {
  B4SVec saved[16], pattern[16];
  VectorsSlow(T, saved);
  for (int i = 0; i < 16; ++i) {
    for (int j = 0; j < 32; ++j) {
      pattern[i].u8[j] = uint8_t(0x11 * i + j + 1);
    }
  }
  SetVectorsSlow(T, pattern);
  auto& S = State(T);
  bool sse = true, avx = true;
  for (int i = 0; i < 16; ++i) {
    sse = sse && !memcmp(S.xmm.sse.data[i], pattern[i].u8, 16) && !memcmp(S.avx_high[i], pattern[i].u8 + 16, 16);
    avx = avx && !memcmp(S.xmm.avx.data[i], pattern[i].u8, 32);
  }
  SetVectorsSlow(T, saved);
  g_vector_layout = sse ? 1 : avx ? 2 : 0;
}
inline void Vectors(Thread* T, B4SVec* ymm) {
  auto& S = State(T);
  if (g_vector_layout == 1) [[likely]] {
    for (int i = 0; i < 16; ++i) {
      memcpy(ymm[i].u8, S.xmm.sse.data[i], 16);
      memcpy(ymm[i].u8 + 16, S.avx_high[i], 16);
    }
  } else if (g_vector_layout == 2) {
    memcpy(ymm, S.xmm.avx.data, 16 * 32);
  } else {
    VectorsSlow(T, ymm);
  }
}
inline void SetVectors(Thread* T, const B4SVec* ymm) {
  auto& S = State(T);
  if (g_vector_layout == 1) [[likely]] {
    for (int i = 0; i < 16; ++i) {
      memcpy(S.xmm.sse.data[i], ymm[i].u8, 16);
      memcpy(S.avx_high[i], ymm[i].u8 + 16, 16);
    }
  } else if (g_vector_layout == 2) {
    memcpy(S.xmm.avx.data, ymm, 16 * 32);
  } else {
    SetVectorsSlow(T, ymm);
  }
}
// x87 (ABI 2): FEX keeps the physical registers in mm[8] (80 bits in the low 10 bytes of 16), FCW and the
// abridged tags in their own fields, TOP and C0..C3, IE as flag bytes (OpcodeDispatcher ReconstructFSW).
namespace X86F = FEXCore::X86State;
inline uint8_t X87Tags(Thread* T) {
  return State(T).AbridgedFTW;
}
inline void X87Load(Thread* T, B4SX87& x, bool regs) {
  auto& S = State(T);
  const uint8_t* f = S.flags;
  x.fcw = S.FCW;
  x.ftw = S.AbridgedFTW;
  x.fsw = uint16_t((f[X86F::X87FLAG_TOP_LOC] & 7) << 11 | (f[X86F::X87FLAG_C0_LOC] & 1) << 8 | (f[X86F::X87FLAG_C1_LOC] & 1) << 9 |
                   (f[X86F::X87FLAG_C2_LOC] & 1) << 10 | (f[X86F::X87FLAG_C3_LOC] & 1) << 14 | (f[X86F::X87FLAG_IE_LOC] & 1));
  if (regs) {
    memcpy(x.r, S.mm, sizeof x.r);
  }
}
inline void X87Store(Thread* T, const B4SX87& x, bool regs) {
  auto& S = State(T);
  uint8_t* f = S.flags;
  S.FCW = x.fcw;
  S.AbridgedFTW = x.ftw;
  f[X86F::X87FLAG_TOP_LOC] = (x.fsw >> 11) & 7;
  f[X86F::X87FLAG_C0_LOC] = (x.fsw >> 8) & 1;
  f[X86F::X87FLAG_C1_LOC] = (x.fsw >> 9) & 1;
  f[X86F::X87FLAG_C2_LOC] = (x.fsw >> 10) & 1;
  f[X86F::X87FLAG_C3_LOC] = (x.fsw >> 14) & 1;
  f[X86F::X87FLAG_IE_LOC] = x.fsw & 1;
  if (regs) {
    memcpy(S.mm, x.r, sizeof x.r);
  }
}
// What HandleCallback's guest code returns to (cpu_fex.cpp g_cbret, the 0F 3E callback-return marker).
inline uint64_t CallbackMarker(Thread* T) {
  return T->CurrentFrame->Pointers.ThunkCallbackRet;
}
// Runs guest code at target until it returns to the callback-return marker HandleCallback pushes
// (rsp - 16; the marker at the new rsp); afterwards rsp is the callee's after its ret, plus 8.
inline void RunCallback(Thread* T, uint64_t target) {
  T->CTX->HandleCallback(T, target);
}
inline uint64_t ReadFPCR() {
  uint64_t v;
  __asm__ volatile("mrs %0, fpcr" : "=r"(v));
  return v;
}
inline void WriteFPCR(uint64_t v) {
  __asm__ volatile("msr fpcr, %0" : : "r"(v));
}
inline void Message(int error, const char* text) {
  __android_log_write(error ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, "B4S/recomp", text);
  fprintf(error ? stderr : stdout, "[%s] [recomp  ] %s\n", error ? "ERROR" : "INFO ", text);
}
} // namespace backend
#endif

namespace {

using backend::Thread;

constexpr uint32_t kTrampSize = 16;
constexpr uint32_t kTrampRet = 11;       // the trampoline's ret, right after the syscall
constexpr uint64_t kStackArgsCopied = 8; // as cpu_fex.cpp: SysV stack words passed on beyond x6/x7
constexpr uint32_t kMaxDepth = 2048;     // native activations entered from FEX, nested, per thread
constexpr uint32_t kMaxEntries = B4S_RECOMP_ENTRY_MASK + 1;
// An escape resumed under FEX starts through the helper below the guest's red zone: HandleCallback's marker
// at rsp - kEscapeGap, the escape address at rsp - kEscapeGap + 8, the 128-byte red zone untouched.
constexpr uint64_t kEscapeGap = 0x100;
constexpr uint32_t kHelperEscape = 0; // offset of the escape helper in the helper page

void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Log(const char* fmt, ...) {
  char text[1024];
  va_list args;
  va_start(args, fmt);
  vsnprintf(text, sizeof text, fmt, args);
  va_end(args);
  backend::Message(0, text);
}
void Warn(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Warn(const char* fmt, ...) {
  char text[1024];
  va_list args;
  va_start(args, fmt);
  vsnprintf(text, sizeof text, fmt, args);
  va_end(args);
  backend::Message(1, text);
}
[[noreturn]] void Fatal(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
[[noreturn]] void Fatal(const char* fmt, ...) {
  char text[1024];
  va_list args;
  va_start(args, fmt);
  vsnprintf(text, sizeof text, fmt, args);
  va_end(args);
  backend::Message(1, text);
  fflush(stdout);
  fflush(stderr);
  abort();
}

struct Entry {
  uint64_t guest; // the function's guest (= host) address
  B4SRecompFn fn; // the chosen version (original or variant); nullptr = none matches the image: FEX
  uint64_t tramp; // its trampoline; 0 when its entry is not patched
  uint32_t size;  // bytes hashed (b4s_recomp_src or the variant), 0 when unknown
  uint32_t fnv1a;
  bool checked;   // the hash was compared with the loaded image already (variant choice)
  const char* variant; // the chosen variant's label, nullptr for the original
  bool cave;           // left to FEX: its patched bytes jump into patch code outside it (LeaveCaveJumpersToFex)
  // B4S, 2026-12-08 (JumpIntoBody): its x86 code starts with push rbp ; mov rbp, rsp, then pushes and sub rsp, imm,
  // and frame = rbp - rsp after that prologue (read before the entry patches).
  bool fp;
  uint32_t frame;
  std::atomic<uint32_t> odd_returns;
  std::atomic<uint32_t> inbody; // B4S, 2026-12-08: native jumps into its own body (JumpIntoBody; the first is logged)
};

struct MapSlot {
  uint64_t key; // guest address, 0 = empty
  B4SRecompFn fn;
};

struct Range {
  uint64_t lo, hi;
  int prot;
};

// Set up once by b4s_recomp_bridge_load_table, before any guest code runs; read-only afterwards.
struct Module {
  std::string what;
  Entry* entries = nullptr;
  uint32_t count = 0;
  MapSlot* map = nullptr;
  uint64_t mask = 0;
  int shift = 64;
  uint64_t image = 0, image_size = 0;
  std::vector<Range> mappings; // the image's mappings and their protection when the module was loaded
  uint64_t tramp_lo = 0, tramp_hi = 0;
  uint64_t helper = 0; // guest-code helper page (the escape start)
  uintptr_t text_lo = 0, text_hi = 0;
  // B4S, 2026-12-11 (JOBGUARD): the veneer pages LoadModule reserved right after the module (b4s_recomp_bridge_wrap
  // takes one per wrapped function from veneer_next on); both 0 when the module was loaded without them.
  uintptr_t veneer_next = 0, veneer_hi = 0;
  size_t page = 4096;
  unsigned abi = 0;
  bool x87 = false;    // ABI 2: contexts carry the x87 state
  bool resume = false; // ABI 3: escapes resume under FEX (B4S_RECOMP_ESCAPE=fatal, or older modules: they stop)
  bool inbody = true;  // B4S, 2026-12-08: jumps into a function's own body run as escapes (B4S_RECOMP_INBODY=0: not)
} g;

// Per-thread counters for the 10 s report (one writer, read racily), never freed: the reporter may
// still read a thread's counters after it ended.
struct Counters {
  std::atomic<uint64_t> entries, native_calls, hle_calls, fex_calls, max_depth, escapes, stranded;
};
// "never returned" warnings so far. B4S, 2026-12-08: the first kStrandedPerThread of each thread are logged, up to
// kStrandedLogged in all (before: the first 8 of the process, which named only the decodeProc threads).
std::atomic<uint32_t> g_stranded_logged;
constexpr uint32_t kStrandedPerThread = 4, kStrandedLogged = 32;
constexpr size_t kCountedThreads = 1024;
std::atomic<Counters*> g_counters[kCountedThreads];
std::atomic<uint32_t> g_counted {0};
Counters g_shared_counters; // threads past kCountedThreads (counts may get lost there)
inline void Bump(std::atomic<uint64_t>& v) {
  v.store(v.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

std::atomic<uint64_t> g_unaligned, g_unaligned_pc; // SIGBUS emulations in native code (cpu_fex.cpp OnSigbus)

bool g_stats; // B4S_RECOMP_STATS=1
std::atomic<uint64_t>* g_entry_counts;
std::mutex g_fex_targets_mutex;
std::unordered_map<uint64_t, uint64_t> g_fex_targets, g_escape_sites; // under g_fex_targets_mutex

// The linked modules' function exports the game imports (libc.prx with native_libc), from the boot file's
// binding table: for names in the reports, and for HostRoutes.
struct Export {
  uint64_t addr;
  std::string label; // symbol name (runtime_symbol), else NID#library
};
std::vector<Export> g_exports; // sorted by address

// B4S_RECOMP_HOST_LIBC (default on): native calls to libc.prx's string and memory functions run the host's
// libc through the HLE call path instead of the guest's libc under FEX (same C semantics; guest pointers are
// host pointers). FEX-run code keeps calling the guest's. memcpy is memmove: the guest's copies forward, so
// an overlapping caller must not break.
uint64_t HostMemcpy(void* d, const void* s, size_t n) {
  return reinterpret_cast<uintptr_t>(memmove(d, s, n));
}
uint64_t HostMemmove(void* d, const void* s, size_t n) {
  return reinterpret_cast<uintptr_t>(memmove(d, s, n));
}
uint64_t HostMemset(void* d, int c, size_t n) {
  return reinterpret_cast<uintptr_t>(memset(d, c, n));
}
int HostMemcmp(const void* a, const void* b, size_t n) {
  return memcmp(a, b, n);
}
uint64_t HostMemchr(const void* s, int c, size_t n) {
  return reinterpret_cast<uintptr_t>(memchr(s, c, n));
}
uint64_t HostStrlen(const char* s) {
  return strlen(s);
}
uint64_t HostStrnlen(const char* s, size_t n) {
  return strnlen(s, n);
}
int HostStrcmp(const char* a, const char* b) {
  return strcmp(a, b);
}
int HostStrncmp(const char* a, const char* b, size_t n) {
  return strncmp(a, b, n);
}
int HostStrcasecmp(const char* a, const char* b) {
  return strcasecmp(a, b);
}
int HostStrncasecmp(const char* a, const char* b, size_t n) {
  return strncasecmp(a, b, n);
}
uint64_t HostStrchr(const char* s, int c) {
  return reinterpret_cast<uintptr_t>(strchr(s, c));
}
uint64_t HostStrrchr(const char* s, int c) {
  return reinterpret_cast<uintptr_t>(strrchr(s, c));
}
uint64_t HostStrstr(const char* s, const char* t) {
  return reinterpret_cast<uintptr_t>(strstr(s, t));
}
uint64_t HostStrcpy(char* d, const char* s) {
  return reinterpret_cast<uintptr_t>(strcpy(d, s));
}
uint64_t HostStrncpy(char* d, const char* s, size_t n) {
  return reinterpret_cast<uintptr_t>(strncpy(d, s, n));
}
uint64_t HostStrcat(char* d, const char* s) {
  return reinterpret_cast<uintptr_t>(strcat(d, s));
}
uint64_t HostStrncat(char* d, const char* s, size_t n) {
  return reinterpret_cast<uintptr_t>(strncat(d, s, n));
}
const struct {
  const char* name;
  const void* fn;
} kHostLibc[] = {
  {"memcpy", reinterpret_cast<const void*>(HostMemcpy)},   {"memmove", reinterpret_cast<const void*>(HostMemmove)},
  {"memset", reinterpret_cast<const void*>(HostMemset)},   {"memcmp", reinterpret_cast<const void*>(HostMemcmp)},
  {"memchr", reinterpret_cast<const void*>(HostMemchr)},   {"strlen", reinterpret_cast<const void*>(HostStrlen)},
  {"strnlen", reinterpret_cast<const void*>(HostStrnlen)}, {"strcmp", reinterpret_cast<const void*>(HostStrcmp)},
  {"strncmp", reinterpret_cast<const void*>(HostStrncmp)}, {"strcasecmp", reinterpret_cast<const void*>(HostStrcasecmp)},
  {"strncasecmp", reinterpret_cast<const void*>(HostStrncasecmp)}, {"strchr", reinterpret_cast<const void*>(HostStrchr)},
  {"strrchr", reinterpret_cast<const void*>(HostStrrchr)}, {"strstr", reinterpret_cast<const void*>(HostStrstr)},
  {"strcpy", reinterpret_cast<const void*>(HostStrcpy)},   {"strncpy", reinterpret_cast<const void*>(HostStrncpy)},
  {"strcat", reinterpret_cast<const void*>(HostStrcat)},   {"strncat", reinterpret_cast<const void*>(HostStrncat)},
};
struct HostRoute {
  uint64_t addr; // the guest function
  uint32_t index; // an HLE stub index of its own (counts, the current-import record), never run
  const void* fn;
};
std::vector<HostRoute> g_host_routes; // sorted by address

const HostRoute* FindRoute(uint64_t address) {
  const auto it = std::lower_bound(g_host_routes.begin(), g_host_routes.end(), address,
                                   [](const HostRoute& r, uint64_t a) { return r.addr < a; });
  return it != g_host_routes.end() && it->addr == address ? &*it : nullptr;
}

const char* ExportName(uint64_t address) {
  const auto it = std::lower_bound(g_exports.begin(), g_exports.end(), address,
                                   [](const Export& e, uint64_t a) { return e.addr < a; });
  return it != g_exports.end() && it->addr == address ? it->label.c_str() : nullptr;
}

// What a b4s_recomp_call target is, cached per thread (direct-mapped by address). kInBody (B4S, 2026-12-08): an
// address inside a recompiled function other than its entry; index is that entry (JumpIntoBody).
enum : uint8_t { kUnknown, kNative, kHle, kGuest, kInBody };
struct CallCache {
  uint64_t target;
  uint64_t resolved; // kGuest: where FEX starts (a PLT stub's destination)
  B4SRecompFn native;
  const void* hle;
  uint32_t index;
  uint8_t kind;
};
constexpr uint32_t kCacheSize = 256;

struct BridgeThread {
  Thread* T;          // this thread's guest CPU, set at every entry from FEX
  Counters* counters;
  uint32_t depth;     // native activations entered from FEX, nested
  // The innermost native activation entered from FEX that has not returned: its guest rsp at the entry
  // (0: none) and image offset; stranded_level: the depth of the last one found stranded (EnterFromGuest).
  uint64_t live_sp, live_fn;
  uint32_t stranded_level;
  // B4S, 2026-12-08: what the innermost live activation handed to FEX (CallGuest's target or an escape's
  // address) and the guest return address of that handoff, 0 while it runs natively: what FEX was running
  // when an activation is found stranded. stranded_logged: this thread's "never returned" warnings so far.
  uint64_t fex_target, fex_return;
  uint32_t stranded_logged;
  CallCache cache[kCacheSize];
};
thread_local BridgeThread tl_bridge;

void RegisterThread(BridgeThread& bt) {
  const uint32_t slot = g_counted.fetch_add(1, std::memory_order_relaxed);
  if (slot < kCountedThreads) {
    bt.counters = new Counters {};
    g_counters[slot].store(bt.counters, std::memory_order_release);
  } else {
    bt.counters = &g_shared_counters;
  }
}

inline B4SRecompFn Lookup(uint64_t address) {
  const MapSlot* map = g.map;
  if (!map) {
    return nullptr;
  }
  for (uint64_t i = (address * 0x9E3779B97F4A7C15ull) >> g.shift;; i = (i + 1) & g.mask) {
    if (map[i].key == address) {
      return map[i].fn;
    }
    if (!map[i].key) {
      return nullptr;
    }
  }
}

// A function whose bytes differ from what it was lifted from runs under FEX: b4s_recomp_call must not find
// its recompiled copy either (the key stays, so probing for the others is unchanged).
void Unmap(uint64_t address) {
  MapSlot* map = g.map;
  if (!map) {
    return;
  }
  for (uint64_t i = (address * 0x9E3779B97F4A7C15ull) >> g.shift;; i = (i + 1) & g.mask) {
    if (map[i].key == address) {
      map[i].fn = nullptr;
      return;
    }
    if (!map[i].key) {
      return;
    }
  }
}

// [address, address + bytes) inside one readable mapping of the image?
bool Readable(uint64_t address, uint64_t bytes) {
  for (const Range& r : g.mappings) {
    if (address >= r.lo && address < r.hi && bytes <= r.hi - address) {
      return (r.prot & PROT_READ) != 0;
    }
  }
  return false;
}

uint32_t Fnv1a(uint64_t address, uint32_t size) {
  const auto* p = reinterpret_cast<const uint8_t*>(address);
  uint32_t h = 0x811C9DC5u;
  for (uint32_t i = 0; i < size; ++i) {
    h = (h ^ p[i]) * 0x01000193u;
  }
  return h;
}

// x86 MXCSR rounding control and FTZ in an FPCR, as FEX's SetRoundingMode does (RC 01 = down and
// 10 = up are the other way round in FPCR.RMode; DAZ has no place without FEAT_AFP).
inline uint64_t FpcrFor(uint64_t fpcr, uint32_t mxcsr) {
  const uint32_t rc = (mxcsr >> 13) & 3;
  const uint64_t rmode = ((rc & 1) << 1) | (rc >> 1);
  return (fpcr & ~((uint64_t(3) << 22) | (uint64_t(1) << 24))) | (rmode << 22) | (uint64_t((mxcsr >> 15) & 1) << 24);
}

// The FEX state from c (exits to FEX). FEX keeps the rounding mode in FPCR while guest code runs.
void ToGuest(Thread* T, const B4SRecompCtx& c) {
  memcpy(backend::Gregs(T), c.gpr, sizeof c.gpr);
  backend::SetFlags(T, uint32_t(c.rflags));
  backend::SetVectors(T, c.ymm);
  const uint32_t mxcsr = c.mxcsr & 0xFFC0; // FEX keeps no exception flags (ldmxcsr masks them too)
  backend::Mxcsr(T) = mxcsr;
  const uint64_t fpcr = backend::ReadFPCR(), want = FpcrFor(fpcr, mxcsr);
  if (want != fpcr) {
    backend::WriteFPCR(want);
  }
  backend::FsBase(T) = c.fs_base;
  if (g.x87) { // control, status and tags always (a few bytes), the registers only while something is on the stack
    backend::X87Store(T, c.x87, c.x87.ftw != 0);
  }
}

// c from the FEX state (returns from FEX); rsp is the caller's business.
void FromGuest(Thread* T, B4SRecompCtx& c) {
  memcpy(c.gpr, backend::Gregs(T), sizeof c.gpr);
  c.rflags = backend::Flags(T);
  backend::Vectors(T, c.ymm);
  c.mxcsr = backend::Mxcsr(T);
  c.fs_base = backend::FsBase(T);
  if (g.x87) {
    backend::X87Load(T, c.x87, backend::X87Tags(T) != 0);
  }
}

// A fresh context's x87 state (FNINIT): what an ABI 1 module sees, and an ABI 2 one before the first copy.
inline void X87Reset(B4SX87& x) {
  memset(&x, 0, sizeof x);
  x.fcw = 0x037F;
}

// The entry whose bytes hold a (its hashed size, else up to the next entry), or nullptr.
Entry* Containing(uint64_t a) {
  uint32_t lo = 0, hi = g.count;
  while (lo < hi) {
    const uint32_t mid = (lo + hi) / 2;
    if (g.entries[mid].guest <= a) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  if (!lo) {
    return nullptr;
  }
  Entry& e = g.entries[lo - 1];
  const uint64_t end = e.size ? e.guest + e.size : lo < g.count ? g.entries[lo].guest : e.guest;
  return a < end ? &e : nullptr;
}

const CallCache& Classify(BridgeThread& bt, uint64_t target) {
  CallCache& e = bt.cache[(target >> 4) & (kCacheSize - 1)];
  if (e.target == target && e.kind != kUnknown) {
    return e;
  }
  CallCache r {target, target, nullptr, nullptr, 0, kGuest};
  uint64_t t = target;
  for (int hop = 0; hop < 4; ++hop) {
    // A libc.prx string/memory function runs the host's libc, even where the module has a recompiled copy
    // (the lifter now lifts the linked modules too): the host's is the optimized one.
    if (const HostRoute* route = FindRoute(t)) {
      r.kind = kHle;
      r.hle = route->fn;
      r.index = route->index;
      break;
    }
    if (B4SRecompFn fn = Lookup(t)) {
      r.kind = kNative;
      r.native = fn;
      break;
    }
    uint32_t index;
    const void* fn;
    const char* name;
    if (b4s_cpu_hle_stub_info(t, &index, &fn, &name)) {
      r.kind = kHle;
      r.hle = fn;
      r.index = index;
      break;
    }
    // A PLT stub, jmp [rip+disp32]: its slot holds what the loader resolved the import to.
    const auto* code = reinterpret_cast<const uint8_t*>(t);
    if (!Readable(t, 6) || code[0] != 0xFF || code[1] != 0x25) {
      break;
    }
    int32_t disp;
    memcpy(&disp, code + 2, 4);
    const uint64_t slot = t + 6 + int64_t(disp);
    if (!Readable(slot, 8)) {
      break;
    }
    memcpy(&t, reinterpret_cast<const void*>(slot), 8);
    r.resolved = t;
  }
  // B4S, 2026-12-08: guest code inside the lifted bytes of a function that runs natively (sizes from b4s_recomp_src),
  // not at its entry: a jump the module took for a tail call, from that function itself (JumpIntoBody).
  if (r.kind == kGuest && g.inbody) {
    if (const Entry* f = Containing(r.resolved); f && f->fn && f->size && f->guest != r.resolved) {
      r.kind = kInBody;
      r.index = uint32_t(f - g.entries);
    }
  }
  e = r;
  return e;
}

// An HLE import from native code: what HandleSyscall does for the stub, without the syscall.
void CallHle(BridgeThread& bt, B4SRecompCtx* c, const CallCache& k) {
  const uint64_t sp = c->gpr[B4S_RSP];
  const auto* stack = reinterpret_cast<const uint64_t*>(sp + 8); // past the return address
  const uint64_t gpr[8] = {c->gpr[B4S_RDI], c->gpr[B4S_RSI], c->gpr[B4S_RDX], c->gpr[B4S_RCX],
                           c->gpr[B4S_R8],  c->gpr[B4S_R9],  stack[0],         stack[1]};
  alignas(16) uint64_t vec[8][2];
  for (int i = 0; i < 8; ++i) {
    vec[i][0] = c->ymm[i].u64[0];
    vec[i][1] = c->ymm[i].u64[1];
  }
  alignas(16) uint64_t ret[6];
  // A guest call made by the host function (b4s_guest_call, nested) continues below this rsp, so it
  // stays clear of the live frames; the FEX state is rewritten from c at the next exit anyway.
  backend::Gregs(bt.T)[B4S_RSP] = sp;
  B4SHleScope scope;
  b4s_cpu_hle_begin(k.index, stack[-1], &scope);
  b4s_recomp_host_call(k.hle, gpr, vec, stack + 2, kStackArgsCopied, ret);
  b4s_cpu_hle_end(&scope);
  c->gpr[B4S_RAX] = ret[0];
  c->gpr[B4S_RDX] = ret[1];
  c->ymm[0].u64[0] = ret[2];
  c->ymm[0].u64[1] = ret[3];
  c->ymm[1].u64[0] = ret[4];
  c->ymm[1].u64[1] = ret[5];
  c->gpr[B4S_RSP] = sp + 8;            // the stub's ret
  c->fs_base = backend::FsBase(bt.T); // the host function may have set the thread's TLS base
  Bump(bt.counters->hle_calls);
}

// Guest code that is not recompiled: FEX runs it until it returns to c's caller frame.
void CallGuest(BridgeThread& bt, B4SRecompCtx* c, uint64_t target) {
  Thread* T = bt.T;
  const uint64_t sp = c->gpr[B4S_RSP];
  auto* slot = reinterpret_cast<uint64_t*>(sp);
  const uint64_t return_address = *slot;
  const uint64_t callret = backend::CallRetSp(T);
  ToGuest(T, *c);
  backend::Gregs(T)[B4S_RSP] = sp + 16; // HandleCallback pushes 16 bytes: the callee starts at rsp = sp, [sp] = the marker
  Bump(bt.counters->fex_calls);
  if (g_stats) {
    std::lock_guard lock(g_fex_targets_mutex);
    ++g_fex_targets[target];
  }
  const uint64_t outer_fn = b4s_recomp_native_fn;
  const uint64_t outer_target = bt.fex_target, outer_return = bt.fex_return;
  b4s_recomp_native_fn = 0;
  bt.fex_target = target;
  bt.fex_return = return_address;
  backend::RunCallback(T, target);
  bt.fex_target = outer_target;
  bt.fex_return = outer_return;
  b4s_recomp_native_fn = outer_fn;
  FromGuest(T, *c);
  c->gpr[B4S_RSP] = backend::Gregs(T)[B4S_RSP] - 8; // CallbackReturn adds 8 after the ret: back to x86's rsp
  *slot = return_address;                          // x86 leaves the return address there, not the marker
  backend::CallRetSp(T) = callret;                 // FEX's call-ret stack pointer as the outer syscall left it
}

// An escape: FEX runs from rip with c's state until the escaping function returns, i.e. pops the
// callback-return marker put in place of its return address at [escape_rsp]. FEX has to start at rip with
// rsp exactly c's, but HandleCallback pushes the marker 16 bytes below the rsp it is given and starts at its
// target: the target is the helper
//     lea rsp, [rsp + 0x100] ; jmp qword ptr [rsp - 0xF8]
// with the marker and the escape address placed below the guest's red zone (kEscapeGap).
void ResumeInGuest(BridgeThread& bt, B4SRecompCtx* c, uint64_t rip, uint64_t escape_rsp) {
  Thread* T = bt.T;
  const uint64_t sp = c->gpr[B4S_RSP];
  auto* slot = reinterpret_cast<uint64_t*>(escape_rsp);
  const uint64_t return_address = *slot;
  const uint64_t callret = backend::CallRetSp(T);
  *slot = backend::CallbackMarker(T);
  memcpy(reinterpret_cast<void*>(sp - kEscapeGap + 8), &rip, 8); // where the helper's jmp reads it
  ToGuest(T, *c);
  backend::Gregs(T)[B4S_RSP] = sp - kEscapeGap + 16; // HandleCallback: rsp - 16 = sp - kEscapeGap, the marker there
  const uint64_t outer_fn = b4s_recomp_native_fn;
  const uint64_t outer_target = bt.fex_target, outer_return = bt.fex_return;
  b4s_recomp_native_fn = 0;
  bt.fex_target = rip;
  bt.fex_return = return_address;
  backend::RunCallback(T, g.helper + kHelperEscape);
  bt.fex_target = outer_target;
  bt.fex_return = outer_return;
  b4s_recomp_native_fn = outer_fn;
  FromGuest(T, *c);
  c->gpr[B4S_RSP] = backend::Gregs(T)[B4S_RSP] - 8; // as after the function's own ret (any ret imm16 included)
  c->rip = return_address;
  *slot = return_address;
  backend::CallRetSp(T) = callret;
}

// B4S, 2026-12-08 (docs/research/crash-decodeproc-2026-12-08.md): native code jumped into the middle of recompiled
// function f. In all6c only an indirect jump the module took for a tail call does that: the jump tables the lifter
// could not resolve (9 jumps in 5 functions: the GUI file parser 0xd84090 that every GUI file load runs, 0x3452e0,
// 0x554c60, 0x5625a0 and libc's demangler 0x158e9e0). f's frame is still on the stack, so the marker CallGuest puts
// at [rsp] (a local) is never popped: FEX runs the rest of f, returns into its callers' code and never comes back to
// the bridge, one native activation stranded per jump until the nesting limit stops the game.
// Instead FEX runs the rest of f as an escape that ends where f returns. That needs f's return address: all five
// keep a frame pointer (Entry::fp; rbp written nowhere but the prologue and the epilogue), so while their frame is
// live rsp = rbp - Entry::frame, and the return address is at rbp + 8. [rsp] cannot tell a jump from a call: in a
// live frame it may hold a stale return address from an earlier callee.
// Anything else goes to CallGuest as before (logged once per function): right for a call or a real tail call into
// f's bytes and for a function without a frame (the return address at [rsp]); if it was a jump inside f after all,
// the "never returned" check names it. B4S_RECOMP_INBODY=0 turns this off (Classify then never returns kInBody).
void JumpIntoBody(BridgeThread& bt, B4SRecompCtx* c, uint64_t target, Entry& f) {
  const uint64_t sp = c->gpr[B4S_RSP], fp = c->gpr[B4S_RBP];
  const char* why = nullptr;
  if (!g.resume) {
    why = "escapes do not resume (B4S_RECOMP_ESCAPE=fatal, or a module before ABI 3)";
  } else if (!f.fp) {
    why = "it does not start with push rbp ; mov rbp, rsp";
  } else if (fp - sp != f.frame) { // also rbp below rsp (wraps)
    why = "rbp - rsp is not its prologue's frame (a call or tail call into its bytes, or a frame grown in the body)";
  } else if (const uint64_t ret = *reinterpret_cast<const uint64_t*>(fp + 8);
             ret - g.image >= g.image_size && ret != backend::CallbackMarker(bt.T)) {
    // Guest code returns into the image or to a host call's marker. Not ProtAt's PROT_EXEC: FEX runs the image from
    // memory it need not map executable (bridge_test/fex maps it read-write).
    why = "rbp + 8 holds no return address";
  }
  const bool first = !f.inbody.fetch_add(1, std::memory_order_relaxed);
  if (why) {
    if (first) {
      Log("recomp: native code jumped into the body of image offset 0x%llx (to 0x%llx), but %s: FEX runs it from there "
          "as a call",
          (unsigned long long)(f.guest - g.image), (unsigned long long)(target - g.image), why);
    }
    CallGuest(bt, c, target);
    return;
  }
  if (first) {
    Log("recomp: image offset 0x%llx jumps into its own body (to 0x%llx: a jump the module took for a tail call, e.g. a "
        "jump table it could not resolve): FEX runs the rest of the function, up to its return, as an escape",
        (unsigned long long)(f.guest - g.image), (unsigned long long)(target - g.image));
  }
  Bump(bt.counters->escapes);
  if (g_stats) {
    std::lock_guard lock(g_fex_targets_mutex);
    ++g_escape_sites[target];
  }
  c->rip = target;
  c->escape_rsp = 0;
  ResumeInGuest(bt, c, target, fp + 8);
}

// A native function started by b4s_recomp_call (the caller pushed the return address). The dispatch is the
// hot path of native code (every indirect call and import): the other kinds of target stay out of line.
__attribute__((always_inline)) inline void RunNative(BridgeThread& bt, B4SRecompCtx* c, B4SRecompFn fn) {
  Bump(bt.counters->native_calls);
  fn(c);
}

// FEX-run code called recompiled function k (its trampoline trapped). The FEX state: rsp after the
// trampoline's three pushes, r11 = rflags and rcx = the next rip (from syscall), eax = tag | k.
void EnterFromGuest(Thread* T, uint32_t k) {
  if (k >= g.count || !g.entries[k].tramp) {
    Fatal("recomp: entry %u from FEX, but no such patched function (%u in the module)", k, g.count);
  }
  Entry& e = g.entries[k];
  BridgeThread& bt = tl_bridge;
  bt.T = T;
  if (!bt.counters) [[unlikely]] {
    RegisterThread(bt);
#ifndef B4S_RECOMP_BRIDGE_TEST
    static std::once_flag probed; // every FEX thread keeps its state the same way: found out once
    std::call_once(probed, [T] {
      backend::ProbeVectorLayout(T);
      backend::ProbeFlags(T);
      Log("recomp: FEX keeps ymm %s; flags %s",
          backend::g_vector_layout == 1   ? "as xmm + upper halves: plain copies"
          : backend::g_vector_layout == 2 ? "as 256-bit registers: plain copies"
                                          : "in an unknown layout: FEX's accessors",
          backend::g_flags_inline == 1 ? "converted inline (checked against FEX's accessors)" : "through FEX's accessors");
    });
#endif
  }
  uint64_t* gr = backend::Gregs(T);
  const uint64_t sp = gr[B4S_RSP];
  const auto* pushed = reinterpret_cast<const uint64_t*>(sp); // r11, rcx, rax
  const uint64_t entry_sp = sp + 24;
  const uint64_t return_address = *reinterpret_cast<const uint64_t*>(entry_sp);

  alignas(64) B4SRecompCtx c;
  memcpy(c.gpr, gr, sizeof c.gpr);
  c.gpr[B4S_R11] = pushed[0];
  c.gpr[B4S_RCX] = pushed[1];
  c.gpr[B4S_RAX] = pushed[2];
  c.gpr[B4S_RSP] = entry_sp;
  c.rip = e.guest;
  c.rflags = gr[B4S_R11]; // syscall put rflags there; push/mov before it change no flags
  c.mxcsr = backend::Mxcsr(T);
  c.pad0 = 0;
  c.fs_base = backend::FsBase(T);
  c.runtime = &bt;
  c.escape_rsp = 0;
  memset(c.reserved, 0, sizeof c.reserved);
  backend::Vectors(T, c.ymm);
  if (g.x87) {
    backend::X87Load(T, c.x87, backend::X87Tags(T) != 0);
  } else {
    X87Reset(c.x87);
  }

  if (++bt.depth > kMaxDepth) [[unlikely]] {
    Fatal("recomp: %u nested native activations on one thread (image offset 0x%llx): runaway recursion between native "
          "code and FEX, or native code FEX never returned to (see the \"never returned\" warnings)",
          bt.depth, (unsigned long long)(e.guest - g.image));
  }
  Counters& n = *bt.counters;
  Bump(n.entries);
  if (bt.depth > n.max_depth.load(std::memory_order_relaxed)) {
    n.max_depth.store(bt.depth, std::memory_order_relaxed);
  }
  if (g_stats) {
    g_entry_counts[k].fetch_add(1, std::memory_order_relaxed);
  }
  // A nested entry's return address is always below the entry rsp of the activation it nests in (one guest
  // stack per thread). One at or above it means FEX runs code outside that activation's frames: its function
  // left through guest code that never came back to the bridge, and its host frames and its depth stay until
  // the thread ends (docs/research/crash-evm014.md). Counted once per such activation (its depth level stays
  // taken), and the first few are named.
  const uint64_t outer_sp = bt.live_sp, outer_live_fn = bt.live_fn;
  const uint64_t outer_target = bt.fex_target, outer_return = bt.fex_return;
  if (outer_sp && entry_sp >= outer_sp && bt.depth - 1 != bt.stranded_level) [[unlikely]] {
    bt.stranded_level = bt.depth - 1;
    Bump(n.stranded);
    // B4S, 2026-12-08: the first few of every thread, and what the stranded activation handed to FEX.
    if (bt.stranded_logged < kStrandedPerThread && g_stranded_logged.fetch_add(1, std::memory_order_relaxed) < kStrandedLogged) {
      ++bt.stranded_logged;
      char thread[32] = "?";
      pthread_getname_np(pthread_self(), thread, sizeof thread);
      const auto off = [](uint64_t a) { return (unsigned long long)(a - g.image < g.image_size ? a - g.image : a); };
      const auto in = [](uint64_t a) { return a - g.image < g.image_size ? "image offset " : "guest address "; };
      Warn("recomp: native code entered at image offset 0x%llx (guest rsp 0x%llx) never returned to the bridge: FEX "
           "runs code at or above its frame (the next entry is image offset 0x%llx at rsp 0x%llx; thread %s, %u "
           "activations deep; it handed FEX %s0x%llx with return address %s0x%llx). Its host frames stay until the "
           "thread ends; most likely guest code jumped out of that function (a patch's code cave, or a jump the module "
           "took for a tail call)",
           (unsigned long long)outer_live_fn, (unsigned long long)outer_sp, (unsigned long long)(e.guest - g.image),
           (unsigned long long)entry_sp, thread, bt.depth, in(outer_target), off(outer_target), in(outer_return),
           off(outer_return));
    }
  }
  bt.live_sp = entry_sp;
  bt.live_fn = e.guest - g.image;
  bt.fex_target = bt.fex_return = 0;
  const uint64_t outer_fn = b4s_recomp_native_fn;
  b4s_recomp_native_fn = e.guest - g.image;
  e.fn(&c);
  b4s_recomp_native_fn = outer_fn;
  bt.live_sp = outer_sp;
  bt.live_fn = outer_live_fn;
  bt.fex_target = outer_target;
  bt.fex_return = outer_return;
  --bt.depth;

  ToGuest(T, c);
  if (c.gpr[B4S_RSP] == entry_sp + 8) [[likely]] {
    gr[B4S_RSP] = entry_sp; // the trampoline's ret pops the return address (still in guest memory)
    backend::Rip(T) = e.tramp + kTrampRet;
  } else {
    // A callee-pops return (ret imm16) or a contract break: continue at the return address directly
    // (FEX's call-ret stack keeps one stale entry; its returns check their targets).
    backend::Rip(T) = return_address;
    if (!e.odd_returns.fetch_add(1, std::memory_order_relaxed)) {
      Warn("recomp: image offset 0x%llx returned with rsp %+lld from its entry (expected +8)",
           (unsigned long long)(e.guest - g.image), (long long)(c.gpr[B4S_RSP] - entry_sp));
    }
  }
}

// ---- loading ----

std::vector<Range> ImageMappings(uint64_t lo, uint64_t hi) {
  std::vector<Range> out;
  FILE* f = fopen("/proc/self/maps", "re");
  if (!f) {
    return out;
  }
  char line[512];
  while (fgets(line, sizeof line, f)) {
    unsigned long long a, b;
    char perms[8];
    if (sscanf(line, "%llx-%llx %7s", &a, &b, perms) != 3 || b <= lo || a >= hi) {
      continue;
    }
    const int prot = (perms[0] == 'r' ? PROT_READ : 0) | (perms[1] == 'w' ? PROT_WRITE : 0) | (perms[2] == 'x' ? PROT_EXEC : 0);
    out.push_back({std::max<uint64_t>(a, lo), std::min<uint64_t>(b, hi), prot});
  }
  fclose(f);
  return out;
}

int ProtAt(uint64_t address) {
  for (const Range& r : g.mappings) {
    if (address >= r.lo && address < r.hi) {
      return r.prot;
    }
  }
  return -1;
}

struct TextFind {
  uintptr_t pc, lo, hi;
};
int FindText(struct dl_phdr_info* info, size_t, void* data) {
  auto* t = static_cast<TextFind*>(data);
  uintptr_t lo = UINTPTR_MAX, hi = 0;
  bool hit = false;
  for (int i = 0; i < info->dlpi_phnum; ++i) {
    const auto& ph = info->dlpi_phdr[i];
    if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_X)) {
      continue;
    }
    const uintptr_t a = info->dlpi_addr + ph.p_vaddr, b = a + ph.p_memsz;
    lo = std::min(lo, a);
    hi = std::max(hi, b);
    hit = hit || (t->pc >= a && t->pc < b);
  }
  if (!hit) {
    return 0;
  }
  t->lo = lo;
  t->hi = hi;
  return 1;
}

// B4S_RECOMP_FUNCS: unset or "all" = every function of the module, "none" = no entry patches (the
// module is loaded and checked, FEX runs everything), else a file of image offsets (hex, one per line,
// "#" comments). selected is sorted; returns false for "all".
bool Selection(std::vector<uint64_t>& selected) {
  const char* choice = getenv("B4S_RECOMP_FUNCS");
  if (!choice || !*choice || !strcmp(choice, "all")) {
    return false;
  }
  if (!strcmp(choice, "none")) {
    return true;
  }
  FILE* f = fopen(choice, "r");
  if (!f) {
    Warn("recomp: cannot read B4S_RECOMP_FUNCS=%s (%s): no entries are patched", choice, strerror(errno));
    return true;
  }
  char line[256];
  while (fgets(line, sizeof line, f)) {
    line[strcspn(line, "#\r\n")] = 0;
    char* end;
    const unsigned long long offset = strtoull(line, &end, 16);
    if (end != line) {
      selected.push_back(offset);
    }
  }
  fclose(f);
  std::sort(selected.begin(), selected.end());
  Log("recomp: B4S_RECOMP_FUNCS=%s: %zu image offsets", choice, selected.size());
  return true;
}

// The boot image file (BBPROBE5) the loader read: B4S_RECOMP_BOOT, else boot-linked.bin next to B4S_RECOMP
// (the app keeps both in /sdcard/B4S/boot/), else the loader's own argument (the adb binaries).
std::string BootPath() {
  if (const char* path = getenv("B4S_RECOMP_BOOT"); path && *path) {
    return path;
  }
  if (const char* module = getenv("B4S_RECOMP"); module && strrchr(module, '/')) {
    const std::string path = std::string(module, strrchr(module, '/') + 1) + "boot-linked.bin";
    if (access(path.c_str(), R_OK) == 0) {
      return path;
    }
  }
  std::string args;
  if (FILE* f = fopen("/proc/self/cmdline", "re")) {
    char buffer[4096];
    for (size_t n; (n = fread(buffer, 1, sizeof buffer, f)) > 0;) {
      args.append(buffer, n);
    }
    fclose(f);
  }
  bool first = true, skip = false;
  for (size_t at = 0; at < args.size(); at += strlen(args.c_str() + at) + 1) {
    const char* arg = args.c_str() + at;
    if (first || skip) {
      first = skip = false;
      continue;
    }
    if (arg[0] == '-') {
      skip = strcmp(arg, "--list-imports") && strcmp(arg, "--unlock-fps"); // the loader's options with a value
      continue;
    }
    return arg;
  }
  return "";
}

// g_exports from the boot file's native bindings (import index -> address in the image, kind 1 = function)
// and import names; symbol names through the runtime's NID table.
void LoadExports() {
  const std::string path = BootPath();
  FILE* f = path.empty() ? nullptr : fopen(path.c_str(), "rb");
  if (!f) {
    Log("recomp: no boot file (B4S_RECOMP_BOOT%s%s): calls into FEX are reported by address only, no host libc",
        path.empty() ? "" : " ", path.c_str());
    return;
  }
  uint64_t h[13] = {}; // size entry ns nr imports capabilities procparam tls[4] modules ; then bindings
  char magic[8] = {};
  bool ok = fread(magic, 1, 8, f) == 8 && !memcmp(magic, "BBPROBE5", 8) && fread(h, 8, 12, f) == 12;
  const uint64_t size = h[0], ns = h[2], imports = h[4], modules = h[11];
  ok = ok && size == g.image_size && ns <= 64 && imports <= 100000 && modules <= 16 && fseek(f, long(modules * 7 * 8), SEEK_CUR) == 0;
  uint64_t nb = 0;
  ok = ok && fread(&nb, 8, 1, f) == 1 && nb <= imports;
  std::vector<uint64_t> bindings(nb * 3);
  ok = ok && (!nb || fread(bindings.data(), 8, nb * 3, f) == nb * 3) && fseek(f, long(ns * 3 * 8), SEEK_CUR) == 0;
  std::vector<char> names(imports * 128);
  ok = ok && (!imports || fread(names.data(), 128, imports, f) == imports);
  fclose(f);
  if (!ok) {
    Warn("recomp: %s is not the boot file of the loaded image (BBPROBE5, image size 0x%llx): no export names, no host libc",
         path.c_str(), (unsigned long long)g.image_size);
    return;
  }
  for (uint64_t i = 0; i < nb; ++i) {
    const uint64_t index = bindings[i * 3], address = bindings[i * 3 + 1], kind = bindings[i * 3 + 2];
    if (kind != 1 || index >= imports || address >= size) {
      continue;
    }
    char* name = &names[index * 128];
    name[127] = 0;
    const char* symbol = runtime_symbol ? runtime_symbol(name) : nullptr;
    g_exports.push_back({g.image + address, symbol ? symbol : name});
  }
  std::sort(g_exports.begin(), g_exports.end(), [](const Export& a, const Export& b) { return a.addr < b.addr; });
  g_exports.erase(std::unique(g_exports.begin(), g_exports.end(), [](const Export& a, const Export& b) { return a.addr == b.addr; }),
                  g_exports.end());

  if (const char* host = getenv("B4S_RECOMP_HOST_LIBC"); host && host[0] == '0') {
    Log("recomp: %s: %zu native exports named; host libc off (B4S_RECOMP_HOST_LIBC=0)", path.c_str(), g_exports.size());
    return;
  }
  std::string routed;
  for (const Export& e : g_exports) {
    for (const auto& host : kHostLibc) {
      if (e.label != host.name) {
        continue;
      }
      uint32_t index;
      const void* fn;
      const char* name;
      const uint64_t stub = b4s_host_stub(host.fn, host.name);
      if (!stub || !b4s_cpu_hle_stub_info(stub, &index, &fn, &name)) {
        Warn("recomp: no HLE stub left for host %s", host.name);
        continue;
      }
      g_host_routes.push_back({e.addr, index, host.fn});
      routed += ' ';
      routed += host.name;
    }
  }
  std::sort(g_host_routes.begin(), g_host_routes.end(), [](const HostRoute& a, const HostRoute& b) { return a.addr < b.addr; });
  // A recompiled copy of a routed function (the lifter lifts the linked modules too) is not called through
  // b4s_recomp_call: its lookup slot keeps the key (probing) but loses the function, so Classify takes the
  // route. Its own entry from FEX and direct calls from other recompiled functions stay native.
  uint32_t replaced = 0;
  for (const HostRoute& route : g_host_routes) {
    for (uint64_t i = (route.addr * 0x9E3779B97F4A7C15ull) >> g.shift; g.map[i].key; i = (i + 1) & g.mask) {
      if (g.map[i].key == route.addr) {
        g.map[i].fn = nullptr;
        ++replaced;
        break;
      }
    }
  }
  Log("recomp: %s: %zu native exports named; native calls to%s run the host's libc (B4S_RECOMP_HOST_LIBC=0: the "
      "guest's under FEX; %u of them also recompiled)",
      path.c_str(), g_exports.size(), routed.empty() ? " (none of them)" : routed.c_str(), replaced);
}

struct Patch {
  uint64_t at;
  uint8_t bytes[14];
  uint8_t n;
};

// A function whose patched bytes branch into patch code outside it (a code cave: bytes a patch wrote that are
// neither in that function nor a function's entry) cannot run recompiled. The lift takes the branch for a
// tail call (b4s_recomp_call, FEX via CallGuest), but the cave jumps back into the middle of the function:
// FEX then runs the rest of it and its callers' code and never returns to the bridge, so each run strands a
// native activation for good, with its host frames. krixsan's font canary (every patch file: 0xc32cf2 in the
// text parser 0xc328e0 jumps to 0x1063e20, which jumps back to 0xc32c30 or 0xc32cf8) did that once per text
// with a tag, until the 2048-level limit stopped the game (docs/research/crash-evm014.md). Such a function
// runs under FEX: no entry patch, and its lookup slot sends native callers to FEX (the lifter makes the
// others call a patched offset through b4s_recomp_call). The branches are found in the bytes of the loader's
// patch writes (runtime_patch_writes): jmp/call rel32, jcc rel32 and jmp/jcc rel8 that overlap a write.
void LeaveCaveJumpersToFex() {
  if (!runtime_patch_writes) {
    return;
  }
  const uint64_t(*writes)[2] = nullptr;
  const size_t nwrites = runtime_patch_writes(&writes);
  if (!nwrites || !writes) {
    return;
  }
  const auto containing = Containing;
  const auto is_entry = [&](uint64_t a) {
    const Entry* e = containing(a);
    return e && e->guest == a;
  };
  const auto patched = [&](uint64_t a) {
    for (size_t w = 0; w < nwrites; ++w) {
      if (a >= g.image + writes[w][0] && a - (g.image + writes[w][0]) < writes[w][1]) {
        return true;
      }
    }
    return false;
  };
  uint32_t found = 0;
  std::string list;
  for (size_t w = 0; w < nwrites; ++w) {
    const uint64_t lo = g.image + writes[w][0], hi = lo + writes[w][1];
    for (uint64_t p = lo >= g.image + 5 ? lo - 5 : g.image; p < hi; ++p) {
      if (!Readable(p, 6)) {
        continue;
      }
      const auto* b = reinterpret_cast<const uint8_t*>(p);
      uint64_t length = 0;
      int64_t rel = 0;
      if (b[0] == 0xE9 || b[0] == 0xE8) { // jmp / call rel32
        int32_t d;
        memcpy(&d, b + 1, 4);
        length = 5;
        rel = d;
      } else if (b[0] == 0x0F && (b[1] & 0xF0) == 0x80) { // jcc rel32
        int32_t d;
        memcpy(&d, b + 2, 4);
        length = 6;
        rel = d;
      } else if (b[0] == 0xEB || (b[0] & 0xF0) == 0x70) { // jmp / jcc rel8
        length = 2;
        rel = int8_t(b[1]);
      }
      if (!length || p + length <= lo) { // no branch, or one that ends before the write
        continue;
      }
      Entry* e = containing(p);
      const uint64_t target = p + length + uint64_t(rel);
      if (!e || !e->fn || e->cave || containing(target) == e || is_entry(target) || !patched(target)) {
        continue;
      }
      e->fn = nullptr;
      e->cave = true;
      ++found;
      if (list.size() < 400) {
        char item[96];
        snprintf(item, sizeof item, " 0x%llx (%s at 0x%llx to 0x%llx)", (unsigned long long)(e->guest - g.image),
                 b[0] == 0xE8 ? "call" : "jump", (unsigned long long)(p - g.image), (unsigned long long)(target - g.image));
        list += item;
      }
    }
  }
  if (found) {
    Log("recomp: %u patched functions jump into patch code outside them (a code cave), so they run under FEX:%s", found,
        list.c_str());
  }
}

// Writes the entry patches and trampolines for the chosen functions; returns how many were patched.
uint32_t PatchEntries(bool sized) {
  std::vector<uint64_t> selected;
  const bool filtered = Selection(selected);
  uint32_t not_selected = 0, too_small = 0, differ = 0, unreadable = 0, trivial = 0, far = 0, none = 0, caves = 0;
  std::vector<uint32_t> chosen;
  std::string differ_list;
  for (uint32_t k = 0; k < g.count; ++k) {
    Entry& e = g.entries[k];
    const uint64_t offset = e.guest - g.image;
    if (!e.fn) { // offset with variants, none of which matches the image, or a jump into a code cave: FEX
      ++(e.cave ? caves : none);
      continue;
    }
    if (filtered && !std::binary_search(selected.begin(), selected.end(), offset)) {
      ++not_selected;
      continue;
    }
    if (sized) {
      if (e.size < 5) {
        ++too_small;
        continue;
      }
      if (!Readable(e.guest, e.size)) {
        ++unreadable;
        continue;
      }
      if (!e.checked && Fnv1a(e.guest, e.size) != e.fnv1a) {
        Unmap(e.guest);
        if (++differ <= 16) {
          char item[24];
          snprintf(item, sizeof item, " 0x%llx", (unsigned long long)offset);
          differ_list += item;
        }
        continue;
      }
    } else {
      // Sizes unknown: a function that starts with ret is (almost certainly) shorter than the patch, and
      // the next recompiled function bounds the others.
      if (!Readable(e.guest, 5)) {
        ++unreadable;
        continue;
      }
      const auto* p = reinterpret_cast<const uint8_t*>(e.guest);
      if (p[0] == 0xC3 || (p[0] == 0xF3 && p[1] == 0xC3)) {
        ++trivial;
        continue;
      }
      if (k + 1 < g.count && g.entries[k + 1].guest - e.guest < 5) {
        ++too_small;
        continue;
      }
    }
    chosen.push_back(k);
  }
  if (filtered) {
    uint32_t unknown = 0;
    for (const uint64_t offset : selected) {
      unknown += !Lookup(g.image + offset);
    }
    if (unknown) {
      Log("recomp: %u offsets of B4S_RECOMP_FUNCS are not functions of the module", unknown);
    }
  }
  if (differ) {
    Warn("recomp: %u functions differ from the loaded image (the loader's patches, or another eboot): they run under "
         "FEX (entry and b4s_recomp_call), except where recompiled callers call them directly:%s%s",
         differ, differ_list.c_str(), differ > 16 ? " ..." : "");
  }
  if (!sized && !chosen.empty()) {
    Log("recomp: the module has no b4s_recomp_src (sizes and hashes): each patched function is assumed to be at least "
        "5 bytes long and to match the loaded image");
  }
  const auto summary = [&](uint32_t patched) {
    Log("recomp: %u of %u entries patched (%u not selected, %u too small, %u start with ret, %u differ, %u unreadable, "
        "%u out of jump range, %u without a matching variant, %u jump into a code cave)",
        patched, g.count, not_selected, too_small, trivial, differ, unreadable, far, none, caves);
  };
  if (chosen.empty()) {
    summary(0);
    return 0;
  }

  // Trampolines next to the image (the guest window's allocator hands out addresses after it), so a
  // 5-byte jmp rel32 reaches them; else the 14-byte jmp [rip+0] form, for functions known to be that long.
  const size_t bytes = (chosen.size() * kTrampSize + g.page - 1) & ~(g.page - 1);
  auto* area = static_cast<uint8_t*>(runtime_low_map ? runtime_low_map(bytes, PROT_READ | PROT_WRITE) : nullptr);
  if (!area) {
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
      Warn("recomp: cannot map %zu bytes of trampolines: no entries patched", bytes);
      summary(0);
      return 0;
    }
    area = static_cast<uint8_t*>(p);
  }
  memset(area, 0xCC, bytes);
  g.tramp_lo = reinterpret_cast<uint64_t>(area);
  g.tramp_hi = g.tramp_lo + bytes;

  std::vector<Patch> patches;
  patches.reserve(chosen.size());
  uint32_t used = 0;
  for (const uint32_t k : chosen) {
    Entry& e = g.entries[k];
    uint8_t* t = area + used * kTrampSize;
    const uint32_t tag = B4S_RECOMP_ENTRY_TAG | k;
    const uint8_t code[kTrampSize] = {
      0x50,                                                                   // push rax
      0x51,                                                                   // push rcx
      0x41, 0x53,                                                             // push r11
      0xB8, uint8_t(tag), uint8_t(tag >> 8), uint8_t(tag >> 16), uint8_t(tag >> 24), // mov eax, tag | k
      0x0F, 0x05,                                                             // syscall
      0xC3,                                                                   // ret (kTrampRet)
      0xCC, 0xCC, 0xCC, 0xCC};
    static_assert(kTrampRet == 11, "the trampoline's ret");
    Patch p {e.guest, {}, 0};
    const int64_t rel = int64_t(reinterpret_cast<uint64_t>(t)) - int64_t(e.guest + 5);
    if (rel >= INT32_MIN && rel <= INT32_MAX) {
      const int32_t rel32 = int32_t(rel);
      p.bytes[0] = 0xE9; // jmp rel32
      memcpy(p.bytes + 1, &rel32, 4);
      p.n = 5;
    } else if (e.size >= 14) {
      const uint64_t abs = reinterpret_cast<uint64_t>(t);
      const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0}; // jmp [rip+0] ; dq trampoline
      memcpy(p.bytes, jmp, 6);
      memcpy(p.bytes + 6, &abs, 8);
      p.n = 14;
    } else {
      ++far;
      continue;
    }
    memcpy(t, code, sizeof code);
    e.tramp = reinterpret_cast<uint64_t>(t);
    patches.push_back(p);
    ++used;
  }

  // Code pages are read-only (the loader's segment protections): writable just for the writes.
  std::vector<uint64_t> pages;
  for (const Patch& p : patches) {
    for (uint64_t page = p.at & ~uint64_t(g.page - 1); page < p.at + p.n; page += g.page) {
      pages.push_back(page);
    }
  }
  std::sort(pages.begin(), pages.end());
  pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
  std::vector<int> prots(pages.size());
  for (size_t i = 0; i < pages.size(); ++i) {
    prots[i] = ProtAt(pages[i]);
    if (prots[i] < 0 || mprotect(reinterpret_cast<void*>(pages[i]), g.page, prots[i] | PROT_READ | PROT_WRITE) != 0) {
      Fatal("recomp: cannot make the image page 0x%llx writable for the entry patches (%s)", (unsigned long long)pages[i],
            prots[i] < 0 ? "not mapped" : strerror(errno));
    }
  }
  for (const Patch& p : patches) {
    memcpy(reinterpret_cast<void*>(p.at), p.bytes, p.n);
  }
  for (size_t i = 0; i < pages.size(); ++i) {
    mprotect(reinterpret_cast<void*>(pages[i]), g.page, prots[i]);
  }
  mprotect(area, bytes, PROT_READ); // FEX only reads guest code
  summary(used);
  return used;
}

void Reporter() {
  pthread_setname_np(pthread_self(), "B4S:recomp");
  uint64_t last[5] = {}, last_unaligned = 0;
  std::vector<uint64_t> last_entries(g_stats ? g.count : 0);
  for (;;) {
    sleep(10);
    uint64_t now[5] = {}, depth = 0, stranded = 0;
    const auto add = [&](const Counters& n) {
      now[0] += n.entries.load(std::memory_order_relaxed);
      now[1] += n.native_calls.load(std::memory_order_relaxed);
      now[2] += n.hle_calls.load(std::memory_order_relaxed);
      now[3] += n.fex_calls.load(std::memory_order_relaxed);
      now[4] += n.escapes.load(std::memory_order_relaxed);
      depth = std::max(depth, n.max_depth.load(std::memory_order_relaxed));
      stranded += n.stranded.load(std::memory_order_relaxed);
    };
    add(g_shared_counters);
    const uint32_t threads = std::min<uint32_t>(g_counted.load(std::memory_order_relaxed), kCountedThreads);
    for (uint32_t i = 0; i < threads; ++i) {
      if (const Counters* n = g_counters[i].load(std::memory_order_acquire)) {
        add(*n);
      }
    }
    if (!memcmp(now, last, sizeof now)) {
      continue;
    }
    char never[96] = "";
    if (stranded) {
      snprintf(never, sizeof never, "; %llu native activations FEX never returned from (since start)",
               (unsigned long long)stranded);
    }
    Log("recomp: in 10 s: %llu entries from FEX, %llu native calls through b4s_recomp_call, %llu HLE calls from native "
        "code, %llu calls into FEX, %llu escapes resumed under FEX; deepest nesting %llu%s",
        (unsigned long long)(now[0] - last[0]), (unsigned long long)(now[1] - last[1]), (unsigned long long)(now[2] - last[2]),
        (unsigned long long)(now[3] - last[3]), (unsigned long long)(now[4] - last[4]), (unsigned long long)depth, never);
    memcpy(last, now, sizeof now);
    if (const uint64_t unaligned = g_unaligned.load(std::memory_order_relaxed); unaligned != last_unaligned) {
      const uintptr_t pc = g_unaligned_pc.load(std::memory_order_relaxed);
      Dl_info where {};
      dladdr(reinterpret_cast<void*>(pc), &where);
      Log("recomp: %llu unaligned guest memory accesses emulated in native code in 10 s (SIGBUS; the last at %s+0x%llx "
          "%s): the module should use B4S_LDU/B4S_STU there",
          (unsigned long long)(unaligned - last_unaligned), where.dli_fname ? where.dli_fname : "?",
          (unsigned long long)(pc - reinterpret_cast<uintptr_t>(where.dli_fbase)), where.dli_sname ? where.dli_sname : "");
      last_unaligned = unaligned;
    }
    if (!g_stats) {
      continue;
    }
    std::vector<std::pair<uint64_t, uint32_t>> busy;
    for (uint32_t k = 0; k < g.count; ++k) {
      const uint64_t total = g_entry_counts[k].load(std::memory_order_relaxed);
      if (total != last_entries[k]) {
        busy.push_back({total - last_entries[k], k});
        last_entries[k] = total;
      }
    }
    std::sort(busy.begin(), busy.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::string line = "recomp: entries in 10 s by image offset:";
    for (size_t i = 0; i < busy.size() && i < 16; ++i) {
      char item[48];
      snprintf(item, sizeof item, " 0x%llx=%llu", (unsigned long long)(g.entries[busy[i].second].guest - g.image),
               (unsigned long long)busy[i].first);
      line += item;
    }
    Log("%s", line.c_str());
    std::vector<std::pair<uint64_t, uint64_t>> targets, escapes;
    {
      std::lock_guard lock(g_fex_targets_mutex);
      targets.assign(g_fex_targets.begin(), g_fex_targets.end());
      escapes.assign(g_escape_sites.begin(), g_escape_sites.end());
    }
    if (!escapes.empty()) {
      std::sort(escapes.begin(), escapes.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
      line = "recomp: escapes since start by guest address (image offset):";
      for (size_t i = 0; i < escapes.size() && i < 16; ++i) {
        char item[48];
        snprintf(item, sizeof item, " 0x%llx=%llu", (unsigned long long)(escapes[i].first - g.image),
                 (unsigned long long)escapes[i].second);
        line += item;
      }
      Log("%s", line.c_str());
    }
    std::sort(targets.begin(), targets.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    line = "recomp: calls into FEX since start by target (image offset):";
    for (size_t i = 0; i < targets.size() && i < 16; ++i) {
      char item[160];
      const char* name = ExportName(targets[i].first);
      snprintf(item, sizeof item, " 0x%llx%s%s=%llu", (unsigned long long)(targets[i].first - g.image), name ? " " : "",
               name ? name : "", (unsigned long long)targets[i].second);
      line += item;
    }
    Log("%s", line.c_str());
  }
}

// /sdcard is mounted noexec and lies outside the app's linker namespace: the module is copied into the
// app's own files (B4S_PRIVATE_DIR, set by GameActivity), as the app does with a GPU driver.
std::string Stage(const char* path) {
  const char* own = getenv("B4S_PRIVATE_DIR");
  if (!own || !*own || !strncmp(path, "/data/", 6)) {
    return path;
  }
  const std::string dir = std::string(own) + "/recomp", out = dir + "/recomp.so", tmp = out + ".tmp";
  mkdir(dir.c_str(), 0700);
  const int in = open(path, O_RDONLY | O_CLOEXEC);
  const int to = in < 0 ? -1 : open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0700);
  bool ok = in >= 0 && to >= 0;
  uint64_t total = 0;
  static char buffer[1 << 16];
  while (ok) {
    const ssize_t n = read(in, buffer, sizeof buffer);
    if (n <= 0) {
      ok = n == 0;
      break;
    }
    ok = write(to, buffer, size_t(n)) == n;
    total += uint64_t(n);
  }
  const int error = errno;
  if (in >= 0) {
    close(in);
  }
  if (to >= 0 && close(to) != 0) {
    ok = false;
  }
  if (!ok || rename(tmp.c_str(), out.c_str()) != 0) {
    Warn("recomp: cannot copy %s to %s (%s)", path, out.c_str(), strerror(error));
    unlink(tmp.c_str());
    return "";
  }
  Log("recomp: copied %s (%llu bytes) to %s", path, (unsigned long long)total, out.c_str());
  return out;
}

} // namespace

// ---- the generated code's entry points into the runtime (b4s_recomp.h) ----

namespace {
// Everything b4s_recomp_call does besides calling a recompiled function it finds in the table.
__attribute__((noinline)) void CallOther(B4SRecompCtx* c, uint64_t target, B4SRecompFn fn, BridgeThread* runtime) {
  BridgeThread& bt = runtime ? *runtime : tl_bridge;
  if (fn) { // only without c->runtime
    RunNative(bt, c, fn);
    return;
  }
  const CallCache& k = Classify(bt, target);
  switch (k.kind) {
  case kNative: {
    const B4SRecompFn native = k.native; // the cache slot may be reused by a nested call
    RunNative(bt, c, native);
    return;
  }
  case kHle: {
    const CallCache hle = k;
    CallHle(bt, c, hle);
    return;
  }
  case kInBody: JumpIntoBody(bt, c, k.resolved, g.entries[k.index]); return;
  default: CallGuest(bt, c, k.resolved); return;
  }
}
} // namespace

extern "C" __attribute__((visibility("default"), no_stack_protector)) void b4s_recomp_call(B4SRecompCtx* c, uint64_t target) {
  auto* bt = static_cast<BridgeThread*>(c->runtime);
  const B4SRecompFn fn = Lookup(target);
  if (fn && bt) [[likely]] {
    RunNative(*bt, c, fn);
    return;
  }
  CallOther(c, target, fn, bt);
}

// The generated code reached rip and cannot go on (everything is written back to c, c->escape_rsp set):
// FEX runs the rest of the function, c gets the state after its return, and the generated function returns
// (see the top of the file).
extern "C" __attribute__((visibility("default"))) void b4s_recomp_escape(B4SRecompCtx* c, uint64_t rip) {
  BridgeThread& bt = c->runtime ? *static_cast<BridgeThread*>(c->runtime) : tl_bridge;
  const uint64_t escape_rsp = c->escape_rsp;
  if (!g.resume || !escape_rsp || escape_rsp < c->gpr[B4S_RSP] || (escape_rsp & 7)) {
    Fatal("recomp: escape at guest 0x%llx (image offset 0x%llx, rsp 0x%llx, escape_rsp 0x%llx; native code entered from FEX "
          "at image offset 0x%llx)%s",
          (unsigned long long)rip, (unsigned long long)(rip - g.image), (unsigned long long)c->gpr[B4S_RSP],
          (unsigned long long)escape_rsp, (unsigned long long)b4s_recomp_native_fn,
          !g.resume ? (g.abi < 3 ? ": the module (contract ABI < 3) sets no escape_rsp" : " with B4S_RECOMP_ESCAPE=fatal")
                    : ": escape_rsp is not the entry rsp of a live function");
  }
  Bump(bt.counters->escapes);
  if (g_stats) {
    std::lock_guard lock(g_fex_targets_mutex);
    ++g_escape_sites[rip];
  }
  c->rip = rip;
  c->escape_rsp = 0;
  ResumeInGuest(bt, c, rip, escape_rsp);
}

// ---- host wrappers (b4s_recomp_bridge_wrap) ----

namespace {
#if defined(__aarch64__)
// The module's direct branches to target: b/bl imm26 (bits 30..26 = 00101). clang puts no data into .text
// (jump tables go to .rodata), so every word of the executable segment is decoded as an instruction.
std::vector<uintptr_t> DirectBranches(uintptr_t target) {
  std::vector<uintptr_t> sites;
  for (uintptr_t pc = (g.text_lo + 3) & ~uintptr_t(3); pc + 4 <= g.text_hi; pc += 4) {
    uint32_t insn;
    memcpy(&insn, reinterpret_cast<const void*>(pc), 4);
    if ((insn & 0x7C000000u) == 0x14000000u && pc + uint64_t(int64_t(int32_t(insn << 6) >> 6) * 4) == target) {
      sites.push_back(pc);
    }
  }
  return sites;
}

// One page within reach of b/bl (+-128 MB) from every site, for the veneers: after the module's text, else
// before it, in 1 MB steps.
uint8_t* MapNear(uintptr_t lo, uintptr_t hi) {
  const uintptr_t reach = (uintptr_t(1) << 27) - g.page;
  for (uintptr_t step = 0; step < (uintptr_t(256) << 20); step += uintptr_t(1) << 20) {
    const uintptr_t after = ((g.text_hi + g.page - 1) & ~uintptr_t(g.page - 1)) + step;
    const uintptr_t before = (g.text_lo & ~uintptr_t(g.page - 1)) - g.page - step;
    for (const uintptr_t want : {after, step + g.page < g.text_lo ? before : uintptr_t(0)}) {
      if (!want || want > lo + reach || hi > want + reach) {
        continue;
      }
      void* p = mmap(reinterpret_cast<void*>(want), g.page, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
      if (p == MAP_FAILED) {
        continue;
      }
      const uintptr_t got = reinterpret_cast<uintptr_t>(p); // a kernel without MAP_FIXED_NOREPLACE takes a hint
      if (got <= lo + reach && hi <= got + reach) {
        return static_cast<uint8_t*>(p);
      }
      munmap(p, g.page);
    }
  }
  return nullptr;
}

// B4S, 2026-12-11 (JOBGUARD): MapNear alone left 0x179f90 unguarded in 13 of 16 Poco X6 sessions ("no page within
// branch reach of the module"; 3 said "both wrapped", same libraries). Its 109 call sites span 99.7 of the module's
// 101.2 MB of text, so a veneer must lie within about 27 MB of either end of the module, and what is mapped there
// (the module's own segments, the linker's placement, everything mmapped by any thread between the dlopen and the
// wrap) differs from run to run; 0x71bd0's sites span 49 MB and always found a page. The veneer page now comes from
// the pages LoadModule reserved right after the module before loading it, which nothing else can map; the search
// remains for a module loaded without them (the bridge tests' linked-in module, a non-Android host). *reserved
// says which one it was.
uint8_t* VeneerPage(uintptr_t lo, uintptr_t hi, bool* reserved) {
  const uintptr_t reach = (uintptr_t(1) << 27) - g.page;
  const uintptr_t want = g.veneer_next;
  *reserved = want && want + g.page <= g.veneer_hi && want <= lo + reach && hi <= want + reach &&
              mprotect(reinterpret_cast<void*>(want), g.page, PROT_READ | PROT_WRITE) == 0;
  if (*reserved) {
    g.veneer_next += g.page;
    return reinterpret_cast<uint8_t*>(want);
  }
  return MapNear(lo, hi);
}

// A veneer page that is not used after all: a reserved one goes back to PROT_NONE (it stays reserved), a found one is unmapped.
void FreeVeneer(uint8_t* veneer, bool reserved) {
  if (reserved) {
    mprotect(veneer, g.page, PROT_NONE);
  } else {
    munmap(veneer, g.page);
  }
}

// Rewrites words in one page of the module's text. The text is a file mapping: writing it in place and
// making it executable again needs SELinux execmod, which apps do not have. An anonymous copy of the page,
// patched and made executable (anonymous executable memory, as FEX's JIT uses), replaces it atomically.
bool PatchTextPage(uintptr_t page, const std::vector<std::pair<uintptr_t, uint32_t>>& words) {
  void* copy = mmap(nullptr, g.page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (copy == MAP_FAILED) {
    return false;
  }
  memcpy(copy, reinterpret_cast<const void*>(page), g.page);
  for (const auto& [pc, insn] : words) {
    memcpy(static_cast<uint8_t*>(copy) + (pc - page), &insn, 4);
  }
  if (mprotect(copy, g.page, PROT_READ | PROT_EXEC) != 0 ||
      mremap(copy, g.page, g.page, MREMAP_MAYMOVE | MREMAP_FIXED, reinterpret_cast<void*>(page)) == MAP_FAILED) {
    munmap(copy, g.page);
    return false;
  }
  __builtin___clear_cache(reinterpret_cast<char*>(page), reinterpret_cast<char*>(page + g.page));
  return true;
}

// Sends the module's direct branches to target through a veneer to wrapper; the number of sites, or -1
// (nothing changed) when no veneer page is in reach or a page cannot be replaced. *reserved: the veneer is one
// of the pages reserved with the module (VeneerPage).
int RedirectDirectCalls(uintptr_t target, uintptr_t wrapper, std::string& why, bool* reserved) {
  const std::vector<uintptr_t> sites = DirectBranches(target);
  *reserved = false;
  if (sites.empty()) {
    return 0;
  }
  uint8_t* veneer = VeneerPage(sites.front(), sites.back(), reserved);
  if (!veneer) {
    why = g.veneer_hi ? "no page within branch reach of the module (the reserved veneer pages are used up or out of "
                        "reach)"
                      : "no page within branch reach of the module (the module was loaded without reserved veneer pages)";
    return -1;
  }
  const uint32_t code[4] = {0x58000050u, // ldr x16, #8
                            0xD61F0200u, // br x16 (x16/x17: free at calls, AAPCS64)
                            uint32_t(wrapper), uint32_t(uint64_t(wrapper) >> 32)};
  memset(veneer, 0, g.page);
  memcpy(veneer, code, sizeof code);
  if (mprotect(veneer, g.page, PROT_READ | PROT_EXEC) != 0) {
    FreeVeneer(veneer, *reserved);
    why = "the veneer page cannot be made executable";
    return -1;
  }
  __builtin___clear_cache(reinterpret_cast<char*>(veneer), reinterpret_cast<char*>(veneer + sizeof code));
  std::vector<std::pair<uintptr_t, uint32_t>> words;
  for (size_t i = 0; i < sites.size(); ++i) {
    uint32_t insn;
    memcpy(&insn, reinterpret_cast<const void*>(sites[i]), 4);
    const int64_t rel = (int64_t(reinterpret_cast<uintptr_t>(veneer)) - int64_t(sites[i])) / 4;
    words.push_back({sites[i], (insn & 0xFC000000u) | (uint32_t(rel) & 0x03FFFFFFu)});
    const uintptr_t page = sites[i] & ~uintptr_t(g.page - 1);
    if (i + 1 == sites.size() || (sites[i + 1] & ~uintptr_t(g.page - 1)) != page) {
      if (!PatchTextPage(page, words)) { // pages patched before stay patched: fatal, the state is mixed
        Fatal("recomp: cannot replace the module page 0x%llx to redirect calls to %p (%s)", (unsigned long long)page,
              reinterpret_cast<void*>(target), strerror(errno));
      }
      words.clear();
    }
  }
  return int(sites.size());
}
#endif
} // namespace

extern "C" int b4s_recomp_bridge_wrap(uint64_t image_offset, B4SRecompFn wrapper, B4SRecompFn* original) {
  const uint64_t guest = g.image + image_offset;
  Entry* const end = g.entries + g.count;
  Entry* e = std::lower_bound(g.entries, end, guest, [](const Entry& a, uint64_t b) { return a.guest < b; });
  if (!g.entries || !wrapper || !original || e == end || e->guest != guest || !e->fn) {
    Log("recomp: no wrapper for image offset 0x%llx: %s", (unsigned long long)image_offset,
        !g.entries ? "no recompiled module loaded" : "not a recompiled function of the module (or none of its variants matches)");
    return -1;
  }
  if (g_counted.load(std::memory_order_relaxed)) {
    Warn("recomp: no wrapper for image offset 0x%llx: guest code ran already (threads may have cached the function)",
         (unsigned long long)image_offset);
    return -1;
  }
  const B4SRecompFn fn = e->fn;
  int sites = 0;
  const char* direct = "direct calls are not redirected on this host (not arm64)";
#if defined(__aarch64__)
  std::string why;
  bool reserved = false;
  const auto start = std::chrono::steady_clock::now();
  sites = RedirectDirectCalls(reinterpret_cast<uintptr_t>(fn), reinterpret_cast<uintptr_t>(wrapper), why, &reserved);
  if (sites < 0) {
    Warn("recomp: no wrapper for image offset 0x%llx: %s", (unsigned long long)image_offset, why.c_str());
    return -1;
  }
  char scanned[160];
  snprintf(scanned, sizeof scanned, "%d direct calls in the module redirected%s (text scanned in %lld ms)", sites,
           !sites ? "" : reserved ? " through a veneer page reserved with the module" : " through a veneer page found near it",
           (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
  direct = scanned;
#endif
  *original = fn;
  e->fn = wrapper;
  for (uint64_t i = (guest * 0x9E3779B97F4A7C15ull) >> g.shift; g.map[i].key; i = (i + 1) & g.mask) {
    if (g.map[i].key == guest) {
      if (g.map[i].fn) { // nullptr: a host libc route takes the dispatch (LoadExports)
        g.map[i].fn = wrapper;
      }
      break;
    }
  }
  Log("recomp: image offset 0x%llx wrapped by the host function at %p: entry from FEX, b4s_recomp_call, %s",
      (unsigned long long)image_offset, reinterpret_cast<void*>(wrapper), direct);
  return sites;
}

#ifdef B4S_RECOMP_BRIDGE_TEST
void b4s_recomp_test_enter(B4STestThread* T, uint32_t k) {
  EnterFromGuest(T, k);
}
#else
void b4s_recomp_enter_from_fex(FEXCore::Core::CpuStateFrame* frame, uint32_t k) {
  EnterFromGuest(frame->Thread, k);
}
#endif

extern "C" int b4s_recomp_owns_pc(uintptr_t pc) {
  return pc >= g.text_lo && pc < g.text_hi;
}

extern "C" void b4s_recomp_note_unaligned(uintptr_t pc) {
  g_unaligned.fetch_add(1, std::memory_order_relaxed);
  g_unaligned_pc.store(pc, std::memory_order_relaxed);
}

extern "C" int b4s_recomp_bridge_load_table(const B4SRecompEntry* table, unsigned abi, const B4SRecompSrcInfo* src,
                                            const B4SRecompVariant* variants, B4SRecompBindFn bind, const char* what) {
  if (g.entries) {
    Warn("recomp: a module is loaded already; %s is not used", what);
    return -1;
  }
  // ABI 2 added the x87 state after ymm (an ABI 1 module never touches it and has the same layout before
  // it), ABI 3 escape_rsp in the first reserved word (older modules leave it alone; their escapes are fatal).
  static_assert(B4S_RECOMP_ABI == 3, "the ABIs this runtime takes");
  if (abi < 1 || abi > B4S_RECOMP_ABI) {
    Warn("recomp: %s follows contract ABI %u, the runtime takes 1 to %u: not used", what, abi, (unsigned)B4S_RECOMP_ABI);
    return -1;
  }
  uint64_t image_size = 0;
  const uint64_t image = runtime_probe_image ? runtime_probe_image(&image_size) : 0;
  if (image != B4S_RECOMP_IMAGE_BASE) {
    Warn("recomp: the game image is at 0x%llx, the recompiled code expects 0x%llx: %s not used", (unsigned long long)image,
         (unsigned long long)B4S_RECOMP_IMAGE_BASE, what);
    return -1;
  }
  uint32_t count = 0;
  while (table[count].fn || table[count].image_offset) {
    const B4SRecompEntry& t = table[count];
    if (!t.fn || t.image_offset >= image_size || (count && t.image_offset <= table[count - 1].image_offset) ||
        count + 1 >= kMaxEntries) {
      Warn("recomp: %s: table entry %u (image offset 0x%llx) is invalid (no function, outside the image, not sorted, or "
           "too many): not used",
           what, count, (unsigned long long)t.image_offset);
      return -1;
    }
    ++count;
  }
  uint32_t nvariants = 0;
  while (variants && variants[nvariants].fn) {
    const B4SRecompVariant& v = variants[nvariants];
    if (v.image_offset >= image_size || !v.size || (nvariants && v.image_offset < variants[nvariants - 1].image_offset)) {
      Warn("recomp: %s: variant %u (image offset 0x%llx) is invalid (outside the image, no size, or not sorted): not used",
           what, nvariants, (unsigned long long)v.image_offset);
      return -1;
    }
    ++nvariants;
  }
  if (!count) {
    Warn("recomp: %s has no functions: not used", what);
    return -1;
  }
  if (nvariants && !src) {
    Warn("recomp: %s has patched variants but no b4s_recomp_src to choose between them: not used", what);
    return -1;
  }

  g.what = what;
  g.abi = abi;
  g.x87 = abi >= 2;
  g.image = image;
  g.image_size = image_size;
  g.page = size_t(sysconf(_SC_PAGESIZE));
  g.mappings = ImageMappings(image, image + image_size);
  g.resume = abi >= 3;
  if (const char* escape = getenv("B4S_RECOMP_ESCAPE"); escape && !strcmp(escape, "fatal")) {
    g.resume = false;
  }

  // Entries: the table, plus offsets only a variant has. Per offset with variants, the first candidate whose
  // hash matches the loaded image (relocated, patched by the loader and --patches) wins: the original, then
  // the variants in table order; none = the offset runs under FEX (fn = nullptr: no entry patch, and its
  // lookup slot sends native callers to FEX).
  std::vector<uint64_t> extra;
  for (uint32_t i = 0, k = 0; i < nvariants; ++i) {
    while (k < count && table[k].image_offset < variants[i].image_offset) {
      ++k;
    }
    if ((k == count || table[k].image_offset != variants[i].image_offset) &&
        (extra.empty() || extra.back() != variants[i].image_offset)) {
      extra.push_back(variants[i].image_offset);
    }
  }
  const uint32_t total = count + uint32_t(extra.size());
  g.entries = new Entry[total];
  for (uint32_t k = 0, x = 0, n = 0; n < total; ++n) {
    Entry& e = g.entries[n];
    const bool from_table = x == extra.size() || (k < count && table[k].image_offset < extra[x]);
    e.guest = image + (from_table ? table[k].image_offset : extra[x]);
    e.fn = from_table ? table[k].fn : nullptr;
    e.tramp = 0;
    e.size = from_table && src ? src[k].size : 0;
    e.fnv1a = from_table && src ? src[k].fnv1a : 0;
    e.checked = false;
    e.variant = nullptr;
    e.cave = false;
    e.fp = false;
    e.frame = 0;
    e.odd_returns.store(0, std::memory_order_relaxed);
    e.inbody.store(0, std::memory_order_relaxed);
    if (from_table) {
      ++k;
    } else {
      ++x;
    }
  }
  g.count = total;
  uint32_t with_variants = 0, chose_variant = 0, chose_none = 0;
  std::string chosen_list;
  for (uint32_t i = 0, n = 0; i < nvariants;) {
    const uint64_t guest = image + variants[i].image_offset;
    while (g.entries[n].guest < guest) {
      ++n;
    }
    Entry& e = g.entries[n];
    ++with_variants;
    bool done = false;
    if (e.fn && Readable(e.guest, e.size) && Fnv1a(e.guest, e.size) == e.fnv1a) {
      done = e.checked = true; // the original bytes: the table's own lift
    }
    for (; i < nvariants && image + variants[i].image_offset == guest; ++i) {
      const B4SRecompVariant& v = variants[i];
      if (!done && Readable(guest, v.size) && Fnv1a(guest, v.size) == v.fnv1a) {
        e.fn = v.fn;
        e.size = v.size;
        e.fnv1a = v.fnv1a;
        e.variant = v.label ? v.label : "?";
        done = e.checked = true;
        ++chose_variant;
        if (chosen_list.size() < 400) {
          char item[160];
          snprintf(item, sizeof item, " 0x%llx (%s)", (unsigned long long)v.image_offset, e.variant);
          chosen_list += item;
        }
      }
    }
    if (!done) {
      e.fn = nullptr;
      ++chose_none;
    }
  }

  LeaveCaveJumpersToFex();

  // B4S, 2026-12-08: the frame-pointer prologues (JumpIntoBody), read before PatchEntries overwrites the first 5
  // bytes: push rbp ; mov rbp, rsp (55 48 89 E5, or 55 48 8B EC), then push r64 (5x, 41 5x) and sub rsp, imm
  // (48 83 EC ib, 48 81 EC id); frame = the bytes they take below rbp.
  if (const char* inbody = getenv("B4S_RECOMP_INBODY"); inbody && inbody[0] == '0') {
    g.inbody = false;
    Log("recomp: B4S_RECOMP_INBODY=0: a native jump into a function's own body is handed to FEX as a call");
  }
  for (uint32_t k = 0; k < total; ++k) {
    Entry& e = g.entries[k];
    const auto* p = reinterpret_cast<const uint8_t*>(e.guest);
    if (!e.fn || !Readable(e.guest, 32) || p[0] != 0x55 || p[1] != 0x48 ||
        !((p[2] == 0x89 && p[3] == 0xE5) || (p[2] == 0x8B && p[3] == 0xEC))) {
      continue;
    }
    uint32_t i = 4, frame = 0;
    while (i < 24 && ((p[i] >= 0x50 && p[i] <= 0x57) || (p[i] == 0x41 && p[i + 1] >= 0x50 && p[i + 1] <= 0x57))) {
      frame += 8;
      i += p[i] == 0x41 ? 2 : 1;
    }
    if (p[i] == 0x48 && p[i + 1] == 0x83 && p[i + 2] == 0xEC && p[i + 3] < 0x80) {
      frame += p[i + 3];
    } else if (p[i] == 0x48 && p[i + 1] == 0x81 && p[i + 2] == 0xEC) {
      int32_t imm;
      memcpy(&imm, p + i + 3, 4);
      if (imm < 0) {
        continue;
      }
      frame += uint32_t(imm);
    }
    e.fp = true;
    e.frame = frame;
  }

  int bits = 6;
  while ((uint64_t(1) << bits) < uint64_t(total) * 2) {
    ++bits;
  }
  g.mask = (uint64_t(1) << bits) - 1;
  g.shift = 64 - bits;
  auto* map = new MapSlot[g.mask + 1]();
  for (uint32_t k = 0; k < total; ++k) {
    uint64_t i = (g.entries[k].guest * 0x9E3779B97F4A7C15ull) >> g.shift;
    while (map[i].key) {
      i = (i + 1) & g.mask;
    }
    map[i] = {g.entries[k].guest, g.entries[k].fn};
  }
  g.map = map;
  TextFind text {reinterpret_cast<uintptr_t>(table[0].fn), 0, 0};
  dl_iterate_phdr(FindText, &text);
  g.text_lo = text.lo;
  g.text_hi = text.hi;
  if (bind) {
    bind(b4s_recomp_call, b4s_recomp_escape);
  }
  if (const char* stats = getenv("B4S_RECOMP_STATS"); stats && stats[0] == '1') {
    g_stats = true;
    g_entry_counts = new std::atomic<uint64_t>[total]();
  }

  // The guest-code helper page (read-only, next to the image like the trampolines): the escape start.
  auto* helper = static_cast<uint8_t*>(runtime_low_map ? runtime_low_map(g.page, PROT_READ | PROT_WRITE) : nullptr);
  if (!helper) {
    void* p = mmap(nullptr, g.page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    helper = p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
  }
  if (!helper) {
    Warn("recomp: no helper page: escapes stop the game");
    g.resume = false;
  } else {
    memset(helper, 0xCC, g.page);
    static const uint8_t escape_start[15] = {
      0x48, 0x8D, 0xA4, 0x24, 0x00, 0x01, 0x00, 0x00, // lea rsp, [rsp + 0x100]
      0xFF, 0xA4, 0x24, 0x08, 0xFF, 0xFF, 0xFF};      // jmp qword ptr [rsp - 0xF8]
    static_assert(kEscapeGap == 0x100, "the helper's displacements");
    memcpy(helper + kHelperEscape, escape_start, sizeof escape_start);
    mprotect(helper, g.page, PROT_READ);
    g.helper = reinterpret_cast<uint64_t>(helper);
  }

  Log("recomp: %s: contract ABI %u%s, %u functions (image offsets 0x%llx..0x%llx), code at %p..%p; escapes %s", what, abi,
      g.x87 ? " (x87 state copied)" : "", count, (unsigned long long)table[0].image_offset,
      (unsigned long long)table[count - 1].image_offset, (void*)g.text_lo, (void*)g.text_hi,
      g.resume ? "resume under FEX" : abi < 3 ? "stop the game (no escape_rsp before ABI 3)" : "stop the game (B4S_RECOMP_ESCAPE=fatal)");
  if (nvariants) {
    Log("recomp: %u patched variants for %u offsets: %u use a variant%s%s, %u the original, %u match none (FEX)", nvariants,
        with_variants, chose_variant, chosen_list.empty() ? "" : ":", chosen_list.c_str(),
        with_variants - chose_variant - chose_none, chose_none);
  }
  LoadExports();
  const uint32_t patched = PatchEntries(src != nullptr);
  if (patched) {
    Log("recomp: trampolines at 0x%llx..0x%llx (16 bytes each, in table order of the patched functions)",
        (unsigned long long)g.tramp_lo, (unsigned long long)g.tramp_hi);
  }
  std::thread(Reporter).detach();
  return 0;
}

namespace {
// B4S, 2026-12-10 (docs/research/rcpc-2026-12-10.md): the CPU features the module's code needs beyond the runtime's own,
// which tools/recomp/build_module.sh exports as b4s_recomp_needs_<cpuinfo name> (MARCH=armv8.2-a+rcpc: LDAPR, lrcpc).
// The launcher refuses such a phone first (DeviceInfo.cpuMissing); this catches what it cannot see (a module from
// B4S_RECOMP, an unreadable /proc/cpuinfo). No module code has run yet: dlopen ran no constructor of it.
bool ModuleCpuOk(void* handle, const char* what) {
#if defined(__aarch64__)
  static const struct {
    const char* symbol;
    unsigned long hwcap;
  } kNeeds[] = {
      {"b4s_recomp_needs_lrcpc", HWCAP_LRCPC},
      {"b4s_recomp_needs_atomics", HWCAP_ATOMICS},
  };
  const unsigned long hwcap = getauxval(AT_HWCAP);
  std::string missing;
  for (const auto& n : kNeeds) {
    if (dlsym(handle, n.symbol) && !(hwcap & n.hwcap)) {
      missing += missing.empty() ? "" : " ";
      missing += n.symbol + strlen("b4s_recomp_needs_");
    }
  }
  if (!missing.empty()) {
    Warn("recomp: %s needs CPU features this phone lacks (%s): not used, the game runs under FEX only (the ARMv8.0 APK "
         "runs natively here)",
         what, missing.c_str());
    return false;
  }
#else
  (void)handle;
  (void)what;
#endif
  return true;
}

// B4S, 2026-12-11 (JOBGUARD): veneer pages reserved with the module, one per wrapped function (VeneerPage); the
// wrappers today: B4S_NDRAW_STATS 1, B4S_DIAG_22690 2, B4S_JOB_GUARD 2.
constexpr size_t kVeneerPages = 16;

// The address space the dynamic linker maps the module at path into: from the page of its lowest PT_LOAD to the end
// of its highest, as bionic's phdr_table_get_load_size, rounded up to *align = the larger of the page size and the
// largest p_align (so it never comes out smaller than the linker's). 0 when path is no ELF of this host's class.
size_t ModuleSpan(const char* path, size_t* align) {
  const size_t page = size_t(sysconf(_SC_PAGESIZE));
  *align = page;
  const int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return 0;
  }
  ElfW(Ehdr) eh;
  std::vector<ElfW(Phdr)> ph;
  bool ok = pread(fd, &eh, sizeof eh, 0) == ssize_t(sizeof eh) && !memcmp(eh.e_ident, ELFMAG, SELFMAG) &&
            eh.e_ident[EI_CLASS] == (sizeof(void*) == 8 ? ELFCLASS64 : ELFCLASS32) &&
            eh.e_phentsize == sizeof(ElfW(Phdr)) && eh.e_phnum && eh.e_phnum < 256;
  if (ok) {
    ph.resize(eh.e_phnum);
    const ssize_t bytes = ssize_t(ph.size() * sizeof ph[0]);
    ok = pread(fd, ph.data(), size_t(bytes), off_t(eh.e_phoff)) == bytes;
  }
  close(fd);
  uint64_t lo = UINT64_MAX, hi = 0;
  for (size_t i = 0; ok && i < ph.size(); ++i) {
    if (ph[i].p_type != PT_LOAD) {
      continue;
    }
    lo = std::min<uint64_t>(lo, ph[i].p_vaddr);
    hi = std::max<uint64_t>(hi, ph[i].p_vaddr + ph[i].p_memsz);
    const uint64_t a = ph[i].p_align;
    if (a > *align && a <= (uint64_t(1) << 30) && !(a & (a - 1))) {
      *align = size_t(a);
    }
  }
  if (!ok || hi <= lo) {
    *align = page;
    return 0;
  }
  lo &= ~uint64_t(page - 1);
  return size_t((hi - lo + *align - 1) & ~uint64_t(*align - 1));
}

// B4S, 2026-12-11 (JOBGUARD): the module's address space and the veneer pages right after it (LoadModule).
struct Reservation {
  uintptr_t base = 0;
  size_t span = 0, size = 0; // the module's part (ModuleSpan) and all of it, veneer pages included
};

// dlopen of the module. On Android it goes into address space reserved first (android_dlopen_ext with
// ANDROID_DLEXT_RESERVED_ADDRESS: the linker puts the module at the start of the given range and fails rather than
// load it elsewhere), with kVeneerPages pages after it that the linker is not given: nobody else can map there, so
// b4s_recomp_bridge_wrap always finds its veneer pages next to the module, whatever the address space looks like.
// Where the module lands is then the kernel's mmap randomization alone (the linker adds its own random offset to a
// library it places itself). If that load fails, the reservation goes and a plain dlopen loads the module as before
// (the wrapper then searches for veneer pages near it).
void* OpenModule(const std::string& local, Reservation& r) {
  r = {};
#if defined(__ANDROID__) && !defined(B4S_RECOMP_BRIDGE_TEST)
  const size_t page = size_t(sysconf(_SC_PAGESIZE));
  size_t align = page;
  const size_t span = ModuleSpan(local.c_str(), &align);
  const size_t size = span + kVeneerPages * page, padded = size + align - page;
  void* p = span ? mmap(nullptr, padded, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0) : MAP_FAILED;
  if (p != MAP_FAILED) {
    const uintptr_t at = reinterpret_cast<uintptr_t>(p), base = (at + align - 1) & ~uintptr_t(align - 1);
    if (base > at) {
      munmap(p, base - at);
    }
    if (at + padded > base + size) {
      munmap(reinterpret_cast<void*>(base + size), at + padded - (base + size));
    }
    android_dlextinfo info;
    memset(&info, 0, sizeof info);
    info.flags = ANDROID_DLEXT_RESERVED_ADDRESS;
    info.reserved_addr = reinterpret_cast<void*>(base);
    info.reserved_size = span;
    if (void* handle = android_dlopen_ext(local.c_str(), RTLD_NOW | RTLD_LOCAL, &info)) {
      r = {base, span, size};
      return handle;
    }
    Warn("recomp: %s does not load into the address space reserved for it (%s): loaded without reserved veneer pages",
         local.c_str(), dlerror());
    munmap(reinterpret_cast<void*>(base), size);
  } else {
    Warn("recomp: no address space reserved for %s (%s): loaded without reserved veneer pages", local.c_str(),
         span ? strerror(errno) : "its program headers are unreadable");
  }
#endif
  return dlopen(local.c_str(), RTLD_NOW | RTLD_LOCAL);
}

void LoadModule() {
  const char* path = getenv("B4S_RECOMP");
  if (!path || !*path) {
    return;
  }
  if (!strcmp(path, "none")) {
    Log("recomp: B4S_RECOMP=none: the game runs under FEX only");
    return;
  }
  const std::string local = Stage(path);
  if (local.empty()) {
    Warn("recomp: B4S_RECOMP=%s not loaded: the game runs under FEX only", path);
    return;
  }
  // A module that is not used after all is closed; its reservation stays (PROT_NONE, nothing maps there).
  Reservation reserved;
  void* handle = OpenModule(local, reserved);
  if (!handle) {
    Warn("recomp: cannot load %s: %s; the game runs under FEX only", local.c_str(), dlerror());
    return;
  }
  if (!ModuleCpuOk(handle, local.c_str())) {
    dlclose(handle);
    return;
  }
  const auto* abi = static_cast<const unsigned*>(dlsym(handle, "b4s_recomp_abi"));
  const auto* table = static_cast<const B4SRecompEntry*>(dlsym(handle, "b4s_recomp_table"));
  const auto* src = static_cast<const B4SRecompSrcInfo*>(dlsym(handle, "b4s_recomp_src"));
  const auto* variants = static_cast<const B4SRecompVariant*>(dlsym(handle, "b4s_recomp_variants"));
  const auto bind = reinterpret_cast<B4SRecompBindFn>(dlsym(handle, "b4s_recomp_module_bind"));
  if (!abi || !table) {
    Warn("recomp: %s exports no b4s_recomp_abi / b4s_recomp_table: not used", local.c_str());
    dlclose(handle);
    return;
  }
  if (!bind) {
    Log("recomp: %s has no b4s_recomp_module_bind (not built by tools/recomp/build_module.sh): its calls into the "
        "runtime use whatever b4s_recomp_call the dynamic linker found",
        local.c_str());
  }
  if (b4s_recomp_bridge_load_table(table, *abi, src, variants, bind, local.c_str()) != 0) {
    dlclose(handle);
    return;
  }
  if (!reserved.base) {
    return;
  }
  if (g.text_lo >= reserved.base && g.text_hi <= reserved.base + reserved.span) {
    g.veneer_next = reserved.base + reserved.span;
    g.veneer_hi = reserved.base + reserved.size;
    Log("recomp: %s loaded at %p into reserved address space, %zu veneer pages for host wrappers after it at %p..%p",
        local.c_str(), reinterpret_cast<void*>(reserved.base), kVeneerPages, reinterpret_cast<void*>(g.veneer_next),
        reinterpret_cast<void*>(g.veneer_hi));
  } else { // loaded before, so dlopen returned it where it was: the reservation is unused
    Warn("recomp: %s's code is not in the address space reserved for it (loaded before?): no reserved veneer pages",
         local.c_str());
    munmap(reinterpret_cast<void*>(reserved.base), reserved.size);
  }
}
} // namespace

#ifdef B4S_RECOMP_BRIDGE_TEST
// tools/recomp/bridge_test: the veneer pages LoadModule reserves on Android (the linked-in module has none), and
// ModuleSpan.
extern "C" void b4s_recomp_test_veneer_pages(uintptr_t lo, uintptr_t hi) {
  g.veneer_next = lo;
  g.veneer_hi = hi;
}
extern "C" size_t b4s_recomp_test_module_span(const char* path, size_t* align) {
  return ModuleSpan(path, align);
}
#endif

extern "C" void b4s_recomp_bridge_init(void) {
  LoadModule();
  if (b4s_ndraw_init) { // host wrappers that need the module (B4S_NDRAW_STATS), before any guest code runs
    b4s_ndraw_init();
  }
  if (b4s_diag_init) { // LIFT, 2026-12-03: B4S_DIAG_22690 (b4s/diag_22690.cpp)
    b4s_diag_init();
  }
  if (b4s_job_guard_init) { // JOBCRASH, 2026-12-10: B4S_JOB_GUARD (b4s/job_guard.cpp)
    b4s_job_guard_init();
  }
}
