// engine: SDL3 window for the Vulkan swapchain (X11 or Wayland).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <SDL3/SDL.h>
#include <fstream>
#include <vector>
#include <miniz.h>
#include "common/assert.h"
#include "common/logging/log.h"
#include "sdl_window.h"
#include "bbport_overlay.h"
#include "bbport_settings.h"
#ifdef B4S_ANDROID
#include <condition_variable>
#include <mutex>
#include <dlfcn.h>
#include <android/native_window.h>
#include "../../b4s/gpu_stall.h" // B4S, 2026-12-08: the stall snapshot's waits (runtime/b4s)
#endif

// B4S, 2026-12-10 (agent GAMEPAD): joysticks opened, mapped and logged as they connect (pcport/runtime_pad.c).
extern "C" void runtime_pad_sdl_event(const SDL_Event* event);

#ifdef B4S_ANDROID
// B4S: the app's surface, from SDLSurface's callbacks (b4s/app_android.c calls
// bbgpu_android_set_surface). SDL releases its own ANativeWindow when the surface is destroyed,
// possibly while the presenter still uses it; this keeps a reference of its own, and a new
// generation tells the swapchain to make a new VkSurfaceKHR. The adb test (no app) never calls it
// and keeps SDL's window (state -1).
namespace {
std::mutex g_surface_mutex;
std::condition_variable g_surface_cv;
ANativeWindow* g_surface_window = nullptr; ///< acquired by app_android.c, released here
std::atomic<int> g_surface_state{-1};      ///< -1 SDL's own, 0 none (background), 1 usable
std::atomic<u32> g_surface_generation{0};
std::atomic<s32> g_surface_width{0}, g_surface_height{0};
std::atomic<u32> g_background_trips{0}; ///< B4S: surfaces gone so far (b4s/gpu_stall.c)
std::atomic<bool> g_menu_pause{false};  ///< B4S, 2026-12-07: GameActivity's in-game menu is open
} // namespace

/// B4S, 2026-12-02: the background trips * 2, plus 1 while in the background: a wait for the GPU that
/// spans one is not a GPU stall (the game holds its frames there on purpose).
/// B4S, 2026-12-07: the in-game menu's pause counts as a trip as well (bbgpu_android_set_menu_pause).
extern "C" uint32_t bbgpu_android_background_epoch(void) {
    return (g_background_trips.load(std::memory_order_acquire) << 1) |
           (g_surface_state.load(std::memory_order_acquire) == 0 || g_menu_pause.load(std::memory_order_acquire) ? 1u
                                                                                                                : 0u);
}

/// B4S, 2026-12-07: GameActivity's in-game menu (PauseMenu.java, through b4s/app_android.c nativeSetMenuPause) opens
/// or closes. While it is open the presenter holds the game's next flip (WindowSDL::WaitWhileMenuPaused), the same
/// wait as in the background, so the game behind the menu stands still; the surface stays (the menu is a dialog).
extern "C" void bbgpu_android_set_menu_pause(int paused) {
    const bool on = paused != 0;
    {
        std::scoped_lock lock{g_surface_mutex};
        if (g_menu_pause.load(std::memory_order_relaxed) == on) {
            return;
        }
        if (on) {
            g_background_trips.fetch_add(1, std::memory_order_acq_rel);
        }
        g_menu_pause.store(on, std::memory_order_release);
    }
    g_surface_cv.notify_all();
}

