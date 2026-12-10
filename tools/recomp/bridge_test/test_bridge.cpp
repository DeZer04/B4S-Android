// tools/recomp/bridge_test: unit test of runtime/b4s/recomp_bridge.cpp (compiled with
// -DB4S_RECOMP_BRIDGE_TEST against bridge_test_backend.h instead of FEX). run.sh builds it twice:
//   - x86-64 host: test_module.c built by tools/recomp/build_module.sh TARGET=host and loaded through the
//     bridge's own B4S_RECOMP path (dlopen, ABI check, b4s_recomp_module_bind glue); the HLE host call is
//     a C stand-in;
//   - arm64 (static Android binary under qemu-aarch64, -DBRIDGE_TEST_STATIC): the module linked in, the
//     real recomp_bridge.S host call with AAPCS64 functions, the real FPCR.
// A fake image at B4S_RECOMP_IMAGE_BASE holds 32 nop bytes per function, PLT stubs (jmp [rip+slot]) and
// their slots; "FEX" is an emulator for exactly what FEX does around the bridge: run a patched entry
// (follow the jmp, execute the trampoline up to its syscall, hand the tagged number to the bridge, execute
// its ret), HandleCallback (push the marker, run, pop) and two small guest functions.
// TEST_FUNCS=1 (with B4S_RECOMP_FUNCS=<file>) checks the selection file instead.
#include "b4s_cpu.h"
#include "b4s_recomp.h"
#include "bridge_test_backend.h"
#include "recomp_bridge.h"

#include <fcntl.h>
#include <link.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <thread>
#include <vector>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

// recomp_bridge.cpp's test hooks (B4S_RECOMP_BRIDGE_TEST)
extern "C" void b4s_recomp_test_veneer_pages(uintptr_t lo, uintptr_t hi);
extern "C" size_t b4s_recomp_test_module_span(const char* path, size_t* align);

