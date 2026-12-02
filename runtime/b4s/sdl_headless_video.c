/* Headless SDL3 video for the adb-shell renderer test (b4s_gpu): the SDL functions the renderer's
 * window, overlay and icon code reference, with the real SDL3 prototypes. With B4S_HEADLESS=1
 * the window code creates no SDL window (gpu/shim/window.cpp), so most of these are never
 * reached; they report no display, no window and no events. Timing (SDL_Delay, SDL_GetTicks)
 * is real: the window thread sleeps with it. The Android app links real SDL3. */
#include <SDL3/SDL.h>

#include <string.h>
#include <time.h>
#include <unistd.h>

void SDL_Delay(Uint32 ms) {
    usleep((useconds_t)ms * 1000u);
}

Uint64 SDL_GetTicks(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (Uint64)now.tv_sec * 1000u + (Uint64)now.tv_nsec / 1000000u;
}

bool SDL_PollEvent(SDL_Event *event) {
    (void)event;
    return false;
}

bool SDL_PushEvent(SDL_Event *event) {
    (void)event;
    return false;
}

char *SDL_strcasestr(const char *haystack, const char *needle) {
    return strcasestr(haystack, needle);
}

/* Properties: nothing is stored. */
SDL_PropertiesID SDL_CreateProperties(void) { return 0; }
void SDL_DestroyProperties(SDL_PropertiesID props) { (void)props; }
bool SDL_SetStringProperty(SDL_PropertiesID props, const char *name, const char *value) {
    (void)props; (void)name; (void)value;
    return false;
}
bool SDL_SetNumberProperty(SDL_PropertiesID props, const char *name, Sint64 value) {
    (void)props; (void)name; (void)value;
    return false;
}
bool SDL_SetBooleanProperty(SDL_PropertiesID props, const char *name, bool value) {
    (void)props; (void)name; (void)value;
    return false;
}
Sint64 SDL_GetNumberProperty(SDL_PropertiesID props, const char *name, Sint64 default_value) {
    (void)props; (void)name;
    return default_value;
}
void *SDL_GetPointerProperty(SDL_PropertiesID props, const char *name, void *default_value) {
    (void)props; (void)name;
    return default_value;
}

/* Displays: none. */
SDL_DisplayID *SDL_GetDisplays(int *count) {
    if (count) *count = 0;
    return NULL;
}
SDL_DisplayID SDL_GetPrimaryDisplay(void) { return 0; }
const char *SDL_GetDisplayName(SDL_DisplayID display_id) {
    (void)display_id;
    return NULL;
}
const SDL_DisplayMode *SDL_GetDesktopDisplayMode(SDL_DisplayID display_id) {
    (void)display_id;
    return NULL;
}
bool SDL_GetDisplayUsableBounds(SDL_DisplayID display_id, SDL_Rect *rect) {
    (void)display_id; (void)rect;
    return false;
}
const char *SDL_GetCurrentVideoDriver(void) { return NULL; }

/* Windows: none is ever created. */
SDL_Window *SDL_CreateWindowWithProperties(SDL_PropertiesID props) {
    (void)props;
    return NULL;
}
SDL_PropertiesID SDL_GetWindowProperties(SDL_Window *window) {
    (void)window;
    return 0;
}
SDL_WindowID SDL_GetWindowID(SDL_Window *window) {
    (void)window;
    return 0;
}
SDL_Window *SDL_GetWindowFromID(SDL_WindowID id) {
    (void)id;
    return NULL;
}
SDL_WindowFlags SDL_GetWindowFlags(SDL_Window *window) {
    (void)window;
    return 0;
}
bool SDL_GetWindowSizeInPixels(SDL_Window *window, int *w, int *h) {
    (void)window;
    if (w) *w = 0;
    if (h) *h = 0;
    return false;
}
float SDL_GetWindowPixelDensity(SDL_Window *window) {
    (void)window;
    return 1.0f;
}
bool SDL_SetWindowFullscreen(SDL_Window *window, bool fullscreen) {
    (void)window; (void)fullscreen;
    return false;
}
bool SDL_SetWindowTitle(SDL_Window *window, const char *title) {
    (void)window; (void)title;
    return false;
}
bool SDL_SetWindowIcon(SDL_Window *window, SDL_Surface *icon) {
    (void)window; (void)icon;
    return false;
}
SDL_Surface *SDL_CreateSurfaceFrom(int width, int height, SDL_PixelFormat format, void *pixels, int pitch) {
    (void)width; (void)height; (void)format; (void)pixels; (void)pitch;
    return NULL;
}
void SDL_DestroySurface(SDL_Surface *surface) { (void)surface; }

/* Mouse, cursor and text input: nothing. */
SDL_Window *SDL_GetMouseFocus(void) { return NULL; }
SDL_MouseButtonFlags SDL_GetMouseState(float *x, float *y) {
    if (x) *x = 0;
    if (y) *y = 0;
    return 0;
}
bool SDL_ShowCursor(void) { return false; }
bool SDL_HideCursor(void) { return false; }
bool SDL_StartTextInput(SDL_Window *window) {
    (void)window;
    return false;
}
bool SDL_StopTextInput(SDL_Window *window) {
    (void)window;
    return false;
}
bool SDL_TextInputActive(SDL_Window *window) {
    (void)window;
    return false;
}
