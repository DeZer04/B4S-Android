/* libScePad on SDL3 gamepads and the keyboard. SDL events are pumped by the window thread
 * (gpu/shim/window.cpp); here state is only sampled.
 *
 * Keyboard layout (also with a gamepad connected: both drive the game):
 *   WASD left stick, arrow keys right stick, Space Cross, LShift Circle,
 *   E Square, Q Triangle, 1 L1, 3 R1, R L2, F R2, Z L3, C R3,
 *   Enter Options, Tab left touchpad, Backspace right touchpad,
 *   IJKL d-pad (I up, K down, J left, L right).
 *
 * Stick neutral and travel: SDL exposes no way to read a pad's calibration
 * and some clones report a biased neutral (a Switch-style pad was seen returning both sticks at a
 * constant ~ +/-16380) and use only part of SDL's -32768..32767 span. The neutral of each axis is
 * taken from a quiet window after the pad opens (SDL returns zero until the first report arrives,
 * so those samples are skipped) and subtracted when all four axes are biased; otherwise (a genuine
 * pad, perhaps opened with a stick held) the neutral is 0. A biased axis is scaled by its own
 * travel, refined by the largest push seen per direction. The stick is then converted as shadPS4
 * does, with an inner/outer dead zone (BB_PAD_DEADZONE, default 5; BB_PAD_DEADZONE_OUTER, default
 * 127). BB_PAD_CENTER=lx,ly,rx,ry overrides the neutral, BB_PAD_CENTER_CAL=0 disables the
 * measurement. The engine keeps one calibration per controller port (split screen). */
#define _GNU_SOURCE
#include "runtime.h"
#include "gpu/bbgpu.h"
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <SDL3/SDL.h>
#include <sys/stat.h>
#include "pad_automap.h" /* B4S, 2026-12-10 (agent GAMEPAD): mappings for the Android pads SDL has none for */
#ifdef _WIN32
#define strcasestr SDL_strcasestr /* not in the MinGW C library */
#include "log.h"
#endif

#define ERR_INVALID_ARG ((int32_t)0x80920001)
#define ERR_INVALID_HANDLE ((int32_t)0x80920003)
#define ERR_ALREADY_OPENED ((int32_t)0x80920004)
#define ERR_NOT_INITIALIZED ((int32_t)0x80920005)
#define PAD_HANDLE 1

enum {
    BTN_L3=0x2, BTN_R3=0x4, BTN_OPTIONS=0x8, BTN_UP=0x10, BTN_RIGHT=0x20, BTN_DOWN=0x40, BTN_LEFT=0x80,
    BTN_L2=0x100, BTN_R2=0x200, BTN_L1=0x400, BTN_R1=0x800, BTN_TRIANGLE=0x1000, BTN_CIRCLE=0x2000,
    BTN_CROSS=0x4000, BTN_SQUARE=0x8000, BTN_TOUCHPAD=0x100000,
};
typedef struct { uint16_t x, y; uint8_t id, reserve[3]; } PadTouch;
typedef struct {
    uint32_t buttons;
    uint8_t left_x, left_y, right_x, right_y;
    uint8_t l2, r2, analog_padding[2];
    float orientation[4], acceleration[3], angular_velocity[3];
    uint8_t touch_count, touch_reserve[3];
    uint32_t touch_held_time;
    PadTouch touches[2];
    uint8_t connected, pad0[3];
    uint64_t timestamp;
    uint8_t extension[16];
    uint8_t connected_count, reserve[2], unique_length, unique[12];
} PadData;
typedef struct {
    float pixel_density; uint16_t resolution_x, resolution_y;
    uint8_t dead_zone_left, dead_zone_right, connection_type, connected_count;
    uint8_t connected, pad[3];
    int32_t device_class;
    uint8_t reserve[8];
} ControllerInfo;
_Static_assert(sizeof(PadData)==120,"OrbisPadData layout");
_Static_assert(sizeof(PadTouch)==8,"OrbisPadTouch layout");
_Static_assert(__builtin_offsetof(PadData,touches)==60,"OrbisPadData touch offset");
_Static_assert(__builtin_offsetof(PadData,timestamp)==80,"OrbisPadData timestamp offset");
_Static_assert(sizeof(ControllerInfo)==28,"OrbisPadControllerInformation layout");

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int initialized, opened, sdl_ready;

/* B4S, 2026-12-10 (agent INPUTLAT, b4s/input_latency.h; docs/research/input-latency-2026-12-10.md): the read ->
 * screen latency per frame ("Input latency:" line) and B4S_INPUT_JIT. Weak: the host tests build this file alone. */
int64_t b4s_lat_read_begin(void) __attribute__((weak));
void b4s_lat_note_read(int64_t read_ns, const int64_t *press_event_ns, int presses) __attribute__((weak));
int64_t b4s_lat_take_event_time(int64_t now_ns) __attribute__((weak));
void b4s_lat_exit_report(void) __attribute__((weak));
static SDL_Gamepad *gamepad;
/* Controller ports 2..4 for split screen: the gamepad named in basara.ini (port.N=), opened while
 * connected; the game sees user N logged in while the port has its gamepad. Port 1 is `gamepad`.
 * v1.8 auto-join: a port without a port.N= binding claims the first connected gamepad no one
 * else holds as soon as input is seen on it (guests join by pressing buttons); the claim is what
 * reports user N as logged in, so it must happen before the game opens that user's pad. The pad
 * is released when the port closes or the pad is unplugged. Pads known to be virtual (vJoy and
 * similar) are ignored. Set BB_PAD_DEBUG=0 to silence the [PAD_DEBUG] stderr trace. */
#define PORTS 4
typedef struct { char want[64]; SDL_Gamepad *pad; int opened, present;
                 int joining; uint64_t last_try; } Port;
static Port ports[PORTS]; /* ports[0].want overrides BB_GAMEPAD for port 1 */
static unsigned pad_rescan_attempts; /* misses in a row looking for a bound controller (current_gamepad) */
static struct timespec config_mtime; static uint64_t config_checked;
/* B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" (Pengaturan › Kontrol and the in-game menu's Kontrol; GameActivity
 * passes B4S_TOUCH_PORT at the start, runtime_pad_set_touch_port while playing). 0, the default: every port as described
 * here, the on-screen controls adding to user 1's pad. 1 or 2: the user the on-screen controls play alone; port 1's
 * gamepad (current_gamepad: the chosen one, port.1= or BB_GAMEPAD, else the first connected, which a pad pressed while it
 * had no press takes over) plays the other user alone, so a pad never takes user 1 from the touch player. The keyboard, the pad file and the replay
 * stay with user 1. Ports 2..4's own pads (port.N=, auto-join) are not used: a second gamepad plays nobody. The UI
 * thread sets touch_port_set; current_gamepad puts it in force under lock (touch_port_apply). Host test:
 * tools/bench/pad_route_test.sh. */
static _Atomic int touch_port_set=-1; /* -1: B4S_TOUCH_PORT not read yet (pad_flags_read) */
static _Atomic int touch_port_live;   /* set by runtime_pad_set_touch_port, for the log */
static int touch_port;                /* in force, under lock */
static int touch_port_wanted(void) {
    const int t=atomic_load_explicit(&touch_port_set,memory_order_relaxed);
    return t>0 ? t : 0;
}

static const char *get_config_path(void) {
    const char *path = getenv("BB_CONFIG");
    if (path && path[0]) return path;
    struct stat st;
    if (stat("basara.ini", &st) == 0) return "basara.ini";
    return "basara.ini";
}

static void load_ports(void) {
    const char *path = get_config_path();
    FILE *f = path ? fopen(path, "r") : NULL;
    char fresh[PORTS][64]; memset(fresh,0,sizeof fresh);
    if (f) {
        char line[512];
        while (fgets(line,sizeof line,f)) {
            if (strncmp(line,"port.",5) || line[5]<'1' || line[5]>'4' || line[6]!='=') continue;
            char *v=line+7; v[strcspn(v,"\r\n")]=0;
            while (*v==' ' || *v=='\t') ++v;
            snprintf(fresh[line[5]-'1'],sizeof fresh[0],"%.63s",v);
        }
        fclose(f);
    }
    for (int p=0;p<PORTS;++p) {
        if (strcmp(fresh[p],ports[p].want)) {
            pad_rescan_attempts=0; /* a new binding is looked for afresh */
            snprintf(ports[p].want,sizeof ports[p].want,"%.63s",fresh[p]);
            if (p) { ports[p].joining=0;
                if (ports[p].pad) { SDL_CloseGamepad(ports[p].pad); ports[p].pad=NULL; } }
            if (p) printf("Runtime: controller port %d -> %s\n",p+1,fresh[p][0] ? fresh[p] : "(none)");
        }
    }
}
/* basara.ini re-read when it changes (the in-game menu writes it); called under lock. */
static void refresh_ports(uint64_t now) {
    if (now-config_checked<1000000) return;
    config_checked=now;
    const char *path = get_config_path();
    struct stat st;
    if (!path || stat(path,&st)) return;
#ifdef _WIN32
    /* No nanoseconds in the CRT's stat: the size tells two writes within a second apart. */
    if (st.st_mtime==config_mtime.tv_sec && (long)st.st_size==config_mtime.tv_nsec) return;
    config_mtime.tv_sec=st.st_mtime; config_mtime.tv_nsec=(long)st.st_size;
#else
    if (st.st_mtim.tv_sec==config_mtime.tv_sec && st.st_mtim.tv_nsec==config_mtime.tv_nsec) return;
    config_mtime=st.st_mtim;
#endif
    load_ports();
}
/* 1 when the gamepad id is claimed by a port other than `except` (ports 2..4 with a name). */
static int is_preferred(SDL_JoystickID id, const char *want);
static uint64_t now_us(void);
static int gamepad_active(SDL_Gamepad *g);
static void pad_watch_track(SDL_Gamepad *g); /* B4S: the event watch follows port 1's gamepad (input-path.md) */
/* The SDL device id is already held by port 1 or another port's pad. */
static int claimed_by_other_port(SDL_JoystickID id, int except) {
    if (touch_port) return 0; /* B4S, 2026-12-11: "2 pemain": port.N= names no pad for ports 2..4 */
    for (int p=1;p<PORTS;++p) if (p!=except && ports[p].want[0] && is_preferred(id,ports[p].want)) return 1;
    return 0;
}
static int claimed_pad(SDL_JoystickID id, int except) {
    if (gamepad && SDL_GetGamepadID(gamepad)==id) return 1;
    for (int p=1;p<PORTS;++p) if (p!=except && ports[p].pad && SDL_GetGamepadID(ports[p].pad)==id) return 1;
    return 0;
}
/* Sticks held by a port (port 1 included), for the scan trace. */
static int claimed_pad_count(void) {
    int count=gamepad ? 1 : 0;
    for (int p=1;p<PORTS;++p) if (ports[p].pad) ++count;
    return count;
}
/* [PAD_DEBUG] trace on stderr, next to the game's console output. On by default so a "Player 2
 * does not join" report shows the enumerated instance ids; BB_PAD_DEBUG=0 turns it off. */
static int pad_debug=-1;
static int pad_debug_on(void) {
    if (pad_debug<0) {
        const char *v=getenv("BB_PAD_DEBUG");
        pad_debug=!(v && *v=='0');
    }
    return pad_debug;
}
#define PAD_DEBUG(...) do { if (pad_debug_on()) { fprintf(stderr,"[PAD_DEBUG] " __VA_ARGS__); fflush(stderr); } } while (0)
/* Software controllers (vJoy, ViGEm/XOutput and the like) show up as real HID gamepads; they
 * never carry a player's input and used to be claimed by a port. SDL's own virtual joysticks
 * (the pad tests) are not filtered: their names do not match these markers. */
static int pad_name_is_virtual(const char *name) {
    static const char *const markers[]={"vjoy","virtual","vigem","xoutput"};
    if (!name) return 0;
    for (size_t i=0;i<sizeof(markers)/sizeof(*markers);++i) if (strcasestr(name,markers[i])) return 1;
    return 0;
}
/* The device name; SDL_GetGamepadNameForID can report another virtual pad's mapping name, while
 * the joystick name is per instance. */
static const char *pad_name(SDL_JoystickID id) {
    const char *name=SDL_GetJoystickNameForID(id);
    if (!name || !*name) name=SDL_GetGamepadNameForID(id);
    return name && *name ? name : "(unnamed)";
}
static const char *pad_name_of(SDL_Gamepad *g) { return pad_name(SDL_GetGamepadID(g)); }
static int pad_id_is_usable(SDL_JoystickID id) {
    return !pad_name_is_virtual(SDL_GetJoystickNameForID(id));
}

/* Per-port stick calibration (the functions follow the axis helpers below). */
typedef struct PadCal {
    int have_center, started, quiet_count;
    int center[4], prev[4];
    int base[4];                       /* 0: normal pad; else |neutral| of a biased axis */
    int max[4][2];                     /* largest push seen per direction on a biased axis */
    uint64_t since;
} PadCal;
static PadCal cals[PORTS];             /* cals[0]: port 1 (`gamepad`), cals[p]: ports[p].pad */
static void cal_reset(PadCal *c);
/* The gamepad of port p (1..3): its named controller while connected (v1.8, else the port
 * keeps none), or the first idle gamepad a player pressed a button on (auto-join). */
