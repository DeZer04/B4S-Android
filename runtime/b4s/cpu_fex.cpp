// B4S-Android guest CPU on FEXCore (FEX-2611.1). Implements b4s_cpu.h.
//
// Guest code runs from host memory (guest address == host address). Each host thread
// that calls into the guest gets its own FEX thread state, created lazily: a 64-bit code
// segment, a call-ret stack with guard pages, a separate guest stack and FS/GS = TCB.
//
// Guest -> host: every HLE function the guest can call gets a 16-byte x86 stub
//   mov eax, <index> ; mov r10, rcx ; syscall ; ret
// FEX hands the syscall to SyscallHandler::HandleSyscall, which calls the native function
// through b4s_host_call (host_call.S) with the SysV arguments mapped onto AAPCS64.
// Host -> guest: Context::HandleCallback, returning at a 0F 3E (CALLBACKRET) marker.
// Nested host -> guest calls (from inside an HLE call) save and restore the guest state.

#include "b4s_cpu.h"
#include "recomp_bridge.h" // B4S static recompilation (b4s/recomp_bridge.cpp)

#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Core/SignalDelegator.h>
#include <FEXCore/Core/X86Enums.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/AllocatorHooks.h>
#include <FEXCore/Utils/ArchHelpers/Arm64.h>
#include <FEXCore/Utils/LogManager.h>

#include <android/log.h>
#include <asm/hwcap.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

extern "C" uint64_t b4s_host_call(const void* fn, const uint64_t gpr[8], const void* vec, const uint64_t* stack, uint64_t nstack,
                                  void* vret);
extern "C" __attribute__((weak)) uintptr_t runtime_probe_image(uint64_t* size); // b4s/loader.c: the guest image

namespace {

using FEXCore::Core::CPUState;
using FEXCore::Core::InternalThreadState;
namespace X86 = FEXCore::X86State;

constexpr size_t kPage = 4096;
constexpr size_t kStubSize = 16;
constexpr size_t kMaxStubs = 8192;
constexpr size_t kDefaultGuestStack = 2u << 20;
constexpr size_t kGuestStackHeadroom = 256; // stack args read by HandleSyscall stay mapped
constexpr uint64_t kStackArgsCopied = 8;    // SysV stack words passed on beyond x6/x7
constexpr int kCallRetSPReg = 25;           // FEX keeps the call-ret stack pointer in x25

void Fatal(const char* fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
void Fatal(const char* fmt, ...) {
  char msg[512];
  va_list args;
  va_start(args, fmt);
  vsnprintf(msg, sizeof msg, fmt, args);
  va_end(args);
  __android_log_write(ANDROID_LOG_FATAL, "B4S/cpu", msg);
  fprintf(stderr, "STOP: %s\n", msg);
  _exit(70);
}

struct StubInfo {
  const void* fn;
  const char* name;
};

fextl::unique_ptr<FEXCore::Context::Context> CTX;
uint8_t* g_stub_area;
uint64_t g_cbret;               // 0F 3E marker: HandleCallback returns here
std::atomic<uint32_t> g_stub_count {0};
StubInfo g_stubs[kMaxStubs];
std::mutex g_stub_mutex;
uint64_t g_host_fpcr;           // FPCR host code runs with (captured at init)
// B4S, 2026-12-01: guest->host call counts (the watchdog line, the headless progress line) per
// thread, summed when read. One shared counter took a contended read-modify-write on every HLE call
// (~150k a second in battle) from up to eight cores. Threads past kCountedThreads share one.
constexpr size_t kCountedThreads = 1024;
std::atomic<std::atomic<uint64_t>*> g_thread_calls[kCountedThreads];
std::atomic<uint32_t> g_counted_threads {0};
std::atomic<uint64_t> g_shared_calls {0};
thread_local std::atomic<uint64_t>* tl_calls;
inline void CountHleCall() {
  std::atomic<uint64_t>* calls = tl_calls;
  if (!calls) [[unlikely]] {
    const uint32_t slot = g_counted_threads.fetch_add(1, std::memory_order_relaxed);
    calls = slot < kCountedThreads ? new std::atomic<uint64_t> {0} : &g_shared_calls;
    if (slot < kCountedThreads) {
      g_thread_calls[slot].store(calls, std::memory_order_release);
    }
    tl_calls = calls;
  }
  if (calls == &g_shared_calls) {
    calls->fetch_add(1, std::memory_order_relaxed);
  } else {
    calls->store(calls->load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); // one writer
  }
}
// B4S_HLE_STATS=1: calls and time (generic timer ticks) per import; every 10 s the busiest and the
// longest-running ones are printed (blocking imports show where guest threads wait).
bool g_hle_stats;
std::atomic<uint64_t> g_stub_calls[kMaxStubs];
std::atomic<uint64_t> g_stub_ticks[kMaxStubs];

inline uint64_t Ticks() {
  uint64_t t;
  __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t));
  return t;
}
struct sigaction g_prev_sigsegv, g_prev_sigbus;

struct ProfThread;
struct ThreadCpu {
  InternalThreadState* T {};
  uint8_t* callret_alloc {};
  uint8_t* stack_alloc {}; // own guest stack mapping (0 when the runtime supplied one)
  size_t stack_alloc_size {};
  uint8_t* stack_base {};
  size_t stack_size {};
  void* tls {};
  int depth {};
  ProfThread* prof {};    // B4S_JIT_PROFILE: this thread as the sampler sees it
  struct GuestThreadRef* ref {}; // B4S, 2026-12-08: this thread in the stall snapshot's list
};
thread_local ThreadCpu tl;
// The HLE function this thread is in, and the guest rip of the stub that called it (crash reports).
thread_local const char* tl_current_hle;
thread_local uint64_t tl_current_hle_rip;

// B4S, 2026-12-08: every guest thread, for the stall snapshot (b4s_cpu_stall_report, b4s/gpu_stall.h): the import it is
// in and the guest address that called it, read from its thread_locals. A thread joins at its first guest call
// (CurrentThread) and leaves before it exits (b4s_cpu_thread_exit); nothing per call.
struct GuestThreadRef {
  int tid {};
  const char* const* hle {};
  const uint64_t* hle_rip {};
  const uint64_t* native {};
};
constexpr size_t kGuestThreadRefs = 256;
GuestThreadRef g_guest_threads[kGuestThreadRefs];
std::mutex g_guest_threads_mutex;

