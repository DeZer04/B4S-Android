/* Headless SDL3 for the adb-shell gate binary: the SDL functions pcport/runtime_audio.c and
 * pcport/runtime_pad.c call, with the real SDL3 prototypes. Audio goes to a null sink that
 * drains in real time; there is no keyboard and no gamepad. The Android app links real SDL3. */
#include <SDL3/SDL.h>

#include <stdlib.h>
#include <strings.h>
#include <time.h>

static SDL_InitFlags initialized;

/* Null audio sink: queued bytes drain at the stream's byte rate, like a real device. */
typedef struct {
    int byte_rate;
    double queued;
    struct timespec last;
} NullStream;

static double seconds_since(struct timespec *last) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const double dt = (double)(now.tv_sec - last->tv_sec) + (double)(now.tv_nsec - last->tv_nsec) / 1e9;
    *last = now;
    return dt;
}

static void drain(NullStream *s) {
    s->queued -= seconds_since(&s->last) * s->byte_rate;
    if (s->queued < 0) s->queued = 0;
}

SDL_InitFlags SDLCALL SDL_WasInit(SDL_InitFlags flags) { return initialized & flags; }
bool SDLCALL SDL_InitSubSystem(SDL_InitFlags flags) { initialized |= flags; return true; }
const char *SDLCALL SDL_GetError(void) { return "headless"; }
void SDLCALL SDL_free(void *mem) { free(mem); }
int SDLCALL SDL_strcasecmp(const char *str1, const char *str2) { return strcasecmp(str1, str2); }
bool SDLCALL SDL_SetCurrentThreadPriority(SDL_ThreadPriority priority) { (void)priority; return true; }

SDL_AudioStream *SDLCALL SDL_OpenAudioDeviceStream(SDL_AudioDeviceID devid, const SDL_AudioSpec *spec,
                                                   SDL_AudioStreamCallback callback, void *userdata) {
    (void)devid; (void)callback; (void)userdata;
    NullStream *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->byte_rate = spec ? spec->freq * spec->channels * (int)SDL_AUDIO_BYTESIZE(spec->format) : 48000 * 8;
    clock_gettime(CLOCK_MONOTONIC, &s->last);
    return (SDL_AudioStream *)s;
}
bool SDLCALL SDL_PutAudioStreamData(SDL_AudioStream *stream, const void *buf, int len) {
    (void)buf;
    NullStream *s = (NullStream *)stream;
    drain(s);
    s->queued += len;
    return true;
}
int SDLCALL SDL_GetAudioStreamQueued(SDL_AudioStream *stream) {
    NullStream *s = (NullStream *)stream;
    drain(s);
    return (int)s->queued;
}
bool SDLCALL SDL_ResumeAudioStreamDevice(SDL_AudioStream *stream) { (void)stream; return true; }
bool SDLCALL SDL_PauseAudioStreamDevice(SDL_AudioStream *stream) { (void)stream; return true; }
void SDLCALL SDL_DestroyAudioStream(SDL_AudioStream *stream) { free(stream); }
const char *SDLCALL SDL_GetCurrentAudioDriver(void) { return "null"; }

const bool *SDLCALL SDL_GetKeyboardState(int *numkeys) {
    static const bool keys[SDL_SCANCODE_COUNT];
    if (numkeys) *numkeys = SDL_SCANCODE_COUNT;
    return keys;
}
SDL_Scancode SDLCALL SDL_GetScancodeFromName(const char *name) { (void)name; return SDL_SCANCODE_UNKNOWN; }