static SDL_Gamepad *port_gamepad(int p) {
    Port *port=&ports[p];
    if (touch_port) return NULL; /* B4S, 2026-12-11: "2 pemain": no pad of its own (touch_port_apply let it go) */
    if (port->pad && !SDL_GamepadConnected(port->pad)) {
        SDL_CloseGamepad(port->pad); port->pad=NULL; port->joining=0;
    }
    if (port->pad) return port->pad;
    const uint64_t now=now_us();
    if (now-port->last_try<250000) return NULL;
    port->last_try=now;

    int count=0;
    SDL_JoystickID *ids=SDL_GetGamepads(&count);
    /* Every scan is walked by SDL's instance id (SDL_JoystickID), never by a 0,1,2,3 index:
     * the index changes when pads connect or disconnect, the instance id does not. */
    /* Scan trace: only while the gamepad count says at least one pad is still free, so a normal
     * one-controller session stays quiet. The summary is what shows a second pad that was not
     * claimed (wrong name filtered as virtual, not sending input, or held by another port). */
    int free_pads=0;
    for (int i=0; ids && i<count; ++i)
        if (!claimed_pad(ids[i],p) && pad_id_is_usable(ids[i])) ++free_pads;
    static uint64_t last_scan_log;
    if (free_pads && pad_debug_on() && now-last_scan_log>=2000000) {
        last_scan_log=now;
        PAD_DEBUG("Scanning %d gamepads for Player %d. Claimed slots: %d\n",count,p+1,claimed_pad_count());
        for (int i=0; ids && i<count; ++i) {
            const char *state=claimed_pad(ids[i],p) ? "claimed"
                            : !pad_id_is_usable(ids[i]) ? "virtual, ignored" : "available";
            PAD_DEBUG("  instance %d \"%s\": %s\n",(int)ids[i],pad_name(ids[i]),state);
        }
    }

    if (port->want[0]) { /* a basara.ini port.N= binding pins this user's controller */
        for (int i=0; ids && i<count && !port->pad; ++i) {
            if (!pad_id_is_usable(ids[i])) continue;
            if (!is_preferred(ids[i],port->want)) continue;
            if (gamepad && SDL_GetGamepadID(gamepad)==ids[i]) continue; /* port 1 has it */
            if (claimed_by_other_port(ids[i],p)) continue;
            port->pad=SDL_OpenGamepad(ids[i]);
            if (!port->pad) {
                PAD_DEBUG("Could not open instance %d \"%s\": %s\n",(int)ids[i],
                          pad_name(ids[i]),
                          SDL_GetError());
                continue;
            }
            cal_reset(&cals[p]);
            PAD_DEBUG("Opened pad: %s (Instance ID: %d)\n",pad_name_of(port->pad),(int)ids[i]);
            printf("Runtime: controller port %d: %s connected\n",p+1,pad_name_of(port->pad));
        }
        SDL_free(ids);
        return port->pad;
    }

    /* v1.8 auto-join: every 250 ms, claim the first connected gamepad no one else holds that
     * has input right now, so the players pick their pads by pressing buttons. This runs even
     * before the game opens user p+1: the claim itself is what makes the port report a user
     * login, and the game opens the pad once it sees that login. Gating this on port->opened
     * was a deadlock (the game waited for user 2, user 2 waited for the game to open it). */
    for (int i=0; ids && i<count; ++i) {
        if (claimed_pad(ids[i],p)) continue;
        if (!pad_id_is_usable(ids[i])) continue;
        SDL_Gamepad *probe=SDL_OpenGamepad(ids[i]);
        if (!probe) continue;
        if (gamepad_active(probe)) {
            port->pad=probe; port->joining=1;
            cal_reset(&cals[p]); /* a newly joined pad has its own neutral */
            PAD_DEBUG("Opened pad: %s (Instance ID: %d)\n",pad_name_of(port->pad),(int)ids[i]);
            printf("Runtime: controller port %d: %s auto-joined (Player %d)\n",
                   p+1,pad_name_of(port->pad),p+1);
            break;
        }
        SDL_CloseGamepad(probe);
    }
    SDL_free(ids);
    return port->pad;
}
/* Logins/logouts of users 2..4 follow their port's gamepad; called under lock once a second. */
/* Weak: tests/test_pad.c links this module without runtime_services.c. */
__attribute__((weak)) void runtime_services_user_change(int user, int login);
static int s_pending_change_user[PORTS];
static int s_pending_change_login[PORTS];
static int s_pending_change_count = 0;

static void update_port_presence(void) {
    for (int p=1;p<PORTS;++p) {
        /* B4S, 2026-12-11: "2 pemain": user 2 is the on-screen controls (always there) or port 1's gamepad; 3 and 4 none */
        const int present=touch_port ? p==1 && (touch_port==2 || gamepad) : port_gamepad(p)!=NULL;
        if (present!=ports[p].present) {
            ports[p].present=present;
            if (s_pending_change_count < PORTS) {
                s_pending_change_user[s_pending_change_count] = p + 1;
                s_pending_change_login[s_pending_change_count] = present;
                s_pending_change_count++;
            }
        }
    }
}

static void flush_port_notifications(void) {
    int count = 0;
    int users[PORTS], logins[PORTS];
    pthread_mutex_lock(&lock);
    if (s_pending_change_count > 0) {
        count = s_pending_change_count;
        memcpy(users, s_pending_change_user, (size_t)count * sizeof(int));
        memcpy(logins, s_pending_change_login, (size_t)count * sizeof(int));
        s_pending_change_count = 0;
    }
    pthread_mutex_unlock(&lock);
    for (int i = 0; i < count; ++i) {
        if (runtime_services_user_change) runtime_services_user_change(users[i], logins[i]);
    }
}
int runtime_pad_user_present(int user) {
    if (user==1) return 1;
    if (user<2 || user>PORTS) return 0;
    pthread_mutex_lock(&lock);
    const int present=ports[user-1].present;
    pthread_mutex_unlock(&lock);
    return present;
}
static size_t reads;
static uint8_t connected_count;

static uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000u+(uint64_t)t.tv_nsec/1000u; }
/* Per-port stick calibration (see the file header). */
#define PAD_CAL_QUIET 512              /* an axis is quiet when it moved no more than this */
#define PAD_CAL_QUIET_SAMPLES 8
#define PAD_CAL_TIMEOUT_US 3000000u    /* after this, an all-zero reading is accepted as the neutral */
#define PAD_CAL_BIAS 8192              /* |neutral| past this: a biased neutral and a reduced travel */
#define PAD_CAL_REFINE 90              /* % of the base travel a push must reach to count as the full scale */
static int cal_enabled=-1, pad_deadzone=-1, pad_deadzone_outer=-1, cal_manual, cal_manual_center[4];
static void cal_load(void) {
    static int loaded;
    if (loaded) return;
    loaded=1;
    const char *v=getenv("BB_PAD_CENTER_CAL"); cal_enabled=!(v && *v=='0');
    /* Inner/outer dead zone, as shadPS4's analog_deadzone: [inner, outer] maps linearly to the
     * full deflection, so an axis with a reduced travel (outer below 127) reaches full. */
    v=getenv("BB_PAD_DEADZONE"); pad_deadzone=v && *v ? atoi(v) : 5;
    if (pad_deadzone<0) pad_deadzone=0; else if (pad_deadzone>126) pad_deadzone=126;
    v=getenv("BB_PAD_DEADZONE_OUTER"); pad_deadzone_outer=v && *v ? atoi(v) : 127;
    if (pad_deadzone_outer<=pad_deadzone) pad_deadzone_outer=pad_deadzone<127 ? pad_deadzone+1 : 127;
    v=getenv("BB_PAD_CENTER");
    if (v && *v && sscanf(v,"%d,%d,%d,%d",&cal_manual_center[0],&cal_manual_center[1],
                          &cal_manual_center[2],&cal_manual_center[3])==4) {
        cal_manual=1;
        printf("Runtime: pad center (BB_PAD_CENTER): lx=%d ly=%d rx=%d ry=%d\n",
               cal_manual_center[0],cal_manual_center[1],cal_manual_center[2],cal_manual_center[3]);
    }
}
static void cal_set_base(PadCal *c) {
    int biased=0;
    for (int i=0;i<4;++i) {
        const int a=abs(c->center[i]);
        c->base[i]=a>=PAD_CAL_BIAS ? a : 0;   /* a biased axis spans one half of the int16 range */
        c->max[i][0]=c->max[i][1]=0;
        biased|=c->base[i]!=0;
    }
    if (biased)
        printf("Runtime: pad travel (biased neutral, per-axis scaling): lx=%d ly=%d rx=%d ry=%d\n",
               c->base[0]?c->base[0]:32768,c->base[1]?c->base[1]:32768,
               c->base[2]?c->base[2]:32768,c->base[3]?c->base[3]:32768);
}
/* Full-scale travel of one direction. A biased axis starts from its neutral's magnitude and is
 * refined by the largest push seen (once that push is close to the base travel). */
static int cal_travel(const PadCal *c,int axis,int dir) {
    const int base=c->base[axis] ? c->base[axis] : 32768;
    return c->base[axis] && c->max[axis][dir]*100>=base*PAD_CAL_REFINE ? c->max[axis][dir] : base;
}
/* A newly opened pad has its own neutral. */
static void cal_reset(PadCal *c) {
    cal_load();
    memset(c,0,sizeof *c);
    if (cal_manual) { memcpy(c->center,cal_manual_center,sizeof c->center); c->have_center=1; }
    else if (!cal_enabled) c->have_center=1;
    if (c->have_center) cal_set_base(c);
}
/* The value each axis holds while the sticks are untouched (SDL's pre-report zeros are skipped);
 * once it is known, the largest push seen per direction on a biased axis (see cal_travel). */
static void cal_sample(PadCal *c,const int16_t raw[4]) {
    if (c->have_center) {
        for (int i=0;i<4;++i) {
            if (!c->base[i]) continue;
            const int d=raw[i]-c->center[i], dir=d>=0, travel=dir ? d : -d;
            if (travel>c->max[i][dir]) c->max[i][dir]=travel;
        }
        return;
    }
    int allzero=1; for (int i=0;i<4;++i) if (raw[i]) allzero=0;
    int quiet=1; for (int i=0;i<4;++i) if (c->started && abs(raw[i]-c->prev[i])>PAD_CAL_QUIET) quiet=0;
    const uint64_t now=now_us();
    if (!c->started) { c->started=1; c->since=now; }
    if (allzero && now-c->since<PAD_CAL_TIMEOUT_US) quiet=0;
    if (quiet) {
        if (++c->quiet_count>=PAD_CAL_QUIET_SAMPLES) {
            /* Only the clone pattern (all four axes biased) is taken as the neutral: a genuine pad
             * opened with a stick held steady would otherwise keep that push as its neutral. */
            int biased=0;
            for (int i=0;i<4;++i) biased+=abs(raw[i])>=PAD_CAL_BIAS;
            for (int i=0;i<4;++i) c->center[i]=biased==4 ? raw[i] : 0;
            c->have_center=1;
            if (biased==4)
                printf("Runtime: pad neutral: lx=%d ly=%d rx=%d ry=%d\n",c->center[0],c->center[1],c->center[2],c->center[3]);
            else if (biased)
                printf("Runtime: pad neutral 0 (%d of 4 axes off-center at open: a stick held, not a biased pad)\n",biased);
            cal_set_base(c);
        }
    } else c->quiet_count=0;
    for (int i=0;i<4;++i) c->prev[i]=raw[i];
}
/* One stick axis in the PS4 0..255 scale: neutral subtracted, the axis' own travel read as
 * -128..127, then the inner/outer dead zone mapped to the full deflection, as shadPS4 does. */
static uint8_t stick_axis(const PadCal *c,int axis,int16_t raw) {
    const int d=raw-c->center[axis];
    const int travel=cal_travel(c,axis,d>=0 ? 1 : 0);
    int v=travel>0 ? (int)((long long)d*128/travel) : 0;
    if (v>127) v=127; else if (v<-128) v=-128;
    const int mag=abs(v);
    if (mag<=pad_deadzone || pad_deadzone>=pad_deadzone_outer) v=0;
    else {
        int scaled=(int)(128.0*(mag-pad_deadzone)/(float)(pad_deadzone_outer-pad_deadzone));
        if (scaled>128) scaled=128;
        v = v>=0 ? scaled : -scaled;
    }
    int x=v+128;
    return (uint8_t)(x<0 ? 0 : x>255 ? 255 : x);
}
static uint8_t trigger(int16_t v) { int x=v>>7; return (uint8_t)(x<0 ? 0 : x>255 ? 255 : x); }
static uint16_t touch_axis(float v, int max) {
    return (uint16_t)(v<=0.0f ? 0 : v>=1.0f ? max : (int)(v*max+0.5f));
}
static void touch_click(PadData *d, int right) {
    d->buttons|=BTN_TOUCHPAD;
    d->touch_count=1;
    d->touches[0]=(PadTouch){.x=right ? 1440 : 480,.y=471,.id=0};
    memset(&d->touches[1], 0, sizeof(PadTouch));
}

/* BB_GAMEPAD (the launcher's controller choice): its SDL GUID, or part of its name. Issue #15:
 * wheels and other controllers connected for good came first. */