// B4S, 2026-12-02: B4S_JIT_PROFILE=<Hz> (e.g. 1000; off when unset): which guest functions the guest
// threads spend their CPU in. simpleperf sees FEX's translated code only as unknown[+addr], and FEX's
// own perf map (BlockJITNaming) is written to /tmp, which Android does not have. A sampler thread looks
// at every guest thread <Hz> times a second: when the thread used CPU since the last look (its
// CLOCK_THREAD_CPUTIME_ID clock), that time goes to where it is now: the HLE import it is in, else the
// guest block it entered last (the frame's InlineJITBlockHeader, the block's RIP through
// Context::RestoreRIPFromHostPC). Counts are CPU microseconds (the report's "hz 1000000").
// The first version sampled with a SIGPROF timer per thread and hung the game at its start on the
// phone (2026-12-02); this one sends no signals. The sampler rewrites jitprof-<pid>.txt next to
// game.log every 5 s (B4S_JIT_PROFILE_DIR to choose the directory); tools/phone/jit_profile.py maps
// the RIPs to the eboot's functions. Nothing runs when unset.
constexpr uint64_t kSampleHle = 1ull << 63;   // | the import's name (a string literal)
constexpr uint64_t kSampleHost = 1ull << 62;  // | 0: in host code with no guest block entered yet
constexpr uint64_t kSampleNative = 1ull << 61; // | image offset: recompiled native code (B4S_RECOMP, b4s/recomp_bridge.cpp)
struct ProfThread {
  int tid {};
  std::mutex lock;                            // held while the sampler reads T; the thread's exit takes it
  std::atomic<bool> live {true};
  InternalThreadState* T {};
  const char** hle {};                        // the thread's tl_current_hle
  const uint64_t* native {};                  // the thread's b4s_recomp_native_fn
  clockid_t clock {};
  uint64_t last_cpu_ns {};
};
uint32_t g_prof_hz;
std::mutex g_prof_mutex;
std::vector<ProfThread*> g_prof_threads; // never freed: an exited thread's counts stay in the report
void StartThreadProfile(ThreadCpu& c);
void StopThreadProfile(ThreadCpu& c);

uint64_t ReadFPCR() {
  uint64_t v;
  __asm__ volatile("mrs %0, fpcr" : "=r"(v));
  return v;
}
void WriteFPCR(uint64_t v) {
  __asm__ volatile("msr fpcr, %0" : : "r"(v));
}

class B4SSignalDelegator final : public FEXCore::SignalDelegator {
public:
  uintptr_t GetThunkCallbackRET() const override {
    return g_cbret;
  }
};

class B4SSyscallHandler final : public FEXCore::HLE::SyscallHandler {
public:
  void HandleSyscall(FEXCore::Core::CpuStateFrame* Frame) override {
    auto& S = Frame->State;
    const uint64_t index = S.gregs[X86::REG_RAX] & 0xFFFFFFFFu;
    if (index >= g_stub_count.load(std::memory_order_acquire)) {
      // B4S static recompilation: the trampoline of a recompiled function (b4s/recomp_bridge.cpp)
      // traps with a tagged number; the bridge runs it natively and sets where FEX continues.
      if ((index & ~uint64_t(B4S_RECOMP_ENTRY_MASK)) == B4S_RECOMP_ENTRY_TAG) {
        b4s_recomp_enter_from_fex(Frame, uint32_t(index & B4S_RECOMP_ENTRY_MASK));
        return;
      }
      Fatal("guest syscall with unknown HLE index %llu at rip 0x%llx", (unsigned long long)index, (unsigned long long)S.rip);
    }
    if (!g_stubs[index].fn) {
      Fatal("the game called unresolved import %s (guest rip 0x%llx)", g_stubs[index].name ? g_stubs[index].name : "?",
            (unsigned long long)S.rip);
    }
    CountHleCall();
    if (g_hle_stats) {
      g_stub_calls[index].fetch_add(1, std::memory_order_relaxed);
    }
    const auto* stack = reinterpret_cast<const uint64_t*>(S.gregs[X86::REG_RSP] + 8); // past the stub's return address
    uint64_t gpr[8] = {S.gregs[X86::REG_RDI], S.gregs[X86::REG_RSI], S.gregs[X86::REG_RDX], S.gregs[X86::REG_R10],
                       S.gregs[X86::REG_R8],  S.gregs[X86::REG_R9],  stack[0],              stack[1]};
    alignas(16) uint64_t vec[8][2];
    for (int i = 0; i < 8; ++i) {
      vec[i][0] = S.xmm.sse.data[i][0];
      vec[i][1] = S.xmm.sse.data[i][1];
    }
    alignas(16) uint64_t vret[2];
    S.rip += 2; // resume after the syscall instruction (set first: the call may not return)

    const char* const outer_hle = tl_current_hle;
    const uint64_t outer_rip = tl_current_hle_rip;
    tl_current_hle = g_stubs[index].name;
    tl_current_hle_rip = stack[-1]; // the guest's return address: the call site of the stub
    // B4S: FPCR is written only when the guest's differs from the host's (an FPCR write can stall
    // the pipeline; this runs on every HLE call), and put back if the call left it changed.
    const uint64_t guest_fpcr = ReadFPCR();
    const bool switch_fpcr = guest_fpcr != g_host_fpcr;
    if (switch_fpcr) {
      WriteFPCR(g_host_fpcr);
    }
    const uint64_t start = g_hle_stats ? Ticks() : 0;
    const uint64_t result = b4s_host_call(g_stubs[index].fn, gpr, vec, stack + 2, kStackArgsCopied, vret);
    if (g_hle_stats) {
      g_stub_ticks[index].fetch_add(Ticks() - start, std::memory_order_relaxed);
    }
    if (switch_fpcr || ReadFPCR() != guest_fpcr) {
      WriteFPCR(guest_fpcr);
    }
    tl_current_hle = outer_hle;
    tl_current_hle_rip = outer_rip;

    S.gregs[X86::REG_RAX] = result;
    S.xmm.sse.data[0][0] = vret[0];
    S.xmm.sse.data[0][1] = vret[1];
  }
  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(InternalThreadState*, uint64_t) override {
    return {0, UINT64_MAX, true};
  }
  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }
};