namespace {
/// B4S, 2026-12-09: the surface frame rate in force: B4S_FRAME_RATE at the start, the in-game menu's later
/// (bbgpu_set_surface_frame_rate); 0 = no request (the system decides).
std::atomic<float> g_surface_rate{[] {
    const char* env = std::getenv("B4S_FRAME_RATE");
    const float rate = env ? float(std::atof(env)) : 0.0f;
    return rate > 0.0f && rate <= 240.0f ? rate : 0.0f; // B4S: a sane rate only (env.txt can say anything)
}()};

/// ANativeWindow_setFrameRate; `rate` 0 withdraws the request. In libnativewindow (API 30), which the binaries do
/// not link: looked up at run time.
void ApplySurfaceFrameRate(ANativeWindow* anw, float rate) {
    using SetFrameRate = int (*)(ANativeWindow*, float, int8_t);
    static const auto set_frame_rate = [] {
        void* lib = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
        return lib ? reinterpret_cast<SetFrameRate>(dlsym(lib, "ANativeWindow_setFrameRate")) : SetFrameRate{};
    }();
    const int rc =
        set_frame_rate ? set_frame_rate(anw, rate, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT) : -1;
    if (rate > 0.0f) {
        std::printf("B4S: surface frame rate %.0f fps%s\n", rate, rc ? " refused" : "");
    } else {
        std::printf("B4S: surface frame rate request withdrawn%s (the system decides)\n", rc ? " (refused)" : "");
    }
}
} // namespace

/// B4S, 2026-12-09 (custom FPS lock): the in-game menu's new lock asks the panel for another mode (b4s/app_android.c
/// nativeSetFrameCap): kept for the next surface and applied to the one in use now. `fps` 0 withdraws the request.
extern "C" void bbgpu_set_surface_frame_rate(float fps) {
    const float rate = fps > 0.0f && fps <= 240.0f ? fps : 0.0f;
    const float before = g_surface_rate.exchange(rate, std::memory_order_relaxed);
    ANativeWindow* anw = nullptr;
    {
        std::scoped_lock lock{g_surface_mutex};
        if (g_surface_window && g_surface_state.load() == 1) {
            anw = g_surface_window;
            ANativeWindow_acquire(anw); // the call below runs outside the lock; the surface may go meanwhile
        }
    }
    if (anw) {
        if (rate > 0.0f || before > 0.0f) {
            ApplySurfaceFrameRate(anw, rate);
        }
        ANativeWindow_release(anw);
    }
}

/// `native_window`: an ANativeWindow the caller acquired (this takes the reference over), or null
/// when the surface goes away.
extern "C" void bbgpu_android_set_surface(void* native_window) {
    auto* const anw = static_cast<ANativeWindow*>(native_window);
    ANativeWindow* old = nullptr;
    {
        std::scoped_lock lock{g_surface_mutex};
        if (anw) {
            // A resize of the surface in use (surfaceChanged again, same window): the swapchain
            // follows the size as for a resized window; only a new window (or one back after
            // surfaceDestroyed) needs a new VkSurfaceKHR.
            const bool same = anw == g_surface_window && g_surface_state.load() == 1;
            old = g_surface_window;
            g_surface_window = anw;
            g_surface_width.store(ANativeWindow_getWidth(anw), std::memory_order_relaxed);
            g_surface_height.store(ANativeWindow_getHeight(anw), std::memory_order_relaxed);
            if (!same) {
                g_surface_generation.fetch_add(1, std::memory_order_release);
            }
            g_surface_state.store(1, std::memory_order_release);
        } else {
            // The window itself is kept (released at the next one): the swapchain made on it
            // may still be presenting, and only fails from now on.
            g_surface_state.store(0, std::memory_order_release);
            g_background_trips.fetch_add(1, std::memory_order_acq_rel);
        }
    }
    g_surface_cv.notify_all();
    // B4S_FRAME_RATE=<fps> (the app's "30 fps" option sets 30): the rate this surface wants, so a
    // 120 Hz panel can switch to a mode the frames divide evenly (60 for 30 fps) and spend less
    // power. Unset or 0: the system decides (120 Hz shows a game under 30 fps with finer steps).
    // B4S, 2026-12-09 (custom FPS lock): the launcher's rate for any lock (40 -> 120 Hz, 45 -> 90 Hz); the in-game
    // menu changes it while playing (bbgpu_set_surface_frame_rate), and a new surface takes the latest.
    const float frame_rate = g_surface_rate.load(std::memory_order_relaxed);
    if (anw && frame_rate > 0.0f) {
        ApplySurfaceFrameRate(anw, frame_rate);
    }
    if (old) {
        // The previous window, or the extra reference the caller took on the same one.
        ANativeWindow_release(old);
    }
    std::printf("B4S: Android surface %s (%dx%d, generation %u)\n", anw ? "ready" : "gone",
                anw ? g_surface_width.load() : 0, anw ? g_surface_height.load() : 0,
                g_surface_generation.load());
}
#endif

