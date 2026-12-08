// engine: the game window. Created by the VideoOut driver on first open; the
// event pump runs on the port's window thread (see window.cpp).
#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include "common/types.h"

struct SDL_Window;

namespace Frontend {

enum class WindowSystemType : u8 { Headless, Windows, X11, Wayland, Metal, Android }; // B4S: Android

struct WindowSystemInfo {
    void* display_connection = nullptr;
    void* render_surface = nullptr;
    float render_surface_scale = 1.0f;
    WindowSystemType type = WindowSystemType::Headless;
};

class WindowSDL {
public:
    WindowSDL(s32 width, s32 height, const char* title);
    ~WindowSDL();
#ifdef B4S_ANDROID
    // B4S: the app's surface size (SDLSurface's hook), 0x0 while the app has no surface (in the
    // background): the presenter then skips its frames as for a minimised window
    // (vk_presenter.cpp) and waits for the surface to return. Without the hook: SDL's size.
    s32 GetWidth() const;
    s32 GetHeight() const;
    /// B4S: the window info with the app's current ANativeWindow (it changes after each pause).
    WindowSystemInfo GetWindowInfo() const;
    /// B4S: counts the surfaces the app was given; the swapchain makes a new VkSurfaceKHR when it
    /// changes. 0 when the surface is SDL's own (no SDLSurface hook, b4s/app_android.c).
    static u32 GetSurfaceGeneration();
    /// B4S: false between SDLSurface.surfaceDestroyed and the next surfaceChanged.
    static bool SurfaceUsable();
    /// B4S: blocks while the app is in the background (no surface), so the game's flips and with
    /// them the game wait; B4S_BACKGROUND_PAUSE=0 keeps the game running unseen instead.
    static void WaitWhileBackground();
    /// B4S, 2026-12-07: blocks while GameActivity's in-game menu is open (bbgpu_android_set_menu_pause), so the
    /// presenter and with it the game's flips wait as in the background.
    static void WaitWhileMenuPaused();
#else
    s32 GetWidth() const { return width.load(std::memory_order_relaxed); }
    s32 GetHeight() const { return height.load(std::memory_order_relaxed); }
    WindowSystemInfo GetWindowInfo() const { return window_info; }
#endif
    SDL_Window* GetSDLWindow() const { return window; }
    bool IsOpen() const { return is_open.load(std::memory_order_relaxed); }
    /// B4S: B4S_HEADLESS=1, no SDL window (see window.cpp).
    static bool IsHeadless();
    /// Processes pending window events. Returns false once the user closed the window.
    bool PollEvents();
    /// Keyboard text entry for the system IME dialog; typed text shows in the title bar.
    /// engine: the window icon from a PNG file (the game's sce_sys/icon0.png); 8-bit RGB/RGBA.
    void SetIcon(const char* png_path);
    void BeginTextInput(const std::string& initial, const std::string& prompt);
    /// 0 while typing, 1 confirmed (Enter), 2 cancelled (Escape); text is UTF-8.
    int PollTextInput(std::string& text);

private:
    std::atomic<s32> width, height;
    std::atomic<bool> is_open{true};
    std::mutex text_mutex;
    bool text_requested{}, text_active{};
    int text_state{};
    std::string text, text_prompt, base_title;
    void UpdateTextTitle();
    void UpdateCursor();
    u64 last_mouse_motion_ms{}; ///< SDL_GetTicks of the last mouse motion (UpdateCursor)
    bool cursor_hidden{};
    SDL_Window* window{};
    WindowSystemInfo window_info{};
};

} // namespace Frontend
