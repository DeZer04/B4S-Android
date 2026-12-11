// SPDX-License-Identifier: GPL-2.0-or-later
#include "sdl_window.h" // B4S: IsHeadless
#include "bbport_overlay.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>

#include <SDL3/SDL.h>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>
#include <miniz.h>
#include "bbport_settings.h"
#include "video_core/renderdoc.h"
#include "imgui.h"
#include "imgui_internal.h" // RegisterUserTexture: the trophy pictures
#include "imgui_impl_vulkan.h"
#include "../../b4s/b4s_hud.h" // B4S: the performance overlay's numbers (b4s/perf_android.c)
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

// DejaVu Sans (Cyrillic), embedded (third_party/fonts, Bitstream Vera license).
#ifdef _WIN32
asm(".section .rdata,\"dr\"\n"
    ".balign 16\n"
    ".global bb_font_ttf\n"
    "bb_font_ttf:\n"
    ".incbin \"" BB_FONT_PATH "\"\n"
    ".global bb_font_ttf_end\n"
    "bb_font_ttf_end:\n"
    ".text\n");
#else
asm(".section .rodata\n"
    ".balign 16\n"
    ".hidden bb_font_ttf\n"
    ".global bb_font_ttf\n"
    "bb_font_ttf:\n"
    ".incbin \"" BB_FONT_PATH "\"\n"
    ".hidden bb_font_ttf_end\n"
    ".global bb_font_ttf_end\n"
    "bb_font_ttf_end:\n"
    ".previous\n");
#endif
extern "C" const unsigned char bb_font_ttf[];
extern "C" const unsigned char bb_font_ttf_end[];

extern "C" void runtime_restart(void); // bb-probe (probe.c)
// B4S, 2026-12-07 (agent CHEAT, docs/research/cheats.md): the cheat caves' three flag bytes in the guest image
// (b4s/loader.c), NULL without patches-cheats.bin in the patch file in force.
extern "C" __attribute__((weak)) unsigned char* b4s_cheat_flags(void);
// B4S, 2026-12-09: a cheat's mode (0 off, 1 Unlimited, 2 Trigger) and whether the file has the trigger (b4s/loader.c).
extern "C" __attribute__((weak)) int b4s_cheat_set(int which, int mode);
extern "C" __attribute__((weak)) int b4s_cheat_trigger(void);
// B4S, 2026-12-11 (docs/research/cheat-invincible-2026-12-11.md): whether the file has Kebal (flag 3, b4s/loader.c).
extern "C" __attribute__((weak)) int b4s_cheat_invincible(void);

namespace BbOverlay {

namespace {

std::mutex imgui_mutex; // the ImGui context: window thread (input) and present thread
bool initialized = false;
std::atomic<bool> menu_open{false};
std::atomic<bool> pad_rescan_requested{false}; // Engine: the menu's "Rescan controllers"
#ifdef __ANDROID__
// B4S, 2026-12-07: on a phone L3+R3 and Insert ask for GameActivity's own menu (PauseMenu.java), which polls this
// (b4s_overlay_take_menu_request); the ImGui menu below never opens there. The performance bar (Hud) stays.
std::atomic<bool> android_menu_requested{false};
#endif
bool l3_down = false, r3_down = false;
bool dirty = false; // settings changed while open: saved on close
float base_scale = 1.0f;

// The game's text dialog (ImeDialog, the character name), typed on the keyboard: drawn while it
// is open. In fullscreen the window title that showed it is not visible (issues #17, #19).
std::mutex prompt_mutex;
std::atomic<bool> prompt_active{false};
std::string prompt_title, prompt_text;

// v0.4: notices over the game (an unlocked trophy), one at a time, each for a few seconds, in the
// launcher's look: the trophy's picture, its grade, name and what it was for.
struct Notice {
    std::string title, name, detail;
    int kind = 0; // trophy grade: 1 bronze, 2 silver, 3 gold, 4 platinum, 0 unknown
    std::shared_ptr<std::vector<unsigned char>> rgba; // the picture, RGBA, icon_size x icon_size
    ImTextureData* texture = nullptr;                // made from rgba on the present thread
    std::chrono::steady_clock::time_point start{};
};
std::mutex notice_mutex;
std::deque<Notice> notices;
constexpr float kNoticeSeconds = 7.0f;
constexpr int kIconSize = 128;
std::vector<std::unique_ptr<ImTextureData>> notice_textures; // kept: a handful per session

/// An 8-bit, non-interlaced PNG (grey, RGB, grey+alpha, RGBA) to RGBA, scaled to kIconSize.
bool DecodePng(const unsigned char* png, size_t size, std::vector<unsigned char>& out) {
    if (size < 33 || std::memcmp(png, "\x89PNG\r\n\x1a\n", 8) != 0) return false;
    auto be32 = [](const unsigned char* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; };
    uint32_t w = 0, h = 0;
    int channels = 0;
    std::vector<unsigned char> idat;
    for (size_t at = 8; at + 12 <= size;) {
        const uint32_t len = be32(png + at);
        const unsigned char* type = png + at + 4;
        if (at + 12 + len > size) return false;
        const unsigned char* data = png + at + 8;
        if (!std::memcmp(type, "IHDR", 4) && len >= 13) {
            w = be32(data);
            h = be32(data + 4);
            const int depth = data[8], color = data[9], interlace = data[12];
            channels = color == 0 ? 1 : color == 2 ? 3 : color == 4 ? 2 : color == 6 ? 4 : 0;
            if (depth != 8 || interlace || !channels || !w || !h || w > 4096 || h > 4096) return false;
        } else if (!std::memcmp(type, "IDAT", 4)) {
            idat.insert(idat.end(), data, data + len);
        } else if (!std::memcmp(type, "IEND", 4)) {
            break;
        }
        at += 12 + len;
    }
    if (!channels || idat.empty()) return false;
    const size_t stride = size_t(w) * channels;
    std::vector<unsigned char> raw((stride + 1) * h);
    mz_ulong raw_size = mz_ulong(raw.size());
    if (mz_uncompress(raw.data(), &raw_size, idat.data(), mz_ulong(idat.size())) != MZ_OK || raw_size != raw.size()) return false;
    std::vector<unsigned char> pixels(stride * h);
    for (uint32_t y = 0; y < h; ++y) {
        const unsigned char filter = raw[y * (stride + 1)];
        const unsigned char* src = &raw[y * (stride + 1) + 1];
        unsigned char* row = &pixels[y * stride];
        const unsigned char* up = y ? &pixels[(y - 1) * stride] : nullptr;
        for (size_t x = 0; x < stride; ++x) {
            const int a = x >= size_t(channels) ? row[x - channels] : 0, b = up ? up[x] : 0,
                      c = up && x >= size_t(channels) ? up[x - channels] : 0;
            int v = src[x];
            switch (filter) {
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) / 2; break;
            case 4: {
                const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
                v += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                break;
            }
            default: break;
            }
            row[x] = (unsigned char)v;
        }
    }
    // Box filter down to kIconSize (trophy pictures are 240 x 240).
    out.assign(size_t(kIconSize) * kIconSize * 4, 0);
    for (int oy = 0; oy < kIconSize; ++oy) {
        for (int ox = 0; ox < kIconSize; ++ox) {
            const uint32_t x0 = ox * w / kIconSize, x1 = std::max(x0 + 1, (ox + 1) * w / kIconSize);
            const uint32_t y0 = oy * h / kIconSize, y1 = std::max(y0 + 1, (oy + 1) * h / kIconSize);
            uint32_t sum[4]{}, n = 0;
            for (uint32_t y = y0; y < y1; ++y) {
                for (uint32_t x = x0; x < x1; ++x, ++n) {
                    const unsigned char* px = &pixels[y * stride + x * channels];
                    const unsigned char r = px[0], g = channels >= 3 ? px[1] : px[0], bl = channels >= 3 ? px[2] : px[0];
                    const unsigned char al = channels == 4 ? px[3] : channels == 2 ? px[1] : 255;
                    sum[0] += r; sum[1] += g; sum[2] += bl; sum[3] += al;
                }
            }
            for (int k = 0; k < 4; ++k) out[(size_t(oy) * kIconSize + ox) * 4 + k] = (unsigned char)(sum[k] / n);
        }
    }
    return true;
}

/// The notice to draw now (its age in seconds), dropping finished ones. Present thread, with the
/// ImGui context: makes the picture's texture the first time.
Notice* CurrentNotice(float& age) {
    std::scoped_lock lock{notice_mutex};
    const auto now = std::chrono::steady_clock::now();
    while (!notices.empty()) {
        Notice& n = notices.front();
        if (n.start == std::chrono::steady_clock::time_point{}) {
            n.start = now;
        }
        age = std::chrono::duration<float>(now - n.start).count();
        if (age < kNoticeSeconds) {
            if (!n.texture && n.rgba && !n.rgba->empty()) {
                auto texture = std::make_unique<ImTextureData>();
                texture->Create(ImTextureFormat_RGBA32, kIconSize, kIconSize);
                std::memcpy(texture->GetPixels(), n.rgba->data(), n.rgba->size());
                texture->UsedRect = {0, 0, (unsigned short)kIconSize, (unsigned short)kIconSize};
                ImGui::RegisterUserTexture(texture.get());
                n.texture = texture.get();
                notice_textures.push_back(std::move(texture));
            }
            return &n;
        }
        notices.pop_front();
    }
    return nullptr;
}

// The launcher's palette (launcher/windows/launcher.cpp ApplyTheme).
const ImVec4 kMenuAccent{1.0f, 0.54f, 0.12f, 1.0f};
const ImVec4 kMenuGrey{0.58f, 0.61f, 0.70f, 1.0f};
const ImVec4 kMenuYellow{1.0f, 0.78f, 0.30f, 1.0f};
const ImVec4 kMenuText{0.92f, 0.93f, 0.96f, 1.0f};

void ApplyMenuTheme() {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 12.0f;
    st.ChildRounding = 8.0f;
    st.FrameRounding = 6.0f;
    st.PopupRounding = 8.0f;
    st.GrabRounding = 6.0f;
    st.TabRounding = 6.0f;
    st.ScrollbarRounding = 8.0f;
    st.WindowPadding = ImVec2(16.0f, 12.0f);
    st.FramePadding = ImVec2(10.0f, 5.0f);
    st.ItemSpacing = ImVec2(10.0f, 7.0f);
    st.WindowBorderSize = 1.0f;
    st.TabBarOverlineSize = 2.0f;
    st.SeparatorTextBorderSize = 2.0f;
    st.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    ImVec4* c = st.Colors;
    const ImVec4 bg{0.067f, 0.075f, 0.102f, 0.96f}, panel{0.098f, 0.110f, 0.149f, 1.0f}, card{0.118f, 0.133f, 0.188f, 1.0f},
        frame{0.149f, 0.169f, 0.231f, 1.0f}, hover{0.184f, 0.208f, 0.314f, 1.0f}, active{0.220f, 0.251f, 0.388f, 1.0f},
        border{0.173f, 0.192f, 0.259f, 1.0f};
    c[ImGuiCol_Text] = kMenuText;
    c[ImGuiCol_TextDisabled] = ImVec4(0.45f, 0.48f, 0.56f, 1.0f);
    c[ImGuiCol_WindowBg] = bg;
    c[ImGuiCol_PopupBg] = panel;
    c[ImGuiCol_Border] = border;
    c[ImGuiCol_TitleBg] = ImVec4(0.16f, 0.11f, 0.24f, 1.0f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.16f, 0.11f, 0.24f, 1.0f);
    c[ImGuiCol_TitleBgCollapsed] = panel;
    c[ImGuiCol_FrameBg] = frame;
    c[ImGuiCol_FrameBgHovered] = hover;
    c[ImGuiCol_FrameBgActive] = active;
    c[ImGuiCol_Button] = frame;
    c[ImGuiCol_ButtonHovered] = hover;
    c[ImGuiCol_ButtonActive] = active;
    c[ImGuiCol_CheckMark] = kMenuAccent;
    c[ImGuiCol_SliderGrab] = kMenuAccent;
    c[ImGuiCol_SliderGrabActive] = ImVec4(1.0f, 0.63f, 0.26f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(1.0f, 0.54f, 0.12f, 0.20f);
    c[ImGuiCol_HeaderHovered] = ImVec4(1.0f, 0.54f, 0.12f, 0.32f);
    c[ImGuiCol_HeaderActive] = ImVec4(1.0f, 0.54f, 0.12f, 0.45f);
    c[ImGuiCol_Separator] = border;
    c[ImGuiCol_Tab] = panel;
    c[ImGuiCol_TabHovered] = hover;
    c[ImGuiCol_TabSelected] = card;
    c[ImGuiCol_TabSelectedOverline] = kMenuAccent;
    c[ImGuiCol_TabDimmed] = panel;
    c[ImGuiCol_TabDimmedSelected] = card;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = hover;
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_NavCursor] = kMenuAccent;
    c[ImGuiCol_PlotHistogram] = kMenuAccent;
}

/// A section title in the accent colour.
void MenuSection(const char* label) {
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, kMenuAccent);
    ImGui::SeparatorText(label);
    ImGui::PopStyleColor();
}