SDL_JoystickID *SDLCALL SDL_GetGamepads(int *count) {
    if (count) *count = 0;
    return calloc(1, sizeof(SDL_JoystickID)); /* zero-terminated empty list, freed with SDL_free */
}
SDL_Gamepad *SDLCALL SDL_OpenGamepad(SDL_JoystickID instance_id) { (void)instance_id; return NULL; }
void SDLCALL SDL_CloseGamepad(SDL_Gamepad *gamepad) { (void)gamepad; }
bool SDLCALL SDL_GamepadConnected(SDL_Gamepad *gamepad) { (void)gamepad; return false; }
SDL_JoystickID SDLCALL SDL_GetGamepadID(SDL_Gamepad *gamepad) { (void)gamepad; return 0; }
Sint16 SDLCALL SDL_GetGamepadAxis(SDL_Gamepad *gamepad, SDL_GamepadAxis axis) { (void)gamepad; (void)axis; return 0; }
bool SDLCALL SDL_GetGamepadButton(SDL_Gamepad *gamepad, SDL_GamepadButton button) { (void)gamepad; (void)button; return false; }
bool SDLCALL SDL_RumbleGamepad(SDL_Gamepad *gamepad, Uint16 low, Uint16 high, Uint32 duration_ms) {
    (void)gamepad; (void)low; (void)high; (void)duration_ms;
    return false;
}
int SDLCALL SDL_GetNumGamepadTouchpads(SDL_Gamepad *gamepad) { (void)gamepad; return 0; }
int SDLCALL SDL_GetNumGamepadTouchpadFingers(SDL_Gamepad *gamepad, int touchpad) { (void)gamepad; (void)touchpad; return 0; }
bool SDLCALL SDL_GetGamepadTouchpadFinger(SDL_Gamepad *gamepad, int touchpad, int finger, bool *down, float *x, float *y,
                                          float *pressure) {
    (void)gamepad; (void)touchpad; (void)finger; (void)down; (void)x; (void)y; (void)pressure;
    return false;
}
const char *SDLCALL SDL_GetJoystickNameForID(SDL_JoystickID instance_id) { (void)instance_id; return NULL; }
const char *SDLCALL SDL_GetGamepadNameForID(SDL_JoystickID instance_id) { (void)instance_id; return NULL; }
SDL_GUID SDLCALL SDL_GetGamepadGUIDForID(SDL_JoystickID instance_id) {
    (void)instance_id;
    SDL_GUID guid = {{0}};
    return guid;
}
void SDLCALL SDL_GUIDToString(SDL_GUID guid, char *pszGUID, int cbGUID) {
    (void)guid;
    if (pszGUID && cbGUID > 0) pszGUID[0] = 0;
}
SDL_GamepadButton SDLCALL SDL_GetGamepadButtonFromString(const char *str) { (void)str; return SDL_GAMEPAD_BUTTON_INVALID; }
int SDLCALL SDL_AddGamepadMappingsFromFile(const char *file) { (void)file; return 0; }
/* B4S, 2026-12-10 (agent GAMEPAD): the joystick scan of pcport/runtime_pad.c (joy_scan): no joysticks here. */
SDL_JoystickID *SDLCALL SDL_GetJoysticks(int *count) {
    if (count) *count = 0;
    return calloc(1, sizeof(SDL_JoystickID));
}
SDL_Joystick *SDLCALL SDL_OpenJoystick(SDL_JoystickID instance_id) { (void)instance_id; return NULL; }
void SDLCALL SDL_CloseJoystick(SDL_Joystick *joystick) { (void)joystick; }
int SDLCALL SDL_GetNumJoystickButtons(SDL_Joystick *joystick) { (void)joystick; return -1; }
int SDLCALL SDL_GetNumJoystickAxes(SDL_Joystick *joystick) { (void)joystick; return -1; }
int SDLCALL SDL_GetNumJoystickHats(SDL_Joystick *joystick) { (void)joystick; return -1; }
SDL_GUID SDLCALL SDL_GetJoystickGUIDForID(SDL_JoystickID instance_id) {
    (void)instance_id;
    SDL_GUID guid = {{0}};
    return guid;
}
Uint16 SDLCALL SDL_GetJoystickVendorForID(SDL_JoystickID instance_id) { (void)instance_id; return 0; }
Uint16 SDLCALL SDL_GetJoystickProductForID(SDL_JoystickID instance_id) { (void)instance_id; return 0; }
char *SDLCALL SDL_GetGamepadMappingForID(SDL_JoystickID instance_id) { (void)instance_id; return NULL; }
int SDLCALL SDL_AddGamepadMapping(const char *mapping) { (void)mapping; return -1; }
bool SDLCALL SDL_IsGamepad(SDL_JoystickID instance_id) { (void)instance_id; return false; }
bool SDLCALL SDL_GetHintBoolean(const char *name, bool default_value) { (void)name; return default_value; }
/* No events here; the pad's event watch (pcport/runtime_pad.c) is accepted and never called. */
bool SDLCALL SDL_AddEventWatch(SDL_EventFilter filter, void *userdata) { (void)filter; (void)userdata; return true; }
