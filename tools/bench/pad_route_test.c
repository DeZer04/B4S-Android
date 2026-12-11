/* B4S-Android: host test of "2 pemain: sentuh + gamepad" (runtime/pcport/runtime_pad.c touch_port, B4S_TOUCH_PORT and
 * runtime_pad_set_touch_port; B4S, 2026-12-11, owner) on a Linux PC: which user the on-screen controls and the gamepad
 * play. runtime_pad.c is compiled into the test (PAD_C) with a fake SDL beside it that has gamepads (the headless SDL of
 * pad_latch_test has none): a pad is connected, its buttons held or let go, its SDL events handed to the event watch;
 * the test plays the game's part (scePadOpen, scePadReadState of users 1 and 2, scePadSetVibration). basara.ini names a
 * pad for port 2 (port.2=Bravo), so the test also sees port.N= ignored in the mode and honoured with it off.
 *
 *   A. B4S_TOUCH_PORT=1 at the start: touch -> user 1 (latched), the first pad -> user 2 (with touch ids), never user 1;
 *      a second pad plays nobody once the first was pressed; the buzz goes to user 2's pad only.
 *   B. runtime_pad_set_touch_port(2) while playing: the pad -> user 1, touch -> user 2 (present without a pad).
 *   C. runtime_pad_set_touch_port(0): as before the mode: touch and port 1's pad -> user 1, port.2=Bravo -> user 2.
 *   D. Back to 1 with a new pad: the pad that is pressed first takes user 2 from one that had no press, and keeps it.
 *
 * Built and run by pad_route_test.sh; exit status 1 when a read differs from the expectation. */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include PAD_C /* its static functions and state are what this test drives */

void log_write(LogLevel level, const char *sub, const char *fmt, ...) { (void)level; (void)sub; (void)fmt; }
int bbgpu_overlay_captures_input(void) { return 0; }
int bbgpu_pad_rescan_take(void) { return 0; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(table[i].name, nid)) return (uintptr_t)table[i].function;
    return 0;
}

/* --- a fake SDL with gamepads ------------------------------------------------------------------------------------- */
typedef struct { SDL_JoystickID id; const char *name; bool connected, buttons[SDL_GAMEPAD_BUTTON_COUNT]; int rumbles; } FakePad;
static FakePad fakes[4];
static int fake_count;
struct SDL_Gamepad { FakePad *pad; };
static SDL_InitFlags inited;