namespace Frontend {

#ifdef B4S_ANDROID
s32 WindowSDL::GetWidth() const {
    const int state = g_surface_state.load(std::memory_order_acquire);
    return state < 0 ? width.load(std::memory_order_relaxed)
                     : state ? g_surface_width.load(std::memory_order_relaxed) : 0;
}

s32 WindowSDL::GetHeight() const {
    const int state = g_surface_state.load(std::memory_order_acquire);
    return state < 0 ? height.load(std::memory_order_relaxed)
                     : state ? g_surface_height.load(std::memory_order_relaxed) : 0;
}

WindowSystemInfo WindowSDL::GetWindowInfo() const {
    WindowSystemInfo info = window_info;
    if (info.type == WindowSystemType::Android && g_surface_state.load() >= 0) {
        std::scoped_lock lock{g_surface_mutex};
        info.render_surface = g_surface_window;
    }
    return info;
}

u32 WindowSDL::GetSurfaceGeneration() {
    return g_surface_generation.load(std::memory_order_acquire);
}

bool WindowSDL::SurfaceUsable() {
    return g_surface_state.load(std::memory_order_acquire) != 0;
}

extern "C" void b4s_audio_background(int background); // pcport/runtime_audio.c

void WindowSDL::WaitWhileBackground() {
    static const bool pause = [] {
        const char* env = std::getenv("B4S_BACKGROUND_PAUSE");
        return !env || env[0] != '0';
    }();
    if (!pause || g_surface_state.load(std::memory_order_acquire) != 0) {
        return;
    }
    std::printf("B4S: in the background, the game waits at its flip\n");
    b4s_audio_background(1); // B4S: its sound threads go on; the device is paused (pcport/runtime_audio.c)
    {
        std::unique_lock lock{g_surface_mutex};
        B4sWaitScope wait_scope{"present: the app in the background, the flip held"}; // B4S, 2026-12-08
        g_surface_cv.wait(lock, [] { return g_surface_state.load() != 0; });
    }
    b4s_audio_background(0);
    std::printf("B4S: back in the foreground\n");
}

void WindowSDL::WaitWhileMenuPaused() {
    if (!g_menu_pause.load(std::memory_order_acquire)) {
        return;
    }
    std::printf("B4S: the in-game menu is open, the game waits at its flip\n");
    b4s_audio_background(2); // B4S, 2026-12-07: the sound devices paused too, as in the background
    {
        std::unique_lock lock{g_surface_mutex};
        B4sWaitScope wait_scope{"present: the in-game menu open, the flip held"}; // B4S, 2026-12-08
        g_surface_cv.wait(lock, [] { return !g_menu_pause.load(); });
    }
    b4s_audio_background(0);
    std::printf("B4S: the in-game menu closed, the game goes on\n");
}
#endif

namespace {

// engine 0.5 (issue 69): the monitor the window (and fullscreen) goes to. BB_DISPLAY: its number
// in SDL's order (1, 2, ...; bb-gpu-capabilities --displays lists them) or a part of its name;
// without it SDL's primary display. The monitors are logged so a report says which one was taken.
SDL_DisplayID ChooseDisplay() {
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    const char* wanted = std::getenv("BB_DISPLAY");
    int count = 0;
    SDL_DisplayID* ids = SDL_GetDisplays(&count);
    SDL_DisplayID chosen = 0;
    if (wanted && *wanted) {
        char* end = nullptr;
        const long number = std::strtol(wanted, &end, 10);
        if (end && *end == '\0') {
            if (number >= 1 && number <= count) {
                chosen = ids[number - 1];
            }
        } else {
            for (int i = 0; i < count && !chosen; ++i) {
                const char* name = SDL_GetDisplayName(ids[i]);
                if (name && SDL_strcasestr(name, wanted)) {
                    chosen = ids[i];
                }
            }
        }
    }
    const SDL_DisplayID display = chosen ? chosen : primary;
    for (int i = 0; i < count; ++i) {
        const char* name = SDL_GetDisplayName(ids[i]);
        const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(ids[i]);
        std::printf("Display %d: %s %dx%d%s%s\n", i + 1, name ? name : "?", mode ? mode->w : 0,
                    mode ? mode->h : 0, ids[i] == primary ? " (primary)" : "",
                    ids[i] == display ? " <- the game's (BB_DISPLAY)" : "");
    }
    if (wanted && *wanted && !chosen) {
        std::printf("Display: BB_DISPLAY=%s matches none, the primary one is used\n", wanted);
    }
    SDL_free(ids);
    return display;
}

} // namespace

WindowSDL::WindowSDL(s32 width_, s32 height_, const char* title) : width{width_}, height{height_} {
#ifdef B4S_ANDROID
    // B4S: B4S_HEADLESS=1 (the adb shell test, no display): no SDL window; the swapchain renders
    // into offscreen images (vk_swapchain.cpp) and BB_FINAL_DUMP_TRIGGER saves frames.
    if (IsHeadless()) {
        window_info.type = WindowSystemType::Headless;
        base_title = title;
        LOG_INFO(Frontend, "Headless window {}x{}", width_, height_);
        return;
    }
#endif
    // Gamepads are sampled by runtime_pad.c; their events are pumped here with the window's.
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        UNREACHABLE_MSG("Failed to initialize SDL video: {}", SDL_GetError());
    }
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title);
    const SDL_DisplayID display = ChooseDisplay();
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    // Engine: the window starts at the display buffer's size (3840x2160 with a 4K internal
    // resolution). Larger than the screen, the window mode had its borders off screen and looked
    // like fullscreen: the windowed size is kept within 80% of the display's usable area.
    SDL_Rect usable{};
    if (SDL_GetDisplayUsableBounds(display, &usable) && usable.w > 0 && usable.h > 0 &&
        (width_ > usable.w * 9 / 10 || height_ > usable.h * 9 / 10)) {
        const double scale = std::min(usable.w * 0.8 / width_, usable.h * 0.8 / height_);
        width_ = std::max(640, int(width_ * scale));
        height_ = std::max(360, int(height_ * scale));
    }
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, width_);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, height_);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
    const char* fullscreen_env = std::getenv("BB_FULLSCREEN");
    // Engine: the setting already folds BB_FULLSCREEN in (Load runs before the window is
    // created); the environment is read again here in case it does not.
    const bool fullscreen = (fullscreen_env && fullscreen_env[0] == '1') ||
                            BbSettings::Get().fullscreen.load(std::memory_order_relaxed);