static const char *preferred_gamepad(void) {
    static const char *want; static int read;
    if (!read) { want=getenv("BB_GAMEPAD"); if (want && !*want) want=NULL; read=1; }
    return ports[0].want[0] ? ports[0].want : want;
}
static int is_preferred(SDL_JoystickID id, const char *want) {
    char guid[33];
    SDL_GUIDToString(SDL_GetGamepadGUIDForID(id),guid,sizeof guid);
    const char *name=pad_name(id);
    return !strcasecmp(guid,want) || (name && strcasestr(name,want));
}
/* Any button, trigger or stick input on a gamepad right now. */
static int gamepad_active(SDL_Gamepad *g) {
    for (int b=0;b<SDL_GAMEPAD_BUTTON_COUNT;++b) if (SDL_GetGamepadButton(g,(SDL_GamepadButton)b)) return 1;
    static const SDL_GamepadAxis axes[]={SDL_GAMEPAD_AXIS_LEFTX,SDL_GAMEPAD_AXIS_LEFTY,SDL_GAMEPAD_AXIS_RIGHTX,SDL_GAMEPAD_AXIS_RIGHTY};
    for (size_t a=0;a<sizeof(axes)/sizeof(*axes);++a) { int v=SDL_GetGamepadAxis(g,axes[a]); if (v>12000 || v<-12000) return 1; }
    return SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFT_TRIGGER)>8000 || SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)>8000;
}
/* B4S, 2026-12-10 (agent GAMEPAD, docs/research/gamepad-otg-2026-12-10.md): every joystick SDL reports is opened as soon
 * as it is seen and logged once ("Runtime: controller connected: <name> (vendor, product; buttons, axes, hats): <what makes
 * it a gamepad>", and "controller disconnected" when it goes):
 *  - opened at once: SDL's Android driver turns the keys of a joystick nobody opened into keyboard keys (Android_OnPadDown:
 *    A -> Return, B and Back -> Escape, Start -> Menu, the D-pad -> the arrows), which the keyboard defaults read as
 *    OPTIONS and the right stick (testers' logs: "keyboard 3" presses as an Xbox pad connected). The window thread hands
 *    SDL's JOYSTICK_ADDED and _REMOVED events over (runtime_pad_sdl_event), so a pad is opened within one pump of SDL
 *    seeing it, also while the game loads and reads no pad; the game's reads scan too (joy_scan, every 250 ms);
 *  - on Android, a pad SDL maps badly or not at all gets B4S's mapping (pad_automap.h): a generic USB pad whose buttons
 *    Android only numbers (BUTTON_1..16) was a plain joystick SDL never listed as a gamepad, so the runtime never used
 *    it; L2/R2 keys were not mapped. With the mapping SDL lists it as a gamepad and the scans below take it.
 * B4S_PAD_AUTOMAP=0: SDL's own mappings only (the log line still says what the pad has). Called under lock. */
#define JOY_MAX 16
typedef struct { SDL_JoystickID id; SDL_Joystick *joy; char name[64]; } Joy;
static Joy joys[JOY_MAX];
static int joy_count;
static uint64_t joy_scanned;
/* For port 1 (current_gamepad): the last other joystick a button was pressed on, and whether port 1's own pad had a
 * press since it became port 1's (both set by the event watch, pad_event_watch). */
static _Atomic SDL_JoystickID other_pressed;
static _Atomic int port1_pressed;
static void joy_added(SDL_JoystickID id) {
    Joy *j=&joys[joy_count++];
    memset(j,0,sizeof *j);
    j->id=id;
    snprintf(j->name,sizeof j->name,"%s",pad_name(id));
    const int usable=pad_id_is_usable(id);
    j->joy=usable ? SDL_OpenJoystick(id) : NULL;
    const int buttons=j->joy ? SDL_GetNumJoystickButtons(j->joy) : -1, axes=j->joy ? SDL_GetNumJoystickAxes(j->joy) : -1;
    const int hats=j->joy ? SDL_GetNumJoystickHats(j->joy) : -1;
    const SDL_GUID guid=SDL_GetJoystickGUIDForID(id);
    char *before=SDL_GetGamepadMappingForID(id); /* NULL: SDL has no mapping (on Android it makes its own here) */
    char mapname[64], note[256];
    pad_automap_name(before,mapname,sizeof mapname);
    if (!usable) snprintf(note,sizeof note,"not used (a virtual controller)");
    else if (!j->joy) snprintf(note,sizeof note,"could not be opened (%s)",SDL_GetError());
    else if (before && strcmp(mapname,"*")) snprintf(note,sizeof note,"gamepad, mapped by SDL's controller database");
    else if (before) snprintf(note,sizeof note,"gamepad, SDL's mapping from its Android key codes");
    else snprintf(note,sizeof note,"not a gamepad: no mapping, not used");
#ifdef __ANDROID__
    static int automap=-1;
    if (automap<0) { const char *v=getenv("B4S_PAD_AUTOMAP"); automap=!(v && *v=='0'); }
    if (automap && j->joy) {
        char bindings[1024], guid_str[33], mapping[1200];
        const int kind=pad_automap_android(guid.data,buttons,axes,before,bindings,sizeof bindings);
        if (kind!=PAD_AUTOMAP_KEEP) {
            SDL_GUIDToString(guid,guid_str,sizeof guid_str);
            snprintf(mapping,sizeof mapping,"%s,*,%s",guid_str,bindings);
            if (SDL_AddGamepadMapping(mapping)<0) {
                const size_t n=strlen(note);
                snprintf(note+n,sizeof note-n,"; B4S's mapping refused by SDL: %s",SDL_GetError());
            } else if (kind==PAD_AUTOMAP_TRIGGERS) {
                snprintf(note,sizeof note,"gamepad, SDL's mapping from its Android key codes with L2/R2 as buttons (B4S)");
            } else if (kind==PAD_AUTOMAP_NUMBERED) {
                snprintf(note,sizeof note,"gamepad, B4S's mapping for numbered buttons: 1 triangle, 2 circle, 3 cross, "
                         "4 square, 5 L1, 6 R1, 7 L2, 8 R2, 9 TOUCHPAD, 10 OPTIONS, 11 L3, 12 R3 (Tombol gamepad changes them)");
            } else {
                snprintf(note,sizeof note,"gamepad, B4S's mapping for every key bit set: the standard and the numbered "
                         "buttons both");
            }
            PAD_DEBUG("B4S mapping for \"%s\": %s\n",j->name,mapping);
        }
    }
#endif
    if (before) SDL_free(before);
    /* Which SDL driver has it: on Android an input device of Android's (its kernel driver, Bluetooth or USB), or SDL's
     * HIDAPI (only with env.txt SDL_JOYSTICK_HIDAPI=1: a USB Xbox/PlayStation/Switch pad read by SDL itself). */
    const char *via=guid.data[14]=='h' ? "SDL HIDAPI" : guid.data[14]=='v' ? "virtual" : "SDL";
#ifdef __ANDROID__
    if (pad_automap_android_guid(guid.data)) via="Android input device";
#endif
    printf("Runtime: controller connected: %s (vendor 0x%04x, product 0x%04x; %d buttons, %d axes, %d hats; joystick %u, %s): %s\n",
           j->name,SDL_GetJoystickVendorForID(id),SDL_GetJoystickProductForID(id),buttons,axes,hats,(unsigned)id,via,note);
    LOG_INFO("pad","Controller connected: %s: %s",j->name,note);
}
static void joy_scan(int force) {
    if (!SDL_WasInit(SDL_INIT_JOYSTICK)) return;
    static int told;
    if (!told) {
        told=1;
        /* SDL 3.4.4 leaves HIDAPI off on Android (SDL_hidapijoystick_c.h SDL_HIDAPI_DEFAULT: it asks for USB access and
         * takes the device for itself): every pad is one of Android's input devices, read through its own drivers. */
#ifdef __ANDROID__
        const bool hidapi_default=false;
#else
        const bool hidapi_default=true;
#endif
        printf("Runtime: controllers: SDL's HIDAPI driver %s (%s)\n",
               SDL_GetHintBoolean(SDL_HINT_JOYSTICK_HIDAPI,hidapi_default) ? "on" : "off",
               SDL_GetHintBoolean(SDL_HINT_JOYSTICK_HIDAPI,hidapi_default)
                   ? "a USB Xbox, PlayStation or Switch pad is read by SDL itself, after asking once for USB access"
                   : "every pad through the system's own drivers; env.txt SDL_JOYSTICK_HIDAPI=1 turns it on");
    }
    const uint64_t now=now_us();
    if (!force && now-joy_scanned<250000) return;
    joy_scanned=now;
    int count=0;
    SDL_JoystickID *ids=SDL_GetJoysticks(&count);
    for (int i=0;i<joy_count;) {
        int present=0;
        for (int k=0; ids && k<count && !present; ++k) present=ids[k]==joys[i].id;
        if (present) { ++i; continue; }
        printf("Runtime: controller disconnected: %s (joystick %u)\n",joys[i].name,(unsigned)joys[i].id);
        if (joys[i].joy) SDL_CloseJoystick(joys[i].joy);
        joys[i]=joys[--joy_count];
    }
    for (int k=0; ids && k<count && joy_count<JOY_MAX; ++k) {
        int known=0;
        for (int i=0;i<joy_count && !known;++i) known=joys[i].id==ids[k];
        if (!known) joy_added(ids[k]);
    }
    SDL_free(ids);
}
/* From the window thread's event loop (gpu/shim/window.cpp), for SDL_EVENT_JOYSTICK_ADDED and _REMOVED. */
void runtime_pad_sdl_event(const SDL_Event *event) {
    if (!event || (event->type!=SDL_EVENT_JOYSTICK_ADDED && event->type!=SDL_EVENT_JOYSTICK_REMOVED)) return;
    pthread_mutex_lock(&lock);
    joy_scan(1);
    pthread_mutex_unlock(&lock);
}
/* A second player in the game: it opened user 2..4 (only after their port reported a login). */
static int second_player_opened(void) {
    for (int p=1;p<PORTS;++p) if (ports[p].opened) return 1;
    return 0;
}
static void touch_port_apply(void);  /* B4S, 2026-12-11: "2 pemain" (after the latch below, whose state it clears) */
static void touch_port_note(void);
/* The chosen gamepad, else the first while it is not connected (checked again every second, it
 * is taken as soon as it connects); the controller used last takes over (below); called under lock. */