// Present rate for the FPS counter.
std::chrono::steady_clock::time_point last_present{};
float frame_ms_avg = 0.0f;

float PixelDensity(SDL_WindowID id);

void SetOpen(bool value) {
    if (menu_open.exchange(value) == value) {
        return;
    }
    // The system cursor shows over the menu (window.cpp); ImGui learns where it is now, not at
    // the next motion: mouse motion is not passed on while the menu is closed.
    if (value) {
        if (SDL_Window* window = SDL_GetMouseFocus()) {
            float x = 0.0f, y = 0.0f;
            SDL_GetMouseState(&x, &y);
            const float density = PixelDensity(SDL_GetWindowID(window));
            ImGui::GetIO().AddMousePosEvent(x * density, y * density);
        }
    }
    if (!value && dirty) {
        dirty = false;
        BbSettings::Save();
    }
}

ImGuiKey KeyFromSdl(SDL_Keycode key) {
    switch (key) {
    case SDLK_TAB: return ImGuiKey_Tab;
    case SDLK_LEFT: return ImGuiKey_LeftArrow;
    case SDLK_RIGHT: return ImGuiKey_RightArrow;
    case SDLK_UP: return ImGuiKey_UpArrow;
    case SDLK_DOWN: return ImGuiKey_DownArrow;
    case SDLK_PAGEUP: return ImGuiKey_PageUp;
    case SDLK_PAGEDOWN: return ImGuiKey_PageDown;
    case SDLK_HOME: return ImGuiKey_Home;
    case SDLK_END: return ImGuiKey_End;
    case SDLK_DELETE: return ImGuiKey_Delete;
    case SDLK_BACKSPACE: return ImGuiKey_Backspace;
    case SDLK_SPACE: return ImGuiKey_Space;
    case SDLK_RETURN: return ImGuiKey_Enter;
    case SDLK_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDLK_ESCAPE: return ImGuiKey_Escape;
    case SDLK_LCTRL: return ImGuiKey_LeftCtrl;
    case SDLK_RCTRL: return ImGuiKey_RightCtrl;
    case SDLK_LSHIFT: return ImGuiKey_LeftShift;
    case SDLK_RSHIFT: return ImGuiKey_RightShift;
    case SDLK_LALT: return ImGuiKey_LeftAlt;
    case SDLK_RALT: return ImGuiKey_RightAlt;
    default: return ImGuiKey_None;
    }
}