#ifdef B4S_ANDROID
    (void)fullscreen; // B4S: an app's window is always the whole screen (immersive, no bars)
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, true);
#else
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, fullscreen);
#endif
    base_title = title;
    window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    ASSERT_MSG(window, "Failed to create window: {}", SDL_GetError());

    const char* driver = SDL_GetCurrentVideoDriver();
    const SDL_PropertiesID wp = SDL_GetWindowProperties(window);
#ifdef _WIN32
    if (driver && !std::strcmp(driver, "windows")) {
        window_info.type = WindowSystemType::Windows;
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    } else
#endif
    if (driver && !std::strcmp(driver, "x11")) {
        window_info.type = WindowSystemType::X11;
        window_info.display_connection = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
        window_info.render_surface = reinterpret_cast<void*>(SDL_GetNumberProperty(wp, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    } else if (driver && !std::strcmp(driver, "android")) { // B4S
        window_info.type = WindowSystemType::Android;
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr);
    } else if (driver && !std::strcmp(driver, "wayland")) {
        window_info.type = WindowSystemType::Wayland;
        window_info.display_connection = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
    } else {
        UNREACHABLE_MSG("Unsupported SDL video driver {}", driver ? driver : "(none)");
    }
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    width = w;
    height = h;
    LOG_INFO(Frontend, "Window {}x{} on {}", w, h, driver);
}

