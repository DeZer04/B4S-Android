// fexprobe: B4S-Android Phase 1 spike.
// Embeds FEXCore in a plain Android executable and runs small x86-64 functions on host
// memory (guest address == host address): integer, SSE, AVX-256, guest->host HLE calls
// through `syscall`, and FS-based TLS. Then times JIT'd loops against native ARM64.
// Run from adb shell: ./fexprobe

#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Core/SignalDelegator.h>
#include <FEXCore/Core/X86Enums.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/AllocatorHooks.h>
#include <FEXCore/Utils/LogManager.h>

#include <asm/hwcap.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "guest_blob.h"

namespace {

using FEXCore::Core::CPUState;
using FEXCore::Core::InternalThreadState;
namespace X86 = FEXCore::X86State;

uint8_t* g_guest;     // guest code, copied from kGuestCode
uint64_t g_cbret;     // address of the 0F 3E callback-return marker
uint64_t g_stack_top; // 16-byte aligned top of the guest stack
int g_failures;

uint64_t Guest(uint32_t offset) {
  return reinterpret_cast<uint64_t>(g_guest) + offset;
}

double NowMs() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

void Check(const char* name, bool ok, const char* detail) {
  printf("[%s] %-34s %s\n", ok ? "PASS" : "FAIL", name, detail);
  g_failures += !ok;
}

// Fatal-signal reporter: the spike installs no recovery, it only says where it died.
void OnFatalSignal(int sig, siginfo_t* info, void* raw) {
  auto* uc = static_cast<ucontext_t*>(raw);
  char msg[160];
  int n = snprintf(msg, sizeof msg, "FATAL signal %d code %d addr %p pc 0x%llx\n", sig, info->si_code, info->si_addr,
                   static_cast<unsigned long long>(uc->uc_mcontext.pc));
  write(2, msg, n);
  _exit(128 + sig);
}

void InstallFatalSignals() {
  struct sigaction sa {};
  sa.sa_sigaction = OnFatalSignal;
  sa.sa_flags = SA_SIGINFO;
  for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE}) {
    sigaction(sig, &sa, nullptr);
  }
}

class ProbeSignalDelegator final : public FEXCore::SignalDelegator {
public:
  uintptr_t GetThunkCallbackRET() const override {
    return g_cbret;
  }
};

// Guest->host calls. Stubs do `mov eax, IDX; mov r10, rcx; syscall; ret`; FEX leaves
// rip on the syscall instruction, so the handler steps over it.
class ProbeSyscallHandler final : public FEXCore::HLE::SyscallHandler {
public:
  uint64_t Calls = 0;

  void HandleSyscall(FEXCore::Core::CpuStateFrame* Frame) override {
    auto& S = Frame->State;
    ++Calls;
    switch (S.gregs[X86::REG_RAX]) {
    case 1: S.gregs[X86::REG_RAX] = S.gregs[X86::REG_RDI] * S.gregs[X86::REG_RSI]; break;
    default: S.gregs[X86::REG_RAX] = ~0ULL; break;
    }
    S.rip += 2;
  }
  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(InternalThreadState*, uint64_t) override {
    return {0, UINT64_MAX, true};
  }
  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }
};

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
  F.SupportsPreserveAllABI = 0; // safe default; the fallback ABI saves registers itself
  uint64_t ctr, dczid;
  asm volatile("mrs %0, ctr_el0" : "=r"(ctr));
  asm volatile("mrs %0, dczid_el0" : "=r"(dczid));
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
    asm volatile("mrs %0, midr_el1" : "=r"(midr));
    F.CPUMIDRs.push_back(static_cast<uint32_t>(midr));
  }
  printf("host: atomics=%d rcpc=%d rcpc2=%d crc=%d aes=%d sha=%d dotprod=%d flagm=%d dcache_line=%u B, %zu cores\n",
         int(F.SupportsAtomics), int(F.SupportsRCPC), int(F.SupportsTSOImm9), int(F.SupportsCRC), int(F.SupportsAES),
         int(F.SupportsSHA), int(F.SupportsDotProd), int(F.SupportsFlagM), F.DCacheSize(), F.CPUMIDRs.size());
  return F;
}