ImGuiKey KeyFromGamepad(u8 button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return ImGuiKey_GamepadFaceDown;
    case SDL_GAMEPAD_BUTTON_EAST: return ImGuiKey_GamepadFaceRight;
    case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
    case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

float PixelDensity(SDL_WindowID id) {
    SDL_Window* window = SDL_GetWindowFromID(id);
    const float density = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
    return density > 0.0f ? density : 1.0f;
}

// Marks the settings dirty when a widget changed them.
template <typename T>
void Store(std::atomic<T>& target, T value, bool changed) {
    if (changed) {
        target = value;
        dirty = true;
    }
}

// The widget runs before `v` is read: in one call, the order the arguments are evaluated in is
// unspecified (GCC went right to left; clang, the Windows build, left to right stored the old value).
void Checkbox(const char* label, std::atomic<bool>& value) {
    bool v = value;
    const bool changed = ImGui::Checkbox(label, &v);
    Store(value, v, changed);
}

void Slider(const char* label, std::atomic<float>& value, float lo, float hi) {
    float v = value;
    const bool changed = ImGui::SliderFloat(label, &v, lo, hi, "%.2f");
    Store(value, v, changed);
}

void Hint(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

bool HudOn();
extern "C" void b4s_hud_set(int on) __attribute__((weak));

// B4S, 2026-12-07 (agent CHEAT, docs/research/cheats.md): with patches-cheats.bin in force, the three cheats switch at
// once: each code cave reads its flag byte whenever the game runs the hooked code. Not saved: the launcher's choices
// (B4S_CHEATS) set them again at the next start. On Android the launcher lays the file over every preset (the cheats
// start off), so this is the menu's first tab there; without the file (it could not be laid over) the tab says so.
void CheatSection() {
    unsigned char* cheat = b4s_cheat_flags ? b4s_cheat_flags() : nullptr;
    if (!cheat) {
#ifdef __ANDROID__
        ImGui::TextWrapped("%s", BbSettings::MenuText(
                                     "The cheats are not installed in this session. Start the game again from the launcher.",
                                     "Читы не установлены в этом сеансе. Запустите игру заново из лаунчера."));
#endif
        return;
    }
    MenuSection(BbSettings::MenuText("Cheats", "Читы"));
    static const char* const keys[3] = {"onehit", "basara", "drive"};
    const char* const labels[3] = {
        BbSettings::MenuText("1 Hit Kill (enemies die from one hit)", "1 Hit Kill (враги гибнут с одного удара)"),
        BbSettings::MenuText("Basara Unlimited (BASARA gauge always full)", "Basara Unlimited (шкала BASARA всегда полна)"),
        BbSettings::MenuText("Ulti / Sengoku Drive Unlimited (Drive gauge always full)",
                             "Ulti / Sengoku Drive Unlimited (шкала Drive всегда полна)")};
    // B4S, 2026-12-09 (docs/research/cheats.md "Trigger"): with the trigger cave in the file, BASARA and Drive take a
    // mode (off / Unlimited / Trigger: full on a kill, or on a hit given or taken); b4s_cheat_set re-arms the trigger.
    const bool trigger = b4s_cheat_set && b4s_cheat_trigger && b4s_cheat_trigger();
    const char* const gauge_labels[3] = {
        nullptr, BbSettings::MenuText("BASARA gauge", "Шкала BASARA"),
        BbSettings::MenuText("Ulti / Sengoku Drive gauge", "Шкала Ulti / Sengoku Drive")};
    const char* const modes[3] = {BbSettings::MenuText("Off", "Выкл."), "Unlimited", "Trigger"};
    for (int k = 0; k < 3; ++k) {
        const int now = __atomic_load_n(&cheat[k], __ATOMIC_RELAXED);
        if (trigger && k > 0) {
            int pick = now > 2 ? 0 : now;
            if (ImGui::Combo(gauge_labels[k], &pick, modes, 3) && pick != now) {
                pick = b4s_cheat_set(k, pick);
                std::printf("Menu: cheat %s = %d (%s, live)\n", keys[k], pick,
                            pick == 2 ? "trigger" : pick ? "unlimited" : "off");
            }
            continue;
        }
        bool on = now != 0;
        if (ImGui::Checkbox(labels[k], &on)) {
            if (b4s_cheat_set) b4s_cheat_set(k, on ? 1 : 0);
            else __atomic_store_n(&cheat[k], static_cast<unsigned char>(on ? 1 : 0), __ATOMIC_RELAXED);
            std::printf("Menu: cheat %s = %d (live)\n", keys[k], int(on));
        }
    }
    // B4S, 2026-12-11: Kebal (flag 3), only with a file that has it: the players' life does not go down in battle.
    if (b4s_cheat_set && b4s_cheat_invincible && b4s_cheat_invincible()) {
        bool on = __atomic_load_n(&cheat[3], __ATOMIC_RELAXED) != 0;
        if (ImGui::Checkbox(BbSettings::MenuText("Invincible (the players' life does not go down in battle)",
                                                 "Неуязвимость (здоровье игроков в бою не убывает)"),
                            &on)) {
            const int now = b4s_cheat_set(3, on ? 1 : 0);
            std::printf("Menu: cheat invincible = %d (%s, live)\n", now, now ? "on" : "off");
        }
    }
    if (trigger)
        Hint(BbSettings::MenuText("Trigger: the gauge drains as usual and fills again: BASARA when you defeat an enemy, "
                                  "Drive when you hit an enemy or an enemy hits you (not while Drive runs).",
                                  "Trigger: шкала тратится как обычно и снова наполняется: BASARA при победе над врагом, "
                                  "Drive при ударе по врагу или от врага (не во время Drive)."));
    Hint(BbSettings::MenuText(
        "Applies at once. Cheats can break story events and trophies. The launcher's choices apply again at the next start.",
        "Действует сразу. Читы могут сломать сюжетные события и трофеи. При следующем запуске снова действует выбор лаунчера."));
}

void Menu() {
    auto& s = BbSettings::Get();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    // Where it was moved last (basara.ini menu_pos, a fraction of the screen), kept on screen.
    ImVec2 pos(viewport->WorkPos.x + 40.0f * base_scale, viewport->WorkPos.y + 40.0f * base_scale);
    if (s.menu_x >= 0.0f && s.menu_y >= 0.0f) {
        const float margin = 80.0f * base_scale;
        pos.x = viewport->WorkPos.x +
                std::clamp(s.menu_x * viewport->WorkSize.x, 0.0f, std::max(viewport->WorkSize.x - margin, 0.0f));
        pos.y = viewport->WorkPos.y +
                std::clamp(s.menu_y * viewport->WorkSize.y, 0.0f, std::max(viewport->WorkSize.y - margin, 0.0f));
    }
    ImGui::SetNextWindowPos(pos, ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(ImVec2(620.0f * base_scale, 0.0f), ImGuiCond_Appearing);
    bool keep_open = true;
    // Engine: the menu title.
#ifdef __ANDROID__
    // B4S, 2026-12-07: opened with the on-screen MENU button or L3+R3 on a phone.
    static constexpr const char* kTitle = "Sengoku Basara 4 Sumeragi  ·  MENU / L3+R3###bbport_settings";
#else
    static constexpr const char* kTitle = "Sengoku Basara 4 Sumeragi  ·  Insert / L3+R3###bbport_settings";
#endif
    if (!ImGui::Begin(BbSettings::MenuText(kTitle, kTitle), &keep_open, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }
    // Moved: remembered (saved with the settings when the menu closes).
    if (!ImGui::IsWindowAppearing() && viewport->WorkSize.x > 0.0f && viewport->WorkSize.y > 0.0f) {
        const ImVec2 at = ImGui::GetWindowPos();
        const float fx = (at.x - viewport->WorkPos.x) / viewport->WorkSize.x;
        const float fy = (at.y - viewport->WorkPos.y) / viewport->WorkSize.y;
        if (std::abs(at.x - pos.x) >= 1.0f || std::abs(at.y - pos.y) >= 1.0f) {
            s.menu_x = fx;
            s.menu_y = fy;
            dirty = true;
        }
    }
    ImGui::TextColored(kMenuGrey, BbSettings::MenuText("%.0f FPS  (%.1f ms)", "%.0f FPS  (%.1f мс)"),
                       frame_ms_avg > 0.0f ? 1000.0f / frame_ms_avg : 0.0f, frame_ms_avg);

    // engine: the engine's temporal upscalers, reactive mask and output scaling read the scene of
    // the game bbport was built for and stay off here (bbport_settings.cpp); their sections show
    // only with BB_UPSCALER_MENU=1, for experiments.
    static const bool upscaler_menu = std::getenv("BB_UPSCALER_MENU") != nullptr;
    if (upscaler_menu) {
    ImGui::SeparatorText(BbSettings::MenuText("Temporal upscaler", "Временной апскейлер"));
    const char* upscalers[] = {
        BbSettings::MenuText("Off", "Выкл"), "FSR 3.1", "FSR 4 (INT8)", "FSR 4.1.1 (INT8)",
        BbSettings::MenuText("TAA (native anti-aliasing)", "TAA (нативное сглаживание)")};
    static const char* later[] = {"DLSS", "XeSS"};
    int upscaler = s.upscaler;
    if (ImGui::BeginCombo(BbSettings::MenuText("Upscaler", "Апскейлер"), upscalers[upscaler])) {
        for (int i = 0; i < BbSettings::UpscalerCount; ++i) {
            const bool supported = i == BbSettings::UpscalerFsr4     ? s.fsr4_supported.load()
                                   : i == BbSettings::UpscalerFsr411 ? s.fsr411_supported.load()
                                                                     : true;
            ImGui::BeginDisabled(!supported);
            if (ImGui::Selectable(upscalers[i], i == upscaler)) {
                Store(s.upscaler, i, true);
            }
            ImGui::EndDisabled();
            if (!supported) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", BbSettings::MenuText("— not supported by this GPU",
                                                         "— не поддерживается видеокартой"));
            }
        }
        for (const char* name : later) {
            ImGui::BeginDisabled();
            ImGui::Selectable(name, false);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextDisabled("%s", BbSettings::MenuText("— in development", "— в работе"));
        }
        ImGui::EndCombo();
    }
    if (const char* problem = s.fsr4_problem.load()) {
        ImGui::PushTextWrapPos();
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f),
                           BbSettings::MenuText("FSR 4 unavailable: %s", "FSR 4 недоступен: %s"),
                           problem);
        if (!BbSettings::IsFsr4(s.upscaler))
            ImGui::TextUnformatted(BbSettings::MenuText(
                "The mode selected above is active. You can select FSR 4 again.",
                "Активен режим, выбранный выше. FSR 4 можно выбрать снова."));
        ImGui::PopTextWrapPos();
    }
    if (BbSettings::IsFsr4(s.upscaler)) {
        if (s.upscaler == BbSettings::UpscalerFsr411) {
            Hint(BbSettings::MenuText(
                "FSR 4.1.1 in INT8 mode: the model from AMD's 4.1.1 DLL, reproduced in Vulkan "
                "(output matches the DLL). One model for Native through Performance and another "
                "for Ultra Performance. Assets: tools/fsr4cap/build_assets.sh (requires the DLL "
                "and Proton).",
                "FSR 4.1.1 в режиме INT8: модель из DLL AMD 4.1.1, воспроизведённая в Vulkan "
                "(результат совпадает с DLL). Одна модель для Native..Performance и отдельная "
                "для Ultra Performance. Ассеты: tools/fsr4cap/build_assets.sh (нужны DLL и "
                "Proton)."));
        } else {
            Hint(BbSettings::MenuText(
                "FSR 4 in INT8 mode (v07 model from AMD FidelityFX SDK sources). Higher quality "
                "than FSR 3.1, but the pass is more demanding. Changing the preset rebuilds the "
                "model (a brief pause). Assets: tools/fetch_fsr4_assets.sh.",
                "FSR 4 в режиме INT8 (модель v07 из исходников AMD FidelityFX SDK). Качество выше, "
                "чем у FSR 3.1, но проход тяжелее. Смена пресета пересобирает модель (короткая "
                "пауза). Ассеты: tools/fetch_fsr4_assets.sh."));
        }
        Checkbox(BbSettings::MenuText("FSR 4: auto exposure", "FSR 4: авто-экспозиция"),
                 s.fsr4_auto_exposure);
        Checkbox(BbSettings::MenuText("FSR 4: invert jitter sign", "FSR 4: обратный знак jitter"),
                 s.fsr4_invert_jitter);
        Hint(BbSettings::MenuText(
            "For diagnosing ghosting: the FSR 4 network normalizes color by exposure and uses "
            "it to decide when to discard previous frames. Changes apply immediately, without a "
            "restart.",
            "Проверка при гостинге: сеть FSR 4 нормирует цвет по экспозиции и по ней решает, "
            "когда отбросить прошлые кадры. Меняются сразу, без перезапуска."));
    }
    const bool upscaler_on = s.upscaler != BbSettings::UpscalerOff;
    const bool taa = s.upscaler == BbSettings::UpscalerTaa;
    ImGui::BeginDisabled(!upscaler_on);
    ImGui::BeginDisabled(taa);
    int preset = taa ? BbSettings::NativeAA : s.preset.load();
    char preset_label[64];
    std::snprintf(preset_label, sizeof(preset_label), "%s (x%.1f)", BbSettings::PresetName(preset),
                  BbSettings::PresetScale(preset));
    if (ImGui::BeginCombo(BbSettings::MenuText("Preset", "Пресет"), preset_label)) {
        for (int i = 0; i < BbSettings::PresetCount; ++i) {
            char label[64];
            const float scale = BbSettings::PresetScale(i);
            const int output = s.output_res;
            std::snprintf(
                label, sizeof(label),
                BbSettings::MenuText("%s (x%.1f, render %dx%d)", "%s (x%.1f, рендер %dx%d)"),
                BbSettings::PresetName(i), scale,
                int(std::lround(BbSettings::OutputWidths[output] / scale / 2) * 2),
                int(std::lround(BbSettings::OutputHeights[output] / scale / 2) * 2));
            if (ImGui::Selectable(label, i == preset)) {
                Store(s.preset, i, true);
            }
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (taa) {
        ImGui::TextWrapped("%s", BbSettings::MenuText(
            "TAA anti-aliases the scene at output resolution, without an FSR model or upscaling. "
            "Your saved FSR preset is restored when you select FSR.",
            "TAA сглаживает сцену в разрешении вывода, без модели FSR и апскейлинга. "
            "Сохранённый пресет FSR восстановится при выборе FSR."));
    }
    ImGui::Text(
        BbSettings::MenuText("Active scene render: %d x %d", "Активный рендер сцены: %d x %d"),
        s.active_render_width.load(), s.active_render_height.load());
    if (BbSettings::FixedRenderSession()) {
        ImGui::Text(BbSettings::MenuText("Startup preset: %s", "Пресет при запуске: %s"),
                    BbSettings::PresetName(s.startup_preset));
        if (const char* automatic = std::getenv("BB_AUTO_RENDER_RES");
            automatic && automatic[0] == '1') {
            Hint(BbSettings::MenuText(
                "When output is not 1080p, the entire game renders at the preset resolution "
                "(startup patch): "
                "this is fastest on Steam Deck and weaker GPUs. Preset or output resolution "
                "changes "
                "require a restart. Enable Live resolution changes below to change them without "
                "restarting (post-processing then stays at 1080p, which is slower).",
                "При выводе не 1080p вся игра рисуется в разрешении пресета (патч при запуске): "
                "это быстрее всего на Steam Deck и слабых GPU. Смена пресета или разрешения "
                "вывода — после перезапуска. Пункт «Смена разрешения на лету» ниже включает "
                "смену без перезапуска (постобработка тогда остаётся в 1080p, медленнее)."));
        } else {
            Hint(BbSettings::MenuText(
                "BB_RENDER_RES fixes the scene size at startup. Remove this explicit environment "
                "variable to change resolution and presets without restarting the game.",
                "BB_RENDER_RES фиксирует размер сцены при запуске. Уберите эту явную переменную "
                "для смены разрешения и пресетов без перезапуска игры."));
        }
    } else {
        Hint(BbSettings::MenuText(
            "Native AA: FSR acts as anti-aliasing. Other presets reduce the scene render "
            "resolution "
            "relative to the output. The UI renders at output resolution. "
            "The preset applies from the next frame without restarting the game.",
            "Native AA: FSR работает как сглаживание. Остальные пресеты уменьшают разрешение "
            "отрисовки сцены относительно вывода. Интерфейс рисуется в разрешении вывода. "
            "Пресет применяется со следующего кадра без перезапуска игры."));
    }
    Checkbox(BbSettings::MenuText("Sharpening (RCAS)", "Резкость (RCAS)"), s.sharpen);
    ImGui::BeginDisabled(!s.sharpen);
    Slider(BbSettings::MenuText("Sharpness", "Сила резкости"), s.sharpness, 0.0f, 2.0f);
    Hint(BbSettings::MenuText(
        "Up to 1: the upscaler's own sharpening (RCAS). Above 1 adds another RCAS pass. "
        "Ctrl+click the slider to enter an exact value.",
        "До 1 — резкость самого апскейлера (RCAS). Выше 1 добавляется ещё один проход RCAS. "
        "Ctrl+клик по ползунку — ввести точное значение."));
    ImGui::EndDisabled();

    const char* aniso_labels[] = {"Off", "2x", "4x", "8x", "16x"};
    const int aniso_values[] = {0, 2, 4, 8, 16};
    int current_aniso = s.anisotropy.load();
    int aniso_idx = 4;
    for (int i = 0; i < 5; ++i) {
        if (aniso_values[i] == current_aniso) aniso_idx = i;
    }
    if (ImGui::BeginCombo(BbSettings::MenuText("Anisotropic filtering", "Анизотропная фильтрация"), aniso_labels[aniso_idx])) {
        for (int i = 0; i < 5; ++i) {
            bool selected = (i == aniso_idx);
            if (ImGui::Selectable(aniso_labels[i], selected)) {
                s.anisotropy.store(aniso_values[i]);
                BbSettings::Save();
            }
        }
        ImGui::EndCombo();
    }
    Hint(BbSettings::MenuText(
        "Forces anisotropic filtering on all game textures (up to 16x). Improves oblique angle clarity.",
        "Принудительная анизотропная фильтрация для всех текстур (до 16x)."));

    Checkbox(BbSettings::MenuText("Subpixel jitter", "Субпиксельный сдвиг (jitter)"), s.jitter);
    Hint(BbSettings::MenuText(
        "Each frame shifts the scene by a fraction of a pixel, letting the upscaler reconstruct "
        "more detail from multiple frames. Without it, only history-based anti-aliasing remains.",
        "Каждый кадр сцена сдвигается на долю пикселя, и апскейлер собирает из нескольких "
        "кадров больше деталей. Без него получается только сглаживание по истории."));

    ImGui::SeparatorText(BbSettings::MenuText("Reactive mask", "Маска реактивности"));
    ImGui::BeginDisabled(taa);
    Checkbox(BbSettings::MenuText("Enable mask", "Включить маску"), s.reactive);
    Hint(BbSettings::IsFsr4(s.upscaler)
             ? BbSettings::MenuText(
                   "Marks transparent effects (haze, light, water, particles). FSR 4 takes no "
                   "mask itself: its output is blended with the current frame there, so the "
                   "effects do not drag previous frames along.",
                   "Помечает прозрачные эффекты (дымку, свет, воду, частицы). FSR 4 сам маску не "
                   "принимает: там его результат смешивается с текущим кадром, и эффекты не "
                   "тянут за собой прошлые кадры.")
             : BbSettings::MenuText(
                   "Marks transparent effects (particles, haze) so the upscaler relies less on "
                   "previous frames. Reduces trails behind effects, but shimmering returns "
                   "underneath them.",
                   "Помечает прозрачные эффекты (частицы, дымку), чтобы апскейлер меньше "
                   "опирался на прошлые кадры. Меньше шлейфов за эффектами, но под ними "
                   "возвращается дрожание."));
    ImGui::BeginDisabled(!s.reactive);
    Slider(BbSettings::MenuText("Scale", "Масштаб"), s.reactive_scale, 0.0f, 4.0f);
    Slider(BbSettings::MenuText("Threshold", "Порог"), s.reactive_threshold, 0.0f, 1.0f);
    Slider(BbSettings::MenuText("Maximum", "Максимум"), s.reactive_max, 0.0f, 1.0f);
    bool show_mask = s.debug_view == BbSettings::DebugReactive;
    if (ImGui::Checkbox(BbSettings::MenuText("Show mask (debug)", "Показать маску (отладка)"),
                        &show_mask)) {
        s.debug_view = show_mask ? BbSettings::DebugReactive : BbSettings::DebugNone;
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    Checkbox(BbSettings::MenuText("Character motion vectors", "Векторы движения персонажей"),
             s.object_motion);
    Hint(BbSettings::MenuText(
        "Accurate vectors for animated objects: clothing and weapons break up less "
        "during movement. The static scene does not get an additional pass. "
        "Changes apply after restarting the game.",
        "Точные векторы для анимированных объектов: одежда и оружие меньше рассыпаются "
        "при движении. Статичная сцена не получает дополнительный проход. "
        "Изменение применяется после перезапуска игры."));
    bool show_motion = s.debug_view == BbSettings::DebugMotion;
    if (ImGui::Checkbox(BbSettings::MenuText("Show motion vectors (debug)",
                                             "Показать векторы движения (отладка)"),
                        &show_motion)) {
        s.debug_view = show_motion ? BbSettings::DebugMotion : BbSettings::DebugNone;
    }
    Hint(BbSettings::MenuText(
        "Red/green: horizontal/vertical motion (8 pixels = full brightness). "
        "Blue: the pixel received an accurate object vector, not just camera motion. "
        "The upscaler treats a moving object with no blue or red/green as "
        "stationary, causing trails.",
        "Красный/зелёный: движение по горизонтали/вертикали (8 пикселей = полная яркость). "
        "Синий: пиксель получил точный вектор объекта, а не только движение камеры. "
        "Движущийся предмет без синего и без красного/зелёного апскейлер считает "
        "неподвижным, отсюда шлейф."));
    ImGui::EndDisabled(); // upscaler off

    ImGui::SeparatorText(BbSettings::MenuText("Output resolution", "Разрешение вывода"));
    // v0.3 native ultrawide (by tcosi): one selector sets the aspect and the output
    // together, so they can never mismatch; run.py prepares the matching assets.
    {
        static const char* entries[] = {"16:9 — 1280 x 720", "16:9 — 1920 x 1080", "16:9 — 2560 x 1440", "16:9 — 3840 x 2160",
                                        "21:9 UltraWide — 2560 x 1080", "21:9 UltraWide — 3440 x 1440", "32:9 Super UltraWide — 5120 x 1440"};
        static const int aspects[] = {0, 0, 0, 0, 1, 1, 2};
        static_assert(sizeof(entries) / sizeof(entries[0]) == BbSettings::OutputCount, "outputs match settings");
        int current = std::clamp(s.output_res.load(), 0, BbSettings::OutputCount - 1);
        if (ImGui::BeginCombo(BbSettings::MenuText("Aspect / output (restart required)",
                                                   "Aspecto / salida (tras reiniciar)"),
                              entries[current])) {
            for (int i = 0; i < BbSettings::OutputCount; ++i) {
                if (ImGui::Selectable(entries[i], i == current)) {
                    Store(s.output_res, i, i != current);
                    Store(s.aspect_ratio, aspects[i], aspects[i] != s.aspect_ratio);
                }
            }
            ImGui::EndCombo();
        }
        Hint(BbSettings::MenuText(
            "One choice: the aspect and the output size together. 21:9 centres the HUD at "
            "2560x1080 or 3440x1440; 32:9 at 5120x1440. Upscaling is off while ultrawide is on "
            "and internal resolution is capped at 1440p. The first ultrawide launch prepares "
            "about 9 GB of patched archives; original files are kept. Applies after restarting.",
            "Una sola opción: aspecto y salida juntos. 21:9 centra el HUD a 2560x1080 o 3440x1440; "
            "32:9 a 5120x1440. Sin escalado con ultra-panorámico; interna hasta 1440p. El primer "
            "arranque prepara unos 9 ГБ архивов; originales intactos. Tras reiniciar."));
    }
    const char* live_modes[] = {BbSettings::MenuText("Auto (based on GPU)", "Авто (по видеокарте)"),
                                BbSettings::MenuText("Off (faster)", "Выключена (быстрее)"),
                                BbSettings::MenuText("On", "Включена")};
    int live = s.live_resolution + 1;
    if (ImGui::BeginCombo(
            BbSettings::MenuText("Live resolution changes", "Смена разрешения на лету"),
            live_modes[live])) {
        for (int i = 0; i < 3; ++i) {
            if (ImGui::Selectable(live_modes[i], i == live)) {
                Store(s.live_resolution, i - 1, true);
            }
        }
        ImGui::EndCombo();
    }
    Hint(BbSettings::MenuText(
        "On: output resolution and preset change without restarting, but game post-processing "
        "stays at 1080p, which is noticeably slower on Steam Deck and older GPUs. "
        "Off: everything renders at the preset resolution, and changes require a restart. Auto "
        "enables this on powerful discrete GPUs. Applies after restarting the game.",
        "Включена: разрешение вывода и пресет меняются без перезапуска, но постобработка игры "
        "остаётся в 1080p — на Steam Deck и старых видеокартах это заметно медленнее. "
        "Выключена: всё рисуется в разрешении пресета, смена — через перезапуск. Авто включает "
        "её на мощных дискретных видеокартах. Применяется после перезапуска игры."));
    }
    // Game patches (patches/the game.xml): the engine's own game-effect patches went with its
    // the engine profile (removed 2026-10-09).
    // v0.4: the menu in tabs, in the launcher's look (ApplyMenuTheme).
    if (!ImGui::BeginTabBar("menu_tabs")) {
        ImGui::End();
        return;
    }
#ifdef __ANDROID__
    // B4S, 2026-12-07: on a phone the menu keeps what applies there. The launcher sets the resolution, the preset, the
    // FPS limit and the image sharpener; the PC's upscalers (FSR, DLSS), output sizes, fullscreen and basara.ini game
    // patches do nothing on Android, so the Picture and Game tabs, the FPS limit list and the Display section are PC only.
    if (ImGui::BeginTabItem(BbSettings::MenuText("Cheats", "Читы"))) {
        CheatSection();
        ImGui::EndTabItem();
    }
#else
    const bool picture_tab = ImGui::BeginTabItem(BbSettings::MenuText("Picture", "Изображение"));
    if (picture_tab) {
    MenuSection(BbSettings::MenuText("Resolution and upscaling", "Разрешение и апскейл"));
    // Engine: the scene resolution (render_res) replaces the 1080p Pro patch's checkbox; a
    // DLSS quality mode sets it instead (scripts/patches.py render_plan).
    const bool dlss_sized = s.temporal == BbSettings::TemporalDlss && s.dlss_quality > 0;
    {
        static const char* labels[] = {"854 x 480", "1280 x 720", "1920 x 1080",
                                       "2560 x 1440 (PS4 Pro)", "2880 x 1620", "3840 x 2160 (4K)"};
        const int current = s.render_res;
        const char* preview =
            dlss_sized    ? BbSettings::MenuText("(DLSS quality decides)", "(решает качество DLSS)")
            : current >= 0 ? labels[current]
                           : BbSettings::MenuText("(game patches decide)", "(решают патчи)");
        ImGui::BeginDisabled(dlss_sized);
        if (ImGui::BeginCombo(BbSettings::MenuText("Internal resolution", "Внутреннее разрешение"),
                              preview)) {
            for (int r = 0; r < BbSettings::RenderResCount; ++r) {
                if (ImGui::Selectable(labels[r], r == current)) {
                    Store(s.render_res, r, r != current);
                    std::printf("Menu: render_res = %d (applies after the restart)\n",
                                BbSettings::RenderResHeights[r]);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        Hint(BbSettings::MenuText(
            "The size the game draws its 3D scene at. Above 1080p it uses the game's PS4 Pro path "
            "and the picture is output at 4K; on a 1080p screen that smooths jagged edges. 4K needs "
            "a strong GPU.",
            "Размер, в котором игра рисует 3D-сцену. Выше 1080p используется режим PS4 Pro, кадр "
            "выводится в 4K; на экране 1080p это сглаживает края. Для 4K нужна мощная видеокарта."));
    }
    // Engine: one upscaler at a time (basara.ini temporal): FSR 1 (spatial) or the temporal
    // ones, FSR 3, DLSS and FSR 4 (vk_ctr_fsr3). Live; DLSS's quality mode and output need a restart.
    {
        // Labels by setting value (BbSettings::Temporal); the list shows them in `order`.
        static constexpr const char* labels[BbSettings::TemporalCount] = {
            "Off", "AMD FSR 1", "AMD FSR 3", "NVIDIA DLSS", "AMD FSR 4 (experimental)"};
        static constexpr int order[BbSettings::TemporalCount] = {
            BbSettings::TemporalOff, BbSettings::TemporalFsr1, BbSettings::TemporalFsr3,
            BbSettings::TemporalFsr4, BbSettings::TemporalDlss};
        const int current = std::clamp(s.temporal.load(), 0, BbSettings::TemporalCount - 1);
        if (ImGui::BeginCombo(BbSettings::MenuText("Upscaling", "Апскейл"), BbSettings::Label(labels[current]))) {
            for (const int t : order) {
                if (ImGui::Selectable(BbSettings::Label(labels[t]), t == current)) {
                    Store(s.temporal, t, t != current);
                }
            }
            ImGui::EndCombo();
        }
        Hint(BbSettings::MenuText(
            "FSR 1 enlarges a smaller scene with sharper edges than the game's plain stretch. "
            "FSR 3, FSR 4 and DLSS rebuild detail over several frames from the game's depth and motion, "
            "and smooth edges even at the same resolution. DLSS needs an NVIDIA RTX card (FSR 3 "
            "runs otherwise); FSR 4 needs INT8 dot-product support and its model files. Applies at once.",
            "FSR 1 увеличивает сцену чётче простого растяжения. FSR 3, FSR 4 и DLSS восстанавливают "
            "детали за несколько кадров. DLSS нужна видеокарта RTX. Применяется сразу."));
    }
    // Engine: frame generation (basara.ini framegen=off|fsr3): one interpolated frame
    // between each pair of game frames, shown halfway between them. Live.
    {
        static constexpr const char* fg_modes[BbSettings::FrameGenCount] = {
            "Off", "AMD FSR 3 (experimental)"};
        const int fg = std::clamp(s.framegen.load(), 0, BbSettings::FrameGenCount - 1);
        if (ImGui::BeginCombo(BbSettings::MenuText("Frame generation", "Генерация кадров"),
                              BbSettings::Label(fg_modes[fg]))) {
            for (int i = 0; i < BbSettings::FrameGenCount; ++i) {
                if (ImGui::Selectable(BbSettings::Label(fg_modes[i]), i == fg)) {
                    Store(s.framegen, i, i != fg);
                }
            }
            ImGui::EndCombo();
        }
        Hint(BbSettings::MenuText(
            "Shows an interpolated frame between each pair of game frames: about twice the "
            "frames on screen (the game itself, its FPS limit and its timing do not change). "
            "Best on 120 Hz+ screens with the game at about half the refresh rate. Works with any "
            "upscaler; FSR 3/4 and DLSS also give it the game's motion. Fast HUD elements may "
            "shimmer. Applies at once.",
            "Показывает промежуточный кадр между каждой парой кадров игры: примерно вдвое больше "
            "кадров на экране (сама игра, её лимит FPS и тайминг не меняются). Лучше всего на "
            "экранах 120 Гц+. Работает с любым апскейлом. Применяется сразу."));
        if (fg != BbSettings::FrameGenOff) {
            static constexpr const char* motions[] = {"Optical flow (recommended)",
                                                      "Game motion + optical flow"};
            const int m = std::clamp(s.framegen_motion.load(), 0, 1);
            if (ImGui::BeginCombo(BbSettings::MenuText("Frame generation motion", "Движение"),
                                  BbSettings::Label(motions[m]))) {
                for (int i = 0; i < 2; ++i) {
                    if (ImGui::Selectable(BbSettings::Label(motions[i]), i == m)) {
                        Store(s.framegen_motion, i, i != m);
                    }
                }
                ImGui::EndCombo();
            }
            Hint(BbSettings::MenuText(
                "Optical flow follows what moves on screen, karts included. The game's motion "
                "needs FSR 3/4 or DLSS and moves karts with the camera, which can smear them.",
                "Оптический поток следует за тем, что движется на экране."));
        }
    }
    if (s.temporal == BbSettings::TemporalDlss) {
        static constexpr const char* qualities[BbSettings::DlssQualityCount] = {
            "Auto (internal resolution)", "DLAA (native)", "Quality", "Balanced", "Performance",
            "Ultra Performance"};
        const int quality = std::clamp(s.dlss_quality.load(), 0, BbSettings::DlssQualityCount - 1);
        if (ImGui::BeginCombo(BbSettings::MenuText("DLSS quality", "Качество DLSS"), BbSettings::Label(qualities[quality]))) {
            for (int q = 0; q < BbSettings::DlssQualityCount; ++q) {
                if (ImGui::Selectable(BbSettings::Label(qualities[q]), q == quality)) {
                    Store(s.dlss_quality, q, q != quality);
                }
            }
            ImGui::EndCombo();
        }
        Hint(BbSettings::MenuText(
            "Auto keeps the internal resolution above. The others render at NVIDIA's share of the "
            "DLSS output: Quality 67%, Balanced 58%, Performance 50%, Ultra Performance 33%, DLAA "
            "100%. Applies after the restart.",
            "Авто: внутреннее разрешение выше. Остальные: доля от вывода DLSS. После перезапуска."));
        if (quality > 0) {
            static constexpr const char* outputs[] = {"1920 x 1080", "3840 x 2160 (4K)"};
            const int output = s.dlss_output ? 1 : 0;
            if (ImGui::BeginCombo(BbSettings::MenuText("DLSS output", "Вывод DLSS"), outputs[output])) {
                for (int o = 0; o < 2; ++o) {
                    if (ImGui::Selectable(outputs[o], o == output)) {
                        Store(s.dlss_output, o, o != output);
                    }
                }
                ImGui::EndCombo();
            }
        }
        static constexpr const char* models[] = {"Transformer (recommended)", "CNN"};
        const int model = s.dlss_model ? 1 : 0;
        if (ImGui::BeginCombo(BbSettings::MenuText("DLSS model", "Модель DLSS"), BbSettings::Label(models[model]))) {
            for (int m = 0; m < 2; ++m) {
                if (ImGui::Selectable(BbSettings::Label(models[m]), m == model)) {
                    Store(s.dlss_model, m, m != model);
                }
            }
            ImGui::EndCombo();
        }
        Hint(BbSettings::MenuText(
            "Transformer: NVIDIA's current model (DLSS 4), sharper and steadier, a little heavier. "
            "CNN: the older model (preset E), lighter; NVIDIA marks it deprecated. Applies at once.",
            "Transformer: текущая модель NVIDIA. CNN: старая, легче. Применяется сразу."));
    }
    if (s.temporal == BbSettings::TemporalFsr3 || s.temporal == BbSettings::TemporalFsr4) {
        Slider(BbSettings::MenuText("FSR 3 sharpness", "Резкость FSR 3"), s.fsr3_sharpness, 0.0f, 1.0f);
    }

    ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(BbSettings::MenuText("Game", "Игра"))) {
    MenuSection(BbSettings::MenuText("Game patches (restart required)", "Патчи игры (после перезапуска)"));
    for (int g = 0; g < BbSettings::GamePatchCount; ++g) {
        const auto& patch = BbSettings::GamePatches[g];
        if (std::strcmp(patch.key, "patch_pro_1080p") == 0) continue; // see Internal resolution
        const bool before = s.game_patches[g];
        Checkbox(BbSettings::MenuText(patch.label, patch.label_ru), s.game_patches[g]);
        if (before != s.game_patches[g]) {
            std::printf("Menu: %s = %d (applies after the restart)\n", patch.key, int(s.game_patches[g]));
        }
    }
    Hint(BbSettings::MenuText("Game patches applied to the executable at start.",
                              "Патчи игры применяются к исполняемому файлу при запуске."));

    CheatSection();

    ImGui::EndTabItem();
    }
#endif
    // Engine: controller ports for split screen. Each port takes one connected gamepad; the
    // runtime logs the matching user in and reads that pad for it. Port 1 is the player.
    if (ImGui::BeginTabItem(BbSettings::MenuText("Controllers", "Контроллеры"))) {
    MenuSection(BbSettings::MenuText("Controllers (split screen)", "Контроллеры (разделённый экран)"));
    {
        int count = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&count);
        std::vector<std::pair<std::string, std::string>> pads; // guid, label
        for (int i = 0; ids && i < count; ++i) {
            char guid[33];
            SDL_GUIDToString(SDL_GetGamepadGUIDForID(ids[i]), guid, sizeof guid);
            const char* name = SDL_GetGamepadNameForID(ids[i]);
            pads.emplace_back(guid, std::string(name ? name : "gamepad") + "  [" + std::string(guid).substr(0, 8) + "]");
        }
        SDL_free(ids);
        bool changed = false;
        for (int p = 0; p < BbSettings::ControllerPorts; ++p) {
            std::string current;
            {
                std::lock_guard lk{BbSettings::PortsMutex()};
                current = s.ports[size_t(p)].data();
            }
            std::string label = current.empty() ? (p == 0 ? BbSettings::MenuText("(first / last used)", "(первый / последний использованный)") : BbSettings::MenuText("(none)", "(нет)")) : current;
            for (const auto& [guid, text] : pads) {
                if (guid == current) label = text;
            }
            char title[32];
            std::snprintf(title, sizeof title, "%s %d", BbSettings::MenuText("Port", "Порт"), p + 1);
            if (ImGui::BeginCombo(title, label.c_str())) {
                if (ImGui::Selectable(p == 0 ? BbSettings::MenuText("(first / last used)", "(первый / последний использованный)") : BbSettings::MenuText("(none)", "(нет)"), current.empty())) {
                    std::lock_guard lk{BbSettings::PortsMutex()};
                    s.ports[size_t(p)][0] = 0;
                    changed = true;
                }
                for (const auto& [guid, text] : pads) {
                    if (ImGui::Selectable(text.c_str(), guid == current)) {
                        std::lock_guard lk{BbSettings::PortsMutex()};
                        std::snprintf(s.ports[size_t(p)].data(), s.ports[size_t(p)].size(), "%s", guid.c_str());
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
        }
        if (changed) {
            BbSettings::Save();
        }
        ImGui::TextDisabled("%s", BbSettings::MenuText("Ports 2-4 log in as Player 2-4 while their gamepad is connected",
                                                 "Порты 2-4 входят как Player 2-4, пока подключён их геймпад"));
    }

    // Engine: the Steam Deck sometimes shows a controller connected after launch only to a
    // fresh enumeration; the runtime restarts SDL's gamepad subsystem on the next input sample.
    if (ImGui::Button(BbSettings::MenuText("Rescan controllers", "Переопознать контроллеры"))) {
        pad_rescan_requested.store(true, std::memory_order_relaxed);
    }
    Hint(BbSettings::MenuText("For a controller connected after the game started and not seen by it.",
                              "Для контроллера, подключённого после запуска игры и не замеченного ею."));
    ImGui::EndTabItem();
    }

    // Engine: performance (both apply at once).
    if (ImGui::BeginTabItem(BbSettings::MenuText("Performance", "Производительность"))) {
    MenuSection(BbSettings::MenuText("Performance", "Производительность"));
#ifdef __ANDROID__
    if (b4s_hud_set) {
        bool hud = HudOn();
        if (ImGui::Checkbox(BbSettings::MenuText("Performance overlay (FPS, CPU, GPU, RAM)",
                                                 "Оверлей производительности (FPS, CPU, GPU, RAM)"),
                            &hud)) {
            b4s_hud_set(hud ? 1 : 0);
            std::printf("Menu: performance overlay = %d (live)\n", int(hud));
        }
        Hint(BbSettings::MenuText(
            "The bar at the top of the screen. Applies at once; the launcher's \"Overlay performa\" decides again at the next start.",
            "Полоса вверху экрана. Действует сразу; при следующем запуске снова решает лаунчер."));
    }
#else
    {
        static constexpr int limits[] = {0, 30, 60, 72, 90, 120, 144, 240};
        const char* names[] = {BbSettings::MenuText("No limit", "Без ограничения"), "30", "60",
                               BbSettings::MenuText("72 (half of 144 Hz)", "72 (половина 144 Гц)"),
                               "90", "120", "144", "240"};
        const int current = s.fps_limit;
        int index = -1;
        for (int i = 0; i < int(std::size(limits)); ++i) {
            if (limits[i] == current) {
                index = i;
            }
        }
        char other[32];
        std::snprintf(other, sizeof(other), "%d", current);
        if (ImGui::BeginCombo(BbSettings::MenuText("FPS limit", "Ограничение FPS"),
                              index >= 0 ? names[index] : other)) {
            for (int i = 0; i < int(std::size(limits)); ++i) {
                if (ImGui::Selectable(names[i], i == index)) {
                    Store(s.fps_limit, limits[i], true);
                }
            }
            ImGui::EndCombo();
        }
        Hint(BbSettings::MenuText(
            "With the 60 FPS patch the game runs as fast as your PC allows. 60 is the pace it was "
            "made for; on a 144 Hz screen without G-Sync/FreeSync, 72 divides the refresh evenly "
            "(240 does the same on a 240 Hz screen). Applies at once.",
            "С патчем 60 FPS игра идёт так быстро, как позволяет ПК. 60 — темп, для которого она "
            "сделана; на экране 144 Гц без G-Sync/FreeSync 72 делит частоту ровно (240 — то же "
            "на экране 240 Гц). Сразу."));
        Checkbox(BbSettings::MenuText("Compile shaders in the background (experimental)",
                                      "Компилировать шейдеры в фоне (экспериментально)"),
                 s.async_pipelines);
        Hint(BbSettings::MenuText(
            "A shader seen for the first time no longer pauses the game: an effect may appear a "
            "frame or two late instead. Shaders seen before load at start either way. Experimental.",
            "Новый шейдер больше не останавливает игру: эффект может появиться на кадр-два позже. "
            "Уже виденные шейдеры загружаются при запуске в любом случае. Экспериментально."));
    }
#endif

    ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem(BbSettings::MenuText("General", "Общие"))) {
#ifndef __ANDROID__
    MenuSection(BbSettings::MenuText("Display", "Экран"));
    {
        Checkbox(BbSettings::MenuText("Fullscreen", "Полный экран"), s.fullscreen);
        Hint(BbSettings::MenuText("Fullscreen on the game's display (BB_DISPLAY). "
                                  "Applies at once; BB_FULLSCREEN=1 at start.",
                                  "Полный экран на дисплее игры (BB_DISPLAY). "
                                  "Сразу; BB_FULLSCREEN=1 при запуске."));
    }

    MenuSection(BbSettings::MenuText("Other", "Прочее"));
    Checkbox(BbSettings::MenuText("FPS counter in corner", "Счётчик FPS в углу"), s.show_fps);
#else
    MenuSection(BbSettings::MenuText("Other", "Прочее"));
#endif
    {
        // Always readable, whatever the menu's language.
        static constexpr BbSettings::MenuLanguage lang_values[] = {
            BbSettings::MenuLanguage::English,
            BbSettings::MenuLanguage::Indonesian,
            BbSettings::MenuLanguage::Japanese,
            BbSettings::MenuLanguage::Chinese,
            BbSettings::MenuLanguage::Spanish,
            BbSettings::MenuLanguage::Portuguese,
            BbSettings::MenuLanguage::Russian,
        };
        static const char* languages[] = {
            "English",
            "Bahasa Indonesia",
            "日本語",
            "简体中文",
            "Español",
            "Português",
            "Русский",
        };
        int language = 0;
        const auto cur_lang = s.menu_language.load();
        for (int i = 0; i < int(std::size(lang_values)); ++i) {
            if (lang_values[i] == cur_lang) {
                language = i;
                break;
            }
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
        if (ImGui::Combo(BbSettings::MenuText("Language", "Язык"), &language, languages, int(std::size(languages)))) {
            s.menu_language = lang_values[std::clamp(language, 0, int(std::size(lang_values)) - 1)];
            BbSettings::Save();
        }
    }
    ImGui::EndTabItem();
    }
    ImGui::EndTabBar();

    bool restart =
        s.object_motion != s.startup_object_motion || s.model_lod != s.startup_model_lod ||
        s.live_resolution != s.startup_live_resolution || BbSettings::ResolutionNeedsRestart();
    for (int e = 0; e < BbSettings::EffectCount; ++e) {
        restart |= s.effects[e] != s.startup_effects[e];
    }
    for (int g = 0; g < BbSettings::GamePatchCount; ++g) {
        restart |= s.game_patches[g] != s.startup_game_patches[g];
    }
    restart |= BbSettings::RenderSizeNeedsRestart();
    if (restart) {
        ImGui::TextColored(kMenuYellow, "%s",
                           BbSettings::MenuText("Changes apply after restarting the game",
                                                "Изменения применятся после перезапуска игры"));
        if (ImGui::Button(
                BbSettings::MenuText("Apply and restart game", "Применить и перезапустить игру"))) {
            BbSettings::Save();
            runtime_restart();
        }
    }


    ImGui::Separator();
    ImGui::Spacing();
    if (ImGui::Button(BbSettings::MenuText("Close", "Закрыть"))) {
        keep_open = false;
    }
    // engine 0.51 (issues 74, 116): leaving the game from the pad (this menu opens with L3+R3). A
    // second press confirms; the window thread then closes like the window's own close button.
    static bool quit_armed;
    ImGui::SameLine();
    if (ImGui::Button(quit_armed ? BbSettings::MenuText("Press again to quit", "Нажмите ещё раз для выхода")
                                 : BbSettings::MenuText("Quit game", "Выйти из игры"))) {
        if (quit_armed) {
            SDL_Event quit{};
            quit.type = SDL_EVENT_QUIT;
            SDL_PushEvent(&quit);
        }
        quit_armed = !quit_armed;
    }
    if (quit_armed && !ImGui::IsItemFocused() && !ImGui::IsItemHovered()) {
        quit_armed = false;
    }
#ifndef __ANDROID__
    ImGui::SameLine();
    ImGui::TextDisabled("%s", BbSettings::MenuText("Settings are saved to basara.ini",
                                             "Настройки сохраняются в basara.ini"));
#endif
    ImGui::End();
    if (!keep_open) {
        SetOpen(false);
    }
}

// B4S, 2026-12-07: the performance overlay (B4S_HUD=1, launcher "Overlay performa"), one bar centred at the top as
// in the Utage port: FPS, the worst frame of the last second, the game's speed when it falls behind, CPU, GPU where
// the kernel lets the app read it, RAM, the battery's temperature, then a strip of the last frames' times. The
// numbers come from b4s/perf_android.c once a second; the strip from each present (Render).
extern "C" unsigned b4s_hud_values(B4sHud* out) __attribute__((weak));
extern "C" int b4s_hud_enabled(void) __attribute__((weak));

constexpr int kHudFrames = 120;
float hud_frame_ms[kHudFrames] = {};
int hud_frame_next = 0;

bool HudOn() {
    return b4s_hud_enabled && b4s_hud_enabled(); // B4S, 2026-12-07: the menu switches it (b4s_hud_set)
}

void HudNoteFrame(float ms) {
    hud_frame_ms[hud_frame_next] = ms;
    hud_frame_next = (hud_frame_next + 1) % kHudFrames;
}

// The frame rate the game is held to (the launcher's B4S_FRAME_CAP; 30 without one). B4S, 2026-12-09 (custom FPS
// lock): the cap in force now where the renderer has one (the in-game menu and the thermal governor change it).
extern "C" unsigned bbgpu_frame_cap(void) __attribute__((weak)); // gpu/.../videoout/driver.cpp (Android)
float HudTargetFps() {
    if (bbgpu_frame_cap) {
        const unsigned now = bbgpu_frame_cap();
        if (now >= 10 && now <= 240) {
            return float(now);
        }
    }
    static const float target = [] {
        const char* env = std::getenv("B4S_FRAME_CAP");
        const int cap = env ? std::atoi(env) : 0;
        return cap >= 10 && cap <= 240 ? float(cap) : 30.0f;
    }();
    return target;
}

const ImVec4 kHudGood(0.45f, 1.0f, 0.45f, 1.0f), kHudWarn(1.0f, 0.85f, 0.3f, 1.0f), kHudBad(1.0f, 0.4f, 0.4f, 1.0f);
const ImVec4 kHudValue(0.95f, 0.96f, 0.98f, 1.0f), kHudSoft(0.72f, 0.77f, 0.84f, 1.0f);

// One item of the bar: a dim divider before all but the first, the label in its colour, the value drawn twice a
// pixel apart (a heavier stroke that reads at a glance).
void HudItem(bool& first, const char* label, const ImVec4& label_color, const ImVec4& value_color, const char* value) {
    const float gap = ImGui::GetFontSize() * 0.35f;
    if (!first) {
        ImGui::SameLine(0.0f, gap);
        ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 0.22f), "|");
        ImGui::SameLine(0.0f, gap);
    }
    first = false;
    if (label) {
        ImGui::TextColored(label_color, "%s", label);
        ImGui::SameLine(0.0f, gap * 0.6f);
    }
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float stroke = std::max(1.0f, ImGui::GetFontSize() / 30.0f);
    ImGui::GetWindowDrawList()->AddText(ImVec2(pos.x + stroke, pos.y), ImGui::GetColorU32(value_color), value);
    ImGui::TextColored(value_color, "%s", value);
}

// The last frames' times as bars one line tall: green near the target, yellow up to 1.6x, red above.
void HudFrameStrip(float target_ms) {
    float peak = 0.0f;
    for (const float t : hud_frame_ms) {
        peak = std::max(peak, t);
    }
    const float line = ImGui::GetTextLineHeight();
    const ImVec2 size(kHudFrames * line * 0.04f, line * 0.8f);
    ImGui::SameLine(0.0f, ImGui::GetFontSize() * 0.4f);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    ImDrawList* list = ImGui::GetWindowDrawList();
    const float top = std::max(target_ms * 1.6f, peak * 1.1f);
    const auto y_of = [&](float ms) { return origin.y + size.y - std::min(ms / top, 1.0f) * size.y; };
    list->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32(0, 0, 0, 70), 3.0f);
    list->AddLine(ImVec2(origin.x, y_of(target_ms)), ImVec2(origin.x + size.x, y_of(target_ms)),
                  IM_COL32(255, 255, 255, 50));
    const float w = size.x / kHudFrames;
    for (int i = 0; i < kHudFrames; ++i) {
        const float t = hud_frame_ms[(hud_frame_next + i) % kHudFrames];
        if (t <= 0.0f) {
            continue;
        }
        const ImU32 color = t < target_ms * 1.1f   ? IM_COL32(90, 220, 90, 230)
                            : t < target_ms * 1.6f ? IM_COL32(240, 200, 60, 230)
                                                   : IM_COL32(240, 80, 70, 240);
        const float x = origin.x + i * w;
        list->AddRectFilled(ImVec2(x, y_of(t)), ImVec2(x + std::max(w, 1.0f), origin.y + size.y), color);
    }
}

// B4S, 2026-12-09: frame generation (B4S_FRAMEGEN=1, shim/b4s_framegen.cpp) as Lossless Scaling shows it: "30/60" (the
// game's frames / the frames on screen, generated ones included) and an "FG x2" tag; b4s/b4s_fg_readout.h. Shown only
// while generated frames are presented: without them both counters are as before.
extern "C" void b4s_framegen_totals(B4sFramegenTotals* out); // shim/b4s_framegen.cpp

// The corner counter's reading: a one-second window over every real frame (Render), so a menu or a pause in between
// does not skew it.
B4sFramegenWindow fg_window{};

void FgNoteFrame(std::chrono::steady_clock::time_point now) {
    B4sFramegenTotals totals{};
    b4s_framegen_totals(&totals);
    b4s_fg_window_frame(
        &fg_window, uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count()),
        &totals);
}

// The tag after the FPS: smaller text on a rounded badge, on the line's baseline.
void FgTag(const char* text) {
    const float line = ImGui::GetFontSize(), size = line * 0.78f, pad = size * 0.3f;
    ImFont* font = ImGui::GetFont();
    const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    ImGui::SameLine(0.0f, line * 0.45f);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(extent.x + 2.0f * pad, line));
    const float top = pos.y + (line - size) * 0.8f;
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(ImVec2(pos.x, top - pad * 0.2f), ImVec2(pos.x + extent.x + 2.0f * pad, top + size + pad * 0.2f),
                        IM_COL32(40, 150, 255, 85), size * 0.35f);
    list->AddText(font, size, ImVec2(pos.x + pad, top), IM_COL32(160, 220, 255, 255), text);
}

void Hud() {
    static B4sHud v{};
    static bool have = false;
    if (b4s_hud_values && b4s_hud_values(&v)) {
        have = true;
    }
    if (!have) {
        return;
    }
    const float target_fps = HudTargetFps(), target_ms = 1000.0f / target_fps;
    // The worst frame of the last second (from the strip).
    float worst = 0.0f, span = 0.0f;
    for (int i = 1; i <= kHudFrames && span < 1000.0f; ++i) {
        const float t = hud_frame_ms[(hud_frame_next + kHudFrames - i) % kHudFrames];
        if (t <= 0.0f) {
            break;
        }
        worst = std::max(worst, t);
        span += t;
    }

    // Text about 2 % of the picture's height (the owner asked for a smaller bar than Utage's 3 %), at least ~10 px.
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float ui = std::clamp(std::min(viewport->Size.x, viewport->Size.y) * 0.02f / 13.0f, 0.75f, 2.0f);
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + 3.0f * ui),
                            ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.38f); // the game shows through
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(7.0f * ui, 2.0f * ui));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f * ui);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    if (ImGui::Begin("##b4s_hud", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                         ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings)) {
        // FontScaleMain (Render) scales the size again: divided out, so the bar has the same size on every surface.
        ImGui::PushFont(nullptr, 13.0f * ui / std::max(ImGui::GetStyle().FontScaleMain, 0.25f));
        bool first = true;
        char s[32];
        if (v.fg.mult) { // B4S, 2026-12-09: frame generation: "30/60", then "FG x2 3.8ms" (its GPU time when timed)
            b4s_fg_fps_text(s, sizeof s, &v.fg);
        } else {
            std::snprintf(s, sizeof s, "%.0f", v.fps);
        }
        HudItem(first, "FPS", ImVec4(0.55f, 0.95f, 0.60f, 1.0f),
                v.fps >= target_fps * 0.9f ? kHudGood : v.fps >= target_fps * 0.66f ? kHudWarn : kHudBad, s);
        if (v.fg.mult) {
            char tag[32];
            b4s_fg_tag_text(tag, sizeof tag, &v.fg, 1);
            FgTag(tag);
        }
        if (worst > 0.0f) {
            std::snprintf(s, sizeof s, "%.0f ms", worst);
            HudItem(first, "MAX", kHudSoft,
                    worst > target_ms * 2.5f ? kHudBad : worst > target_ms * 1.5f ? kHudWarn : kHudGood, s);
        }
        if (v.speed >= 0.0f && v.speed < 95.0f) { // the game runs slower than real time
            std::snprintf(s, sizeof s, "%.0f%%", v.speed);
            HudItem(first, "SPD", kHudSoft, v.speed < 80.0f ? kHudBad : kHudWarn, s);
        }
        if (v.cpu_pct >= 0.0f) {
            if (v.cpu_ghz > 0.0f) {
                std::snprintf(s, sizeof s, "%.0f%% %.1fG", v.cpu_pct, v.cpu_ghz);
            } else {
                std::snprintf(s, sizeof s, "%.0f%%", v.cpu_pct);
            }
            HudItem(first, "CPU", ImVec4(0.40f, 0.78f, 1.0f, 1.0f), kHudValue, s);
        }
        if (v.gpu_pct >= 0.0f) {
            if (v.gpu_mhz > 0.0f) {
                std::snprintf(s, sizeof s, "%.0f%% %.0fM", v.gpu_pct, v.gpu_mhz);
            } else {
                std::snprintf(s, sizeof s, "%.0f%%", v.gpu_pct);
            }
            HudItem(first, "GPU", ImVec4(0.78f, 0.58f, 1.0f, 1.0f), v.gpu_pct >= 95.0f ? kHudWarn : kHudValue, s);
        }
        if (v.ram_gb >= 0.0f) {
            if (v.free_gb >= 0.0f) {
                std::snprintf(s, sizeof s, "%.1fG/%.1fG", v.ram_gb, v.free_gb);
            } else {
                std::snprintf(s, sizeof s, "%.1fG", v.ram_gb);
            }
            HudItem(first, "RAM", kHudSoft,
                    v.free_gb >= 0.0f && v.free_gb < 0.5f   ? kHudBad
                    : v.free_gb >= 0.0f && v.free_gb < 1.0f ? kHudWarn
                                                            : kHudValue,
                    s);
        }
        if (v.temp_c > 0.0f) {
            std::snprintf(s, sizeof s, "%.0f°C", v.temp_c);
            HudItem(first, nullptr, kHudSoft, v.temp_c >= 45.0f ? kHudBad : v.temp_c >= 40.0f ? kHudWarn : kHudValue,
                    s);
        }
        HudFrameStrip(target_ms);
        ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
}

