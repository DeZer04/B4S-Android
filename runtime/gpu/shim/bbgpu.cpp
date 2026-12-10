#include "bbport_write_log.h"
#include "bbport_gnm_hooks.h"
// engine: glue between the C loader and the vendored shadPS4 video core.
#include "bbport_overlay.h"
#include "bbport_settings.h"
#include "bbport_copy.h"
#ifndef _WIN32
#include <sys/resource.h>
#endif
#include "bbport_free_check.h"
#include "bbport_clobber.h"
#include "bbport_toggles.h"
#include "bbport_pm4_fast.h"
#include "bbport_cache_guard.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <boost/asio/io_context.hpp>
#include "common/polyfill_thread.h"
#include "video_core/renderdoc.h"
#include <cstring>
#include <mutex>
#include <string>
#include <chrono>
#include <thread>
#include <vector>
#include <SDL3/SDL.h>
#include "../bbgpu.h"
#include "common/elf_info.h"
#include "common/logging/log.h"
#include "common/rdtsc.h"
#include "core/libraries/kernel/orbis_error.h"
#include "core/libraries/libs.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "core/signals.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

extern "C" {
// runtime_memory.c
int runtime_memory_is_mapped(uintptr_t address, uint64_t size);
int runtime_memory_write_backing(uintptr_t address, const void* data, uint64_t size);
void runtime_memory_read_backing(uintptr_t address, void* data, uint64_t size);
uint64_t runtime_memory_clamp(uintptr_t address, uint64_t size);
int runtime_memory_region(uintptr_t address, uintptr_t* start, uintptr_t* end, int* mapped);
const uint64_t* runtime_memory_generation(void);
void runtime_memory_gpu_protect(uintptr_t address, uint64_t size, int read, int write);
typedef void (*RuntimeGpuRange)(uintptr_t address, uint64_t size);
// runtime_kernel.c: one clock for guest and GPU timestamps
uint64_t runtime_process_time_us(void);
uint64_t runtime_process_time_counter(void);
uint64_t runtime_tsc_frequency(void);
int32_t* runtime_errno(void);
void runtime_memory_set_gpu_hooks(RuntimeGpuRange map, RuntimeGpuRange unmap, RuntimeGpuRange invalidate);
void runtime_memory_set_note_write_hook(RuntimeGpuRange note);
void runtime_memory_set_cpu_write_hook(RuntimeGpuRange hook);
}

Frontend::WindowSDL* g_window = nullptr;