B4SSignalDelegator g_signals;
B4SSyscallHandler g_syscalls;

FEXCore::HostFeatures DetectHost() {
  FEXCore::HostFeatures F {};
  const unsigned long hw = getauxval(AT_HWCAP), hw2 = getauxval(AT_HWCAP2);
  F.SupportsAES = !!(hw & HWCAP_AES);
  F.SupportsCRC = !!(hw & HWCAP_CRC32);
  F.SupportsAtomics = !!(hw & HWCAP_ATOMICS);
  F.SupportsRCPC = !!(hw & HWCAP_LRCPC);
  F.SupportsTSOImm9 = !!(hw & HWCAP_ILRCPC);
  F.SupportsSHA = !!(hw & HWCAP_SHA1) && !!(hw & HWCAP_SHA2);
  F.SupportsPMULL_128Bit = !!(hw & HWCAP_PMULL);
  F.SupportsFlagM = !!(hw & HWCAP_FLAGM);
  F.SupportsFlagM2 = !!(hw2 & HWCAP2_FLAGM2);
  F.SupportsFCMA = !!(hw & HWCAP_FCMA);
  F.SupportsDotProd = !!(hw & HWCAP_ASIMDDP);
  F.SupportsRAND = !!(hw2 & HWCAP2_RNG);
  F.SupportsFRINTTS = !!(hw2 & HWCAP2_FRINT);
  F.SupportsI8MM = !!(hw2 & HWCAP2_I8MM);
  F.SupportsBF16 = !!(hw2 & HWCAP2_BF16);
  F.SupportsCacheMaintenanceOps = 1;
  F.Supports3DNow = 1;
  F.SupportsSSE4a = 1;            // the PS4's Jaguar has SSE4a
  F.SupportsPreserveAllABI = 0;   // safe default: FEX saves registers around its own calls
  uint64_t ctr, dczid;
  __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
  __asm__ volatile("mrs %0, dczid_el0" : "=r"(dczid));
  F.DCacheLineLog2 = (ctr >> 16) & 0xF;
  F.SupportsCLZERO = !(dczid & 0x10) && (4u << (dczid & 0xF)) == 64;
  F.ProcessFeatures.HostType = FEXCore::HostFeatures::HostTypeEnum::Linux;
  F.ProcessFeatures.Is64BitMode = 1;
  F.ProcessFeatures.SupportsAVX = 1;
  for (int cpu = 0; cpu < 64; ++cpu) {
    char path[96];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/regs/identification/midr_el1", cpu);
    FILE* f = fopen(path, "r");
    if (!f) {
      break;
    }
    unsigned long long midr = 0;
    if (fscanf(f, "%llx", &midr) == 1) {
      F.CPUMIDRs.push_back(static_cast<uint32_t>(midr));
    }
    fclose(f);
  }
  if (F.CPUMIDRs.empty()) {
    uint64_t midr;
    __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
    F.CPUMIDRs.push_back(static_cast<uint32_t>(midr));
  }
  return F;
}