void FpsCounter() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - pad, viewport->WorkPos.y + pad),
        ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.5f);
    ImGui::Begin("##fps", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    const auto& s = BbSettings::Get();
    if (fg_window.shown.mult) { // B4S, 2026-12-09: frame generation: "30/60 FPS  33.3 ms" and "FG x2"
        char fps[32], tag[32];
        b4s_fg_fps_text(fps, sizeof fps, &fg_window.shown);
        b4s_fg_tag_text(tag, sizeof tag, &fg_window.shown, 0);
        ImGui::Text(BbSettings::MenuText("%s FPS  %.1f ms", "%s FPS  %.1f мс"), fps, frame_ms_avg);
        FgTag(tag);
        ImGui::End();
        return;
    }
    ImGui::Text(BbSettings::MenuText("%.0f FPS  %.1f ms  %s", "%.0f FPS  %.1f мс  %s"),
                frame_ms_avg > 0.0f ? 1000.0f / frame_ms_avg : 0.0f, frame_ms_avg,
                s.upscaler == BbSettings::UpscalerFsr3     ? "FSR 3.1"
                : s.upscaler == BbSettings::UpscalerFsr4   ? "FSR 4"
                : s.upscaler == BbSettings::UpscalerFsr411 ? "FSR 4.1.1"
                : s.upscaler == BbSettings::UpscalerTaa    ? "TAA"
                                                           : "");
    ImGui::End();
}