namespace Libraries::GnmDriver { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::AvPlayer { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::VideoOut { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Kernel { void RegisterEventQueue(Core::Loader::SymbolsResolver* sym); }

namespace {
struct Symbol {
    std::string nid, library, module;
    u64 address;
};
std::vector<Symbol> g_symbols;
u32 g_sdk_version;
} // namespace

namespace Core::Loader {
void SymbolsResolver::AddSymbol(const char* nid, const char* library, const char* module, SymbolType,
                                u64 address) {
    for (auto& s : g_symbols) {
        if (s.nid == nid) {
            s.address = address;
            return;
        }
    }
    g_symbols.push_back({nid, library, module, address});
}
} // namespace Core::Loader

// ElfInfo's fields are private to Core::Emulator; the port fills them here.
namespace Core {
class Emulator {
public:
    static void FillElfInfo(const BbGpuConfig& config) {
        auto& info = Common::ElfInfo::Instance();
        info.initialized = true;
        info.game_serial = config.serial ? config.serial : "UNKNOWN";
        info.title = config.title ? config.title : "";
        info.sdk_ver = config.sdk_version;
        info.psf_attributes.raw = config.psf_attributes;
    }
};

void MemoryManager::SetRasterizer(Vulkan::Rasterizer* rasterizer_) {
    rasterizer = rasterizer_;
    // Existing guest mappings are replayed by the runtime when hooks are installed.
    runtime_memory_set_gpu_hooks(
        [](uintptr_t address, uint64_t size) {
            auto* r = Memory::Instance()->GetRasterizer();
            r->RegisterMemory(address, size);
            r->MapMemory(address, size);
        },
        [](uintptr_t address, uint64_t size) { Memory::Instance()->GetRasterizer()->UnmapMemory(address, size); },
        [](uintptr_t address, uint64_t size) {
            Memory::Instance()->GetRasterizer()->InvalidateMemory(address, size);
        });
    // engine: data written into GPU memory by a path the GPU side hears of (file reads, the game's
    // resource loaders): invalidated, and an asset (it may keep a VRAM copy).
    runtime_memory_set_note_write_hook([](uintptr_t address, uint64_t size) {
        Memory::Instance()->GetRasterizer()->NoteAssetWrite(address, size);
    });
    // engine: the game's libc copies (memcpy, memset, memmove) over pages the caches watch.
    runtime_memory_set_cpu_write_hook([](uintptr_t address, uint64_t size) {
        Memory::Instance()->GetRasterizer()->OnCpuWrite(address, size);
    });
}
void MemoryManager::InvalidateMemory(VAddr address, u64 size) {
    if (rasterizer) rasterizer->InvalidateMemory(address, size);
}
#ifdef B4S_ANDROID
// B4S: B4S_FAST_COPY=1 (an A/B switch, off by default): the guest copy helpers below without their
// load-acquires. Every copy (thousands a frame) read two function-local statics' guards and the
// mapping generation with load-acquire (ldar). In the Poco X6 battle profile (2026-11-25, Vulkan
// recorder thread) 96 % of CopySparseSerial's own time, ~24 % of that thread, sat on the
// instruction after its guard's ldarb: an acquire there waits, it seems, for the previous copy's
// stores into GPU staging memory to drain. Plain globals, written by bbgpu_init before any GPU
// thread runs; the generation is read relaxed (a copy racing a remap is not ordered by the acquire
// either: the memcpy itself can still meet the change).
namespace B4sFastCopy {
bool enabled = false;
bool precise = false;
const uint64_t* generation = nullptr;
} // namespace B4sFastCopy

// B4S, 2026-12-01: without B4S_FAST_COPY the copies still read the two settings below, but no longer
// through function-local statics: those cost a load-acquire of their guard on every copy (the same
// ldarb the profile above shows). Each value is the same whichever thread computes it first, so a
// relaxed load is enough; the mapping generation itself keeps its load-acquire. A cache line of
// their own, so no counter written by other threads shares it.
namespace {
struct alignas(64) CopySettings {
    std::atomic<const uint64_t*> generation{nullptr};
    std::atomic<int8_t> precise{-1}; // -1: not read yet
};
CopySettings copy_settings;

const uint64_t* CopyGeneration() {
    const uint64_t* generation = copy_settings.generation.load(std::memory_order_relaxed);
    if (!generation) [[unlikely]] {
        generation = runtime_memory_generation();
        copy_settings.generation.store(generation, std::memory_order_relaxed);
    }
    return generation;
}

bool CopyPrecise() {
    int8_t precise = copy_settings.precise.load(std::memory_order_relaxed);
    if (precise < 0) [[unlikely]] {
        precise = EmulatorSettings.GetReadbacksMode() == GpuReadbacksMode::Precise ? 1 : 0;
        copy_settings.precise.store(precise, std::memory_order_relaxed);
    }
    return precise != 0;
}
} // namespace
#endif

namespace {
// engine: the mapped region of the last lookup, per thread, valid for the mapping table generation
// it was read at. The GPU command thread clamps and copies thousands of constant ranges a frame,
// nearly all within the region of the one before: two calls into the runtime each (~5% of it).
// B4S (BB_PM4_REGION_CACHE, default on): four regions instead of one. A draw's bindings alternate
// between the command buffer (inline constants and vertices), the game's heaps and its VRAM pool:
// with one entry ~40 % of ClampRangeSize went to runtime_memory_region (2026-12-02 profile). All
// entries are of one generation; a new generation empties the cache (as before).
using RegionCache = BbPm4::RegionWays<4>;
// B4S, 2026-12-07 (B4S_TLS_SLOTS): the same cache per thread without the TLSDESC call of a thread_local
// (ThreadSlots: the GPU command thread, the recording threads, the copy threads; a thread_local beyond them).
constinit BbPm4::ThreadSlots<RegionCache, 16> region_cache;

bool CachedMapped(VAddr address, u64 size) {
    u64 generation;
#ifdef B4S_ANDROID
    if (B4sFastCopy::enabled) {
        generation = __atomic_load_n(B4sFastCopy::generation, __ATOMIC_RELAXED);
    } else {
        generation = __atomic_load_n(CopyGeneration(), __ATOMIC_ACQUIRE);
    }
#else
    {
        static const uint64_t* const generation_ptr = runtime_memory_generation();
        generation = __atomic_load_n(generation_ptr, __ATOMIC_ACQUIRE);
    }
#endif
    if (generation & 1) {
        return false; // being changed
    }
    auto& cache = region_cache.Get<RegionCache>();
    const u32 ways = BbPm4::RegionCache4() ? 4u : 1u; // B4S, 2026-12-07: a plain byte, no static's guard
    if (cache.Contains(generation, address, size, ways)) {
        return true;
    }
    uintptr_t start = 0, end = 0;
    int mapped = 0;
    if (!runtime_memory_region(address, &start, &end, &mapped) || !mapped) {
        return false;
    }
    cache.Insert(start, end, ways);
    return address + size <= end;
}
} // namespace

u64 MemoryManager::ClampRangeSize(VAddr virtual_addr, u64 size) {
    if (size && CachedMapped(virtual_addr, size)) {
        return size;
    }
    return runtime_memory_clamp(virtual_addr, size);
}
static void CopySparseSerial(VAddr source, u8* dest, u64 size) {
    // BB_READBACKS=2 protects GPU-written pages against reads: the copy threads and recorders
    // read through the backing view, as a read fault on them would wait for the GPU thread,
    // which waits for them.
#ifdef B4S_ANDROID
    if (B4sFastCopy::enabled ? B4sFastCopy::precise : CopyPrecise()) {
        runtime_memory_read_backing(source, dest, size);
        return;
    }
#else
    {
        static const bool precise =
            EmulatorSettings.GetReadbacksMode() == GpuReadbacksMode::Precise;
        if (precise) {
            runtime_memory_read_backing(source, dest, size);
            return;
        }
    }
#endif
    if (size && CachedMapped(source, size)) {
        std::memcpy(dest, reinterpret_cast<const void*>(source), size);
        return;
    }
    while (size) {
        uintptr_t start = 0, end = 0;
        int mapped = 0;
        if (!runtime_memory_region(source, &start, &end, &mapped)) {
            end = source + size;
        }
        const u64 n = std::min<u64>(size, end - source);
        if (mapped) std::memcpy(dest, reinterpret_cast<const void*>(source), n);
        else std::memset(dest, 0, n);
        source += n; dest += n; size -= n;
    }
}
void MemoryManager::CopySparseMemory(VAddr source, u8* dest, u64 size) {
    // engine: large uploads (streaming) are split across the copy threads.
    constexpr u64 Chunk = 512 * 1024;
    if (size < 4 * Chunk || !BbCopy::Enabled()) {
        return CopySparseSerial(source, dest, size);
    }
    BbCopy::ParallelFor((size + Chunk - 1) / Chunk, [&](std::size_t i) {
        const u64 offset = i * Chunk;
        CopySparseSerial(source + offset, dest + offset, std::min(Chunk, size - offset));
    });
}
bool MemoryManager::TryWriteBacking(void* address, const void* data, u64 size) {
    BbWriteLog::Note(reinterpret_cast<uintptr_t>(address), data, size, BbWriteLog::Backing);
    return runtime_memory_write_backing(reinterpret_cast<uintptr_t>(address), data, size) != 0;
}
void AddressSpace::Protect(VAddr virtual_addr, u64 size, MemoryPermission perms) {
    BbStats::Timer timer{BbStats::t_protect};
    const u64 pages = (size + 4095) / 4096;
    BbStats::protect_calls.fetch_add(1, std::memory_order_relaxed);
    BbStats::protect_pages.fetch_add(pages, std::memory_order_relaxed);
    if (!True(perms & MemoryPermission::Write)) {
        BbStats::protect_revoke_calls.fetch_add(1, std::memory_order_relaxed);
        BbStats::protect_revoke_pages.fetch_add(pages, std::memory_order_relaxed);
    }
    runtime_memory_gpu_protect(virtual_addr, size, True(perms & MemoryPermission::Read),
                               True(perms & MemoryPermission::Write));
}
boost::icl::interval_set<VAddr> AddressSpace::GetUsableRegions() {
    boost::icl::interval_set<VAddr> set;
    set += boost::icl::interval<VAddr>::right_open(0x10'0000'0000ULL, 0xfc'0000'0000ULL);
    return set;
}
} // namespace Core

// Kernel services the vendored libraries call directly.
namespace Libraries::Kernel {
u64 PS4_SYSV_ABI sceKernelGetTscFrequency() { return runtime_tsc_frequency(); }
u64 PS4_SYSV_ABI sceKernelReadTsc() { return Common::FencedRDTSC(); }
u64 PS4_SYSV_ABI sceKernelGetProcessTime() { return runtime_process_time_us(); }
u64 PS4_SYSV_ABI sceKernelGetProcessTimeCounter() { return runtime_process_time_counter(); }
u64 PS4_SYSV_ABI sceKernelGetProcessTimeCounterFrequency() { return 1'000'000'000; }
s32 PS4_SYSV_ABI sceKernelIsNeoMode() { return 0; } // base PS4
s32 PS4_SYSV_ABI sceKernelGetCompiledSdkVersion(s32* ver) {
    if (!ver) return ORBIS_KERNEL_ERROR_EINVAL;
    *ver = s32(g_sdk_version);
    return ORBIS_OK;
}
s32 PS4_SYSV_ABI sceKernelUsleep(u32 microseconds) {
    std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
    return ORBIS_OK;
}
} // namespace Libraries::Kernel

namespace {
// SDL video must be driven from one thread: the window lives on its own host thread.
std::thread g_window_thread;
std::mutex g_window_mutex;
std::condition_variable g_window_cv;
bool g_window_ready;
} // namespace

#ifdef BB_PGO_GENERATE
extern "C" void __gcov_dump(void);
extern "C" void __gcov_reset(void);
// Instrumented build (BB_PGO=generate): the game often ends through _exit (watchdog, guest
// exit), which skips the profile write at exit. Write every 30 s and reset: the files sum the
// intervals.
static void StartProfileWriter() {
    std::thread([] {
        Common::SetCurrentThreadName("bb:pgo");
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(30));
            __gcov_dump();
            __gcov_reset();
            std::printf("PGO: profile written\n");
        }
    }).detach();
}
#endif

extern "C" void runtime_audio_shutdown(void);
#ifdef B4S_ANDROID
extern "C" void b4s_avplayer_shutdown(int wait_ms); // compat/avplayer_android.cpp
#endif

extern "C" int bbgpu_init(const BbGpuConfig* config) {
    BbSettings::Load();
#ifdef B4S_ANDROID
    if (const char* fast = std::getenv("B4S_FAST_COPY"); fast && fast[0] == '1') {
        Core::B4sFastCopy::precise = EmulatorSettings.GetReadbacksMode() == GpuReadbacksMode::Precise;
        Core::B4sFastCopy::generation = runtime_memory_generation();
        Core::B4sFastCopy::enabled = true;
        std::printf("B4S: B4S_FAST_COPY=1: guest copies without load-acquires\n");
    }
#endif
#ifdef BB_PGO_GENERATE
    StartProfileWriter();
#endif
    g_sdk_version = config->sdk_version;
#ifdef _WIN32
    if (config->user_dir && !std::getenv("BB_GPU_USER_DIR")) _putenv_s("BB_GPU_USER_DIR", config->user_dir);
#else
    if (config->user_dir) setenv("BB_GPU_USER_DIR", config->user_dir, 0);
#endif
    Core::Emulator::FillElfInfo(*config);
    const std::string title = config->title ? config->title : "Sengoku Basara 4 Sumeragi";
    const s32 width = config->width, height = config->height;
    const std::string icon = config->icon ? config->icon : "";
    g_window_thread = std::thread([title, width, height, icon] {
        Common::SetCurrentThreadName("bb:window");
        auto* window = new Frontend::WindowSDL(width, height, title.c_str());
        if (!icon.empty()) {
            window->SetIcon(icon.c_str());
        }
        {
            std::scoped_lock lock{g_window_mutex};
            g_window = window;
            g_window_ready = true;
        }
        g_window_cv.notify_all();
        while (window->PollEvents()) {
            SDL_Delay(2);
        }
        // B4S, 2026-12-02: on Android SDL's quit event means the activity is being destroyed (finished, or
        // recreated by Android); said in the game log, where LOG_INFO lines do not go.
        std::printf("B4S: SDL quit event (the window closed or the activity is being destroyed): the game ends\n");
        // B4S, 2026-12-10 (bbport_cache_guard.h): a clean end while the shader cache loads is not a crash: the cache
        // is kept, unless the loading had stopped moving (a driver call that hangs on a cache entry).
        {
            double idle = 0.0;
            const auto exit = BbCacheGuard::CleanExit(&idle);
            if (exit == BbCacheGuard::Exit::Kept) {
                std::printf("Shaders: the game ended while the shader cache was loading (a clean exit, last progress "
                            "%.1f s ago): the cache is kept for the next start\n",
                            idle);
            } else if (exit == BbCacheGuard::Exit::Stuck) {
                std::printf("Shaders: the game ended while the shader cache was loading, which had made no progress "
                            "for %.1f s (a driver call that may hang): the next start sets the cache aside\n",
                            idle);
            }
        }
        LOG_INFO(Frontend, "Window closed by user - performing clean teardown");
#ifdef B4S_ANDROID
        // B4S, 2026-12-09: the movies' decoders given back before _Exit (the phone's hardware decoder sessions are few,
        // and the next start can follow at once); SDLActivity waits up to 1 s for this thread.
        b4s_avplayer_shutdown(300);
#endif
        runtime_audio_shutdown();
        std::fflush(stdout);
        std::fflush(stderr);
        std::_Exit(0);
    });
    g_window_thread.detach();
    {
        std::unique_lock lock{g_window_mutex};
        g_window_cv.wait(lock, [] { return g_window_ready; });
    }
    Core::Loader::SymbolsResolver resolver;
    // GnmDriver creates the presenter that the VideoOut present thread uses.
    Libraries::GnmDriver::RegisterLib(&resolver);
    Libraries::VideoOut::RegisterLib(&resolver);
    return 0;
}

namespace Libraries::Kernel { void StartKernelService(); }
extern "C" void bbgpu_register_kernel(void) {
    std::set_terminate([] {
        const char* what = "unknown exception";
        if (const auto ep = std::current_exception()) {
            try {
                std::rethrow_exception(ep);
            } catch (const std::exception& e) {
                what = e.what();
            } catch (...) {
            }
        } else {
            what = "std::terminate() with no active exception";
        }
        std::fprintf(stderr, "[CRASH] std::terminate: %s\n", what);
        std::fflush(stderr);
        try {
            LOG_ERROR(Frontend, "[CRASH] std::terminate: {}", what);
        } catch (...) {
        }
        std::abort();
    });
    Libraries::Kernel::StartKernelService();
    Core::Loader::SymbolsResolver resolver;
    Libraries::Kernel::RegisterEventQueue(&resolver);
    Libraries::AvPlayer::RegisterLib(&resolver);
    Libraries::VideoOut::RegisterLib(&resolver);
    Libraries::GnmDriver::RegisterLib(&resolver);
}

extern "C" uintptr_t bbgpu_resolve(const char* scoped_nid) {
    const char* hash = std::strchr(scoped_nid, '#');
    const size_t length = hash ? size_t(hash - scoped_nid) : std::strlen(scoped_nid);
    for (const auto& symbol : g_symbols) {
        if (symbol.nid.size() == length && !std::memcmp(symbol.nid.data(), scoped_nid, length)) {
            return uintptr_t(symbol.address);
        }
    }
    return 0;
}

extern "C" int bbgpu_handle_fault(void* ucontext, void* address) {
    // Engine issue #2, BB_COPY_PROTECT=1: a write into the read-only copy of a submitted
    // command buffer. Reported here; fatal, so that the runtime prints the writer's call chain.
    if (BbClobber::OnFault(ucontext, reinterpret_cast<std::uint64_t>(address))) {
        return 0;
    }
    // BB_LABEL_TRAP (diagnostic): its read-only label pages first. Not passed on to GPU page
    // tracking (a write fault drains the draw pipe: thousands a second would change the timing
    // under test); label pages are not expected to be GPU-tracked.
    if (BbFreeCheck::OnTrapFault(ucontext, reinterpret_cast<std::uint64_t>(address))) {
        return 1;
    }
    if (Core::Signals::Instance()->DispatchAccessViolation(ucontext, address)) {
        return 1;
    }
    return BbFreeCheck::OnStaleTrapFault(reinterpret_cast<std::uint64_t>(address)) ? 1 : 0;
}

extern "C" void bbgpu_patch_image(unsigned char* image, uint64_t size) {
    BbGnmHooks::PatchImage(image, size);
}

extern "C" unsigned bbgpu_symbol_count(void) {
    return unsigned(g_symbols.size());
}

// Kernel service thread: runs boost::asio timers for equeue timer events.
namespace Libraries::Kernel {
boost::asio::io_context io_context;
static std::mutex m_asio_req;
static std::condition_variable_any cv_asio_req;
static std::atomic<u32> asio_requests;
static std::jthread service_thread;

void KernelSignalRequest() {
    std::unique_lock lock{m_asio_req};
    ++asio_requests;
    cv_asio_req.notify_one();
}

static void KernelServiceThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("bb:kernel_service");
    while (!stoken.stop_requested()) {
        {
            std::unique_lock lock{m_asio_req};
            cv_asio_req.wait(lock, stoken, [] { return asio_requests != 0; });
        }
        if (stoken.stop_requested()) break;
        io_context.run();
        io_context.restart();
        asio_requests = 0;
    }
}

void StartKernelService() {
    service_thread = std::jthread{KernelServiceThread};
}

int* PS4_SYSV_ABI __Error() {
    return runtime_errno();
}
} // namespace Libraries::Kernel

// RenderDoc capture hooks: not used by the port.
namespace VideoCore {
namespace {
std::atomic<u32> screenshot_requests{0};
}
void LoadRenderDoc() {}
void StartCapture() {}
void EndCapture() {}
void TriggerCapture() {}
void SetOutputDir(const std::filesystem::path&, const std::string&) {}
bool IsRenderDocLoaded() { return false; }
void RequestScreenshot(ScreenshotRequest request) {
    if (request != ScreenshotRequest::None) {
        screenshot_requests.fetch_add(1, std::memory_order_relaxed);
    }
}
u32 ConsumeGameOnlyScreenshotRequests() {
    return screenshot_requests.exchange(0, std::memory_order_acq_rel);
}
u32 ConsumeWithOverlaysScreenshotRequests() { return 0; }
ScreenshotRequests ConsumeScreenshotRequests() {
    return {.game_only_count = ConsumeGameOnlyScreenshotRequests(), .with_overlays_count = 0};
}
} // namespace VideoCore

extern "C" int bbgpu_overlay_captures_input(void) {
    return BbOverlay::CapturesInput() ? 1 : 0;
}

extern "C" void bbgpu_notify(const char* title, const char* name, const char* detail, int kind, const void* png,
                             uint64_t png_size) {
    BbOverlay::Notify(title ? title : "", name ? name : "", detail ? detail : "", kind, png, size_t(png_size));
}

extern "C" int bbgpu_pad_rescan_take(void) {
    return BbOverlay::TakePadRescan() ? 1 : 0;
}

extern "C" int bbgpu_text_input_begin(const char* initial, const char* prompt) {
    if (!g_window) return 0;
    g_window->BeginTextInput(initial ? initial : "", prompt ? prompt : "Text");
    return 1;
}

extern "C" int bbgpu_text_input_poll(char* out, uint64_t size) {
    if (!g_window) return 2;
    std::string text;
    const int state = g_window->PollTextInput(text);
    if (size) {
        const size_t n = std::min<size_t>(text.size(), size - 1);
        std::memcpy(out, text.data(), n);
        out[n] = 0;
    }
    return state;
}