// One guest thread: 64-bit code segment, call-ret stack with guard pages, FS base = TCB.
InternalThreadState* SetupThread(FEXCore::Context::Context* CTX, uint64_t tcb) {
  FEXCore::Allocator::InitializeThread();
  auto* T = CTX->CreateThread();
  auto* gdt = new CPUState::gdt_segment[32] {};
  auto& cs = gdt[CPUState::DEFAULT_USER_CS];
  CPUState::SetGDTBase(&cs, 0);
  CPUState::SetGDTLimit(&cs, 0xF'FFFFU);
  cs.L = 1;
  cs.D = 0;
  auto& S = T->CurrentFrame->State;
  S.segment_arrays[CPUState::SEGMENT_ARRAY_INDEX_GDT] = gdt;
  S.segment_arrays[CPUState::SEGMENT_ARRAY_INDEX_LDT] = gdt;
  S.cs_idx = CPUState::DEFAULT_USER_CS << 3;
  S.cs_cached = CPUState::CalculateGDTBase(cs);

  const size_t page = 4096, size = InternalThreadState::CALLRET_STACK_SIZE;
  auto* alloc = static_cast<uint8_t*>(mmap(nullptr, size + 2 * page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  T->CallRetStackBase = alloc + page;
  mprotect(T->CallRetStackBase, size, PROT_READ | PROT_WRITE);
  S.callret_sp = reinterpret_cast<uint64_t>(T->CallRetStackBase) + size / 4;

  S.fs_cached = tcb;
  S.mxcsr = 0x1F80;
  CTX->SetFlagsFromCompactedEFLAGS(T, 0x202);
  T->CurrentFrame->Pointers.ThunkCallbackRet = g_cbret;
  return T;
}

// Host->guest call: SysV args in rdi/rsi/rdx, returns rax when the guest function rets.
uint64_t CallGuest(FEXCore::Context::Context* CTX, InternalThreadState* T, uint32_t fn, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0) {
  auto& S = T->CurrentFrame->State;
  S.gregs[X86::REG_RDI] = a;
  S.gregs[X86::REG_RSI] = b;
  S.gregs[X86::REG_RDX] = c;
  S.gregs[X86::REG_RSP] = g_stack_top - 8; // HandleCallback pushes 16 bytes: entry rsp = 8 mod 16
  CTX->HandleCallback(T, Guest(fn));
  return S.gregs[X86::REG_RAX];
}

__attribute__((noinline)) uint64_t NativeLoop(uint64_t n) {
  uint64_t x = 0x9E3779B97F4A7C15ULL;
  for (uint64_t i = 0; i < n; ++i) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    x += i;
    asm volatile("" : "+r"(x)); // keep the loop honest
  }
  return x;
}

__attribute__((noinline)) void NativeAvxLoop(float* buf, uint64_t n) {
  float x[8], y[8];
  memcpy(x, buf, sizeof x);
  memcpy(y, buf + 8, sizeof y);
  for (uint64_t i = 0; i < n; ++i) {
    for (int l = 0; l < 8; ++l) {
      x[l] = (x[l] + y[l]) * y[l];
    }
    asm volatile("" : : "r"(x) : "memory");
  }
  memcpy(buf, x, sizeof x);
}

void FexAssert(const char* message) {
  fprintf(stderr, "[FEX assert] %s\n", message);
  _exit(90);
}

void FexMessage(LogMan::DebugLevels level, const char* message) {
  fprintf(stderr, "[FEX %s] %s\n", LogMan::DebugLevelStr(level), message);
}

} // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  InstallFatalSignals();
  LogMan::Throw::InstallHandler(FexAssert);
  LogMan::Msg::InstallHandler(FexMessage);

  FEXCore::Config::Initialize();
  FEXCore::Config::Load();
  FEXCore::Config::ReloadMetaLayer();
  FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "1");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_SMCCHECKS, "0"); // guest code is never modified here

  const auto host = DetectHost();
  double t0 = NowMs();
  auto CTX = FEXCore::Context::Context::CreateNewContext(host);
  static ProbeSignalDelegator signals;
  static ProbeSyscallHandler syscalls;
  CTX->SetSignalDelegator(&signals);
  CTX->SetSyscallHandler(&syscalls);
  if (!CTX->InitCore()) {
    puts("InitCore failed");
    return 1;
  }

  g_guest = static_cast<uint8_t*>(mmap(nullptr, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  memcpy(g_guest, kGuestCode, sizeof kGuestCode);
  g_cbret = Guest(OFF_g_cbret);
  const size_t stack_size = 1 << 20;
  auto* stack = static_cast<uint8_t*>(mmap(nullptr, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  g_stack_top = reinterpret_cast<uint64_t>(stack) + stack_size;
  alignas(16) static uint64_t tcb[4];
  tcb[0] = reinterpret_cast<uint64_t>(tcb); // PS4/FreeBSD: tcb[0] points to itself
  tcb[1] = 0xB45A5A4A5EC0DE01ULL;

  auto* T = SetupThread(CTX.get(), reinterpret_cast<uint64_t>(tcb));
  printf("FEXCore context + thread ready in %.1f ms (guest code at %p)\n\n", NowMs() - t0, static_cast<void*>(g_guest));

  char detail[160];
  {
    const double s = NowMs();
    const uint64_t r = CallGuest(CTX.get(), T, OFF_g_add, 40, 2);
    snprintf(detail, sizeof detail, "40 + 2 = %llu (first call incl. JIT %.2f ms)", (unsigned long long)r, NowMs() - s);
    Check("integer add", r == 42, detail);
  }
  {
    const uint64_t r = CallGuest(CTX.get(), T, OFF_g_loop, 1000), want = NativeLoop(1000);
    snprintf(detail, sizeof detail, "0x%016llx vs native 0x%016llx", (unsigned long long)r, (unsigned long long)want);
    Check("integer loop (1000 rounds)", r == want, detail);
  }
  {
    alignas(16) float out[4] {}, a[4] = {1, 2, 3, 4}, b[4] = {0.5f, 2, -1, 10};
    CallGuest(CTX.get(), T, OFF_g_sse, reinterpret_cast<uint64_t>(out), reinterpret_cast<uint64_t>(a), reinterpret_cast<uint64_t>(b));
    bool ok = true;
    for (int i = 0; i < 4; ++i) {
      ok &= out[i] == (a[i] + b[i]) * b[i];
    }
    snprintf(detail, sizeof detail, "{%g %g %g %g}", out[0], out[1], out[2], out[3]);
    Check("SSE addps/mulps", ok, detail);
  }
  {
    alignas(32) float out[8] {}, a[8], b[8];
    for (int i = 0; i < 8; ++i) {
      a[i] = float(i + 1);
      b[i] = 0.25f * float(i + 2);
    }
    CallGuest(CTX.get(), T, OFF_g_avx, reinterpret_cast<uint64_t>(out), reinterpret_cast<uint64_t>(a), reinterpret_cast<uint64_t>(b));
    bool ok = true;
    for (int i = 0; i < 8; ++i) {
      ok &= out[i] == (a[i] + b[i]) * b[i];
    }
    snprintf(detail, sizeof detail, "lanes 0..7 = %g .. %g", out[0], out[7]);
    Check("AVX-256 vaddps/vmulps (ymm)", ok, detail);
  }
  {
    const uint64_t before = syscalls.Calls;
    const uint64_t r = CallGuest(CTX.get(), T, OFF_g_hle, 6, 7);
    snprintf(detail, sizeof detail, "host_mul(6,7)+1 = %llu, %llu host call(s)", (unsigned long long)r,
             (unsigned long long)(syscalls.Calls - before));
    Check("guest->host HLE call (syscall trap)", r == 43 && syscalls.Calls - before == 1, detail);
  }
  {
    const uint64_t r = CallGuest(CTX.get(), T, OFF_g_tls);
    snprintf(detail, sizeof detail, "fs:[0]->[1] = 0x%016llx", (unsigned long long)r);
    Check("TLS through fs base (PS4 TCB)", r == tcb[1], detail);
  }
  {
    bool ok = true;
    for (uint64_t i = 1; i <= 200 && ok; ++i) {
      ok = CallGuest(CTX.get(), T, OFF_g_add, i, i) == 2 * i;
    }
    Check("200 repeated host->guest calls", ok, ok ? "stable" : "mismatch");
  }

  puts("\n--- speed (JIT vs native ARM64, same work) ---");
  {
    const uint64_t n = 100'000'000;
    double s = NowMs();
    const uint64_t g = CallGuest(CTX.get(), T, OFF_g_loop, n);
    const double guest_ms = NowMs() - s;
    s = NowMs();
    const uint64_t h = NativeLoop(n);
    const double native_ms = NowMs() - s;
    printf("integer loop x%llu: FEX %.0f ms, native %.0f ms -> %.2fx native time%s\n", (unsigned long long)n, guest_ms, native_ms,
           guest_ms / native_ms, g == h ? "" : "  (RESULT MISMATCH)");
    g_failures += g != h;
  }
  {
    const uint64_t n = 20'000'000;
    alignas(32) float gbuf[16], hbuf[16];
    for (int i = 0; i < 8; ++i) {
      gbuf[i] = hbuf[i] = 1.0f + i;
      gbuf[8 + i] = hbuf[8 + i] = 0.5f;
    }
    double s = NowMs();
    CallGuest(CTX.get(), T, OFF_g_avx_loop, reinterpret_cast<uint64_t>(gbuf), n);
    const double guest_ms = NowMs() - s;
    s = NowMs();
    NativeAvxLoop(hbuf, n);
    const double native_ms = NowMs() - s;
    const bool same = memcmp(gbuf, hbuf, 8 * sizeof(float)) == 0;
    printf("AVX-256 loop x%llu: FEX %.0f ms, native %.0f ms -> %.2fx native time%s\n", (unsigned long long)n, guest_ms, native_ms,
           guest_ms / native_ms, same ? "" : "  (RESULT MISMATCH)");
    g_failures += !same;
  }
  {
    const uint64_t n = 1'000'000;
    const double s = NowMs();
    const uint64_t r = CallGuest(CTX.get(), T, OFF_g_hle_loop, n);
    const double ms = NowMs() - s;
    const uint64_t want = n * (n + 1); // sum of 2*i
    printf("HLE round trips x%llu: %.0f ms -> %.0f ns per guest->host->guest call%s\n", (unsigned long long)n, ms, ms * 1e6 / n,
           r == want ? "" : "  (RESULT MISMATCH)");
    g_failures += r != want;
  }

  printf("\n%s: %d failure(s)\n", g_failures ? "SPIKE FAILED" : "SPIKE PASSED", g_failures);
  fflush(stdout);
  _exit(g_failures ? 1 : 0); // skip FEXCore teardown; this is a one-shot probe
}