static SDL_Gamepad *current_gamepad(void) {
    static int on_preferred; static uint64_t last_scan;
    touch_port_apply(); /* B4S, 2026-12-11: B4S_TOUCH_PORT, or the in-game menu's change, in force from this read */
    if (!sdl_ready) {
        sdl_ready = SDL_WasInit(SDL_INIT_GAMEPAD) ? 1 : SDL_InitSubSystem(SDL_INIT_GAMEPAD) ? 1 : -1;
        if (sdl_ready > 0) {
            static int mappings_loaded = 0;
            if (!mappings_loaded) {
                mappings_loaded = 1;
                if (SDL_AddGamepadMappingsFromFile("user/gamepad_mapping.txt") > 0) {
                    printf("Runtime: loaded custom gamepad mappings from user/gamepad_mapping.txt\n");
                } else if (SDL_AddGamepadMappingsFromFile("gamepad_mapping.txt") > 0) {
                    printf("Runtime: loaded custom gamepad mappings from gamepad_mapping.txt\n");
                }
            }
        }
    }
    if (sdl_ready<0) return NULL;
    joy_scan(0); /* B4S, 2026-12-10 (agent GAMEPAD): every joystick opened, mapped if needs be, logged */
    if (gamepad && !SDL_GamepadConnected(gamepad)) { SDL_CloseGamepad(gamepad); gamepad=NULL; }
    const uint64_t now=now_us();
    refresh_ports(now);
    const char *want=preferred_gamepad();
    /* In a container SDL gets no hot-plug notification (no udev), and the Steam Deck
     * sometimes shows a controller connected after launch only to a fresh enumeration. While the
     * chosen gamepad is missing, port 1 has no pad at all or a named port 2..4 is unfulfilled, the
     * gamepad subsystem is restarted every 5 s, which enumerates devices afresh (open handles are
     * dropped and reopened by the scans below); the in-game menu's "Rescan controllers" button does
     * it at once. */
    static uint64_t last_reinit; static unsigned reinits;
#define attempts pad_rescan_attempts
    /* Only ports with a controller bound to them are looked for (ports 2..4 without one are not
     * in use); port 1 always is, so it is looked for while it has no pad at all. After
     * PAD_RESCAN_ATTEMPTS misses in a row the bound controller counts as disconnected and the
     * rescans stop until the button, a binding change or a connected pad starts them again. */
    enum { PAD_RESCAN_ATTEMPTS=6 };
    int port_missing=0;
    for (int p=1;p<PORTS;++p) if (!touch_port && ports[p].want[0] && !ports[p].pad) port_missing=1; /* B4S: not in "2 pemain" */
    const int requested=bbgpu_pad_rescan_take();
    if (requested) attempts=0;
    const int rescan_due=now-last_reinit>5000000 && attempts<PAD_RESCAN_ATTEMPTS;
    if (!gamepad || requested || (port_missing && rescan_due) || (want && !on_preferred && now-last_scan>1000000)) {
        last_scan=now;
        int count=0;
        SDL_JoystickID pick=0; /* SDL instance id, 0: none (instance ids are never 0) */
        SDL_JoystickID *ids=SDL_GetGamepads(&count);
        for (int i=0; want && ids && i<count && !pick; ++i)
            if (pad_id_is_usable(ids[i]) && is_preferred(ids[i],want) &&
                !claimed_by_other_port(ids[i],0) && !claimed_pad(ids[i],0)) pick=ids[i];
        if (requested || (((want ? !pick : count==0) || port_missing) && rescan_due)) { /* the plain scan found nothing usable */
            last_reinit=now;
            /* Never call SDL_QuitSubSystem during active gameplay to prevent thread collision with SDL_PollEvent */
            if (!ids) ids=SDL_GetGamepads(&count);
            if (requested) printf("Runtime: controllers re-enumerated on request: %d found\n",count);
            else if (reinits++<3) printf("Runtime: %s; devices re-enumerated: %d found\n",want && !pick ? "chosen gamepad not seen" : "no gamepad or a port's controller missing",count);
            for (int i=0; want && ids && i<count && !pick; ++i)
                if (pad_id_is_usable(ids[i]) && is_preferred(ids[i],want) &&
                    !claimed_by_other_port(ids[i],0) && !claimed_pad(ids[i],0)) pick=ids[i];
            /* Found what was missing: attempts start over; else one more miss, the last one reported. */
            int still_missing=(want ? !pick : count==0);
            for (int p=1;p<PORTS && !still_missing;++p) if (!touch_port && ports[p].want[0] && !ports[p].pad) {
                still_missing=1;
                for (int i=0; ids && i<count; ++i) if (pad_id_is_usable(ids[i]) && is_preferred(ids[i],ports[p].want)) still_missing=0;
            }
            if (!still_missing) attempts=0;
            else if (++attempts==PAD_RESCAN_ATTEMPTS)
                printf("Runtime: a bound controller was not found in %d rescans: treated as disconnected (the in-game menu's Rescan controllers tries again)\n",PAD_RESCAN_ATTEMPTS);
        }
        if (!pick && !gamepad && ids) for (int i=0;i<count && !pick;++i)
            if (pad_id_is_usable(ids[i]) && !claimed_by_other_port(ids[i],0) && !claimed_pad(ids[i],0)) pick=ids[i];
        if (pick && (!gamepad || SDL_GetGamepadID(gamepad)!=pick)) {
            if (gamepad) SDL_CloseGamepad(gamepad);
            gamepad=SDL_OpenGamepad(pick);
            cal_reset(&cals[0]); /* a new pad has its own neutral */
            on_preferred=want && gamepad && is_preferred(pick,want);
            if (gamepad) {
                ++connected_count;
                PAD_DEBUG("Opened pad: %s (Instance ID: %d)\n",pad_name_of(gamepad),(int)pick);
                LOG_INFO("pad", "Gamepad connected: %s%s", pad_name_of(gamepad),
                         !want ? "" : on_preferred ? " (the chosen one)" : " (the chosen one is not connected)");
                printf("Runtime: gamepad connected: %s%s\n",pad_name_of(gamepad),
                       !want ? "" : on_preferred ? " (the chosen one)" : " (the chosen one is not connected)");
            }
        }
        SDL_free(ids);
    }
    /* Periodic gamepad activity check (throttled to 2 seconds to avoid excessive open/poll churn) */
    static uint64_t last_switch_scan;
    if (now-last_switch_scan>2000000) {
        last_switch_scan=now;
        static SDL_Gamepad *others[8]; static int other_count;
        int count=0;
        SDL_JoystickID *ids=SDL_GetGamepads(&count);
        for (int i=0;i<other_count;++i) {
            if (others[i] && !SDL_GamepadConnected(others[i])) {
                SDL_CloseGamepad(others[i]);
                others[i]=NULL;
            }
        }
        for (int i=0; ids && i<count; ++i) {
            if (!pad_id_is_usable(ids[i])) continue;
            if (gamepad && SDL_GetGamepadID(gamepad)==ids[i]) continue;
            if (claimed_by_other_port(ids[i],0) || claimed_pad(ids[i],0)) continue;
            int known=0;
            for (int j=0;j<other_count;++j) if (others[j] && SDL_GetGamepadID(others[j])==ids[i]) known=1;
            if (!known) {
                int slot=-1;
                for (int j=0;j<other_count;++j) if (!others[j]) { slot=j; break; }
                if (slot<0 && other_count<8) slot=other_count++;
                if (slot>=0) others[slot]=SDL_OpenGamepad(ids[i]);
            }
        }
        SDL_free(ids);
        if (!gamepad || !SDL_GamepadConnected(gamepad)) {
            for (int j=0;j<other_count;++j) {
                if (!others[j] || !gamepad_active(others[j])) continue;
                gamepad=others[j]; others[j]=NULL; on_preferred=1;
                PAD_DEBUG("Opened pad: %s (Instance ID: %d)\n",pad_name_of(gamepad),(int)SDL_GetGamepadID(gamepad));
                LOG_INFO("pad", "Gamepad switched to %s (it was used)", pad_name_of(gamepad));
                printf("Runtime: gamepad switched to %s (it was used)\n",pad_name_of(gamepad));
                break;
            }
        }
    }
    /* B4S, 2026-12-10 (agent GAMEPAD, docs/research/gamepad-otg-2026-12-10.md): port 1 goes over to the pad a button is
     * pressed on while its own pad had no press since it became port 1's (a pad connected earlier and left idle, an OTG
     * pad plugged in next to a Bluetooth one), so the pad in the player's hands drives the game. Not with a controller
     * chosen (BB_GAMEPAD, port.1=), nor once the game plays a second user: then a new pad's press is a guest joining
     * (port_gamepad's auto-join). A pad that auto-join took for a user the game has not opened is taken back first.
     * B4S, 2026-12-11 (owner): in "2 pemain" (touch_port) also with user 2 in the game: no pad joins as a guest there, and
     * this pad plays the gamepad's user, so the one pressed first keeps it and a second pad plays nobody. */
    const SDL_JoystickID pressed=atomic_exchange_explicit(&other_pressed,0,memory_order_relaxed);
    if (pressed && gamepad && !want && !atomic_load_explicit(&port1_pressed,memory_order_relaxed) &&
        SDL_GetGamepadID(gamepad)!=pressed && (touch_port || !second_player_opened()) && SDL_IsGamepad(pressed) &&
        pad_id_is_usable(pressed) && !claimed_by_other_port(pressed,0)) {
        for (int p=1;p<PORTS;++p) if (ports[p].pad && SDL_GetGamepadID(ports[p].pad)==pressed) {
            SDL_CloseGamepad(ports[p].pad); ports[p].pad=NULL; ports[p].joining=0;
        }
        SDL_Gamepad *g=SDL_OpenGamepad(pressed);
        if (g) {
            char old[64];
            snprintf(old,sizeof old,"%s",pad_name_of(gamepad));
            SDL_CloseGamepad(gamepad);
            gamepad=g; on_preferred=0;
            cal_reset(&cals[0]); /* its own neutral */
            LOG_INFO("pad", "Gamepad switched to %s (pressed; %s had no press)", pad_name_of(gamepad), old);
            printf("Runtime: gamepad switched to %s (a button pressed on it; %s had no press since it was taken)\n",
                   pad_name_of(gamepad),old);
        }
    }
    static uint64_t last_presence;
    if (now-last_presence>1000000) { last_presence=now; update_port_presence(); }
    pad_watch_track(gamepad);
    touch_port_note();
    return gamepad;
}
#undef attempts
/* Controls: what each PS4 input is bound to. Defaults below; basara.ini (BB_CONFIG) lines
 * key.<input>=<SDL key names> and pad.<input>=<SDL gamepad button names>, comma-separated,
 * replace an input's binding (empty: unbound). Inputs: the buttons (cross ... right, touchpad =
 * a left-side click, touchpad_right), and on the keyboard the sticks: move_* (left), look_*
 * (right). Gamepad names as SDL's: a b x y back start leftstick rightstick leftshoulder
 * rightshoulder dpup dpdown dpleft dpright touchpad misc1 paddle1-4, plus lefttrigger and
 * righttrigger. The keyboard works next to a gamepad (the Steam Deck always has one): its buttons
 * add to the gamepad's, a held move/look key moves the stick all the way. */
enum {
    IN_CROSS, IN_CIRCLE, IN_SQUARE, IN_TRIANGLE, IN_L1, IN_R1, IN_L2, IN_R2, IN_L3, IN_R3,
    IN_OPTIONS, IN_TOUCHPAD, IN_TOUCHPAD_RIGHT, IN_UP, IN_DOWN, IN_LEFT, IN_RIGHT,
    IN_MOVE_UP, IN_MOVE_DOWN, IN_MOVE_LEFT, IN_MOVE_RIGHT, IN_LOOK_UP, IN_LOOK_DOWN, IN_LOOK_LEFT,
    IN_LOOK_RIGHT, IN_COUNT
};
static const char *const input_names[IN_COUNT]={
    "cross","circle","square","triangle","l1","r1","l2","r2","l3","r3","options","touchpad",
    "touchpad_right","up","down","left","right","move_up","move_down","move_left","move_right",
    "look_up","look_down","look_left","look_right",
};
static const uint32_t input_buttons[IN_COUNT]={
    BTN_CROSS,BTN_CIRCLE,BTN_SQUARE,BTN_TRIANGLE,BTN_L1,BTN_R1,BTN_L2,BTN_R2,BTN_L3,BTN_R3,
    BTN_OPTIONS,BTN_TOUCHPAD,0,BTN_UP,BTN_DOWN,BTN_LEFT,BTN_RIGHT,
};
#define MAX_BIND 4
enum { PAD_LEFT_TRIGGER=SDL_GAMEPAD_BUTTON_COUNT, PAD_RIGHT_TRIGGER }; /* triggers as buttons */
typedef struct { int key_count, pad_count; SDL_Scancode keys[MAX_BIND]; int pad[MAX_BIND]; } Binding;
static Binding bindings[IN_COUNT];
static int bindings_ready;