static FakePad *fake(SDL_JoystickID id) {
    for (int i = 0; i < fake_count; ++i) if (fakes[i].id == id && fakes[i].connected) return &fakes[i];
    return NULL;
}
SDL_InitFlags SDLCALL SDL_WasInit(SDL_InitFlags flags) { return inited & flags; }
bool SDLCALL SDL_InitSubSystem(SDL_InitFlags flags) { inited |= flags; return true; } /* GAMEPAD only: no joy_scan */
const char *SDLCALL SDL_GetError(void) { return "fake"; }
void SDLCALL SDL_free(void *mem) { free(mem); }
int SDLCALL SDL_strcasecmp(const char *a, const char *b) { return strcasecmp(a, b); }
const bool *SDLCALL SDL_GetKeyboardState(int *numkeys) { if (numkeys) *numkeys = 0; return NULL; }
SDL_Scancode SDLCALL SDL_GetScancodeFromName(const char *name) { (void)name; return SDL_SCANCODE_UNKNOWN; }
SDL_JoystickID *SDLCALL SDL_GetGamepads(int *count) {
    SDL_JoystickID *ids = calloc(5, sizeof *ids);
    int n = 0;
    for (int i = 0; i < fake_count; ++i) if (fakes[i].connected) ids[n++] = fakes[i].id;
    if (count) *count = n;
    return ids;
}
SDL_Gamepad *SDLCALL SDL_OpenGamepad(SDL_JoystickID id) {
    FakePad *p = fake(id);
    if (!p) return NULL;
    SDL_Gamepad *g = malloc(sizeof *g);
    g->pad = p;
    return g;
}
void SDLCALL SDL_CloseGamepad(SDL_Gamepad *g) { free(g); }
bool SDLCALL SDL_GamepadConnected(SDL_Gamepad *g) { return g && g->pad->connected; }
SDL_JoystickID SDLCALL SDL_GetGamepadID(SDL_Gamepad *g) { return g ? g->pad->id : 0; }
Sint16 SDLCALL SDL_GetGamepadAxis(SDL_Gamepad *g, SDL_GamepadAxis axis) { (void)g; (void)axis; return 0; }
bool SDLCALL SDL_GetGamepadButton(SDL_Gamepad *g, SDL_GamepadButton b) {
    return g && g->pad->connected && b >= 0 && b < SDL_GAMEPAD_BUTTON_COUNT && g->pad->buttons[b];
}
bool SDLCALL SDL_RumbleGamepad(SDL_Gamepad *g, Uint16 low, Uint16 high, Uint32 ms) {
    (void)low; (void)high; (void)ms;
    ++g->pad->rumbles;
    return true;
}
int SDLCALL SDL_GetNumGamepadTouchpads(SDL_Gamepad *g) { (void)g; return 0; }
int SDLCALL SDL_GetNumGamepadTouchpadFingers(SDL_Gamepad *g, int touchpad) { (void)g; (void)touchpad; return 0; }
bool SDLCALL SDL_GetGamepadTouchpadFinger(SDL_Gamepad *g, int touchpad, int finger, bool *down, float *x, float *y,
                                          float *pressure) {
    (void)g; (void)touchpad; (void)finger; (void)down; (void)x; (void)y; (void)pressure;
    return false;
}
const char *SDLCALL SDL_GetJoystickNameForID(SDL_JoystickID id) { FakePad *p = fake(id); return p ? p->name : NULL; }
const char *SDLCALL SDL_GetGamepadNameForID(SDL_JoystickID id) { return SDL_GetJoystickNameForID(id); }
SDL_GUID SDLCALL SDL_GetGamepadGUIDForID(SDL_JoystickID id) { (void)id; SDL_GUID g = {{0}}; return g; }
void SDLCALL SDL_GUIDToString(SDL_GUID guid, char *out, int size) { (void)guid; if (out && size > 0) snprintf(out, (size_t)size, "fake"); }
SDL_GamepadButton SDLCALL SDL_GetGamepadButtonFromString(const char *s) { (void)s; return SDL_GAMEPAD_BUTTON_INVALID; }
int SDLCALL SDL_AddGamepadMappingsFromFile(const char *file) { (void)file; return 0; }
SDL_JoystickID *SDLCALL SDL_GetJoysticks(int *count) { if (count) *count = 0; return calloc(1, sizeof(SDL_JoystickID)); }
SDL_Joystick *SDLCALL SDL_OpenJoystick(SDL_JoystickID id) { (void)id; return NULL; }
void SDLCALL SDL_CloseJoystick(SDL_Joystick *j) { (void)j; }
int SDLCALL SDL_GetNumJoystickButtons(SDL_Joystick *j) { (void)j; return -1; }
int SDLCALL SDL_GetNumJoystickAxes(SDL_Joystick *j) { (void)j; return -1; }
int SDLCALL SDL_GetNumJoystickHats(SDL_Joystick *j) { (void)j; return -1; }
SDL_GUID SDLCALL SDL_GetJoystickGUIDForID(SDL_JoystickID id) { (void)id; SDL_GUID g = {{0}}; return g; }
Uint16 SDLCALL SDL_GetJoystickVendorForID(SDL_JoystickID id) { (void)id; return 0; }
Uint16 SDLCALL SDL_GetJoystickProductForID(SDL_JoystickID id) { (void)id; return 0; }
char *SDLCALL SDL_GetGamepadMappingForID(SDL_JoystickID id) { (void)id; return NULL; }
int SDLCALL SDL_AddGamepadMapping(const char *mapping) { (void)mapping; return -1; }
bool SDLCALL SDL_IsGamepad(SDL_JoystickID id) { return fake(id) != NULL; }
bool SDLCALL SDL_GetHintBoolean(const char *name, bool value) { (void)name; return value; }
bool SDLCALL SDL_AddEventWatch(SDL_EventFilter filter, void *userdata) { (void)filter; (void)userdata; return true; }

/* --- the test ----------------------------------------------------------------------------------------------------- */
static int failures, checks;