// engine: a small PNG reader for the window icon (8-bit RGB or RGBA, no interlace; the PS4's
// icon0.png is 512x512 RGB). The game's files never enter the repository, so the icon is read from
// the game folder at start. Anything unexpected leaves the default icon.
static bool ReadPngRgba(const char* path, std::vector<u8>& rgba, int& width, int& height) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    std::vector<u8> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    static constexpr u8 signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (data.size() < 8 + 25 || std::memcmp(data.data(), signature, 8) != 0) {
        return false;
    }
    const auto be32 = [&](size_t at) {
        return u32(data[at]) << 24 | u32(data[at + 1]) << 16 | u32(data[at + 2]) << 8 | data[at + 3];
    };
    std::vector<u8> idat;
    u32 w = 0, h = 0;
    u8 depth = 0, color = 0, interlace = 0;
    for (size_t pos = 8; pos + 12 <= data.size();) {
        const u32 length = be32(pos);
        if (length > data.size() - pos - 12) {
            return false;
        }
        const char* type = reinterpret_cast<const char*>(&data[pos + 4]);
        const u8* body = &data[pos + 8];
        if (std::memcmp(type, "IHDR", 4) == 0 && length == 13) {
            w = be32(pos + 8);
            h = be32(pos + 12);
            depth = body[8];
            color = body[9];
            interlace = body[12];
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            idat.insert(idat.end(), body, body + length);
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            break;
        }
        pos += 12 + length;
    }
    if (w == 0 || h == 0 || w > 4096 || h > 4096 || depth != 8 || interlace != 0 ||
        (color != 2 && color != 6) || idat.empty()) {
        return false;
    }
    const u32 channels = color == 6 ? 4 : 3;
    const size_t stride = size_t(w) * channels;
    std::vector<u8> raw((stride + 1) * h);
    mz_ulong out_len = raw.size();
    if (mz_uncompress(raw.data(), &out_len, idat.data(), idat.size()) != MZ_OK || out_len != raw.size()) {
        return false;
    }
    // Undo the per-row filters (PNG filter types 0..4) in place.
    std::vector<u8> prev(stride, 0), cur(stride);
    rgba.resize(size_t(w) * h * 4);
    for (u32 y = 0; y < h; ++y) {
        const u8 filter = raw[y * (stride + 1)];
        const u8* src = &raw[y * (stride + 1) + 1];
        for (size_t i = 0; i < stride; ++i) {
            const int a = i >= channels ? cur[i - channels] : 0;
            const int b = prev[i];
            const int c = i >= channels ? prev[i - channels] : 0;
            int predictor = 0;
            switch (filter) {
            case 1: predictor = a; break;
            case 2: predictor = b; break;
            case 3: predictor = (a + b) / 2; break;
            case 4: {
                const int p = a + b - c;
                const int pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
                predictor = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                break;
            }
            default: break;
            }
            cur[i] = u8(src[i] + predictor);
        }
        for (u32 x = 0; x < w; ++x) {
            u8* out = &rgba[(size_t(y) * w + x) * 4];
            out[0] = cur[x * channels];
            out[1] = cur[x * channels + 1];
            out[2] = cur[x * channels + 2];
            out[3] = channels == 4 ? cur[x * channels + 3] : 255;
        }
        std::swap(prev, cur);
    }
    width = int(w);
    height = int(h);
    return true;
}

void WindowSDL::SetIcon(const char* png_path) {
    std::vector<u8> rgba;
    int w = 0, h = 0;
    if (!ReadPngRgba(png_path, rgba, w, h)) {
        LOG_INFO(Frontend, "Window icon: {} not usable, keeping the default", png_path);
        return;
    }
    SDL_Surface* surface = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, rgba.data(), w * 4);
    if (!surface) {
        LOG_WARNING(Frontend, "Window icon: {}", SDL_GetError());
        return;
    }
    if (!SDL_SetWindowIcon(window, surface)) {
        LOG_WARNING(Frontend, "Window icon: {}", SDL_GetError());
    }
    SDL_DestroySurface(surface);
    LOG_INFO(Frontend, "Window icon: {} ({}x{})", png_path, w, h);
}

WindowSDL::~WindowSDL() {
    if (window) {
        SDL_DestroyWindow(window);
    }
}

bool WindowSDL::IsHeadless() {
    const char* headless = std::getenv("B4S_HEADLESS");
    return headless && headless[0] == '1';
}