static void bind_defaults(void) {
    static const struct { int input; SDL_Scancode key; } keys[]={
        {IN_CROSS,SDL_SCANCODE_SPACE}, {IN_CIRCLE,SDL_SCANCODE_LSHIFT}, {IN_SQUARE,SDL_SCANCODE_E},
        {IN_TRIANGLE,SDL_SCANCODE_Q}, {IN_L1,SDL_SCANCODE_1}, {IN_R1,SDL_SCANCODE_3},
        {IN_L2,SDL_SCANCODE_R}, {IN_R2,SDL_SCANCODE_F}, {IN_L3,SDL_SCANCODE_Z}, {IN_R3,SDL_SCANCODE_C},
        {IN_OPTIONS,SDL_SCANCODE_RETURN}, {IN_TOUCHPAD,SDL_SCANCODE_TAB},
        {IN_TOUCHPAD_RIGHT,SDL_SCANCODE_BACKSPACE},
        {IN_UP,SDL_SCANCODE_I}, {IN_DOWN,SDL_SCANCODE_K}, {IN_LEFT,SDL_SCANCODE_J}, {IN_RIGHT,SDL_SCANCODE_L},
        {IN_MOVE_UP,SDL_SCANCODE_W}, {IN_MOVE_DOWN,SDL_SCANCODE_S}, {IN_MOVE_LEFT,SDL_SCANCODE_A},
        {IN_MOVE_RIGHT,SDL_SCANCODE_D}, {IN_LOOK_UP,SDL_SCANCODE_UP}, {IN_LOOK_DOWN,SDL_SCANCODE_DOWN},
        {IN_LOOK_LEFT,SDL_SCANCODE_LEFT}, {IN_LOOK_RIGHT,SDL_SCANCODE_RIGHT},
    };
    static const struct { int input, button; } pads[]={
        {IN_CROSS,SDL_GAMEPAD_BUTTON_SOUTH}, {IN_CIRCLE,SDL_GAMEPAD_BUTTON_EAST},
        {IN_SQUARE,SDL_GAMEPAD_BUTTON_WEST}, {IN_TRIANGLE,SDL_GAMEPAD_BUTTON_NORTH},
        {IN_L1,SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {IN_R1,SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
        {IN_L2,PAD_LEFT_TRIGGER}, {IN_R2,PAD_RIGHT_TRIGGER},
        {IN_L3,SDL_GAMEPAD_BUTTON_LEFT_STICK}, {IN_R3,SDL_GAMEPAD_BUTTON_RIGHT_STICK},
        {IN_OPTIONS,SDL_GAMEPAD_BUTTON_START},
        {IN_TOUCHPAD,SDL_GAMEPAD_BUTTON_BACK}, {IN_TOUCHPAD,SDL_GAMEPAD_BUTTON_TOUCHPAD},
        {IN_UP,SDL_GAMEPAD_BUTTON_DPAD_UP}, {IN_DOWN,SDL_GAMEPAD_BUTTON_DPAD_DOWN},
        {IN_LEFT,SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {IN_RIGHT,SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    };
    memset(bindings,0,sizeof bindings);
    for (size_t i=0;i<sizeof(keys)/sizeof(*keys);++i) {
        Binding *b=&bindings[keys[i].input]; b->keys[b->key_count++]=keys[i].key;
    }
    for (size_t i=0;i<sizeof(pads)/sizeof(*pads);++i) {
        Binding *b=&bindings[pads[i].input]; b->pad[b->pad_count++]=pads[i].button;
    }
}
static int pad_button_from_name(const char *name) {
    if (!SDL_strcasecmp(name,"lefttrigger")) return PAD_LEFT_TRIGGER;
    if (!SDL_strcasecmp(name,"righttrigger")) return PAD_RIGHT_TRIGGER;
    const SDL_GamepadButton b=SDL_GetGamepadButtonFromString(name);
    return b==SDL_GAMEPAD_BUTTON_INVALID ? -1 : (int)b;
}
/* key.<input>= / pad.<input>= lines of the settings file. */
static void load_bindings(void) {
    bind_defaults();
    load_ports();
    const char *path=getenv("BB_CONFIG");
    FILE *f=path ? fopen(path,"r") : NULL;
    if (!f) return;
    char line[512];
    while (fgets(line,sizeof line,f)) {
        const int keyboard=!strncmp(line,"key.",4), pad=!strncmp(line,"pad.",4);
        char *eq=strchr(line,'=');
        if ((!keyboard && !pad) || !eq) continue;
        *eq=0;
        int input=-1;
        for (int i=0;i<IN_COUNT;++i) if (!strcmp(line+4,input_names[i])) input=i;
        if (input<0 || (pad && input>=IN_MOVE_UP)) { printf("Runtime: controls: unknown input %s\n",line); continue; }
        Binding *b=&bindings[input];
        if (keyboard) b->key_count=0; else b->pad_count=0;
        for (char *name=strtok(eq+1,",\r\n"); name; name=strtok(NULL,",\r\n")) {
            while (*name==' ') ++name;
            for (char *end=name+strlen(name); end>name && end[-1]==' ';) *--end=0;
            if (!*name) continue;
            if (keyboard) {
                const SDL_Scancode s=SDL_GetScancodeFromName(name);
                if (s==SDL_SCANCODE_UNKNOWN) printf("Runtime: controls: unknown key \"%s\" for %s\n",name,line+4);
                else if (b->key_count<MAX_BIND) b->keys[b->key_count++]=s;
            } else {
                const int button=pad_button_from_name(name);
                if (button<0) printf("Runtime: controls: unknown gamepad button \"%s\" for %s\n",name,line+4);
                else if (b->pad_count<MAX_BIND) b->pad[b->pad_count++]=button;
            }
        }
    }
    fclose(f);
}
static int key_down(const bool *k, int numkeys, int input) {
    if (!k || numkeys <= 0 || input < 0 || input >= IN_COUNT) return 0;
    for (int i=0;i<bindings[input].key_count && i<MAX_BIND;++i) {
        int sc = (int)bindings[input].keys[i];
        if (sc >= 0 && sc < numkeys && k[sc]) return 1;
    }
    return 0;
}
/* The bound gamepad buttons' state; triggers as their analog value. */
static int pad_value(SDL_Gamepad *g, int input) {
    int value=0;
    for (int i=0;i<bindings[input].pad_count;++i) {
        const int b=bindings[input].pad[i];
        const int v=b==PAD_LEFT_TRIGGER ? trigger(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFT_TRIGGER))
                  : b==PAD_RIGHT_TRIGGER ? trigger(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER))
                  : SDL_GetGamepadButton(g,(SDL_GamepadButton)b) ? 255 : 0;
        if (v>value) value=v;
    }
    return value;
}

/* key held for the negative / positive direction: the stick all the way, else the gamepad's. */
static uint8_t key_axis(uint8_t value, int negative, int positive) {
    return negative || positive ? (uint8_t)(128-(negative ? 128 : 0)+(positive ? 127 : 0)) : value;
}
static void apply_keyboard(PadData *d, const bool *k, int numkeys) {
    for (int i=IN_CROSS;i<=IN_RIGHT;++i)
        if (i!=IN_TOUCHPAD && i!=IN_TOUCHPAD_RIGHT && key_down(k,numkeys,i)) d->buttons|=input_buttons[i];
    if (key_down(k,numkeys,IN_TOUCHPAD)) touch_click(d,0);
    if (key_down(k,numkeys,IN_TOUCHPAD_RIGHT)) touch_click(d,1);
    if (key_down(k,numkeys,IN_L2)) d->l2=255;
    if (key_down(k,numkeys,IN_R2)) d->r2=255;
    d->left_x=key_axis(d->left_x,key_down(k,numkeys,IN_MOVE_LEFT),key_down(k,numkeys,IN_MOVE_RIGHT));
    d->left_y=key_axis(d->left_y,key_down(k,numkeys,IN_MOVE_UP),key_down(k,numkeys,IN_MOVE_DOWN));
    d->right_x=key_axis(d->right_x,key_down(k,numkeys,IN_LOOK_LEFT),key_down(k,numkeys,IN_LOOK_RIGHT));
    d->right_y=key_axis(d->right_y,key_down(k,numkeys,IN_LOOK_UP),key_down(k,numkeys,IN_LOOK_DOWN));
}

/* B4S, 2026-12-06 (docs/research/input-path.md): presses and releases between two of the game's reads.
 * The game reads user 1's pad once a frame (its pad system's move: scePadReadState from a single call
 * site, image 0xdb3ad3; scePadRead is not imported) and takes its trigger bits from two reads in a row
 * (on & ~old), so a press that begins and ends between two reads never reaches it: the battle
 * preparation screen reads every ~55 ms (18 fps), a heavy battle every 70-100 ms, longer than a quick
 * tap. Every source reports its button changes here when they happen: the on-screen controls (UI
 * thread, runtime_pad_set_touch), the gamepad and the keyboard (an SDL event watch), the pad file (its
 * poller thread) and the replay. At the game's read (pad_latch):
 *  - a button pressed since the last read and already released again is reported down for this read
 *    (the release is the next read's state);
 *  - a held button released and pressed again since the last read is reported up for this read.
 * Each press and each release thus lasts at least one read, in order; a held button is reported as
 * before. A change shorter than B4S_PAD_MIN_TAP_MS (default 20 ms) is not latched (a thumb on the edge
 * of an on-screen button).
 * B4S_PAD_BUFFERED: 1 (default) the latch; 0 no latch, the changes still counted (the stats line's
 * "missed": the A/B arm); none: no event watch and no pad file poller either (the code before).
 * B4S_PAD_STATS=0 silences the "Pad input" line (every B4S_PAD_STATS_S, default 10 s, while presses come in).
 * Host test: tools/bench/pad_latch_test.sh. */
enum { SRC_TOUCH, SRC_GAMEPAD, SRC_KEYS, SRC_FILE, SRC_REPLAY, SRC_COUNT };
static const char *const src_names[SRC_COUNT]={"on-screen","gamepad","keyboard","pad file","replay"};
static int pad_buffered=1;           /* 1 latch, 0 changes counted only, -1 neither (none) */
static uint64_t min_tap_us=20000;
static int pad_stats_on=1;
static uint64_t pad_stats_us=10000000u; /* B4S_PAD_STATS_S: the line's window */
static pthread_once_t pad_flags_once=PTHREAD_ONCE_INIT;
static void pad_flags_read(void) {
    const char *v=getenv("B4S_PAD_BUFFERED");
    pad_buffered=!v || !*v ? 1 : !strcmp(v,"none") ? -1 : atoi(v) ? 1 : 0;
    v=getenv("B4S_PAD_MIN_TAP_MS");
    if (v && *v) { const long ms=atol(v); min_tap_us=ms>0 ? (uint64_t)ms*1000u : 0; }
    v=getenv("B4S_PAD_STATS");
    pad_stats_on=!(v && *v=='0');
    v=getenv("B4S_PAD_STATS_S");
    if (v && atoi(v)>0) pad_stats_us=(uint64_t)atoi(v)*1000000u;
    /* B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" at the start (touch_port above): 1 or 2, else off. A change the
     * in-game menu made before this ran (runtime_pad_set_touch_port) is kept. */
    v=getenv("B4S_TOUCH_PORT");
    int unread=-1;
    atomic_compare_exchange_strong(&touch_port_set,&unread,v && (v[0]=='1' || v[0]=='2') && !v[1] ? v[0]-'0' : 0);
}
static void pad_flags(void) { pthread_once(&pad_flags_once,pad_flags_read); }

/* Under edge_lock, a leaf: no other lock is taken and no SDL function called while it is held (the SDL
 * event watch runs with SDL's joystick lock held, the game's read with `lock`). */
static pthread_mutex_t edge_lock=PTHREAD_MUTEX_INITIALIZER;
static struct {
    uint32_t src[SRC_COUNT], merged;  /* each source's buttons now; their union */
    uint32_t down, up;                /* went down / up since the game's last read (latched) */
    uint32_t fresh, counted;          /* down set by the latest press / the latest press counted */
    uint64_t down_at[32], up_at[32];  /* when each button last went down / up (us, CLOCK_MONOTONIC) */
    uint64_t event_at[32];            /* B4S, 2026-12-10: when its press happened (the app's event time, us) */
    unsigned received[SRC_COUNT], presses, blips;
} edges;
static void edge_note_locked(int src, uint32_t buttons, uint64_t now) {
    const uint32_t before=edges.src[src];
    /* B4S, 2026-12-10: the app's MotionEvent/KeyEvent time for this change, set on this thread just before (JNI
     * nativeNoteInputTime); else now. Taken (cleared) on every call. */
    const uint64_t event=b4s_lat_take_event_time ? (uint64_t)(b4s_lat_take_event_time((int64_t)now*1000)/1000) : now;
    if (buttons==before) return;
    edges.src[src]=buttons;
    edges.received[src]+=(unsigned)__builtin_popcount(buttons & ~before);
    uint32_t merged=0;
    for (int s=0;s<SRC_COUNT;++s) merged|=edges.src[s];
    const uint32_t went_down=merged & ~edges.merged, went_up=edges.merged & ~merged;
    edges.merged=merged;
    for (uint32_t m=went_down; m; m&=m-1) {
        const int b=__builtin_ctz(m); const uint32_t bit=1u<<b;
        if ((edges.up & bit) && now-edges.up_at[b]<min_tap_us) { /* a short gap in a hold */
            edges.up&=~bit; edges.counted&=~bit; ++edges.blips;
        } else {
            ++edges.presses; edges.counted|=bit;
            if (edges.down & bit) edges.fresh&=~bit; else { edges.down|=bit; edges.fresh|=bit; }
            edges.event_at[b]=event<=now ? event : now;
        }
        edges.down_at[b]=now;
    }
    for (uint32_t m=went_up; m; m&=m-1) {
        const int b=__builtin_ctz(m); const uint32_t bit=1u<<b;
        if ((edges.counted & bit) && now-edges.down_at[b]<min_tap_us) { /* down too briefly: a blip */
            --edges.presses; ++edges.blips;
            if (edges.fresh & bit) edges.down&=~bit;
        } else edges.up|=bit;
        edges.fresh&=~bit; edges.counted&=~bit;
        edges.up_at[b]=now;
    }
}
static void edge_note(int src, uint32_t buttons, uint64_t now) {
    pthread_mutex_lock(&edge_lock);
    edge_note_locked(src,buttons,now);
    pthread_mutex_unlock(&edge_lock);
}

/* The SDL event watch: gamepad button and trigger events of port 1's gamepad and keyboard keys, as they
 * are pushed (on Android from the UI thread that delivers the input, inside SDL's joystick lock). The
 * tables are filled once from the bindings before the watch is added; the bindings never change after. */
static _Atomic SDL_JoystickID watch_pad_id;            /* port 1's gamepad (0: none) */
static uint32_t gp_map[SDL_GAMEPAD_BUTTON_COUNT+2];    /* SDL button, or the two triggers -> PS4 buttons */
static struct { uint32_t bit; int count; SDL_Scancode keys[MAX_BIND]; } key_map[IN_COUNT];
static int key_map_count, watch_installed;
static uint64_t watch_gp_down;                         /* under edge_lock: SDL buttons down (gp_map index) */
static uint64_t watch_keys_down[SDL_SCANCODE_COUNT/64+1];
static bool SDLCALL pad_event_watch(void *userdata, SDL_Event *e) {
    (void)userdata;
    int button=-1; bool down=false;
    switch (e->type) {
    /* B4S, 2026-12-10 (agent GAMEPAD): which pad the player presses (current_gamepad gives port 1 to it while port 1's own
     * pad had no press). Every joystick is open (joy_scan), so its presses come here; a hat is the D-pad of a HIDAPI pad. */
    case SDL_EVENT_JOYSTICK_BUTTON_DOWN: case SDL_EVENT_JOYSTICK_HAT_MOTION: {
        const SDL_JoystickID which=e->type==SDL_EVENT_JOYSTICK_BUTTON_DOWN ? e->jbutton.which : e->jhat.which;
        if (e->type==SDL_EVENT_JOYSTICK_HAT_MOTION && e->jhat.value==SDL_HAT_CENTERED) return true;
        if (which==atomic_load_explicit(&watch_pad_id,memory_order_relaxed))
            atomic_store_explicit(&port1_pressed,1,memory_order_relaxed);
        else atomic_store_explicit(&other_pressed,which,memory_order_relaxed);
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (e->gbutton.which!=atomic_load_explicit(&watch_pad_id,memory_order_relaxed) ||
            e->gbutton.button>=SDL_GAMEPAD_BUTTON_COUNT) return true;
        button=e->gbutton.button; down=e->gbutton.down;
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (e->gaxis.which!=atomic_load_explicit(&watch_pad_id,memory_order_relaxed)) return true;
        if (e->gaxis.axis==SDL_GAMEPAD_AXIS_LEFT_TRIGGER) button=PAD_LEFT_TRIGGER;
        else if (e->gaxis.axis==SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) button=PAD_RIGHT_TRIGGER;
        else return true;
        down=trigger(e->gaxis.value)>30; /* as sample_host_from */
        break;
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
        const unsigned sc=(unsigned)e->key.scancode;
        if (e->key.repeat || sc>=SDL_SCANCODE_COUNT) return true;
        const uint64_t now=now_us();
        pthread_mutex_lock(&edge_lock);
        if (e->key.down) watch_keys_down[sc/64]|=1ull<<(sc%64); else watch_keys_down[sc/64]&=~(1ull<<(sc%64));
        uint32_t mask=0;
        for (int i=0;i<key_map_count;++i)
            for (int j=0;j<key_map[i].count;++j) {
                const unsigned k=(unsigned)key_map[i].keys[j];
                if (k<SDL_SCANCODE_COUNT && (watch_keys_down[k/64]>>(k%64) & 1)) mask|=key_map[i].bit;
            }
        edge_note_locked(SRC_KEYS,mask,now);
        pthread_mutex_unlock(&edge_lock);
        return true;
    }
    default:
        return true;
    }
    /* B4S, 2026-12-11 (owner): "2 pemain" with the on-screen controls on user 1: port 1's gamepad plays user 2, whose reads
     * have no latch; its presses stay out of user 1's (their event time is taken all the same: b4s/input_latency.h). */
    if (touch_port_wanted()==1) {
        if (b4s_lat_take_event_time) (void)b4s_lat_take_event_time(0);
        return true;
    }
    const uint64_t now=now_us();
    pthread_mutex_lock(&edge_lock);
    if (down) watch_gp_down|=1ull<<button; else watch_gp_down&=~(1ull<<button);
    uint32_t mask=0;
    for (uint64_t m=watch_gp_down; m; m&=m-1) mask|=gp_map[__builtin_ctzll(m)];
    edge_note_locked(SRC_GAMEPAD,mask,now);
    pthread_mutex_unlock(&edge_lock);
    return true;
}
/* Once SDL's gamepad subsystem is up and the bindings are read; called under lock. */
static void pad_watch_install(void) {
    pad_flags();
    if (watch_installed || pad_buffered<0) return;
    watch_installed=1;
    for (int i=IN_CROSS;i<=IN_RIGHT;++i) {
        const uint32_t bit=i==IN_TOUCHPAD_RIGHT ? BTN_TOUCHPAD : input_buttons[i];
        for (int j=0;j<bindings[i].pad_count;++j) {
            const int b=bindings[i].pad[j];
            if (b>=0 && b<SDL_GAMEPAD_BUTTON_COUNT+2) gp_map[b]|=bit;
        }
        if (bindings[i].key_count) {
            key_map[key_map_count].bit=bit;
            key_map[key_map_count].count=bindings[i].key_count;
            memcpy(key_map[key_map_count].keys,bindings[i].keys,sizeof key_map[0].keys);
            ++key_map_count;
        }
    }
    if (!SDL_AddEventWatch(pad_event_watch,NULL))
        printf("Runtime: pad: no SDL event watch (%s): gamepad and keyboard presses between the game's reads are not kept\n",
               SDL_GetError());
}
/* Port 1's gamepad changed (or went away): its events count from now on, the old one's held buttons are let
 * go. Called under lock (from current_gamepad). */
static void pad_watch_track(SDL_Gamepad *g) {
    static SDL_JoystickID tracked;
    const SDL_JoystickID id=g ? SDL_GetGamepadID(g) : 0; /* before edge_lock: SDL takes its own lock */
    if (id==tracked) return;
    tracked=id;
    atomic_store_explicit(&watch_pad_id,id,memory_order_relaxed);
    atomic_store_explicit(&port1_pressed,0,memory_order_relaxed); /* B4S, 2026-12-10 (agent GAMEPAD): a new pad, no press yet */
    pthread_mutex_lock(&edge_lock);
    watch_gp_down=0;
    edge_note_locked(SRC_GAMEPAD,0,now_us());
    pthread_mutex_unlock(&edge_lock);
}

/* B4S, 2026-12-11 (owner): "2 pemain: sentuh + gamepad" (touch_port, at the top) put in force, under lock (current_gamepad):
 * on, ports 2..4 let their own pads go; either way the gamepad's and the on-screen controls' buttons are let go in user 1's
 * latch, so neither stays pressed there across the change. Logged with the user of each input. */
static void touch_port_apply(void) {
    pad_flags(); /* B4S_TOUCH_PORT */
    const int want=touch_port_wanted();
    if (want==touch_port) return;
    const char *how=atomic_load_explicit(&touch_port_live,memory_order_relaxed) ? "the in-game menu" : "B4S_TOUCH_PORT";
    touch_port=want;
    if (want) for (int p=1;p<PORTS;++p) {
        if (ports[p].pad) { SDL_CloseGamepad(ports[p].pad); ports[p].pad=NULL; }
        ports[p].joining=0;
    }
    /* Off: a pad basara.ini names for port 2..4 that port 1 took in the mode goes back to its port (current_gamepad's scan
     * then picks port 1's anew), as at a start without the mode. */
    if (!want && gamepad && claimed_by_other_port(SDL_GetGamepadID(gamepad),0)) { SDL_CloseGamepad(gamepad); gamepad=NULL; }
    const uint64_t now=now_us();
    pthread_mutex_lock(&edge_lock);
    watch_gp_down=0;
    edge_note_locked(SRC_GAMEPAD,0,now);
    edge_note_locked(SRC_TOUCH,0,now);
    pthread_mutex_unlock(&edge_lock);
    if (want)
        printf("Runtime: 2 players (touch + gamepad) on (%s): on-screen controls -> user %d, gamepad -> user %d (one pad: "
               "port.1=/BB_GAMEPAD's, else the first connected, given up to a pad pressed while it had no press; a second "
               "pad plays nobody); keyboard and pad file -> user 1; ports 2-4's own pads (port.N=, auto-join) not used\n",
               how,want,3-want);
    else
        printf("Runtime: 2 players (touch + gamepad) off (%s): on-screen controls and port 1's gamepad -> user 1, ports 2-4 "
               "by port.N= or auto-join\n",how);
}
/* At the end of current_gamepad, under lock: in "2 pemain", the gamepad's user in the log whenever its pad changes. */
static void touch_port_note(void) {
    static SDL_JoystickID logged; static int logged_port;
    if (!touch_port) { logged_port=0; return; }
    const SDL_JoystickID id=gamepad ? SDL_GetGamepadID(gamepad) : 0;
    if (id==logged && touch_port==logged_port) return;
    logged=id; logged_port=touch_port;
    if (gamepad) printf("Runtime: 2 players (touch + gamepad): gamepad %s -> user %d (Player %d); on-screen controls -> user %d\n",
                        pad_name_of(gamepad),3-touch_port,3-touch_port,touch_port);
    else printf("Runtime: 2 players (touch + gamepad): no gamepad yet for user %d; on-screen controls -> user %d\n",
                3-touch_port,touch_port);
}

/* The game's view: what user 1's last read reported, and the stats of the "Pad input" line (under lock). */
static uint32_t latch_reported;
/* B4S, 2026-12-10: the presses the last read of user 1 reported first, with their event times (ns), under lock. */
static int64_t read_press_events[32];
static int read_presses;
static struct {
    uint64_t start, last_read, gap_sum, gap_max, age_sum, age_max;
    unsigned reads, gaps, seen, kept_press, kept_release, missed, age_n;
} pst;
static struct { unsigned long long received, seen, kept, missed; } pad_totals;
/* At the game's read of user 1, with d holding the state sampled now (every source merged): applies the
 * presses and releases seen since the last read (see above); neutral: the settings menu holds the input. */
static void pad_latch(PadData *d, int neutral) {
    const uint64_t now=now_us();
    uint32_t pressed=0, released=0;
    uint64_t pressed_at[32], pressed_event[32];
    read_presses=0;
    if (pad_buffered>=0) {
        pthread_mutex_lock(&edge_lock);
        pressed=edges.down; released=edges.up;
        edges.down=edges.up=edges.fresh=edges.counted=0;
        for (uint32_t m=pressed; m; m&=m-1) {
            pressed_at[__builtin_ctz(m)]=edges.down_at[__builtin_ctz(m)];
            pressed_event[__builtin_ctz(m)]=edges.event_at[__builtin_ctz(m)];
        }
        pthread_mutex_unlock(&edge_lock);
    }
    if (neutral) { latch_reported=0; return; }
    const uint32_t cur=d->buttons, rep=latch_reported;
    const uint32_t lone_press=pressed & ~cur & ~rep;   /* pressed and released again since the last read */
    const uint32_t lone_release=released & cur & rep;  /* released and pressed again since the last read */
    uint32_t out=cur;
    if (pad_buffered>0) {
        out=(cur | lone_press) & ~lone_release;
        if (lone_press & BTN_L2) d->l2=255;
        if (lone_press & BTN_R2) d->r2=255;
        if (lone_release & BTN_L2) d->l2=0;
        if (lone_release & BTN_R2) d->r2=0;
        if (lone_release & BTN_TOUCHPAD) { d->touch_count=0; memset(d->touches,0,sizeof d->touches); }
        pst.kept_press+=(unsigned)__builtin_popcount(lone_press);
        pst.kept_release+=(unsigned)__builtin_popcount(lone_release);
    } else pst.missed+=(unsigned)__builtin_popcount(lone_press | lone_release);
    d->buttons=out;
    const uint32_t shown=out & ~rep;
    pst.seen+=(unsigned)__builtin_popcount(shown);
    for (uint32_t m=shown & pressed; m; m&=m-1) { /* how old the press is when the game gets it */
        const uint64_t age=now-pressed_at[__builtin_ctz(m)];
        pst.age_sum+=age; if (age>pst.age_max) pst.age_max=age; ++pst.age_n;
        const uint64_t ev=pressed_event[__builtin_ctz(m)];
        read_press_events[read_presses++]=(int64_t)(ev && ev<=now ? ev : pressed_at[__builtin_ctz(m)])*1000;
    }
    latch_reported=out;
}
/* Per read of user 1 (under lock): the read gaps; every B4S_PAD_STATS_S with presses in it, the "Pad input"
 * line into line (printed by the caller after the lock). */
static void pad_stats_read(char *line, size_t size) {
    line[0]=0;
    const uint64_t now=now_us();
    if (pst.last_read) {
        const uint64_t gap=now-pst.last_read;
        pst.gap_sum+=gap; ++pst.gaps; if (gap>pst.gap_max) pst.gap_max=gap;
    }
    pst.last_read=now; ++pst.reads;
    if (!pst.start) pst.start=now;
    if (now-pst.start<pad_stats_us) return;
    unsigned received[SRC_COUNT], presses, blips;
    pthread_mutex_lock(&edge_lock);
    memcpy(received,edges.received,sizeof received); presses=edges.presses; blips=edges.blips;
    memset(edges.received,0,sizeof edges.received); edges.presses=edges.blips=0;
    pthread_mutex_unlock(&edge_lock);
    pad_totals.received+=presses; pad_totals.seen+=pst.seen;
    pad_totals.kept+=pst.kept_press+pst.kept_release; pad_totals.missed+=pst.missed;
    if (pad_stats_on && (presses || pst.seen || pst.missed)) {
        const double secs=(double)(now-pst.start)/1e6;
        char thread[32]="?";
#if defined(__ANDROID__) || defined(__linux__)
        pthread_getname_np(pthread_self(),thread,sizeof thread);
#endif
        snprintf(line,size,
                 "Pad input (%.1f s, B4S_PAD_BUFFERED=%s): presses received %u (%s %u, %s %u, %s %u, %s %u, %s %u), "
                 "seen by the game %u; kept by the latch: %u released before the game's read, %u released and pressed "
                 "again; missed %u; %u changes under %llu ms ignored; press age at the game's read mean %.1f ms, max "
                 "%.1f ms (%u); game reads %.1f/s on %s, gap mean %.1f ms, max %.1f ms\n",
                 secs,pad_buffered>0 ? "1" : pad_buffered==0 ? "0" : "none",presses,
                 src_names[0],received[0],src_names[1],received[1],src_names[2],received[2],src_names[3],received[3],
                 src_names[4],received[4],pst.seen,pst.kept_press,pst.kept_release,pst.missed,blips,
                 (unsigned long long)(min_tap_us/1000u),pst.age_n ? (double)pst.age_sum/pst.age_n/1000.0 : 0.0,
                 (double)pst.age_max/1000.0,pst.age_n,pst.reads/secs,thread,
                 pst.gaps ? (double)pst.gap_sum/pst.gaps/1000.0 : 0.0,(double)pst.gap_max/1000.0);
    }
    const uint64_t last=pst.last_read;
    memset(&pst,0,sizeof pst);
    pst.start=now; pst.last_read=last;
}

static void sample_host_from(PadData *d, SDL_Gamepad *g, int keyboard, PadCal *cal) {
    memset(d,0,sizeof(*d));
    d->left_x=d->left_y=d->right_x=d->right_y=128;
    d->orientation[3]=1.0f;
    /* User 1 ALWAYS reports connected=1, even without physical gamepad (keyboard fallback).
     * This prevents MT Framework from blocking input waiting for controller connection. */
    d->connected=1; d->connected_count=connected_count ? connected_count : 1;
    d->timestamp=now_us();
    if (!bindings_ready) { load_bindings(); bindings_ready=1; }
    if (keyboard && sdl_ready>0) pad_watch_install(); /* B4S: once (input-path.md) */
    if (bbgpu_overlay_captures_input()) return; /* settings menu open: neutral input */
    int numkeys = 0;
    const bool *k=keyboard && SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetKeyboardState(&numkeys) : NULL;
    if (g) {
        int touch_right=0;
        for (int i=IN_CROSS;i<=IN_RIGHT;++i) {
            const int v=pad_value(g,i);
            if (i==IN_L2) d->l2=(uint8_t)v;
            if (i==IN_R2) d->r2=(uint8_t)v;
            if (i==IN_TOUCHPAD_RIGHT) touch_right=v>30;
            else if (v>30) d->buttons|=input_buttons[i];
        }
        static const SDL_GamepadAxis stick_axes[4]={SDL_GAMEPAD_AXIS_LEFTX,SDL_GAMEPAD_AXIS_LEFTY,
                                                    SDL_GAMEPAD_AXIS_RIGHTX,SDL_GAMEPAD_AXIS_RIGHTY};
        int16_t raw[4];
        for (int i=0;i<4;++i) raw[i]=(int16_t)SDL_GetGamepadAxis(g,stick_axes[i]);
        cal_load();
        cal_sample(cal,raw);
        uint8_t *axis_out[4]={&d->left_x,&d->left_y,&d->right_x,&d->right_y};
        for (int i=0;i<4;++i) *axis_out[i]=stick_axis(cal,i,raw[i]); /* center 0 until the neutral is known */
        if (SDL_GetNumGamepadTouchpads(g)>0) {
            const int fingers=SDL_GetNumGamepadTouchpadFingers(g,0);
            for (int finger=0;finger<fingers && d->touch_count<2;++finger) {
                bool down=false;
                float x=0, y=0;
                if (SDL_GetGamepadTouchpadFinger(g,0,finger,&down,&x,&y,NULL) && down) {
                    d->touches[d->touch_count++]=(PadTouch){.x=touch_axis(x,1919),
                        .y=touch_axis(y,942),.id=(uint8_t)finger};
                }
            }
        }
        // Back/Select on pads without a touch surface is a left-side click.
        if ((d->buttons & BTN_TOUCHPAD) && !d->touch_count) touch_click(d,0);
        if (touch_right) touch_click(d,1);
    }
    if (k && numkeys > 0) apply_keyboard(d,k,numkeys);
}
static void sample_host(PadData *d) {
    SDL_Gamepad *g=current_gamepad();
    /* B4S, 2026-12-11 (owner): "2 pemain" with the on-screen controls on user 1: the gamepad plays user 2 (sample_port) */
    sample_host_from(d,touch_port==1 ? NULL : g,1,&cals[0]);
}
/* touch_ids' state, one per user (B4S, 2026-12-11: user 2 has touch ids in "2 pemain") */
typedef struct TouchIds { uint8_t next_id, ids[2]; int down[2]; uint64_t since; } TouchIds;
static TouchIds touch_ids_user1={.next_id=1}, touch_ids_user2={.next_id=1};
static void touch_merge(PadData *d);
static void touch_ids(PadData *d, TouchIds *t);
/* Ports 2..4: their own gamepad only, no keyboard, no scripted input.
 * B4S, 2026-12-11 (owner): in "2 pemain" (touch_port) user 2 is port 1's gamepad (touch_port 1) or the on-screen controls
 * (touch_port 2), with touch points and ids as user 1's (touch_ids); users 3 and 4 have nothing. */
static void sample_port(PadData *d, int p) {
    current_gamepad(); /* keeps the port table fresh */
    if (!touch_port) { sample_host_from(d,port_gamepad(p),0,&cals[p]); return; }
    sample_host_from(d,p==1 && touch_port==1 ? gamepad : NULL,0,&cals[0]); /* cals[0]: port 1's gamepad's own */
    if (p!=1 || bbgpu_overlay_captures_input()) return;
    if (touch_port==2) {
        touch_merge(d);
        if ((d->buttons & BTN_TOUCHPAD) && !d->touch_count) touch_click(d,0);
    }
    touch_ids(d,&touch_ids_user2);
}

/* BB_PAD_FILE=<file>: scripted input for automated runs. The file holds whitespace-separated
 * tokens, re-read when it changes: button names (cross circle square triangle l1 r1 l2 r2 l3 r3
 * options touchpad touchpad_left touchpad_right up down left right) are held while listed;
 * touchpad defaults to a left-side click; lx= ly= rx= ry= (0..255) override
 * the sticks. An empty file releases everything. */
static struct { uint32_t buttons; int stick[4]; int touch_side; } injected={0,{-1,-1,-1,-1},-1};
static int replay_armed;      /* 1 while a BB_PAD_REPLAY recording plays, 2 once it ended */
static uint64_t replay_start; /* 0: (re)start at the next sample */
/* B4S, 2026-12-06 (docs/research/input-path.md): with B4S_PAD_BUFFERED (default) the file is polled by its own
 * thread every B4S_PAD_FILE_POLL_MS (default 10; 0: at the game's reads, every 20 ms at most, as before), so a
 * scripted press shorter than the game's frame is seen and latched; the log line gives the time it was
 * seen (CLOCK_MONOTONIC, s). A change shows in the file's mtime, ctime, size or inode. locked: called from
 * sample(), under lock. */
static _Atomic int padfile_poller_on;
static void read_inject(int locked) {
    static const char *path; static int checked; static uint64_t last_check; static struct stat last;
    static int have_last;
    if (!checked) { path=getenv("BB_PAD_FILE"); checked=1; }
    if (!path || !*path) return;
    const uint64_t now=now_us();
    if (locked) {
        if (now-last_check<20000) return;
        last_check=now;
    }
    struct stat st;
    if (stat(path,&st)!=0) return;
#ifdef _WIN32
    /* Whole-second mtimes: the size tells two edits within a second apart. */
    if (have_last && st.st_mtime==last.st_mtime && st.st_size==last.st_size) return;
#else
    if (have_last && st.st_mtim.tv_sec==last.st_mtim.tv_sec && st.st_mtim.tv_nsec==last.st_mtim.tv_nsec &&
        st.st_ctim.tv_sec==last.st_ctim.tv_sec && st.st_ctim.tv_nsec==last.st_ctim.tv_nsec &&
        st.st_size==last.st_size && st.st_ino==last.st_ino) return;
#endif
    last=st; have_last=1;
    FILE *f=fopen(path,"r");
    if (!f) return;
    static const struct { const char *name; uint32_t ps; } names[]={
        {"cross",BTN_CROSS}, {"circle",BTN_CIRCLE}, {"square",BTN_SQUARE}, {"triangle",BTN_TRIANGLE},
        {"l1",BTN_L1}, {"r1",BTN_R1}, {"l2",BTN_L2}, {"r2",BTN_R2}, {"l3",BTN_L3}, {"r3",BTN_R3},
        {"options",BTN_OPTIONS}, {"touchpad",BTN_TOUCHPAD},
        {"up",BTN_UP}, {"down",BTN_DOWN}, {"left",BTN_LEFT}, {"right",BTN_RIGHT},
    };
    static const char *sticks[]={"lx=","ly=","rx=","ry="};
    uint32_t buttons=0; int touch_side=-1, stick[4]={-1,-1,-1,-1}, replay=0;
    char token[64];
    while (fscanf(f,"%63s",token)==1) {
        if (!strcmp(token,"replay")) replay=1; /* BB_PAD_REPLAY */
        if (!strcmp(token,"touchpad_left") || !strcmp(token,"touchpad_right")) {
            buttons|=BTN_TOUCHPAD;
            touch_side=!strcmp(token,"touchpad_right");
        }
        for (size_t i=0;i<sizeof(names)/sizeof(*names);++i) if (!strcmp(token,names[i].name)) buttons|=names[i].ps;
        for (int i=0;i<4;++i) if (!strncmp(token,sticks[i],3)) { int v=atoi(token+3); stick[i]=v<0 ? 0 : v>255 ? 255 : v; }
    }
    fclose(f);
    if (!locked) pthread_mutex_lock(&lock);
    if (replay && replay_armed!=1) { replay_armed=1; replay_start=0; }
    injected.buttons=buttons;
    injected.touch_side=touch_side;
    for (int i=0;i<4;++i) injected.stick[i]=stick[i];
    if (pad_buffered>=0) edge_note(SRC_FILE,buttons,now);
    if (!locked) pthread_mutex_unlock(&lock);
    printf("Runtime: pad file: buttons 0x%x sticks %d %d %d %d (at %.3f s)\n",buttons,
           stick[0],stick[1],stick[2],stick[3],(double)now/1e6);
}
static void *padfile_poller(void *arg) {
    const long ms=(long)(intptr_t)arg;
#if defined(__ANDROID__) || defined(__linux__)
    pthread_setname_np(pthread_self(),"bb:padfile");
#endif
    for (;;) {
        const struct timespec t={ms/1000,(ms%1000)*1000000L};
        nanosleep(&t,NULL);
        read_inject(0);
    }
    return NULL;
}
/* From pad_init: the poller, when BB_PAD_FILE is set and B4S_PAD_BUFFERED is not none. */
static void padfile_start(void) {
    static int started;
    if (started) return;
    started=1;
    const char *path=getenv("BB_PAD_FILE"), *v=getenv("B4S_PAD_FILE_POLL_MS");
    const long ms=v && *v ? atol(v) : 10;
    if (!path || !*path || pad_buffered<0 || ms<=0) return;
    atomic_store(&padfile_poller_on,1); /* before the thread: sample() stops reading the file itself */
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr,PTHREAD_CREATE_DETACHED);
    if (pthread_create(&thread,&attr,padfile_poller,(void *)(intptr_t)(ms>1000 ? 1000 : ms))!=0) {
        atomic_store(&padfile_poller_on,0);
        printf("Runtime: pad file: no poller thread, read at the game's reads\n");
    }
    pthread_attr_destroy(&attr);
}
/* BB_PAD_RECORD=<file>: F9 starts and stops recording the pad state (gamepad or keyboard) with
 * the time since F9; BB_PAD_REPLAY=<file> plays such a recording back, started by the token
 * "replay" in BB_PAD_FILE (scripted tests repeat a route the player ran once). Lines: ms buttons
 * lx ly rx ry l2 r2, written when the state changes. */
typedef struct { uint32_t ms, buttons; uint8_t axes[4], l2, r2; } PadSample;
static FILE *record_file;
static uint64_t record_start;
static PadSample record_last;
static void record_sample(const PadData *d) {
    static const char *path; static int checked, f9_was_down;
    if (!checked) { path=getenv("BB_PAD_RECORD"); checked=1; }
    if (!path || !*path || !sdl_ready) return;
    int numkeys = 0;
    const bool *k=SDL_GetKeyboardState(&numkeys);
    const int f9=k && SDL_SCANCODE_F9 < numkeys && k[SDL_SCANCODE_F9];
    if (f9 && !f9_was_down) {
        if (record_file) {
            fclose(record_file); record_file=NULL;
            printf("Runtime: pad recording stopped (%s)\n",path);
        } else if ((record_file=fopen(path,"w"))) {
            record_start=now_us();
            memset(&record_last,0xff,sizeof(record_last));
            printf("Runtime: pad recording started (%s, F9 stops)\n",path);
        }
    }
    f9_was_down=f9;
    if (!record_file) return;
    PadSample s={(uint32_t)((now_us()-record_start)/1000),d->buttons,
                 {d->left_x,d->left_y,d->right_x,d->right_y},d->l2,d->r2};
    if (s.buttons==record_last.buttons && !memcmp(s.axes,record_last.axes,4) &&
        s.l2==record_last.l2 && s.r2==record_last.r2) return;
    record_last=s;
    fprintf(record_file,"%u %u %u %u %u %u %u %u\n",s.ms,s.buttons,s.axes[0],s.axes[1],s.axes[2],
            s.axes[3],s.l2,s.r2);
    fflush(record_file);
}
static PadSample *replay; static size_t replay_count, replay_next;
static void replay_sample(PadData *d) {
    if (!replay_armed) return;
    if (!replay_start) {
        static int loaded;
        if (!loaded) {
            loaded=1;
            const char *path=getenv("BB_PAD_REPLAY");
            FILE *f=path ? fopen(path,"r") : NULL;
            PadSample s; unsigned v[8]; size_t cap=0;
            while (f && fscanf(f,"%u %u %u %u %u %u %u %u",&v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7])==8) {
                s=(PadSample){v[0],v[1],{(uint8_t)v[2],(uint8_t)v[3],(uint8_t)v[4],(uint8_t)v[5]},(uint8_t)v[6],(uint8_t)v[7]};
                if (replay_count==cap && !(replay=realloc(replay,(cap=cap ? cap*2 : 1024)*sizeof(*replay)))) break;
                replay[replay_count++]=s;
            }
            if (f) fclose(f);
            printf("Runtime: pad replay of %zu samples from %s\n",replay_count,path ? path : "(unset)");
        }
        replay_start=now_us();
        replay_next=0;
    }
    const uint32_t ms=(uint32_t)((now_us()-replay_start)/1000);
    while (replay_next<replay_count && replay[replay_next].ms<=ms) {
        /* B4S: every recorded change, also those between two reads, at its recorded time (input-path.md) */
        if (pad_buffered>=0) edge_note(SRC_REPLAY,replay[replay_next].buttons,replay_start+(uint64_t)replay[replay_next].ms*1000u);
        ++replay_next;
    }
    if (!replay_next) return;
    if (replay_next==replay_count && ms>replay[replay_count-1].ms+500) {
        if (replay_armed==1) {
            puts("Runtime: pad replay finished"); replay_armed=2;
            if (pad_buffered>=0) edge_note(SRC_REPLAY,0,now_us());
        }
        return;
    }
    const PadSample *s=&replay[replay_next-1];
    d->buttons=s->buttons;
    d->left_x=s->axes[0]; d->left_y=s->axes[1]; d->right_x=s->axes[2]; d->right_y=s->axes[3];
    d->l2=s->l2; d->r2=s->r2;
}
/* B4S: the Android app's on-screen controls (TouchControlsView, set through b4s/app_android.c
 * from the UI thread): held buttons add to the pad's and the keyboard's, a stick being touched
 * replaces the pad's stick; L2/R2 are full presses. Nothing is set in the adb test binaries. */