static void ms(int n) {
    const struct timespec t = {n / 1000, (n % 1000) * 1000000L};
    nanosleep(&t, NULL);
}
static PadData rd(int user) {
    PadData d;
    if (pad_read_state(user, &d) != 0) { printf("FAIL: scePadReadState refused user %d\n", user); exit(1); }
    return d;
}
static void check(const char *what, int ok) {
    ++checks;
    if (!ok) ++failures;
    printf("%s %s\n", ok ? "ok:  " : "FAIL:", what);
}
static void expect(const char *what, int user, uint32_t want) {
    const PadData d = rd(user);
    char line[200];
    snprintf(line, sizeof line, "%s: user %d buttons 0x%x (expected 0x%x)", what, user, d.buttons, want);
    check(line, d.buttons == want);
}
static FakePad *plug(SDL_JoystickID id, const char *name) {
    FakePad *p = &fakes[fake_count++];
    memset(p, 0, sizeof *p);
    p->id = id; p->name = name; p->connected = true;
    return p;
}
/* What the window thread's SDL events hand the watch: a press on a joystick (which pad the player uses), and the
 * gamepad button event of it (the latch of port 1's pad). */
static void joy_press(SDL_JoystickID id) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = SDL_EVENT_JOYSTICK_BUTTON_DOWN;
    e.jbutton.which = id;
    pad_event_watch(NULL, &e);
}
static void pad_button_event(SDL_JoystickID id, int button, bool down) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
    e.gbutton.which = id;
    e.gbutton.button = (Uint8)button;
    e.gbutton.down = down;
    pad_event_watch(NULL, &e);
}
/* Presence is looked at once a second (update_port_presence): reads until it shows, at most 2 s. */
static int present_after_reads(int user, int want) {
    for (int i = 0; i < 25; ++i) {
        rd(1);
        if (runtime_pad_user_present(user) == want) return 1;
        ms(100);
    }
    return 0;
}
/* Port 1's gamepad (current_gamepad): the gamepad player's pad (user 2 with touch_port 1, user 1 with 2 or off). */
static SDL_JoystickID the_pad(void) { return gamepad ? SDL_GetGamepadID(gamepad) : 0; }

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    char ini[256];
    snprintf(ini, sizeof ini, "%s/basara.ini", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    FILE *f = fopen(ini, "w");
    if (!f) { perror(ini); return 1; }
    fputs("port.2=Bravo\n", f);
    fclose(f);
    setenv("BB_CONFIG", ini, 1);
    setenv("B4S_TOUCH_PORT", "1", 1);
    setenv("B4S_PAD_STATS", "0", 1);
    setenv("BB_PAD_DEBUG", "0", 1);
    if (pad_init() || pad_open(1, 0, 0, NULL) != 1) { printf("FAIL: scePadInit/scePadOpen\n"); return 1; }

    printf("--- A. B4S_TOUCH_PORT=1: touch -> user 1, gamepad -> user 2\n");
    rd(1);
    check("touch_port 1 in force from the first read", touch_port == 1);
    check("no pad: user 2 is not there", present_after_reads(2, 0));
    FakePad *alpha = plug(11, "Alpha pad");
    check("a pad connected: user 2 logs in", present_after_reads(2, 1));
    check("  user 2's pad is Alpha", the_pad() == 11);
    if (pad_open(2, 0, 0, NULL) != 2) check("scePadOpen(user 2)", 0);
    alpha->buttons[SDL_GAMEPAD_BUTTON_SOUTH] = true;
    expect("Alpha holds Cross", 1, 0);
    expect("  ", 2, BTN_CROSS);
    runtime_pad_set_touch(BTN_CIRCLE, -1, -1, -1, -1);
    expect("touch holds Circle too", 1, BTN_CIRCLE);
    expect("  ", 2, BTN_CROSS);
    runtime_pad_set_touch(0, -1, -1, -1, -1);
    alpha->buttons[SDL_GAMEPAD_BUTTON_SOUTH] = false;
    expect("both let go", 1, 0);
    expect("  ", 2, 0);
    runtime_pad_set_touch(BTN_SQUARE, -1, -1, -1, -1); ms(40);
    runtime_pad_set_touch(0, -1, -1, -1, -1); ms(20);
    expect("a touch tap between two reads is latched for user 1", 1, BTN_SQUARE);
    expect("  then its release", 1, 0);
    pad_button_event(11, SDL_GAMEPAD_BUTTON_EAST, true); ms(40);
    pad_button_event(11, SDL_GAMEPAD_BUTTON_EAST, false); ms(20);
    expect("an Alpha tap between two reads is not user 1's", 1, 0);
    joy_press(11); /* Alpha has been pressed: a second pad plays nobody now */
    FakePad *bravo = plug(12, "Bravo pad");
    bravo->buttons[SDL_GAMEPAD_BUTTON_NORTH] = true;
    joy_press(12);
    ms(300);
    expect("Bravo (named port.2=) pressed: nobody", 1, 0);
    expect("  ", 2, 0);
    check("  user 2's pad is still Alpha", the_pad() == 11);
    bravo->buttons[SDL_GAMEPAD_BUTTON_NORTH] = false;
    pad_vibration(1, (const uint8_t[]){200, 200});
    pad_vibration(2, (const uint8_t[]){200, 200});
    check("the buzz of user 1 goes nowhere, user 2's to Alpha", alpha->rumbles == 1 && bravo->rumbles == 0);
    alpha->buttons[SDL_GAMEPAD_BUTTON_BACK] = true; /* Back/Select = the touchpad */
    rd(2);
    ms(5);
    PadData d = rd(2);
    check("user 2's touchpad (Back) has a touch point with an id", (d.buttons & BTN_TOUCHPAD) && d.touch_count == 1 &&
          d.touches[0].id != 0 && d.touch_held_time > 0);
    alpha->buttons[SDL_GAMEPAD_BUTTON_BACK] = false;

    printf("--- B. set to 2 while playing: gamepad -> user 1, touch -> user 2\n");
    runtime_pad_set_touch_port(2);
    alpha->buttons[SDL_GAMEPAD_BUTTON_SOUTH] = true;
    runtime_pad_set_touch(BTN_CIRCLE, -1, -1, -1, -1);
    expect("Alpha holds Cross, touch Circle", 1, BTN_CROSS);
    expect("  ", 2, BTN_CIRCLE);
    runtime_pad_set_touch(0, -1, -1, -1, -1);
    alpha->buttons[SDL_GAMEPAD_BUTTON_SOUTH] = false;
    runtime_pad_set_touch(BTN_TOUCHPAD, -1, -1, -1, -1);
    d = rd(2);
    check("user 2's on-screen TOUCHPAD has a touch point with an id", (d.buttons & BTN_TOUCHPAD) && d.touch_count == 1 &&
          d.touches[0].id != 0);
    runtime_pad_set_touch(0, -1, -1, -1, -1);
    expect("  let go", 1, 0);
    check("user 2 (touch) is there", present_after_reads(2, 1));
    alpha->connected = false;
    rd(1);
    check("Alpha gone: Bravo (port.2= ignored in the mode) plays user 1", the_pad() == 12);
    alpha->connected = true;

    printf("--- C. off while playing: as before the mode\n");
    runtime_pad_set_touch_port(0);
    alpha->buttons[SDL_GAMEPAD_BUTTON_SOUTH] = true;
    runtime_pad_set_touch(BTN_CIRCLE, -1, -1, -1, -1);
    expect("Bravo back to port.2=; Alpha's Cross and touch's Circle are user 1's", 1, BTN_CROSS | BTN_CIRCLE);
    runtime_pad_set_touch(0, -1, -1, -1, -1);
    alpha->buttons[SDL_GAMEPAD_BUTTON_SOUTH] = false;
    ms(300);
    check("port.2=Bravo: user 2 logs in", present_after_reads(2, 1));
    bravo->buttons[SDL_GAMEPAD_BUTTON_NORTH] = true;
    expect("Bravo holds Triangle", 2, BTN_TRIANGLE);
    expect("  not user 1's", 1, 0);
    bravo->buttons[SDL_GAMEPAD_BUTTON_NORTH] = false;

    printf("--- D. 1 again, a new pad: the one pressed first keeps user 2\n");
    runtime_pad_set_touch_port(1);
    alpha->connected = false;
    ms(300);
    rd(1);
    check("Alpha gone: Bravo, never pressed since, plays user 2", the_pad() == 12);
    FakePad *charlie = plug(13, "Charlie pad");
    joy_press(13);
    rd(1);
    check("Charlie pressed while Bravo had no press: Charlie plays user 2", the_pad() == 13);
    joy_press(13);
    joy_press(12);
    rd(1);
    check("Bravo pressed after Charlie: Charlie keeps user 2", the_pad() == 13);
    charlie->buttons[SDL_GAMEPAD_BUTTON_WEST] = true;
    expect("Charlie holds Square", 2, BTN_SQUARE);
    expect("  not user 1's", 1, 0);
    charlie->buttons[SDL_GAMEPAD_BUTTON_WEST] = false;

    runtime_pad_report();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