// Lazily creates the FEX thread state for the calling host thread.
ThreadCpu& CurrentThread() {
  ThreadCpu& c = tl;
  if (c.T) {
    return c;
  }
  FEXCore::Allocator::InitializeThread();
  c.T = CTX->CreateThread();

  auto* gdt = new CPUState::gdt_segment[32] {};
  auto& cs = gdt[CPUState::DEFAULT_USER_CS];
  CPUState::SetGDTBase(&cs, 0);
  CPUState::SetGDTLimit(&cs, 0xF'FFFFU);
  cs.L = 1;
  cs.D = 0;
  auto& S = c.T->CurrentFrame->State;
  S.segment_arrays[CPUState::SEGMENT_ARRAY_INDEX_GDT] = gdt;
  S.segment_arrays[CPUState::SEGMENT_ARRAY_INDEX_LDT] = gdt;
  S.cs_idx = CPUState::DEFAULT_USER_CS << 3;
  S.cs_cached = CPUState::CalculateGDTBase(cs);

  const size_t callret = InternalThreadState::CALLRET_STACK_SIZE;
  c.callret_alloc = static_cast<uint8_t*>(mmap(nullptr, callret + 2 * kPage, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  if (c.callret_alloc == MAP_FAILED) {
    Fatal("cannot map the FEX call-ret stack");
  }
  c.T->CallRetStackBase = c.callret_alloc + kPage;
  mprotect(c.T->CallRetStackBase, callret, PROT_READ | PROT_WRITE);
  S.callret_sp = reinterpret_cast<uint64_t>(c.T->CallRetStackBase) + callret / 4;

  if (!c.stack_base) {
    c.stack_alloc_size = kDefaultGuestStack + kPage;
    c.stack_alloc = static_cast<uint8_t*>(mmap(nullptr, c.stack_alloc_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (c.stack_alloc == MAP_FAILED) {
      Fatal("cannot map a guest stack");
    }
    mprotect(c.stack_alloc, kPage, PROT_NONE); // guard page below
    c.stack_base = c.stack_alloc + kPage;
    c.stack_size = kDefaultGuestStack;
  }

  S.fs_cached = S.gs_cached = reinterpret_cast<uint64_t>(c.tls);
  S.mxcsr = 0x1F80;
  CTX->SetFlagsFromCompactedEFLAGS(c.T, 0x202);
  c.T->CurrentFrame->Pointers.ThunkCallbackRet = g_cbret;
  if (g_prof_hz) {
    StartThreadProfile(c);
  }
  {
    // B4S, 2026-12-08: the stall snapshot's list of guest threads.
    std::lock_guard lock(g_guest_threads_mutex);
    for (auto& ref : g_guest_threads) {
      if (ref.tid == 0) {
        ref.hle = &tl_current_hle;
        ref.hle_rip = &tl_current_hle_rip;
        ref.native = &b4s_recomp_native_fn;
        ref.tid = gettid();
        c.ref = &ref;
        break;
      }
    }
  }
  return c;
}

void ChainSignal(const struct sigaction& prev, int sig, siginfo_t* info, void* uc) {
  if (prev.sa_flags & SA_SIGINFO) {
    if (prev.sa_sigaction) {
      prev.sa_sigaction(sig, info, uc);
      return;
    }
  } else if (prev.sa_handler != SIG_DFL && prev.sa_handler != SIG_IGN) {
    prev.sa_handler(sig);
    return;
  }
  signal(sig, SIG_DFL); // nothing else handles it: let the default action happen
  raise(sig);
}

// SIGBUS: unaligned atomic/TSO accesses inside JIT code (no LSE2 on Cortex-A78) get backpatched.
void OnSigbus(int sig, siginfo_t* info, void* raw) {
  auto* uc = static_cast<ucontext_t*>(raw);
  ThreadCpu& c = tl;
  const uintptr_t pc = uc->uc_mcontext.pc;
  if (c.T && CTX->IsAddressInCodeBuffer(c.T, pc)) {
    const auto offset = FEXCore::ArchHelpers::Arm64::HandleUnalignedAccess(
      c.T, FEXCore::ArchHelpers::Arm64::UnalignedHandlerType::HalfBarrier, pc, reinterpret_cast<uint64_t*>(uc->uc_mcontext.regs));
    if (offset) {
      uc->uc_mcontext.pc = pc + *offset;
      return;
    }
  }
  // B4S static recompilation: the same for recompiled native code, whose TSO loads and stores are
  // LDAR/STLR as well (b4s_recomp.h B4S_LD/B4S_ST); emulated in place (not JIT code, nothing to backpatch).
  if (c.T && b4s_recomp_owns_pc(pc)) {
    const auto offset = FEXCore::ArchHelpers::Arm64::HandleUnalignedAccess(
      c.T, FEXCore::ArchHelpers::Arm64::UnalignedHandlerType::HalfBarrier, pc, reinterpret_cast<uint64_t*>(uc->uc_mcontext.regs),
      false);
    if (offset) {
      b4s_recomp_note_unaligned(pc);
      uc->uc_mcontext.pc = pc + *offset;
      return;
    }
  }
  ChainSignal(g_prev_sigbus, sig, info, raw);
}

// SIGSEGV: a call-ret stack overflow/underflow resets FEX's call-ret pointer; everything
// else (GPU page tracking, guest faults, real crashes) goes to the runtime's handler.
void OnSigsegv(int sig, siginfo_t* info, void* raw) {
  auto* uc = static_cast<ucontext_t*>(raw);
  ThreadCpu& c = tl;
  const auto addr = reinterpret_cast<uintptr_t>(info->si_addr);
  if (c.T && c.callret_alloc) {
    const auto lo = reinterpret_cast<uintptr_t>(c.callret_alloc);
    const auto hi = lo + InternalThreadState::CALLRET_STACK_SIZE + 2 * kPage;
    if (addr >= lo && addr < hi) {
      uc->uc_mcontext.regs[kCallRetSPReg] = reinterpret_cast<uint64_t>(c.T->CallRetStackBase) + InternalThreadState::CALLRET_STACK_SIZE / 4;
      return;
    }
  }
  ChainSignal(g_prev_sigsegv, sig, info, raw);
}

void FexAssert(const char* message) {
  Fatal("FEX assertion: %s", message);
}

void FexMessage(LogMan::DebugLevels level, const char* message) {
  const int prio = level <= LogMan::ERROR ? ANDROID_LOG_ERROR : level == LogMan::INFO ? ANDROID_LOG_INFO : ANDROID_LOG_DEBUG;
  __android_log_write(prio, "B4S/fex", message);
  if (level <= LogMan::ERROR) {
    fprintf(stderr, "[FEX %s] %s\n", LogMan::DebugLevelStr(level), message);
  }
}

} // namespace

// The 20 imports with the largest growth of `counter` since the last report.
void PrintTop(const char* title, std::atomic<uint64_t>* counter, uint64_t* last, uint32_t count, double scale,
              const char* unit) {
  uint32_t top[20] = {};
  uint64_t top_delta[20] = {};
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t now = counter[i].load(std::memory_order_relaxed);
    uint64_t delta = now - last[i];
    last[i] = now;
    uint32_t index = i;
    for (int k = 0; k < 20 && delta; ++k) {
      if (delta > top_delta[k]) {
        std::swap(delta, top_delta[k]);
        std::swap(index, top[k]);
      }
    }
  }
  char line[2048];
  int n = snprintf(line, sizeof line, "%s:", title);
  for (int k = 0; k < 20 && top_delta[k] && n < (int)sizeof line - 96; ++k) {
    n += snprintf(line + n, sizeof line - n, " %s=%.0f%s", g_stubs[top[k]].name ? g_stubs[top[k]].name : "?",
                  double(top_delta[k]) * scale, unit);
  }
  printf("%s\n", line);
}

void HleStatsReporter() {
  static uint64_t last_calls[kMaxStubs], last_ticks[kMaxStubs];
  uint64_t frequency;
  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
  for (;;) {
    sleep(10);
    const uint32_t count = g_stub_count.load(std::memory_order_acquire);
    PrintTop("HLE stats (calls in 10 s)", g_stub_calls, last_calls, count, 1.0, "");
    PrintTop("HLE time (ms in 10 s, all threads)", g_stub_ticks, last_ticks, count, 1000.0 / double(frequency), "ms");
  }
}

namespace {
// B4S_JIT_PROFILE: a thread joins the sampler's list (CurrentThread), and leaves it before FEX frees
// its state (b4s_cpu_thread_exit).
void StartThreadProfile(ThreadCpu& c) {
  auto* r = new ProfThread;
  r->tid = gettid();
  r->T = c.T;
  r->hle = &tl_current_hle;
  r->native = &b4s_recomp_native_fn;
  if (pthread_getcpuclockid(pthread_self(), &r->clock) != 0) {
    delete r;
    return;
  }
  c.prof = r;
  std::lock_guard lock(g_prof_mutex);
  g_prof_threads.push_back(r);
}

void StopThreadProfile(ThreadCpu& c) {
  if (!c.prof) {
    return;
  }
  std::lock_guard lock(c.prof->lock);
  c.prof->live.store(false, std::memory_order_relaxed);
  c.prof->T = nullptr;
  c.prof = nullptr;
}

void ProfReporter(std::string path) {
  pthread_setname_np(pthread_self(), "B4S:jitprof");
  struct Counts {
    int tid {};
    std::string name;
    std::unordered_map<uint64_t, uint64_t> hits;
    uint64_t total {}, lost {};
  };
  std::vector<std::pair<ProfThread*, Counts>> all; // in the order the threads started
  const auto start = std::chrono::steady_clock::now();
  const uint64_t stubs_begin = reinterpret_cast<uint64_t>(g_stub_area);
  const uint64_t stubs_end = stubs_begin + kStubSize * (kMaxStubs + 1);
  const long period_ns = 1'000'000'000L / long(g_prof_hz);
  for (uint64_t tick = 1;; ++tick) {
    const timespec period {0, period_ns};
    nanosleep(&period, nullptr);
    {
      std::lock_guard lock(g_prof_mutex);
      for (size_t i = all.size(); i < g_prof_threads.size(); ++i) {
        all.push_back({g_prof_threads[i], Counts {}});
        all.back().second.tid = g_prof_threads[i]->tid;
      }
    }
    for (auto& [r, k] : all) {
      std::lock_guard lock(r->lock);
      if (!r->live.load(std::memory_order_relaxed)) {
        continue;
      }
      timespec now {};
      if (clock_gettime(r->clock, &now) != 0) {
        continue;
      }
      const uint64_t cpu_ns = uint64_t(now.tv_sec) * 1'000'000'000ull + uint64_t(now.tv_nsec);
      const uint64_t used_us = (cpu_ns - r->last_cpu_ns) / 1000;
      if (!r->last_cpu_ns || !used_us) {
        r->last_cpu_ns = cpu_ns;
        continue;
      }
      r->last_cpu_ns = cpu_ns;
      uint64_t sample;
      if (const char* hle = __atomic_load_n(r->hle, __ATOMIC_RELAXED)) {
        sample = kSampleHle | reinterpret_cast<uintptr_t>(hle);
      } else if (const uint64_t native = __atomic_load_n(r->native, __ATOMIC_RELAXED)) {
        sample = kSampleNative | native;
      } else if (const uint64_t header = __atomic_load_n(&r->T->CurrentFrame->State.InlineJITBlockHeader, __ATOMIC_RELAXED)) {
        sample = CTX->RestoreRIPFromHostPC(r->T, header); // the block's first guest instruction
      } else {
        sample = kSampleHost;
      }
      k.hits[sample] += used_us;
      k.total += used_us;
    }
    if (tick % (uint64_t(g_prof_hz) * 5)) {
      continue;
    }

    uint64_t image_size = 0;
    const uint64_t image = runtime_probe_image ? runtime_probe_image(&image_size) : 0;
    std::string out;
    char line[512];
    snprintf(line, sizeof line,
             "# B4S jitprof (b4s/cpu_fex.cpp, B4S_JIT_PROFILE): each guest thread's CPU time in microseconds\n"
             "# (\"hz 1000000\"), looked at %u times a second. R <rip>: the guest block it was in; H <import>: inside\n"
             "# that HLE import (\"inline\": its stub ran in guest code); P: host code before any guest block.\n"
             "# Read with tools/phone/jit_profile.py.\n"
             "version 1\npid %d hz 1000000 seconds %.1f\nimage 0x%llx 0x%llx\n",
             g_prof_hz, getpid(), std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(),
             (unsigned long long)image, (unsigned long long)image_size);
    out += line;
    for (auto& [r, k] : all) {
      if (r->live.load(std::memory_order_relaxed) || k.name.empty()) {
        char comm_path[64], comm[64] = "";
        snprintf(comm_path, sizeof comm_path, "/proc/self/task/%d/comm", k.tid);
        if (FILE* f = fopen(comm_path, "r")) {
          if (fgets(comm, sizeof comm, f)) {
            comm[strcspn(comm, "\n")] = 0;
          }
          fclose(f);
        }
        if (comm[0]) {
          for (char* p = comm; *p; ++p) {
            *p = *p == ' ' ? '_' : *p; // one word in the report
          }
          k.name = comm;
        }
      }
      if (!k.total) {
        continue;
      }
      // Host PCs grouped by place, stub RIPs by import; guest RIPs as they are.
      std::unordered_map<std::string, uint64_t> places;
      std::vector<std::pair<uint64_t, std::string>> rows;
      for (const auto& [sample, count] : k.hits) {
        if (sample & kSampleHle) {
          places["H " + std::string(reinterpret_cast<const char*>(sample & ~kSampleHle))] += count;
        } else if (sample & kSampleHost) {
          places["P host"] += count;
        } else if (sample & kSampleNative) {
          snprintf(line, sizeof line, "N recomp 0x%llx", (unsigned long long)(sample & ~kSampleNative));
          places[line] += count;
        } else if (sample >= stubs_begin && sample < stubs_end && sample >= stubs_begin + kStubSize) {
          const uint64_t index = (sample - stubs_begin) / kStubSize - 1;
          const char* name = index < g_stub_count.load(std::memory_order_acquire) ? g_stubs[index].name : nullptr;
          places[std::string("H ") + (name ? name : "?") + " inline"] += count;
        } else {
          snprintf(line, sizeof line, "R %llx", (unsigned long long)sample);
          rows.push_back({count, line});
        }
      }
      for (auto& [place, count] : places) {
        rows.push_back({count, place});
      }
      std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
      snprintf(line, sizeof line, "thread %d %s samples %llu lost %llu\n", k.tid, k.name.empty() ? "?" : k.name.c_str(),
               (unsigned long long)k.total, (unsigned long long)k.lost);
      out += line;
      for (const auto& [count, text] : rows) {
        snprintf(line, sizeof line, "%llu %s\n", (unsigned long long)count, text.c_str());
        out += line;
      }
    }
    // Whole file each time, replaced in one step: a pull mid-write still gets the previous report.
    const std::string tmp = path + ".tmp";
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
      continue;
    }
    const char* p = out.data();
    size_t left = out.size();
    while (left) {
      const ssize_t n = write(fd, p, left);
      if (n <= 0) {
        break;
      }
      p += n;
      left -= size_t(n);
    }
    close(fd);
    rename(tmp.c_str(), path.c_str());
  }
}
} // namespace

extern "C" int b4s_cpu_init(void) {
  if (CTX) {
    return 0;
  }
  if (const char* stats = getenv("B4S_HLE_STATS"); stats && stats[0] == '1') {
    g_hle_stats = true;
    std::thread(HleStatsReporter).detach();
  }
  LogMan::Throw::InstallHandler(FexAssert);
  LogMan::Msg::InstallHandler(FexMessage);
  FEXCore::Config::Initialize();
  FEXCore::Config::Load();
  FEXCore::Config::ReloadMetaLayer();
  FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "1");
  // The game's code is loaded and relocated before it runs and never rewritten afterwards.
  FEXCore::Config::Set(FEXCore::Config::CONFIG_SMCCHECKS, "0");
  // Experiments, FEX's defaults otherwise: B4S_FEX_TSO=0 drops the x86 memory-ordering emulation
  // (plain loads/stores instead of LDAPR/STLR: unsafe for code that publishes data without a lock),
  // B4S_FEX_HALFBARRIER, B4S_FEX_X87REDUCED, B4S_FEX_MULTIBLOCK=0/1.
  static const struct {
    const char* env;
    FEXCore::Config::ConfigOption option;
  } kOverrides[] = {
    {"B4S_FEX_TSO", FEXCore::Config::CONFIG_TSOENABLED},
    {"B4S_FEX_HALFBARRIER", FEXCore::Config::CONFIG_HALFBARRIERTSOENABLED},
    {"B4S_FEX_X87REDUCED", FEXCore::Config::CONFIG_X87REDUCEDPRECISION},
    {"B4S_FEX_MULTIBLOCK", FEXCore::Config::CONFIG_MULTIBLOCK},
  };
  for (const auto& o : kOverrides) {
    if (const char* value = getenv(o.env); value && (value[0] == '0' || value[0] == '1')) {
      FEXCore::Config::Set(o.option, value[0] == '1' ? "1" : "0");
      __android_log_print(ANDROID_LOG_INFO, "B4S/fex", "%s=%c", o.env, value[0]);
      printf("[INFO ] [fex     ] %s=%c\n", o.env, value[0]);
    }
  }

  g_host_fpcr = ReadFPCR();
  CTX = FEXCore::Context::Context::CreateNewContext(DetectHost());
  CTX->SetSignalDelegator(&g_signals);
  CTX->SetSyscallHandler(&g_syscalls);
  if (!CTX->InitCore()) {
    return -1;
  }

  // Stub area: slot 0 holds the callback-return marker, HLE stubs follow.
  const size_t size = kStubSize * (kMaxStubs + 1);
  g_stub_area = static_cast<uint8_t*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  if (g_stub_area == MAP_FAILED) {
    return -1;
  }
  memset(g_stub_area, 0xCC, size); // int3 padding
  g_stub_area[0] = 0x0F;
  g_stub_area[1] = 0x3E;
  g_cbret = reinterpret_cast<uint64_t>(g_stub_area);

  struct sigaction sa {};
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
  sigemptyset(&sa.sa_mask);
  sa.sa_sigaction = OnSigbus;
  sigaction(SIGBUS, &sa, &g_prev_sigbus);
  sa.sa_sigaction = OnSigsegv;
  sigaction(SIGSEGV, &sa, &g_prev_sigsegv);

  if (const char* hz = getenv("B4S_JIT_PROFILE"); hz && atoi(hz) > 0) {
    g_prof_hz = uint32_t(std::clamp(atoi(hz), 10, 10000));
    std::string dir = "/data/local/tmp"; // the adb harness; the app: next to game.log
    if (const char* chosen = getenv("B4S_JIT_PROFILE_DIR"); chosen && *chosen) {
      dir = chosen;
    } else if (const char* log = getenv("B4S_LOG_FILE"); log && strrchr(log, '/')) {
      dir.assign(log, strrchr(log, '/'));
    }
    const std::string path = dir + "/jitprof-" + std::to_string(getpid()) + ".txt";
    std::thread(ProfReporter, path).detach();
    __android_log_print(ANDROID_LOG_INFO, "B4S/fex", "JIT profile: %u Hz per guest thread, %s", g_prof_hz, path.c_str());
    printf("[INFO ] [fex     ] JIT profile: each guest thread looked at %u times a second, report %s\n", g_prof_hz, path.c_str());
  }
  return 0;
}

extern "C" uint64_t b4s_host_stub(const void* fn, const char* name) {
  std::lock_guard lock(g_stub_mutex);
  const uint32_t index = g_stub_count.load(std::memory_order_relaxed);
  if (index >= kMaxStubs) {
    return 0;
  }
  g_stubs[index] = {fn, name};
  uint8_t* stub = g_stub_area + kStubSize * (index + 1);
  const uint8_t code[] = {
    0xB8, uint8_t(index), uint8_t(index >> 8), uint8_t(index >> 16), uint8_t(index >> 24), // mov eax, index
    0x49, 0x89, 0xCA,                                                                    // mov r10, rcx
    0x0F, 0x05,                                                                          // syscall
    0xC3,                                                                                // ret
  };
  memcpy(stub, code, sizeof code);
  g_stub_count.store(index + 1, std::memory_order_release);
  return reinterpret_cast<uint64_t>(stub);
}

// B4S, 2026-12-01: stubs that run the body of a trivial import in guest code, inside the translated
// block, instead of leaving it through the syscall path (block exit, the dispatcher, HandleSyscall,
// the stub's ret looked up again) on every call. Battle, 2026-12-01 (B4S_HLE_STATS): libc memcpy
// ~100k calls a second, sceGnmIsUserPaEnabled ~17k. memcpy and memset become rep movsb / rep stosb:
// FEX's MemCpy/MemSet ops (32-byte ldp/stp loops, plain loads and stores as in the host memcpy since
// MemcpySetTSOEnabled is off). A null pointer still takes the HLE function `fn` (runtime.c reports
// and ignores it). Two stub slots: the inline body, then the usual syscall stub as its slow path.
extern "C" uint64_t b4s_host_stub_inline(const void* fn, const char* name, int kind) {
  std::lock_guard lock(g_stub_mutex);
  const uint32_t index = g_stub_count.load(std::memory_order_relaxed);
  if (index + 2 > kMaxStubs) {
    return 0;
  }
  g_stubs[index] = {fn, name};
  g_stubs[index + 1] = {nullptr, "(inline stub)"};
  uint8_t code[2 * kStubSize];
  size_t n = 0;
  const auto put = [&](std::initializer_list<uint8_t> bytes) {
    for (const uint8_t b : bytes) {
      code[n++] = b;
    }
  };
  switch (kind) {
  case B4S_INLINE_MEMCPY:
    put({0x48, 0x85, 0xFF,   // test rdi, rdi
         0x74, 0x0E,         // jz slow
         0x48, 0x85, 0xF6,   // test rsi, rsi
         0x74, 0x09,         // jz slow
         0x48, 0x89, 0xF8,   // mov rax, rdi
         0x48, 0x89, 0xD1,   // mov rcx, rdx
         0xF3, 0xA4,         // rep movsb
         0xC3});             // ret
    break;
  case B4S_INLINE_MEMSET:
    put({0x48, 0x85, 0xFF,   // test rdi, rdi
         0x74, 0x0E,         // jz slow
         0x49, 0x89, 0xF8,   // mov r8, rdi
         0x89, 0xF0,         // mov eax, esi
         0x48, 0x89, 0xD1,   // mov rcx, rdx
         0xF3, 0xAA,         // rep stosb
         0x4C, 0x89, 0xC0,   // mov rax, r8
         0xC3});             // ret
    break;
  case B4S_INLINE_RETURN0:
    put({0x31, 0xC0, 0xC3}); // xor eax, eax; ret
    break;
  default: return 0;
  }
  if (kind != B4S_INLINE_RETURN0 && n != 19) { // the jz targets above: slow = offset 19
    Fatal("inline stub %d: body is %zu bytes, not 19", kind, n);
  }
  put({0xB8, uint8_t(index), uint8_t(index >> 8), uint8_t(index >> 16), uint8_t(index >> 24), // slow: mov eax, index
       0x49, 0x89, 0xCA,                                                                    // mov r10, rcx
       0x0F, 0x05,                                                                          // syscall
       0xC3});                                                                              // ret
  uint8_t* stub = g_stub_area + kStubSize * (index + 1);
  memcpy(stub, code, n);
  g_stub_count.store(index + 2, std::memory_order_release);
  return reinterpret_cast<uint64_t>(stub);
}

extern "C" void b4s_cpu_set_tls(void* tcb) {
  tl.tls = tcb;
  if (tl.T) {
    auto& S = tl.T->CurrentFrame->State;
    S.fs_cached = S.gs_cached = reinterpret_cast<uint64_t>(tcb);
  }
}

extern "C" void b4s_cpu_set_guest_stack(void* base, uint64_t size) {
  ThreadCpu& c = tl;
  if (c.stack_alloc) {
    munmap(c.stack_alloc, c.stack_alloc_size);
    c.stack_alloc = nullptr;
  }
  if (!base) {
    // Own stack of `size` bytes with a guard page below, freed in b4s_cpu_thread_exit.
    size = (size + kPage - 1) & ~uint64_t(kPage - 1);
    c.stack_alloc_size = size + kPage;
    c.stack_alloc = static_cast<uint8_t*>(mmap(nullptr, c.stack_alloc_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (c.stack_alloc == MAP_FAILED) {
      Fatal("cannot map a %llu-byte guest stack", (unsigned long long)size);
    }
    mprotect(c.stack_alloc, kPage, PROT_NONE);
    base = c.stack_alloc + kPage;
  }
  c.stack_base = static_cast<uint8_t*>(base);
  c.stack_size = size;
}

extern "C" uint64_t b4s_guest_call(uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
  // B4S static recompilation: B4S_RECOMP's module is loaded and its entries patched before the first
  // guest code runs (the loader has relocated and patched the image by then; FEX has compiled nothing).
  static std::once_flag recomp_once;
  std::call_once(recomp_once, b4s_recomp_bridge_init);
  ThreadCpu& c = CurrentThread();
  auto& S = c.T->CurrentFrame->State;
  const bool nested = c.depth > 0;
  CPUState* saved = nullptr;
  uint64_t rsp;
  if (nested) {
    // Inside an HLE call: keep the interrupted guest frame (and its red zone) intact.
    saved = static_cast<CPUState*>(malloc(sizeof(CPUState)));
    memcpy(saved, &S, sizeof(CPUState));
    rsp = (S.gregs[X86::REG_RSP] - 128) & ~uint64_t(15);
  } else {
    rsp = (reinterpret_cast<uint64_t>(c.stack_base) + c.stack_size - kGuestStackHeadroom) & ~uint64_t(15);
  }
  S.gregs[X86::REG_RDI] = a0;
  S.gregs[X86::REG_RSI] = a1;
  S.gregs[X86::REG_RDX] = a2;
  S.gregs[X86::REG_RCX] = a3;
  S.gregs[X86::REG_R8] = a4;
  S.gregs[X86::REG_R9] = a5;
  S.gregs[X86::REG_RSP] = rsp - 8; // HandleCallback pushes 16 bytes: entry rsp = 8 mod 16

  ++c.depth;
  const uint64_t host_fpcr = ReadFPCR();
  CTX->HandleCallback(c.T, fn);
  WriteFPCR(host_fpcr);
  --c.depth;

  const uint64_t result = S.gregs[X86::REG_RAX];
  if (saved) {
    memcpy(&S, saved, sizeof(CPUState));
    free(saved);
  }
  return result;
}

extern "C" void b4s_cpu_thread_exit(void) {
  ThreadCpu& c = tl;
  if (!c.T) {
    return;
  }
  StopThreadProfile(c);
  if (c.ref) {
    std::lock_guard lock(g_guest_threads_mutex); // B4S, 2026-12-08: out of the stall snapshot's list
    c.ref->tid = 0;
  }
  CTX->DestroyThread(c.T);
  munmap(c.callret_alloc, InternalThreadState::CALLRET_STACK_SIZE + 2 * kPage);
  if (c.stack_alloc) {
    munmap(c.stack_alloc, c.stack_alloc_size);
  }
  c = ThreadCpu {};
}

extern "C" uint64_t b4s_cpu_hle_calls(void) {
  uint64_t total = g_shared_calls.load(std::memory_order_relaxed);
  const uint32_t threads = std::min<uint32_t>(g_counted_threads.load(std::memory_order_relaxed), kCountedThreads);
  for (uint32_t i = 0; i < threads; ++i) {
    if (const auto* calls = g_thread_calls[i].load(std::memory_order_acquire)) {
      total += calls->load(std::memory_order_relaxed);
    }
  }
  return total;
}

// B4S, 2026-12-08: the stall snapshot's guest threads (b4s/gpu_stall.c): the import each is in now (a host wait: a
// kernel object, a GPU label, a flip) and the guest address that called it, else the recompiled function it runs.
extern "C" void b4s_stall_printf(const char* format, ...) __attribute__((format(printf, 1, 2)));
extern "C" int b4s_stall_peek(const void* address, void* out, uint64_t size);
extern "C" void b4s_cpu_stall_report(void) {
  std::unique_lock lock(g_guest_threads_mutex, std::defer_lock);
  for (int i = 0; i < 50 && !lock.try_lock(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1)); // a thread starting or exiting
  }
  if (!lock.owns_lock()) {
    b4s_stall_printf("guest threads: the list is locked");
    return;
  }
  const uint64_t image = runtime_probe_image ? uint64_t(runtime_probe_image(nullptr)) : 0;
  std::string line;
  unsigned in_hle = 0, total = 0;
  for (const auto& ref : g_guest_threads) {
    if (ref.tid == 0) {
      continue;
    }
    ++total;
    // The thread's own variables, read while it runs, without faulting: a host thread that ran guest code may have
    // ended without b4s_cpu_thread_exit, its thread_locals gone.
    const char* hle_ptr = nullptr;
    uint64_t site = 0, native = 0;
    if (!b4s_stall_peek(ref.hle, &hle_ptr, sizeof(hle_ptr)) || !b4s_stall_peek(ref.hle_rip, &site, sizeof(site)) ||
        !b4s_stall_peek(ref.native, &native, sizeof(native))) {
      continue;
    }
    char hle_name[48] = "";
    const char* hle = nullptr;
    for (size_t size = sizeof(hle_name) - 1; hle_ptr && !hle && size >= 8; size /= 2) {
      if (b4s_stall_peek(hle_ptr, hle_name, size)) {
        hle_name[size] = 0;
        hle = hle_name;
      }
    }
    char name[32] = "?";
    char path[64];
    snprintf(path, sizeof(path), "/proc/self/task/%d/comm", ref.tid);
    if (FILE* f = fopen(path, "re")) {
      if (fgets(name, sizeof(name), f)) {
        name[strcspn(name, "\n")] = 0;
      }
      fclose(f);
    }
    char item[200];
    if (hle) {
      ++in_hle;
      snprintf(item, sizeof(item), " %d %s: %s from +0x%llx;", ref.tid, name, hle,
               (unsigned long long)(site >= image && image ? site - image : site));
    } else {
      snprintf(item, sizeof(item), " %d %s: guest code (native +0x%llx);", ref.tid, name, (unsigned long long)native);
    }
    line += item;
    if (line.size() > 700) {
      b4s_stall_printf("guest threads:%s", line.c_str());
      line.clear();
    }
  }
  if (!line.empty()) {
    b4s_stall_printf("guest threads:%s", line.c_str());
  }
  b4s_stall_printf("guest threads: %u, %u of them in an import (a host function; image offsets)", total, in_hle);
}

extern "C" const char* b4s_cpu_current_hle(uint64_t* guest_call_site) {
  if (guest_call_site) {
    *guest_call_site = tl_current_hle_rip;
  }
  return tl_current_hle;
}

// ---- B4S static recompilation (b4s/recomp_bridge.cpp): HLE imports called from native code ----
extern "C" int b4s_cpu_hle_stub_info(uint64_t address, uint32_t* index, const void** fn, const char** name) {
  const uint64_t base = reinterpret_cast<uint64_t>(g_stub_area);
  if (!g_stub_area || address < base + kStubSize || address >= base + kStubSize * (kMaxStubs + 1) || (address - base) % kStubSize) {
    return 0;
  }
  const uint64_t i = (address - base) / kStubSize - 1;
  // An unresolved import (or an inline stub's second half) has no function: FEX runs the stub, which
  // reports it as before.
  if (i >= g_stub_count.load(std::memory_order_acquire) || !g_stubs[i].fn) {
    return 0;
  }
  *index = uint32_t(i);
  *fn = g_stubs[i].fn;
  *name = g_stubs[i].name;
  return 1;
}

extern "C" void b4s_cpu_hle_begin(uint32_t index, uint64_t call_site, B4SHleScope* scope) {
  CountHleCall();
  if (g_hle_stats) {
    g_stub_calls[index].fetch_add(1, std::memory_order_relaxed);
  }
  scope->outer_hle = tl_current_hle;
  scope->outer_site = tl_current_hle_rip;
  tl_current_hle = g_stubs[index].name;
  tl_current_hle_rip = call_site;
  scope->guest_fpcr = ReadFPCR();
  scope->switched = scope->guest_fpcr != g_host_fpcr;
  if (scope->switched) {
    WriteFPCR(g_host_fpcr);
  }
  scope->index = index;
  scope->start = g_hle_stats ? Ticks() : 0;
}

extern "C" void b4s_cpu_hle_end(const B4SHleScope* scope) {
  if (g_hle_stats) {
    g_stub_ticks[scope->index].fetch_add(Ticks() - scope->start, std::memory_order_relaxed);
  }
  if (scope->switched || ReadFPCR() != scope->guest_fpcr) {
    WriteFPCR(scope->guest_fpcr);
  }
  tl_current_hle = scope->outer_hle;
  tl_current_hle_rip = scope->outer_site;
}