static _Atomic uint32_t touch_buttons;
static _Atomic int touch_sticks[4] = {-1, -1, -1, -1};
void runtime_pad_set_touch(uint32_t buttons, int lx, int ly, int rx, int ry) {
    const int v[4] = {lx, ly, rx, ry};
    for (int i=0;i<4;++i) atomic_store_explicit(&touch_sticks[i], v[i]<-1 ? -1 : v[i]>255 ? 255 : v[i], memory_order_relaxed);
    atomic_store_explicit(&touch_buttons, buttons, memory_order_release);
    pad_flags();
    /* B4S, 2026-12-11 (owner): "2 pemain" with the on-screen controls on user 2: not latched for user 1 (its event time is
     * taken all the same) */
    if (touch_port_wanted()==2) { if (b4s_lat_take_event_time) (void)b4s_lat_take_event_time(0); return; }
    if (pad_buffered>=0) edge_note(SRC_TOUCH, buttons, now_us()); /* B4S: kept until the game's next read (input-path.md) */
}
/* B4S, 2026-12-11 (owner): the in-game menu's "2 pemain: sentuh + gamepad" (b4s/app_android.c): 0 off, 1 or 2 the user the
 * on-screen controls play; in force from the game's next read (touch_port_apply). */
void runtime_pad_set_touch_port(int user) {
    pad_flags(); /* B4S_TOUCH_PORT read first: this one wins */
    atomic_store_explicit(&touch_port_live,1,memory_order_relaxed);
    atomic_store_explicit(&touch_port_set,user==1 || user==2 ? user : 0,memory_order_relaxed);
}
static void touch_merge(PadData *d) {
    const uint32_t buttons=atomic_load_explicit(&touch_buttons, memory_order_acquire);
    d->buttons|=buttons;
    if (buttons & BTN_L2) d->l2=255;
    if (buttons & BTN_R2) d->r2=255;
    uint8_t *axes[4]={&d->left_x,&d->left_y,&d->right_x,&d->right_y};
    for (int i=0;i<4;++i) {
        const int v=atomic_load_explicit(&touch_sticks[i], memory_order_relaxed);
        if (v>=0) *axes[i]=(uint8_t)v;
    }
}