void WindowSDL::BeginTextInput(const std::string& initial, const std::string& prompt) {
    std::scoped_lock lock{text_mutex};
    text = initial;
    text_prompt = prompt;
    text_state = 0;
    text_requested = true;
}

int WindowSDL::PollTextInput(std::string& out) {
    std::scoped_lock lock{text_mutex};
    out = text;
    return text_state;
}

void WindowSDL::UpdateTextTitle() {
    const std::string title = text_active ? base_title + " \u2014 " + text_prompt + ": " + text + "_  (Enter = OK, Esc = cancel)"
                                          : base_title;
    SDL_SetWindowTitle(window, title.c_str());
    BbOverlay::SetTextPrompt(text_active, text_prompt, text);
}

bool WindowSDL::PollEvents() {
    if (!window) { // B4S: headless
        return true;
    }
#ifndef B4S_ANDROID // B4S: the app stays fullscreen; leaving it would bring back the system bars
    // Engine: the menu's fullscreen switch applies here, on the window thread.
    {
        // A failure is logged once per requested state, not on every poll.
        static int failed_for = -1;
        const bool want = BbSettings::Get().fullscreen.load(std::memory_order_relaxed);
        const bool have = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
        if (want == have) {
            failed_for = -1;
        } else if (failed_for != int(want)) {
            if (SDL_SetWindowFullscreen(window, want)) {
                failed_for = -1;
            } else {
                failed_for = int(want);
                LOG_ERROR(Frontend, "Failed to set fullscreen {}: {}", want, SDL_GetError());
            }
        }
    }
#endif
    {
        std::scoped_lock lock{text_mutex};
        if (text_requested) { // SDL text input must be toggled from the window thread
            text_requested = false;
            text_active = true;
            SDL_StartTextInput(window);
            UpdateTextTitle();
        }
    }
    if (!text_active) {
        BbOverlay::UpdateTextInput(window);
    }
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_MOUSE_MOTION) {
            last_mouse_motion_ms = SDL_GetTicks();
        }
        if (event.type == SDL_EVENT_JOYSTICK_ADDED || event.type == SDL_EVENT_JOYSTICK_REMOVED) {
            // B4S, 2026-12-10 (agent GAMEPAD): a pad is opened, mapped and logged as it connects, also while the game
            // loads and reads no pad (pcport/runtime_pad.c joy_scan).
            runtime_pad_sdl_event(&event);
        }
        if (text_active && (event.type == SDL_EVENT_TEXT_INPUT || event.type == SDL_EVENT_KEY_DOWN)) {
            std::scoped_lock lock{text_mutex};
            if (event.type == SDL_EVENT_TEXT_INPUT) {
                text += event.text.text;
            } else if (event.key.key == SDLK_BACKSPACE && !text.empty()) {
                size_t cut = text.size() - 1; // drop one UTF-8 code point
                while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
                text.erase(cut);
            } else if (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER || event.key.key == SDLK_ESCAPE) {
                text_state = event.key.key == SDLK_ESCAPE ? 2 : 1;
                text_active = false;
                SDL_StopTextInput(window);
            }
            UpdateTextTitle();
            continue;
        }
        if (BbOverlay::HandleEvent(event)) {
            continue;
        }
        switch (event.type) {
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED: {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            width = w;
            height = h;
            break;
        }
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            is_open = false;
            break;
        default:
            break;
        }
    }
#ifndef B4S_ANDROID // B4S: no mouse cursor on a phone
    UpdateCursor();
#endif
    return is_open;
}

// Issue #3: the OS cursor over the game. Hidden in fullscreen, and in a window after 3 s without
// moving the mouse; always shown while the settings menu is open.
void WindowSDL::UpdateCursor() {
    const bool fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    const bool hide = !BbOverlay::MenuOpen() &&
                      (fullscreen || SDL_GetTicks() - last_mouse_motion_ms > 3000);
    if (hide != cursor_hidden) {
        cursor_hidden = hide;
        hide ? SDL_HideCursor() : SDL_ShowCursor();
    }
}

} // namespace Frontend