namespace {
int failures, checks;
#define CHECK(cond, what)                                                       \
  do {                                                                          \
    ++checks;                                                                   \
    if (!(cond)) {                                                              \
      ++failures;                                                               \
      printf("FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, #cond, what);         \
    }                                                                           \
  } while (0)
#define CHECK_EQ(a, b)                                                                                         \
  do {                                                                                                         \
    ++checks;                                                                                                  \
    const unsigned long long va = (unsigned long long)(a), vb = (unsigned long long)(b);                       \
    if (va != vb) {                                                                                            \
      ++failures;                                                                                              \
      printf("FAIL %s:%d: %s == %s: 0x%llx != 0x%llx\n", __FILE__, __LINE__, #a, #b, va, vb);                  \
    }                                                                                                          \
  } while (0)

constexpr uint64_t kBase = B4S_RECOMP_IMAGE_BASE;
constexpr uint64_t kImageSize = 0x10000;
constexpr uint64_t kMarker = 0x7ffe00000000ull;  // the callback-return marker's stand-in
constexpr uint64_t kCaller = kBase + 0x5000;     // the "FEX code" that calls the functions
constexpr uint64_t kCallRet = 0x123450;          // FEX's call-ret stack pointer at the outermost level
uint8_t* g_stubs;                                // fake HLE stub area: stub i at +16 * (i + 1)
B4STestThread* volatile g_hle_thread;            // the guest thread an HLE function runs for
#if !defined(__aarch64__)
uint64_t g_fake_fpcr;
#endif
uint32_t g_hle_index;
uint64_t g_hle_site, g_hle_rsp;
int g_hle_open;
B4SRecompFn g_wrapped; // what the host wrapper of 0x2500 calls (b4s_recomp_bridge_wrap's original)
int g_wrapper_calls;
void Wrapper(B4SRecompCtx* c) {
  ++g_wrapper_calls;
  g_wrapped(c);
  c->gpr[B4S_R10] = 0x2500;
}

uint64_t Load64(uint64_t a) {
  uint64_t v;
  memcpy(&v, reinterpret_cast<const void*>(a), 8);
  return v;
}
void Store64(uint64_t a, uint64_t v) {
  memcpy(reinterpret_cast<void*>(a), &v, 8);
}
void Push(B4STestThread* T, uint64_t v) {
  T->gregs[B4S_RSP] -= 8;
  Store64(T->gregs[B4S_RSP], v);
}
uint64_t Pop(B4STestThread* T) {
  const uint64_t v = Load64(T->gregs[B4S_RSP]);
  T->gregs[B4S_RSP] += 8;
  return v;
}
uint64_t Stub(int i) {
  return reinterpret_cast<uint64_t>(g_stubs) + 16 * uint64_t(i + 1);
}
uint8_t Code(uint64_t offset) {
  return *reinterpret_cast<const uint8_t*>(kBase + offset);
}

// ---- B4S, 2026-12-11 (JOBGUARD): veneer pages of a wrap (test 17) and the module's span (test 18) ----
#if defined(__aarch64__)
// The module's code as the bridge takes it (FindText): the executable PT_LOADs of the object holding pc.
struct TextRange {
  uintptr_t pc, lo, hi;
};
int TextOf(struct dl_phdr_info* info, size_t, void* data) {
  auto* t = static_cast<TextRange*>(data);
  uintptr_t lo = UINTPTR_MAX, hi = 0;
  bool hit = false;
  for (int i = 0; i < info->dlpi_phnum; ++i) {
    const auto& ph = info->dlpi_phdr[i];
    if (ph.p_type == PT_LOAD && (ph.p_flags & PF_X)) {
      const uintptr_t a = info->dlpi_addr + ph.p_vaddr;
      lo = std::min(lo, a);
      hi = std::max(hi, uintptr_t(a + ph.p_memsz));
      hit = hit || (t->pc >= a && t->pc < a + ph.p_memsz);
    }
  }
  if (hit) {
    t->lo = lo;
    t->hi = hi;
  }
  return hit;
}

// Takes every page the bridge's search for a veneer page (MapNear: 1 MB steps after and before the code, up to
// 256 MB) would try, with PROT_NONE pages of its own: the address space of the Poco X6 sessions in which 0x179f90
// went unwrapped ("no page within branch reach of the module"). Returns the pages it mapped.
std::vector<uintptr_t> Crowd(uintptr_t lo, uintptr_t hi, size_t page) {
  std::vector<uintptr_t> taken;
  for (uintptr_t step = 0; step < (uintptr_t(256) << 20); step += uintptr_t(1) << 20) {
    const uintptr_t after = ((hi + page - 1) & ~uintptr_t(page - 1)) + step;
    const uintptr_t before = (lo & ~uintptr_t(page - 1)) - page - step;
    for (const uintptr_t want : {after, step + page < lo ? before : uintptr_t(0)}) {
      if (!want) {
        continue;
      }
      void* p = mmap(reinterpret_cast<void*>(want), page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
                     -1, 0);
      if (p == MAP_FAILED) {
        continue; // taken already
      }
      if (reinterpret_cast<uintptr_t>(p) != want) { // a kernel that took the address as a hint
        munmap(p, page);
        continue;
      }
      taken.push_back(want);
    }
  }
  return taken;
}

// PROT_NONE pages right after the code, as LoadModule reserves them with the module before anything else can map
// there (android_dlopen_ext into its own reservation); 0 when none are free within 64 MB.
uintptr_t ReserveAfter(uintptr_t hi, size_t bytes, size_t page) {
  for (uintptr_t at = (hi + page - 1) & ~uintptr_t(page - 1); at < hi + (uintptr_t(64) << 20); at += page) {
    void* p = mmap(reinterpret_cast<void*>(at), bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) {
      continue;
    }
    if (reinterpret_cast<uintptr_t>(p) == at) {
      return at;
    }
    munmap(p, bytes);
  }
  return 0;
}

// The first bl/b in the 64 words from fn whose target lies in [lo, hi), or 0.
uintptr_t BranchInto(const void* fn, uintptr_t lo, uintptr_t hi) {
  const uintptr_t start = reinterpret_cast<uintptr_t>(fn);
  for (uintptr_t pc = start; pc < start + 64 * 4; pc += 4) {
    uint32_t insn;
    memcpy(&insn, reinterpret_cast<const void*>(pc), 4);
    const uintptr_t to = pc + uintptr_t(int64_t(int32_t(insn << 6) >> 6) * 4);
    if ((insn & 0x7C000000u) == 0x14000000u && to >= lo && to < hi) {
      return pc;
    }
  }
  return 0;
}
#else
// The address range the dynamic linker mapped the object named path into (its PT_LOADs, by page).
struct Mapped {
  const char* path;
  uintptr_t lo, hi;
  size_t align;
};
int MappedOf(struct dl_phdr_info* info, size_t, void* data) {
  auto* m = static_cast<Mapped*>(data);
  if (!info->dlpi_name || strcmp(info->dlpi_name, m->path)) {
    return 0;
  }
  for (int i = 0; i < info->dlpi_phnum; ++i) {
    const auto& ph = info->dlpi_phdr[i];
    if (ph.p_type == PT_LOAD) {
      m->lo = std::min(m->lo, uintptr_t(info->dlpi_addr + ph.p_vaddr));
      m->hi = std::max(m->hi, uintptr_t(info->dlpi_addr + ph.p_vaddr + ph.p_memsz));
      m->align = std::max(m->align, size_t(ph.p_align));
    }
  }
  return 1;
}
#endif

// ---- HLE functions (index 0 sum10, 1 fadd, 2 pair, 3 ret42; 4 registered by the bridge: host strcasecmp) ----
void NoteHle() {
  g_hle_rsp = g_hle_thread->gregs[B4S_RSP]; // what a nested b4s_guest_call would build below
}
#if defined(__aarch64__)
uint64_t HleSum10(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                  uint64_t a8, uint64_t a9) {
  NoteHle();
  return a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 * 1000 + a9 * 100000;
}
double HleFadd(double a, double b) {
  return a + 2 * b;
}
struct Pair {
  uint64_t a, b;
};
Pair HlePair(uint64_t x) {
  return {x + 1, x + 2};
}
uint64_t HleRet42() {
  return 42;
}
#else
// The x86-64 host has no AAPCS64: the stand-in host call hands over the marshalled arrays as they are.
void HleSum10(const uint64_t* gpr, const void*, const uint64_t* stack, uint64_t* ret) {
  NoteHle();
  ret[0] = gpr[0] + gpr[1] + gpr[2] + gpr[3] + gpr[4] + gpr[5] + gpr[6] + gpr[7] + stack[0] * 1000 + stack[1] * 100000;
}
void HleFadd(const uint64_t*, const void* vec, const uint64_t*, uint64_t* ret) {
  double a, b;
  memcpy(&a, static_cast<const uint8_t*>(vec), 8);
  memcpy(&b, static_cast<const uint8_t*>(vec) + 16, 8);
  const double r = a + 2 * b;
  memcpy(&ret[2], &r, 8);
}
void HlePair(const uint64_t* gpr, const void*, const uint64_t*, uint64_t* ret) {
  ret[0] = gpr[0] + 1;
  ret[1] = gpr[0] + 2;
}
void HleRet42(const uint64_t*, const void*, const uint64_t*, uint64_t* ret) {
  ret[0] = 42;
}
#endif
const void* kHle[5] = {reinterpret_cast<const void*>(HleSum10), reinterpret_cast<const void*>(HleFadd),
                       reinterpret_cast<const void*>(HlePair), reinterpret_cast<const void*>(HleRet42), nullptr};

uint64_t Guest(B4STestThread* T, uint64_t rip);
} // namespace

#if !defined(__aarch64__)
extern "C" void b4s_recomp_host_call(const void* fn, const uint64_t gpr[8], const void* vec, const uint64_t* stack, uint64_t,
                                     uint64_t ret[6]) {
  memset(ret, 0, 6 * sizeof *ret);
  if (fn == kHle[4]) { // the bridge's own host-libc function: integer arguments only, the same registers on x86-64
    ret[0] = reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(const_cast<void*>(fn))(
      gpr[0], gpr[1], gpr[2], gpr[3], gpr[4], gpr[5]);
    return;
  }
  reinterpret_cast<void (*)(const uint64_t*, const void*, const uint64_t*, uint64_t*)>(const_cast<void*>(fn))(gpr, vec, stack, ret);
}
#endif

// ---- what cpu_fex.cpp and the loader provide in the runtime ----
extern "C" int b4s_cpu_hle_stub_info(uint64_t address, uint32_t* index, const void** fn, const char** name) {
  const uint64_t base = reinterpret_cast<uint64_t>(g_stubs);
  if (address < base + 16 || address >= base + 16 * 6 || (address - base) % 16 || !kHle[(address - base) / 16 - 1]) {
    return 0;
  }
  *index = uint32_t((address - base) / 16 - 1);
  *fn = kHle[*index];
  *name = "fake";
  return 1;
}
extern "C" void b4s_cpu_hle_begin(uint32_t index, uint64_t call_site, B4SHleScope* scope) {
  g_hle_index = index;
  g_hle_site = call_site;
  ++g_hle_open;
  scope->index = index;
}
extern "C" void b4s_cpu_hle_end(const B4SHleScope*) {
  --g_hle_open;
}
extern "C" uint64_t b4s_host_stub(const void* fn, const char*) { // the bridge's host-libc routes
  if (kHle[4]) {
    return 0; // one slot in this test
  }
  kHle[4] = fn;
  return Stub(4);
}
extern "C" const char* runtime_symbol(const char* nid) {
  return !strncmp(nid, "AV6ipCNa4Rw", 11) ? "strcasecmp" : nullptr;
}
extern "C" uintptr_t runtime_probe_image(uint64_t* size) {
  *size = kImageSize;
  return kBase;
}
extern "C" void* runtime_low_map(size_t size, int prot) { // after the image, as the runtime's allocator
  static uint64_t next = kBase + 0x100000;
  void* p = mmap(reinterpret_cast<void*>(next), size, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  next += (size + 0xFFFF) & ~uint64_t(0xFFFF);
  return p == MAP_FAILED ? nullptr : p;
}

namespace backend {
uint64_t ReadFPCR() {
#if defined(__aarch64__)
  uint64_t v;
  __asm__ volatile("mrs %0, fpcr" : "=r"(v));
  return v;
#else
  return g_fake_fpcr;
#endif
}
void WriteFPCR(uint64_t value) {
#if defined(__aarch64__)
  __asm__ volatile("msr fpcr, %0" : : "r"(value));
#else
  g_fake_fpcr = value;
#endif
}
void Message(int error, const char* text) {
  printf("  %s %s\n", error ? "[bridge ERROR]" : "[bridge]", text);
  fflush(stdout);
}
uint64_t CallbackMarker(Thread*) {
  return kMarker;
}
void RunCallback(Thread* T, uint64_t target) { // FEX's HandleCallback / CallbackReturn
  T->gregs[B4S_RSP] -= 16;
  Store64(T->gregs[B4S_RSP], kMarker);
  T->callret_sp += 0x10; // moves while guest code runs; the bridge puts the outer value back
  CHECK_EQ(Guest(T, target), kMarker);
  T->gregs[B4S_RSP] += 8;
}
} // namespace backend

namespace {
uint64_t g_seen_mxcsr, g_seen_ymm3; // the guest state an escape continued with (snippet 0x3300)

bool IsSnippet(uint64_t a) {
  switch (a - kBase) {
  case 0x3000: case 0x3100: case 0x3300: case 0x3400: case 0x3410: case 0x3500: case 0x3600: case 0x3700: case 0x2200:
    return true;
  default: return false;
  }
}

// Guest code that is not recompiled: runs from rip to its ret; returns where that ret went.
uint64_t Snippet(B4STestThread* T, uint64_t rip) {
  switch (rip - kBase) {
  case 0x3000: { // rdi *= 3 ; call 0x1000 (rsi = 1) ; flags = 0x8d3 ; ret
    T->gregs[B4S_RDI] *= 3;
    T->gregs[B4S_RSI] = 1;
    Push(T, kBase + 0x3010);
    CHECK_EQ(Guest(T, kBase + 0x1000), kBase + 0x3010);
    T->flags = 0x8d3;
    return Pop(T);
  }
  case 0x3100: // rax = [rsp+8] + [rsp+16] ; ret
    T->gregs[B4S_RAX] = Load64(T->gregs[B4S_RSP] + 8) + Load64(T->gregs[B4S_RSP] + 16);
    return Pop(T);
  case 0x3300: // where 0x1e00 escapes: rax += 1000 ; ymm4[0] = 0x5555 ; ret
    g_seen_mxcsr = T->mxcsr;
    g_seen_ymm3 = T->ymm[3].u64[2];
    T->gregs[B4S_RAX] += 1000;
    T->ymm[4].u64[0] = 0x5555;
    return Pop(T);
  case 0x3400: // call 0x1e00 (its patched entry: native, which escapes) ; then 0x3410
    Push(T, kBase + 0x3410);
    return Guest(T, kBase + 0x1e00);
  case 0x3410: // rax += 5 ; ret
    T->gregs[B4S_RAX] += 5;
    return Pop(T);
  case 0x3500: { // rax = 7 ; ret 16
    T->gregs[B4S_RAX] = 7;
    const uint64_t to = Pop(T);
    T->gregs[B4S_RSP] += 16;
    return to;
  }
  case 0x3600: // ud2: FEX raises SIGILL, the runtime reports it and the game ends (the PS4 would crash too)
    abort();
  case 0x3700: // where 0x1e80 escapes: pop rbx ; rax = 0x77 ; ret
    T->gregs[B4S_RBX] = Pop(T);
    T->gregs[B4S_RAX] = 0x77;
    return Pop(T);
  case 0x2200: // 0x2200 runs under FEX (no variant matches the image): rax = 0xFE ; ret
    T->gregs[B4S_RAX] = 0xFE;
    return Pop(T);
  default: CHECK(false, "no guest code there"); return 0;
  }
}

// Runs the guest function at rip (its return address at [rsp]) as FEX would, including its ret, and the
// guest code it returns into while that is code of the test; returns where execution left the test's code.
uint64_t Guest(B4STestThread* T, uint64_t rip) {
  const auto* code = reinterpret_cast<const uint8_t*>(rip);
  uint64_t tramp = 0;
  if (code[0] == 0xE9) {
    int32_t rel;
    memcpy(&rel, code + 1, 4);
    tramp = rip + 5 + int64_t(rel);
  } else if (code[0] == 0xFF && code[1] == 0x25 && !code[2] && !code[3] && !code[4] && !code[5]) {
    tramp = Load64(rip + 6);
  }
  if (tramp) { // a patched entry: the trampoline, then the syscall into the bridge
    const auto* t = reinterpret_cast<const uint8_t*>(tramp);
    CHECK(t[0] == 0x50 && t[1] == 0x51 && t[2] == 0x41 && t[3] == 0x53 && t[4] == 0xB8 && t[9] == 0x0F && t[10] == 0x05 &&
            t[11] == 0xC3,
          "trampoline bytes");
    uint32_t eax;
    memcpy(&eax, t + 5, 4);
    Push(T, T->gregs[B4S_RAX]);
    Push(T, T->gregs[B4S_RCX]);
    Push(T, T->gregs[B4S_R11]);
    T->gregs[B4S_RAX] = eax;
    T->gregs[B4S_RCX] = tramp + 11; // syscall: rcx = the next rip, r11 = rflags
    T->gregs[B4S_R11] = T->flags;
    T->rip = tramp + 9;
    CHECK_EQ(eax & ~B4S_RECOMP_ENTRY_MASK, B4S_RECOMP_ENTRY_TAG);
    b4s_recomp_test_enter(T, eax & B4S_RECOMP_ENTRY_MASK);
    if (T->rip == tramp + 11) {
      return Pop(T); // the trampoline's ret
    }
    return T->rip; // continued at the return address directly
  } else if (!memcmp(code, "\x48\x8D\xA4\x24\x00\x01\x00\x00\xFF\xA4\x24\x08\xFF\xFF\xFF", 15)) {
    // the bridge's escape start: lea rsp, [rsp + 0x100] ; jmp qword ptr [rsp - 0xF8]
    T->gregs[B4S_RSP] += 0x100;
    rip = Load64(T->gregs[B4S_RSP] - 0xF8);
  }
  for (;;) {
    const uint64_t next = Snippet(T, rip);
    if (!IsSnippet(next)) {
      return next;
    }
    rip = next;
  }
}

// FEX code at kCaller: call target.
void CallFromFex(B4STestThread* T, uint64_t target, int64_t popped = 0) {
  const uint64_t sp = T->gregs[B4S_RSP];
  Push(T, kCaller);
  CHECK_EQ(Guest(T, target), kCaller);
  CHECK_EQ(T->gregs[B4S_RSP], sp + popped);
  CHECK_EQ(T->callret_sp, kCallRet);
}

B4STestThread* NewThread() {
  auto* T = new B4STestThread {};
  auto* stack = static_cast<uint8_t*>(mmap(nullptr, 1 << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  T->gregs[B4S_RSP] = reinterpret_cast<uint64_t>(stack) + (1 << 16) - 256;
  T->mxcsr = 0x1F80;
  T->flags = 0x202;
  T->fs = 0x7777000;
  T->callret_sp = kCallRet;
  g_hle_thread = T;
  return T;
}

void MakeImage() {
  auto* img = static_cast<uint8_t*>(mmap(reinterpret_cast<void*>(kBase), kImageSize, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0));
  if (img != reinterpret_cast<uint8_t*>(kBase)) {
    printf("cannot map the fake image at 0x%llx\n", (unsigned long long)kBase);
    exit(2);
  }
  memset(img, 0xCC, kImageSize);
  for (uint64_t offset = 0x1000; offset < 0x1c00; offset += 0x100) {
    memset(img + offset, 0x90, 32);
  }
  memset(img + 0x1550, 0x90, 32);
  memset(img + 0x1c00, 0x90, 3);
  memset(img + 0x1d00, 0x90, 32);
  for (uint64_t offset : {0x1e00, 0x1e10, 0x1e30, 0x1e40, 0x1e50, 0x1e60, 0x1e70, 0x1e80, 0x1f00}) {
    memset(img + offset, 0x90, 8);
  }
  memset(img + 0x2000, 0x90, 32);
  memset(img + 0x2100, 0x91, 32); // variant B's bytes
  memset(img + 0x2200, 0x93, 32); // no candidate's bytes
  memset(img + 0x2300, 0x90, 32); // the original
  memset(img + 0x2400, 0x90, 32);
  memset(img + 0x2500, 0x90, 32);
  memset(img + 0x2580, 0x90, 32);
  memcpy(img + 0x9000, "Hello", 6);
  memcpy(img + 0x9010, "hELLO", 6);
  memcpy(img + 0x9020, "abd", 4);
  // PLT stubs: jmp [rip+slot] ; push i ; jmp <plt0>, slots at 0x8000
  const uint64_t slots[5] = {Stub(0), Stub(1), Stub(2), kBase + 0x3000, kBase + 0x1000};
  for (int i = 0; i < 5; ++i) {
    uint8_t* p = img + 0x4000 + 16 * i;
    const int32_t disp = int32_t((0x8000 + 8 * i) - (0x4000 + 16 * i + 6));
    p[0] = 0xFF;
    p[1] = 0x25;
    memcpy(p + 2, &disp, 4);
    p[6] = 0x68;
    p[7] = uint8_t(i);
    memcpy(img + 0x8000 + 8 * i, &slots[i], 8);
  }
  mprotect(img, 0x8000, PROT_READ); // code read-only, as the loader leaves it
}
// A boot file (BBPROBE5) as far as the bridge reads it: one import, strcasecmp of the linked libc, bound to
// image offset 0x3200 (B4S_RECOMP_BOOT).
void MakeBootFile(const char* path) {
  uint64_t head[13] = {kImageSize, 0, 1, 0, 1, 1, 0, 0, 0, 0, 0, 1};
  const uint64_t module[7] = {0x3000, 0x1000, 0x3000, 0, 0, 0, 0}, nb = 1, binding[3] = {0, 0x3200, 1},
                 segment[3] = {0, kImageSize, 5};
  char name[128] = "AV6ipCNa4Rw#libc";
  FILE* f = fopen(path, "wb");
  fwrite("BBPROBE5", 1, 8, f);
  fwrite(head, 8, 12, f);
  fwrite(module, 8, 7, f);
  fwrite(&nb, 8, 1, f);
  fwrite(binding, 8, 3, f);
  fwrite(segment, 8, 3, f);
  fwrite(name, 1, 128, f);
  fclose(f);
}
} // namespace

#ifdef BRIDGE_TEST_STATIC
extern "C" const B4SRecompEntry b4s_recomp_table[];
extern "C" const unsigned b4s_recomp_abi;
extern "C" const B4SRecompSrcInfo b4s_recomp_src[];
extern "C" const B4SRecompVariant b4s_recomp_variants[];
#endif

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  g_stubs = static_cast<uint8_t*>(mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  memset(g_stubs, 0xCC, 4096);
  MakeImage();
  char boot[64];
  snprintf(boot, sizeof boot, "/tmp/b4s-bridge-test-%d.bin", int(getpid()));
  MakeBootFile(boot);
  setenv("B4S_RECOMP_BOOT", boot, 1);
#ifdef BRIDGE_TEST_STATIC
  (void)argc;
  (void)argv;
  // TEST_ABI=2: the same module taken as an older one (its escapes must be fatal)
  const unsigned abi = getenv("TEST_ABI") ? unsigned(atoi(getenv("TEST_ABI"))) : b4s_recomp_abi;
  CHECK_EQ(b4s_recomp_bridge_load_table(b4s_recomp_table, abi, b4s_recomp_src, b4s_recomp_variants, nullptr,
                                         "linked-in test module"), 0);
#else
  if (argc < 2) {
    printf("usage: test_bridge <module.so>\n");
    return 2;
  }
  setenv("B4S_RECOMP", argv[1], 1);
  b4s_recomp_bridge_init();

  // 18. B4S, 2026-12-11 (JOBGUARD): ModuleSpan, the room LoadModule reserves for the module on Android (with the
  //     veneer pages after it), covers what the dynamic linker mapped for it (glibc's here, the same page rule) and
  //     is a whole number of its largest p_align; no ELF, no span.
  {
    const size_t page = size_t(sysconf(_SC_PAGESIZE));
    Mapped m {argv[1], UINTPTR_MAX, 0, page};
    CHECK(dl_iterate_phdr(MappedOf, &m) == 1, "the module is mapped");
    size_t align = 0;
    const size_t span = b4s_recomp_test_module_span(argv[1], &align);
    const size_t mapped = ((m.hi + page - 1) & ~uintptr_t(page - 1)) - (m.lo & ~uintptr_t(page - 1));
    CHECK_EQ(align, m.align);
    CHECK(span >= mapped && span < mapped + align && span % align == 0, "the module's span");
    CHECK_EQ(b4s_recomp_test_module_span("/nonexistent/recomp.so", &align), 0);
    char text[64];
    snprintf(text, sizeof text, "/tmp/b4s-bridge-test-%d.txt", int(getpid()));
    if (FILE* f = fopen(text, "w")) {
      fputs("not an ELF file\n", f);
      fclose(f);
    }
    CHECK_EQ(b4s_recomp_test_module_span(text, &align), 0);
    CHECK_EQ(align, page);
    unlink(text);
  }
#endif
  unlink(boot);
  B4STestThread* T = NewThread();

  if (getenv("TEST_ESCAPE_FATAL")) { // B4S_RECOMP_ESCAPE=fatal or a module before ABI 3: an escape stops the game
    const pid_t child = fork();
    if (!child) {
      CallFromFex(T, kBase + 0x1e00);
      _exit(0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT, "escape stops the game");
    printf("%s: %d checks, %d failed (%s)\n", failures ? "FAILED" : "passed", checks, failures,
           getenv("TEST_ABI") ? "ABI 2: escapes fatal" : "B4S_RECOMP_ESCAPE=fatal");
    return failures ? 1 : 0;
  }
  if (getenv("TEST_FUNCS")) { // B4S_RECOMP_FUNCS lists 0x1000 and 0x1500 (and an offset that is no function)
    CHECK_EQ(Code(0x1000), 0xE9);
    CHECK_EQ(Code(0x1500), 0xE9);
    CHECK_EQ(Code(0x1100), 0x90);
    CHECK_EQ(Code(0x1300), 0x90);
    T->gregs[B4S_RDI] = 4;
    CallFromFex(T, kBase + 0x1500);
    CHECK_EQ(T->gregs[B4S_RAX], 113);
    printf("%s: %d checks, %d failed (B4S_RECOMP_FUNCS)\n", failures ? "FAILED" : "passed", checks, failures);
    return failures ? 1 : 0;
  }

#if defined(__aarch64__)
  // 17 (before any guest code runs). B4S, 2026-12-11 (JOBGUARD): the veneer page of a wrap. On the Poco X6 the job
  //    guard's 0x179f90 went unwrapped in 13 of 16 sessions ("no page within branch reach of the module"): every page
  //    near the module that the search tried was taken. Here the test takes every one of them: the wrap is refused
  //    and changes nothing. With pages reserved right after the code before that (as LoadModule reserves them with
  //    the module), the same wrap goes through the first of them, whatever else is mapped around.
  const size_t page = size_t(sysconf(_SC_PAGESIZE));
  TextRange text {reinterpret_cast<uintptr_t>(b4s_recomp_table[0].fn), 0, 0};
  dl_iterate_phdr(TextOf, &text);
  CHECK(text.hi > text.lo, "the module's code");
  const uintptr_t veneers = ReserveAfter(text.hi, 4 * page, page);
  CHECK(veneers, "pages right after the module's code");
  const std::vector<uintptr_t> crowd = Crowd(text.lo, text.hi, page);
  CHECK(!crowd.empty(), "pages near the module taken");
  CHECK_EQ(b4s_recomp_bridge_wrap(0x2500, Wrapper, &g_wrapped), -1); // the phone's "0x179f90: -1"
  CHECK(!g_wrapped, "a refused wrap changes nothing");
  b4s_recomp_test_veneer_pages(veneers, veneers + 4 * page);
#endif

  // 16 (before any guest code runs). A host wrapper for 0x2500 (checked below): arm64 also redirects the
  //    module's direct call to it in 0x2580
  const int wrapped_sites = b4s_recomp_bridge_wrap(0x2500, Wrapper, &g_wrapped);
#if defined(__aarch64__)
  CHECK_EQ(wrapped_sites, 1);
  // 17. through the first reserved page, the crowd notwithstanding
  const void* g2580 = nullptr;
  for (const B4SRecompEntry* t = b4s_recomp_table; t->fn; ++t) {
    if (t->image_offset == 0x2580) {
      g2580 = reinterpret_cast<const void*>(t->fn);
    }
  }
  CHECK(g2580 && BranchInto(g2580, veneers, veneers + page), "0x2580's call goes through the first reserved page");
  for (const uintptr_t p : crowd) {
    munmap(reinterpret_cast<void*>(p), page);
  }
#else
  CHECK_EQ(wrapped_sites, 0);
#endif
  CHECK(g_wrapped && g_wrapped != Wrapper, "the wrapper's original");

  // Entry patches: jmp rel32 everywhere except the function whose bytes differ and the 3-byte one.
  for (uint64_t offset : {0x1000, 0x1100, 0x1200, 0x1300, 0x1400, 0x1500, 0x1550, 0x1600, 0x1700, 0x1900, 0x1a00, 0x1b00, 0x1d00,
                          0x1e00, 0x1e10, 0x1e30, 0x1e40, 0x1e50, 0x1e60, 0x1e70, 0x1e80, 0x1f00, 0x2000, 0x2100, 0x2300, 0x2400, 0x2500, 0x2580}) {
    CHECK_EQ(Code(offset), 0xE9);
  }
  CHECK_EQ(Code(0x1800), 0x90);
  CHECK_EQ(Code(0x1c00), 0x90);
  CHECK_EQ(Code(0x2200), 0x93); // no variant matches: no entry patch

  // 1. a leaf from FEX: arguments, rax, the registers the trampoline pushed, flags, ymm untouched
  T->gregs[B4S_RDI] = 5;
  T->gregs[B4S_RSI] = 7;
  T->gregs[B4S_RAX] = 0x3333;
  T->gregs[B4S_RCX] = 0x1111;
  T->gregs[B4S_R11] = 0x2222;
  T->flags = 0x202 | B4S_ZF | B4S_CF;
  for (int i = 0; i < 16; ++i) {
    for (int j = 0; j < 4; ++j) {
      T->ymm[i].u64[j] = 0x0101010101010101ull * uint64_t(i * 4 + j + 1);
    }
  }
  const B4SVec ymm5 = T->ymm[5];
  CallFromFex(T, kBase + 0x1000);
  CHECK_EQ(T->gregs[B4S_RAX], 12);
  CHECK_EQ(T->gregs[B4S_RCX], 0x1111);
  CHECK_EQ(T->gregs[B4S_R11], 0x2222);
  CHECK_EQ(T->gregs[B4S_RDI], 5);
  CHECK_EQ(T->flags, 0x202 | B4S_CF); // ZF cleared by the function, the rest kept
  CHECK(!memcmp(&T->ymm[5], &ymm5, sizeof ymm5), "ymm5 kept");
  CHECK_EQ(T->fs, 0x7777000);

  // 2. a direct C call between generated functions
  CallFromFex(T, kBase + 0x1100);
  CHECK_EQ(T->gregs[B4S_RAX], 24);

  // 3. indirect calls: a recompiled function, an HLE stub, a PLT stub leading to a recompiled function,
  //    and a recompiled function whose entry is not patched
  T->gregs[B4S_RDX] = kBase + 0x1000;
  CallFromFex(T, kBase + 0x1200);
  CHECK_EQ(T->gregs[B4S_RAX], 13);
  T->gregs[B4S_RDX] = Stub(3);
  CallFromFex(T, kBase + 0x1200);
  CHECK_EQ(T->gregs[B4S_RAX], 43);
  T->gregs[B4S_RDX] = kBase + 0x4040;
  CallFromFex(T, kBase + 0x1200);
  CHECK_EQ(T->gregs[B4S_RAX], 13);
  T->gregs[B4S_RDX] = kBase + 0x1800;
  CallFromFex(T, kBase + 0x1200);
  CHECK_EQ(T->gregs[B4S_RAX], 0x1801);
  CallFromFex(T, kBase + 0x1900);
  CHECK_EQ(T->gregs[B4S_RAX], 12);

  // 4. an import through its PLT stub with ten arguments (four on the stack)
  const uint64_t sp = T->gregs[B4S_RSP];
  CallFromFex(T, kBase + 0x1300);
  CHECK_EQ(T->gregs[B4S_RAX], 1 + 2 + 3 + 4 + 5 + 6 + 7 + 8 + 9 * 1000 + 10 * 100000);
  CHECK_EQ(g_hle_index, 0);
  CHECK_EQ(g_hle_site, kBase + 0x1320);
  CHECK_EQ(g_hle_rsp, sp - 8 - 32 - 8); // FEX's rsp during the call: the native frame's, at the return address
  CHECK_EQ(g_hle_open, 0);

  // 5. vector argument and result; a two-register result (rax, rdx)
  const double a = 1.5, b = 2.25;
  memcpy(&T->ymm[0].u64[0], &a, 8);
  memcpy(&T->ymm[1].u64[0], &b, 8);
  T->gregs[B4S_RDI] = 10;
  CallFromFex(T, kBase + 0x1400);
  double r;
  memcpy(&r, &T->ymm[8].u64[0], 8); // the module keeps fadd's xmm0 in xmm8 (pair's call clobbers xmm0)
  CHECK(r == 6.0, "fadd result in xmm0");
  CHECK_EQ(T->gregs[B4S_RAX], 11);
  CHECK_EQ(T->gregs[B4S_RDX], 12);

  // 6. native -> FEX (guest 0x3000 through a PLT stub) -> native (0x1000 through its patched entry)
  T->gregs[B4S_RDI] = 4;
  CallFromFex(T, kBase + 0x1500);
  CHECK_EQ(T->gregs[B4S_RAX], 113);
  CHECK_EQ(T->gregs[B4S_R8], 0x8d3); // the guest code's flags came back into the native code
  T->gregs[B4S_RAX] = 0;
  CallFromFex(T, kBase + 0x1550); // guest code reading two stack arguments
  CHECK_EQ(T->gregs[B4S_RAX], 42);

  // 7. ldmxcsr in native code: the FEX state and FPCR follow (round down = FPCR.RMode 2)
  const uint64_t fpcr = backend::ReadFPCR();
  CallFromFex(T, kBase + 0x1700);
  CHECK_EQ(T->mxcsr, 0x3F80);
  CHECK_EQ((backend::ReadFPCR() >> 22) & 3, 2);
  backend::WriteFPCR(fpcr);
  T->mxcsr = 0x1F80;

  // 8. the upper half of a ymm register written in native code
  CallFromFex(T, kBase + 0x1a00);
  CHECK_EQ(T->ymm[3].u64[2], 0xDEAD0003);
  CHECK_EQ(T->ymm[3].u64[3], 0xBEEF0003);
  CHECK_EQ(T->ymm[3].u64[0], 0x0101010101010101ull * 13);

  // 9. ret 16: FEX continues at the return address with rsp past the arguments
  CallFromFex(T, kBase + 0x1b00, 16);
  CHECK_EQ(T->gregs[B4S_RAX], 0x1b00);
  T->gregs[B4S_RSP] = sp;

  // 9b. a libc.prx export (from the boot file) called from native code runs the host's strcasecmp: no FEX
  //     (the stand-in has no guest code at 0x3200 and would fail)
  T->gregs[B4S_RDI] = kBase + 0x9000;
  T->gregs[B4S_RSI] = kBase + 0x9010;
  CallFromFex(T, kBase + 0x1d00);
  CHECK_EQ(uint32_t(T->gregs[B4S_RAX]), 0);
  CHECK_EQ(g_hle_index, 4);
  T->gregs[B4S_RSI] = kBase + 0x9020;
  CallFromFex(T, kBase + 0x1d00);
  CHECK(int32_t(T->gregs[B4S_RAX]) > 0, "strcasecmp(Hello, abd) > 0");

  // 12. escapes: the guest state at the escape (rounding, ymm) reaches FEX and comes back
  //  a. from FEX straight into 0x1e00, which escapes: FEX goes on at 0x3300 and returns to the caller
  T->gregs[B4S_RDI] = 3;
  CallFromFex(T, kBase + 0x1e00);
  CHECK_EQ(T->gregs[B4S_RAX], 6 + 1000);
  CHECK_EQ(g_seen_mxcsr, 0x3F80);
  CHECK_EQ(g_seen_ymm3, 0x1234);
  CHECK_EQ(T->mxcsr, 0x3F80);
  CHECK_EQ(T->ymm[4].u64[0], 0x5555);
  T->mxcsr = 0x1F80;
  T->ymm[4].u64[0] = 0;
  //  b. 0x1e00 dispatched by native 0x1e10: FEX runs the rest of 0x1e00, 0x1e10 goes on natively
  g_seen_mxcsr = 0;
  CallFromFex(T, kBase + 0x1e10);
  CHECK_EQ(T->gregs[B4S_RAX], 6 + 1000 + 1);
  CHECK_EQ(g_seen_mxcsr, 0x3F80);
  CHECK_EQ(T->gregs[B4S_R8], 0x5555); // FEX's ymm4 back in the native caller
  T->mxcsr = 0x1F80;
  //  c. through a direct call: 0x1e40 dispatches 0x1e30, which calls 0x1e00 directly; FEX runs only the rest
  //     of 0x1e00, then 0x1e30 and 0x1e40 go on natively
  T->gregs[B4S_R9] = 0;
  CallFromFex(T, kBase + 0x1e40);
  CHECK_EQ(T->gregs[B4S_RAX], 6 + 1000 + 10 + 1);
  CHECK_EQ(T->gregs[B4S_R9], 0x1e30);
  T->mxcsr = 0x1F80;
  //  d. the escaped function returns with ret 16 (its two stack arguments): rsp as x86 leaves it
  CallFromFex(T, kBase + 0x1e60);
  CHECK_EQ(T->gregs[B4S_RAX], 8);
  //  e. nested: native 0x1f00 -> FEX (0x3400) -> native 0x1e00 (patched entry), which escapes
  CallFromFex(T, kBase + 0x1f00);
  CHECK_EQ(T->gregs[B4S_RAX], 6 + 1000 + 5 + 1);
  T->mxcsr = 0x1F80;
  //  f. an escape below the entry rsp (0x1e80 pushed rbx): from FEX, and dispatched by 0x1200
  const uint64_t rsp0 = T->gregs[B4S_RSP];
  T->gregs[B4S_RBX] = 0xB0B0;
  CallFromFex(T, kBase + 0x1e80);
  CHECK_EQ(T->gregs[B4S_RAX], 0x77);
  CHECK_EQ(T->gregs[B4S_RBX], 0xB0B0);
  CHECK_EQ(T->gregs[B4S_RSP], rsp0);
  T->gregs[B4S_RDX] = kBase + 0x1e80;
  CallFromFex(T, kBase + 0x1200);
  CHECK_EQ(T->gregs[B4S_RAX], 0x77 + 1);
  CHECK_EQ(T->gregs[B4S_RBX], 0xB0B0);
  CHECK_EQ(T->gregs[B4S_RSP], rsp0);
  //  g. an escape without escape_rsp (a contract break) stops the game
  {
    const pid_t child = fork();
    if (!child) {
      CallFromFex(T, kBase + 0x1600);
      _exit(0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT, "an escape without escape_rsp is fatal");
  }

  // 13. x87 (ABI 2): FEX's stack comes into the context and back; registers are copied only while it holds
  //     something
  T->fcw = 0x027F;
  T->ftw = 0x80;            // R7 holds st(0)
  T->fsw = 7 << 11;         // TOP = 7
  memset(T->mm[7], 0, 16);
  T->mm[7][7] = 0x80;       // 1.0: mantissa 0x8000000000000000, exponent 0x3FFF
  T->mm[7][8] = 0xFF;
  T->mm[7][9] = 0x3F;
  T->x87_register_copies = 0;
  CallFromFex(T, kBase + 0x2000);
  CHECK_EQ(T->gregs[B4S_RAX], 0x027F);
  CHECK_EQ(T->gregs[B4S_RDX], 0x80);
  CHECK_EQ(T->gregs[B4S_R8], 0x8000000000000000ull);
  CHECK_EQ(T->gregs[B4S_R9], 7);
  CHECK_EQ(T->fcw, 0x037F);
  CHECK_EQ(T->ftw, 0);
  CHECK_EQ((T->fsw >> 11) & 7, 0);
  CHECK_EQ(T->x87_register_copies, 1); // in (the stack held st(0)), not out (empty again)
  CallFromFex(T, kBase + 0x1000);
  CHECK_EQ(T->x87_register_copies, 1);

  // 14. patched variants: 0x2100 runs variant B (the image has its bytes), 0x2200 none (FEX), 0x2300 the original
  CallFromFex(T, kBase + 0x2100);
  CHECK_EQ(T->gregs[B4S_RAX], 0xB);
  T->gregs[B4S_RDX] = kBase + 0x2100;
  CallFromFex(T, kBase + 0x1200);
  CHECK_EQ(T->gregs[B4S_RAX], 0xB + 1);
  T->gregs[B4S_RDX] = kBase + 0x2200;
  CallFromFex(T, kBase + 0x1200);
  CHECK_EQ(T->gregs[B4S_RAX], 0xFE + 1);
  CallFromFex(T, kBase + 0x2300);
  CHECK_EQ(T->gregs[B4S_RAX], 0x2300);

  // 15. b4s_recomp_call with a context whose runtime is NULL: a native and a FEX target
  T->gregs[B4S_RDI] = 40;
  T->gregs[B4S_RSI] = 2;
  T->gregs[B4S_RDX] = kBase + 0x1000;
  CallFromFex(T, kBase + 0x2400);
  CHECK_EQ(T->gregs[B4S_RAX], 42 + 1);
  T->gregs[B4S_RDX] = kBase + 0x2200;
  CallFromFex(T, kBase + 0x2400);
  CHECK_EQ(T->gregs[B4S_RAX], 0xFE + 1);

  // 16. the host wrapper of 0x2500: its entry from FEX, b4s_recomp_call (0x1200 with rdx) and the direct
  //     call in 0x2580 (arm64: the bl through the veneer; other hosts: the original, not redirected)
  g_wrapper_calls = 0;
  T->gregs[B4S_RDI] = 5;
  T->gregs[B4S_R10] = 0;
  CallFromFex(T, kBase + 0x2500);
  CHECK_EQ(T->gregs[B4S_RAX], 16);
  CHECK_EQ(T->gregs[B4S_R10], 0x2500);
  CHECK_EQ(g_wrapper_calls, 1);
  T->gregs[B4S_RDX] = kBase + 0x2500;
  CallFromFex(T, kBase + 0x1200);
  CHECK_EQ(T->gregs[B4S_RAX], 17);
  CHECK_EQ(g_wrapper_calls, 2);
  T->gregs[B4S_R10] = 0;
  CallFromFex(T, kBase + 0x2580);
  CHECK_EQ(T->gregs[B4S_RAX], 1016);
#if defined(__aarch64__)
  CHECK_EQ(g_wrapper_calls, 3);
  CHECK_EQ(T->gregs[B4S_R10], 0x2500);
#else
  CHECK_EQ(g_wrapper_calls, 2);
#endif
  CHECK_EQ(b4s_recomp_bridge_wrap(0x1000, Wrapper, &g_wrapped), -1); // guest code ran already
  CHECK_EQ(b4s_recomp_bridge_wrap(0x1050, Wrapper, &g_wrapped), -1); // no function there
  CHECK(g_wrapped && g_wrapped != Wrapper, "a refused wrap changes nothing");

  // 10. another thread (its own bridge data)
  std::thread([] {
    B4STestThread* T2 = NewThread();
    T2->gregs[B4S_RDI] = 4;
    CallFromFex(T2, kBase + 0x1500);
    CHECK_EQ(T2->gregs[B4S_RAX], 113);
  }).join();
  g_hle_thread = T;

  // 11. an escape into a ud2 (FEX: SIGILL, a fatal report) still ends the game
  const pid_t child = fork();
  if (!child) {
    CallFromFex(T, kBase + 0x1e70);
    _exit(0);
  }
  int status = 0;
  waitpid(child, &status, 0);
  CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT, "ud2 after an escape is fatal");

  printf("%s: %d checks, %d failed\n", failures ? "FAILED" : "passed", checks, failures);
  return failures ? 1 : 0;
}