/* Touches as the DualShock 4 reports them: every finger that goes down gets a new id (1..127, kept
 * while it stays down) and the time since the first one went down. With id 0 and no hold time
 * the game ignored touchpad presses: no gesture menu from the touchpad, Back or Tab. B4S, 2026-12-11: one state per user
 * (TouchIds, at sample_port: user 2 has them in "2 pemain"). */
static void touch_ids(PadData *d, TouchIds *t) {
    if (d->touch_count > 2) d->touch_count = 2;
    for (int i=0;i<2;++i) {
        const int now=i<d->touch_count;
        if (now && !t->down[i]) { t->ids[i]=t->next_id; t->next_id=t->next_id==127 ? 1 : t->next_id+1; }
        t->down[i]=now;
        if (now) d->touches[i].id=t->ids[i];
    }
    if (!d->touch_count) t->since=0;
    else if (!t->since) t->since=d->timestamp;
    d->touch_held_time=d->touch_count ? (uint32_t)(d->timestamp-t->since) : 0;
}
static void sample(PadData *d) {
    sample_host(d);
    if (bbgpu_overlay_captures_input()) { pad_latch(d,1); return; }
    record_sample(d);
    if (!atomic_load_explicit(&padfile_poller_on,memory_order_relaxed)) read_inject(1);
    replay_sample(d);
    d->buttons|=injected.buttons;
    if (touch_port!=2) touch_merge(d); /* B4S: the app's on-screen controls (B4S, 2026-12-11: user 2's in "2 pemain" 2) */
    pad_latch(d,0); /* B4S: presses and releases since the last read (input-path.md); last, as late as possible */
    if (d->buttons & BTN_TOUCHPAD) {
        if (injected.touch_side>=0) touch_click(d,injected.touch_side);
        else if (!d->touch_count) touch_click(d,0);
    }
    if ((injected.buttons & BTN_L2) && (d->buttons & BTN_L2)) d->l2=255;
    if ((injected.buttons & BTN_R2) && (d->buttons & BTN_R2)) d->r2=255;
    uint8_t *axes[4]={&d->left_x,&d->left_y,&d->right_x,&d->right_y};
    for (int i=0;i<4;++i) if (injected.stick[i]>=0) *axes[i]=(uint8_t)injected.stick[i];
    touch_ids(d,&touch_ids_user1);
}