void NoticeBox(const Notice& n, float age) {
    // Slides in from the top, stays, fades out.
    const float in = std::min(age / 0.35f, 1.0f), out = std::clamp((kNoticeSeconds - age) / 0.6f, 0.0f, 1.0f);
    const float alpha = std::min(in, out);
    static const ImVec4 grades[] = {
        ImVec4(1.0f, 0.54f, 0.12f, 1.0f),  // unknown: the port's orange
        ImVec4(0.82f, 0.54f, 0.32f, 1.0f), // bronze
        ImVec4(0.80f, 0.83f, 0.88f, 1.0f), // silver
        ImVec4(1.0f, 0.80f, 0.29f, 1.0f),  // gold
        ImVec4(0.55f, 0.83f, 1.0f, 1.0f),  // platinum
    };
    static const char* const grade_en[] = {"", "Bronze", "Silver", "Gold", "Platinum"};
    static const char* const grade_id[] = {"", "Perunggu", "Perak", "Emas", "Platinum"};
    static const char* const grade_ja[] = {"", "ブロンズ", "シルバー", "ゴールド", "プラチナ"};
    static const char* const grade_zh[] = {"", "铜杯", "银杯", "金杯", "白金杯"};
    static const char* const grade_es[] = {"", "Bronce", "Plata", "Oro", "Platino"};
    static const char* const grade_pt[] = {"", "Bronze", "Prata", "Ouro", "Platina"};
    static const char* const grade_ru[] = {"", "Бронза", "Серебро", "Золото", "Платина"};
    const int kind = std::clamp(n.kind, 0, 4);
    const ImVec4 color = grades[kind];
    const auto mlang = BbSettings::Get().menu_language.load();
    const char* const* grade_tbl =
        (mlang == BbSettings::MenuLanguage::Spanish || n.title.rfind("Logro", 0) == 0) ? grade_es :
        mlang == BbSettings::MenuLanguage::Indonesian ? grade_id :
        mlang == BbSettings::MenuLanguage::Japanese ? grade_ja :
        mlang == BbSettings::MenuLanguage::Chinese ? grade_zh :
        mlang == BbSettings::MenuLanguage::Portuguese ? grade_pt :
        mlang == BbSettings::MenuLanguage::Russian ? grade_ru : grade_en;
    const float s = base_scale;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float width = 520.0f * s, icon = 84.0f * s, pad = 14.0f * s;
    const float y = viewport->WorkPos.y + 22.0f * s - (1.0f - in) * 80.0f * s;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, y), ImGuiCond_Always,
                            ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.118f, 0.133f, 0.188f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(color.x, color.y, color.z, 0.55f));
    ImGui::Begin("##notice", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImU32 c = ImGui::GetColorU32(color);
    // The picture (or a cup in the grade's colour), with a ring in that colour.
    if (n.texture) {
        dl->AddImageRounded(ImTextureRef(n.texture->GetTexRef()), p, ImVec2(p.x + icon, p.y + icon), ImVec2(0, 0),
                            ImVec2(1, 1), ImGui::GetColorU32(ImVec4(1, 1, 1, 1)), 10.0f * s);
    } else {
        dl->AddRectFilled(p, ImVec2(p.x + icon, p.y + icon), ImGui::GetColorU32(ImVec4(0.149f, 0.169f, 0.231f, 1.0f)), 10.0f * s);
        const float w = icon * 0.5f, x = p.x + icon * 0.25f, top = p.y + icon * 0.2f;
        dl->AddRectFilled(ImVec2(x + w * 0.15f, top), ImVec2(x + w * 0.85f, top + w * 0.55f), c, w * 0.3f,
                          ImDrawFlags_RoundCornersBottom);
        dl->AddRectFilled(ImVec2(x + w * 0.44f, top + w * 0.55f), ImVec2(x + w * 0.56f, top + w * 0.85f), c);
        dl->AddRectFilled(ImVec2(x + w * 0.22f, top + w * 0.85f), ImVec2(x + w * 0.78f, top + w), c, 2.0f * s);
    }
    dl->AddRect(p, ImVec2(p.x + icon, p.y + icon), c, 10.0f * s, 0, 2.0f * s);
    ImGui::Dummy(ImVec2(icon, icon));
    ImGui::SameLine(0.0f, 14.0f * s);
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width - icon - pad * 2.0f - 14.0f * s);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.85f);
    std::string header = n.title;
    if (kind) header += std::string("  ·  ") + grade_tbl[kind];
    ImGui::TextColored(color, "%s", header.c_str());
    ImGui::PopFont();
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.3f);
    ImGui::TextUnformatted(n.name.c_str());
    ImGui::PopFont();
    if (!n.detail.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, kMenuGrey);
        ImGui::TextUnformatted(n.detail.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
}