static ABI int32_t pad_init(void) {
    LOG_INFO("pad", "scePadInit called (pad subsystem initialized)");
    pthread_mutex_lock(&lock);
    initialized=1;
    /* Force User 1 (keyboard fallback) to appear as "always connected" even with no physical gamepad.
     * MT Framework checks connection state before accepting input; connected_count=1 signals that
     * a controller is present, allowing keyboard input to drive the game from boot. */
    if (connected_count == 0) connected_count = 1;
    pthread_mutex_unlock(&lock);
    /* B4S, 2026-12-06 (docs/research/input-path.md): presses between the game's reads. */
    pad_flags();
    padfile_start();
    static int told;
    if (!told) {
        told=1;
        if (pad_buffered>0)
            printf("Runtime: pad: presses and releases between the game's reads are kept for one read (B4S_PAD_BUFFERED=1; "
                   "changes under %llu ms ignored)%s\n",(unsigned long long)(min_tap_us/1000u),
                   atomic_load(&padfile_poller_on) ? "; pad file polled by its own thread" : "");
        else
            printf("Runtime: pad: plain sampling at the game's reads (B4S_PAD_BUFFERED=%s)\n",pad_buffered ? "none" : "0");
    }
    return 0;
}
/* Handles are the user ids: 1 is the player's port, 2..4 the split-screen ports while assigned. */
static int handle_open(int32_t handle) {
    if (handle==PAD_HANDLE) return opened;
    return handle>=2 && handle<=PORTS && ports[handle-1].opened;
}
static ABI int32_t pad_open(int32_t user, int32_t type, int32_t index, const void *param) {
    (void)param;
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (user<1 || user>PORTS) return ERR_INVALID_ARG;
    if (type!=0 && type!=2) return ERR_INVALID_ARG; /* standard / special port */
    if (index) return ERR_INVALID_ARG;
    pthread_mutex_lock(&lock);
    int already;
    if (user==1) { already=opened; opened=1; }
    else { /* v1.8: every user 2..4 the game opens joins automatically (see port_gamepad);
            * a basara.ini port.N= binding still pins that user's controller explicitly. */
        already=ports[user-1].opened; ports[user-1].opened=1;
        ports[user-1].last_try=0; /* scan at once, not after the 250 ms throttle */ }
    pthread_mutex_unlock(&lock);
    if (already) return ERR_ALREADY_OPENED;
    LOG_INFO("pad", "scePadOpen called (user=%d, type=%d)", user, type);
    if (user==1) printf("Runtime: pad opened for user 1 (SDL gamepad or keyboard)\n");
    else printf("Runtime: pad opened for user %d (%s)\n",user,
                touch_port_wanted() ? "2 players: touch + gamepad" /* B4S, 2026-12-11 */
                : ports[user-1].want[0] ? "the bound controller" : "auto-join: a pressed controller is claimed");
    return user;
}
static ABI int32_t pad_close(int32_t handle) {
    LOG_INFO("pad", "scePadClose called (handle=%d)", handle);
    if (!handle_open(handle)) return ERR_INVALID_HANDLE;
    if (handle==PAD_HANDLE) opened=0; else ports[handle-1].opened=0;
    return 0;
}
static ABI int32_t pad_read_state(int32_t handle, PadData *data) {
    if (!handle_open(handle)) return ERR_INVALID_HANDLE;
    if (!data) return ERR_INVALID_ARG;
    char line[512];
    line[0]=0;
    /* B4S, 2026-12-10 (b4s/input_latency.h): user 1's read, the one the game makes once per pass of its main loop:
     * B4S_INPUT_JIT may wait here first (no lock held), so the sample is as late as the frame's cap slot allows. */
    const int64_t read_ns=handle==PAD_HANDLE && b4s_lat_read_begin ? b4s_lat_read_begin() : 0;
    int64_t presses[32]; int npresses=0;
    pthread_mutex_lock(&lock);
    if (handle==PAD_HANDLE) {
        sample(data); pad_stats_read(line,sizeof line);
        npresses=read_presses; memcpy(presses,read_press_events,sizeof(int64_t)*(size_t)npresses);
    } else sample_port(data,handle-1);
    ++reads;
    pthread_mutex_unlock(&lock);
    if (read_ns && b4s_lat_note_read) b4s_lat_note_read(read_ns,presses,npresses);
    if (line[0]) fputs(line,stdout);
    flush_port_notifications();
    return 0;
}
/* Buffered read: the port samples once per call, so one entry is returned. B4S: the game does not import
 * scePadRead (only scePadReadState, once a frame); presses between its reads go through pad_latch. */
static ABI int32_t pad_read(int32_t handle, PadData *data, int32_t count) {
    if (!handle_open(handle)) return ERR_INVALID_HANDLE;
    if (!data || count<1 || count>64) return ERR_INVALID_ARG;
    pad_read_state(handle,data);
    return 1;
}
static ABI int32_t pad_info(int32_t handle, ControllerInfo *info) {
    if (!handle_open(handle)) return ERR_INVALID_HANDLE;
    if (!info) return ERR_INVALID_ARG;
    memset(info,0,sizeof(*info));
    info->pixel_density=44.86f; info->resolution_x=1920; info->resolution_y=943;
    info->dead_zone_left=info->dead_zone_right=2;
    /* User 1 ALWAYS reports connected=1 and device_class=0 (STANDARD).
     * This is critical: MT Framework queries this to verify controller presence before
     * accepting input. Without this, the game blocks until a physical gamepad connects. */
    info->connection_type=0; info->connected=1; info->device_class=0;
    pthread_mutex_lock(&lock);
    current_gamepad();
    info->connected_count=connected_count ? connected_count : 1;
    pthread_mutex_unlock(&lock);
    flush_port_notifications();
    return 0;
}
static ABI int32_t pad_vibration(int32_t handle, const uint8_t *param) {
    if (!handle_open(handle)) return ERR_INVALID_HANDLE;
    if (!param) return ERR_INVALID_ARG;
    pthread_mutex_lock(&lock);
    SDL_Gamepad *g=handle==PAD_HANDLE ? current_gamepad() : port_gamepad(handle-1);
    if (touch_port) g=handle==3-touch_port ? gamepad : NULL; /* B4S, 2026-12-11: "2 pemain": the gamepad's own user only */
    if (g) SDL_RumbleGamepad(g,(uint16_t)(param[0]*257),(uint16_t)(param[1]*257),1000);
    pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t pad_ok_handle(int32_t handle) { return handle_open(handle) ? 0 : ERR_INVALID_HANDLE; }
static ABI int32_t pad_ok_handle_flag(int32_t handle, uint8_t flag) { (void)flag; return pad_ok_handle(handle); }
/* DualShock light bar: no host equivalent; a valid handle accepts any colour. */
static ABI int32_t pad_set_light_bar(int32_t handle, const void *color) { if (!color) return ERR_INVALID_ARG; return pad_ok_handle(handle); }

static const RuntimeExport exports[]={
    {"scePadInit",pad_init}, {"scePadOpen",pad_open}, {"scePadClose",pad_close},
    {"scePadReadState",pad_read_state}, {"scePadRead",pad_read},
    {"scePadGetControllerInformation",pad_info}, {"scePadSetVibration",pad_vibration},
    {"scePadResetOrientation",pad_ok_handle},
    {"scePadSetAngularVelocityDeadbandState",pad_ok_handle_flag}, {"scePadSetTiltCorrectionState",pad_ok_handle_flag},
    {"scePadSetMotionSensorState",pad_ok_handle_flag},
    {"scePadSetLightBar",pad_set_light_bar}, {"scePadResetLightBar",pad_ok_handle},
};
uintptr_t runtime_pad_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_pad_report(void) {
    if (b4s_lat_exit_report) b4s_lat_exit_report(); /* B4S, 2026-12-10 */
    printf("Runtime: pad reads=%zu, gamepad=%s; presses received %llu, seen by the game %llu, kept by the latch %llu, "
           "missed %llu (whole 10 s windows)\n",reads,gamepad ? pad_name_of(gamepad) : "none",pad_totals.received,
           pad_totals.seen,pad_totals.kept,pad_totals.missed);
}