void TextPrompt() {
    std::string title, text;
    {
        std::scoped_lock lock{prompt_mutex};
        title = prompt_title;
        text = prompt_text;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.9f);
    ImGui::Begin("##textprompt", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextUnformatted(title.c_str());
    ImGui::Separator();
    ImGui::Text("%s_", text.c_str());
    ImGui::Separator();
    ImGui::TextUnformatted("Keyboard: type, Backspace = delete, Enter = OK, Esc = cancel");
    ImGui::End();
}

} // namespace

void SetTextPrompt(bool active, const std::string& prompt, const std::string& text) {
    {
        std::scoped_lock lock{prompt_mutex};
        prompt_title = prompt;
        prompt_text = text;
    }
    prompt_active = active;
}

void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count) {
    std::scoped_lock lock{imgui_mutex};
    if (initialized) {
        return;
    }
#ifdef B4S_ANDROID
    // B4S: no overlay without a window (B4S_HEADLESS=1): the driver is loaded without WSI, and
    // ImGui's Vulkan backend stops loading its functions at the first missing swapchain one.
    if (Frontend::WindowSDL::IsHeadless()) {
        return;
    }
#endif
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // window positions are not kept
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.BackendPlatformName = "bbport";

    ImGui::StyleColorsDark();
    ApplyMenuTheme();

    ImFontConfig font_config;
    font_config.FontDataOwnedByAtlas = false;
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(bb_font_ttf),
                                   int(bb_font_ttf_end - bb_font_ttf), 18.0f, &font_config);
#ifdef _WIN32
    // Merge system CJK font on demand (ImGui 1.92+ dynamic baking) so Japanese/Chinese menu & PS4 trophies render cleanly.
    for (const char* cjk_font : {"C:/Windows/Fonts/meiryo.ttc", "C:/Windows/Fonts/YuGothM.ttc",
                                 "C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/msgothic.ttc"}) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(cjk_font, ec)) {
            ImFontConfig merge_cfg;
            merge_cfg.MergeMode = true;
            io.Fonts->AddFontFromFileTTF(cjk_font, 18.0f, &merge_cfg);
            break;
        }
    }
#endif

    const vk::Instance vk_instance = instance.GetInstance();
    ImGui_ImplVulkan_LoadFunctions(
        instance.ApiVersion(),
        [](const char* name, void* user) {
            return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr(
                *static_cast<const vk::Instance*>(user), name);
        },
        const_cast<vk::Instance*>(&vk_instance));

    const VkFormat color_format = static_cast<VkFormat>(format);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = instance.ApiVersion();
    info.Instance = vk_instance;
    info.PhysicalDevice = instance.GetPhysicalDevice();
    info.Device = instance.GetDevice();
    info.QueueFamily = instance.GetGraphicsQueueFamilyIndex();
    info.Queue = instance.GetGraphicsQueue();
    info.DescriptorPoolSize = 96; // the font atlas and the trophy pictures
    info.MinImageCount = std::max(image_count, 2u);
    info.ImageCount = std::max(image_count, 2u);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &color_format,
    };
    if (!ImGui_ImplVulkan_Init(&info)) {
        std::printf("Overlay: ImGui Vulkan backend init failed\n");
        ImGui::DestroyContext();
        return;
    }
    initialized = true;
    std::printf("Overlay: menu ready (Insert or L3+R3)\n");
}

void UpdateTextInput(SDL_Window* window) {
    bool want = false;
    {
        std::scoped_lock lock{imgui_mutex};
        want = initialized && menu_open && ImGui::GetIO().WantTextInput;
    }
    if (want != SDL_TextInputActive(window)) {
        if (want) {
            SDL_StartTextInput(window);
        } else {
            SDL_StopTextInput(window);
        }
    }
}

bool HandleEvent(const SDL_Event& event) {
    std::scoped_lock lock{imgui_mutex};
    if (!initialized) {
        return false;
    }
    ImGuiIO& io = ImGui::GetIO();
    const bool is_open = menu_open;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        const bool down = event.type == SDL_EVENT_KEY_DOWN;
        if (down && !event.key.repeat) {
            if (event.key.key == SDLK_F12) {
                VideoCore::RequestScreenshot(VideoCore::ScreenshotRequest::GameOnly);
                return true;
            }
            if (event.key.key == SDLK_INSERT || (is_open && event.key.key == SDLK_ESCAPE)) {
#ifdef __ANDROID__
                android_menu_requested.store(true, std::memory_order_release); // B4S, 2026-12-07: GameActivity's menu
#else
                SetOpen(event.key.key == SDLK_INSERT ? !is_open : false);
#endif
                return true;
            }
        }
        if (!is_open) {
            return false;
        }
        io.AddKeyEvent(ImGuiMod_Ctrl, (event.key.mod & SDL_KMOD_CTRL) != 0);
        io.AddKeyEvent(ImGuiMod_Shift, (event.key.mod & SDL_KMOD_SHIFT) != 0);
        io.AddKeyEvent(ImGuiMod_Alt, (event.key.mod & SDL_KMOD_ALT) != 0);
        if (const ImGuiKey key = KeyFromSdl(event.key.key); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const u8 button = event.gbutton.button;
        if (button == SDL_GAMEPAD_BUTTON_LEFT_STICK) {
            l3_down = down;
        } else if (button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {
            r3_down = down;
        }
        if (down && l3_down && r3_down) {
#ifdef __ANDROID__
            // B4S, 2026-12-07: GameActivity's menu; both clicks again for the next one (the menu takes the releases).
            android_menu_requested.store(true, std::memory_order_release);
            l3_down = r3_down = false;
#else
            SetOpen(!is_open);
#endif
            return true;
        }
        if (!is_open) {
            return false;
        }
        if (const ImGuiKey key = KeyFromGamepad(button); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_TEXT_INPUT: {
        // Typed characters (Ctrl+click on a slider, a text field): key events alone erase but
        // do not type. SDL sends them while text input is on (UpdateTextInput).
        if (!is_open) {
            return false;
        }
        io.AddInputCharactersUTF8(event.text.text);
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        if (!is_open) {
            return false;
        }
        const float density = PixelDensity(event.motion.windowID);
        io.AddMousePosEvent(event.motion.x * density, event.motion.y * density);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (!is_open) {
            return false;
        }
        const int button = event.button.button == SDL_BUTTON_LEFT    ? 0
                           : event.button.button == SDL_BUTTON_RIGHT  ? 1
                           : event.button.button == SDL_BUTTON_MIDDLE ? 2
                                                                      : -1;
        if (button >= 0) {
            io.AddMouseButtonEvent(button, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        }
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (!is_open) {
            return false;
        }
        io.AddMouseWheelEvent(event.wheel.x, event.wheel.y);
        return true;
    default:
        return false;
    }
}

bool Visible() {
    bool notice = false;
    {
        std::scoped_lock lock{notice_mutex};
        notice = !notices.empty();
    }
    return initialized && (menu_open || prompt_active || BbSettings::Get().show_fps || HudOn() || notice);
}

void Notify(const std::string& title, const std::string& name, const std::string& detail, int kind,
            const void* png, size_t png_size) {
    Notice n;
    n.title = title;
    n.name = name;
    n.detail = detail;
    n.kind = kind;
    if (png && png_size) {
        auto rgba = std::make_shared<std::vector<unsigned char>>();
        if (DecodePng(static_cast<const unsigned char*>(png), png_size, *rgba)) n.rgba = rgba;
    }
    std::scoped_lock lock{notice_mutex};
    if (notices.size() < 16) {
        notices.push_back(std::move(n));
    }
}

bool MenuOpen() {
    return menu_open;
}

bool TakePadRescan() {
    return pad_rescan_requested.exchange(false, std::memory_order_relaxed);
}

bool CapturesInput() {
    // The text dialog too: keys typed into it (Backspace is the touchpad) stay out of the game.
    return menu_open || prompt_active;
}

void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent) {
    // Present interval for the FPS readout (measured also while nothing is drawn).
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last_present).count();
    last_present = now;
    if (ms > 0.0f && ms < 1000.0f) {
        frame_ms_avg = frame_ms_avg == 0.0f ? ms : frame_ms_avg * 0.95f + ms * 0.05f;
        HudNoteFrame(ms);
    }
    FgNoteFrame(now); // B4S, 2026-12-09: frame generation's "30/60 FPS" in the corner counter
    if (!Visible()) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(extent.width), float(extent.height));
    io.DeltaTime = ms > 0.0f && ms < 1000.0f ? ms / 1000.0f : 1.0f / 60.0f;
    // UI scale follows the display height (1080p = 1).
    const float scale = std::max(float(extent.height) / 1080.0f, 0.75f);
    if (std::abs(scale - base_scale) > 0.01f) {
        ImGuiStyle& style = ImGui::GetStyle();
        style.ScaleAllSizes(scale / base_scale);
        style.FontScaleMain = scale;
        base_scale = scale;
    }

    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    if (menu_open) {
        Menu();
    }
    if (BbSettings::Get().show_fps && !menu_open) {
        FpsCounter();
    }
    if (HudOn() && !menu_open) {
        Hud();
    }
    if (prompt_active && !menu_open) {
        TextPrompt();
    }
    {
        float age = 0.0f;
        if (Notice* notice = CurrentNotice(age)) {
            const Notice copy = *notice;
            NoticeBox(copy, age);
        }
    }
    ImGui::Render();

    // B4S, 2026-12-07: without a menu or a prompt open, the pass covers only what the overlay draws (the bar, the FPS
    // counter, a notice): on a tiled GPU a full-image pass loads and stores every tile again for a small bar.
    vk::Rect2D area{{0, 0}, extent};
    if (!menu_open && !prompt_active) {
        const ImDrawData* data = ImGui::GetDrawData();
        float x0 = float(extent.width), y0 = float(extent.height), x1 = 0.0f, y1 = 0.0f;
        for (int n = 0; n < data->CmdListsCount; ++n) {
            for (const ImDrawCmd& cmd : data->CmdLists[n]->CmdBuffer) {
                x0 = std::min(x0, cmd.ClipRect.x);
                y0 = std::min(y0, cmd.ClipRect.y);
                x1 = std::max(x1, cmd.ClipRect.z);
                y1 = std::max(y1, cmd.ClipRect.w);
            }
        }
        const s32 left = std::clamp(s32(std::floor(x0)), 0, s32(extent.width));
        const s32 top = std::clamp(s32(std::floor(y0)), 0, s32(extent.height));
        const s32 right = std::clamp(s32(std::ceil(x1)), 0, s32(extent.width));
        const s32 bottom = std::clamp(s32(std::ceil(y1)), 0, s32(extent.height));
        if (right <= left || bottom <= top) {
            return; // nothing to draw
        }
        area = {{left, top}, {u32(right - left), u32(bottom - top)}};
    }

    const vk::RenderingAttachmentInfo attachment{
        .imageView = view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = area,
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    });
    {
        // Font atlas uploads submit to the graphics queue themselves.
        std::scoped_lock submit_lock{Vulkan::Scheduler::submit_mutex};
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmdbuf);
    }
    cmdbuf.endRendering();
}

} // namespace BbOverlay

#ifdef __ANDROID__
// B4S, 2026-12-07: for GameActivity's in-game menu (b4s/app_android.c): whether L3+R3 or Insert asked for it since the
// last call (it polls every 100 ms), and its "Pindai ulang kontroler" (the ImGui menu's Rescan controllers: the pad
// code re-enumerates at its next input sample, pcport/runtime_pad.c).
extern "C" int b4s_overlay_take_menu_request(void) {
    return BbOverlay::android_menu_requested.exchange(false, std::memory_order_acq_rel) ? 1 : 0;
}

extern "C" void b4s_overlay_request_pad_rescan(void) {
    BbOverlay::pad_rescan_requested.store(true, std::memory_order_relaxed);
}
#endif
