/* B4S, 2026-12-10 (agent GAMEPAD, docs/research/gamepad-otg-2026-12-10.md): a gamepad mapping for the Android pads that SDL
 * maps badly or not at all. Pure, with no SDL calls: pcport/runtime_pad.c applies the result with SDL_AddGamepadMapping, and
 * tools/bench/pad_automap_test.c checks it on the host.
 *
 * SDL's Android joystick driver (SDL 3.4.4 src/joystick/android/SDL_sysjoystick.c, keycode_to_SDL) numbers a pad's buttons
 * by their Android key codes:
 *   0 A, 1 B, 2 X, 3 Y, 4 BACK/SELECT, 5 MODE, 6 START/MENU, 7 THUMBL, 8 THUMBR, 9 L1, 10 R1, 11..14 the D-pad (a hat is
 *   turned into these too), 15 L2, 16 R2, 17 C, 18 Z, 20..35 BUTTON_1..BUTTON_16.
 * The GUID keeps the first 16 bits of the pad's button mask (bits as above; bit 15 L2) in bytes 12-13, and its axis mask
 * in bytes 14-15. The axes are sorted X, Y, RX, RY, Z, RZ, then the triggers (SDLControllerManager.RangeComparator).
 *
 * SDL's own Android mapping (SDL_gamepad.c SDL_CreateMappingForAndroidGamepad) has two gaps:
 *  - without one of A/B/X/Y in the mask it makes no mapping at all. The pad stays a plain joystick, SDL_GetGamepads()
 *    never lists it, and the runtime never opened it. That is every pad whose buttons Android only knows by number
 *    (BUTTON_1..16: a generic USB "DirectInput" pad, Linux BTN_TRIGGER..BTN_DEAD, Generic.kl) and has no key layout file
 *    of its own: most cheap OTG pads;
 *  - it never maps the L2/R2 keys (buttons 15 and 16). A pad whose triggers are buttons (no LTRIGGER/BRAKE axis, fewer
 *    than 6 axes) has no L2/R2;
 *  - a pad with BUTTON_13..16 gets the mask 0xFFFFFFFF (SDLControllerManager.getButtonMask: "out of room"), so SDL maps
 *    a:b0, b:b1 ... to keys the pad never sends.
 *
 * The numbered buttons get the layout of the common PS-style generic pads (DragonRise "Generic USB Joystick" and its
 * clones; SDL's own database maps them the same way on Linux): 1 △, 2 ○, 3 ×, 4 □, 5 L1, 6 R1, 7 L2, 8 R2, 9 Select,
 * 10 Start, 11 L3, 12 R3, 13 the PS/Home button, 14..16 paddles. Pengaturan › Kontrol › Tombol gamepad changes them
 * (GamepadButtons.keyButton names BUTTON_n the same way). */
#ifndef B4S_PAD_AUTOMAP_H
#define B4S_PAD_AUTOMAP_H

#include <stdio.h>
#include <string.h>

enum {
    PAD_AUTOMAP_KEEP = 0,     /* nothing to add: SDL's mapping (or none) stays */
    PAD_AUTOMAP_TRIGGERS = 1, /* SDL's automatic mapping plus L2/R2 as the buttons 15/16 */
    PAD_AUTOMAP_NUMBERED = 2, /* no mapping before: the B4S default (numbered buttons, D-pad, sticks) */
    PAD_AUTOMAP_ALL_BITS = 3, /* SDL's automatic mapping for the mask 0xFFFF... replaced: standard and numbered both */
};

/* A GUID made by SDL's Android joystick driver: bus Bluetooth (the driver always says so) and an axis mask where the other
 * drivers keep their signature letter ('h' HIDAPI, 'v' virtual: 0x68, 0x76; an axis mask never has bit 0x40). */
static inline int pad_automap_android_guid(const unsigned char g[16]) {
    return g[0] == 0x05 && g[1] == 0x00 && g[14] <= 0x3f;
}

/* The name field of SDL_GetGamepadMappingForID's "GUID,name,bindings" into name (empty when there is none). */
static inline void pad_automap_name(const char *mapping, char *name, size_t size) {
    name[0] = 0;
    const char *a = mapping ? strchr(mapping, ',') : NULL;
    if (!a || !size) return;
    const char *b = strchr(a + 1, ',');
    size_t n = b ? (size_t)(b - a - 1) : strlen(a + 1);
    if (n >= size) n = size - 1;
    memcpy(name, a + 1, n);
    name[n] = 0;
}

/* The bindings of a mapping string (after its second comma), "" when there are none. */
static inline const char *pad_automap_bindings(const char *mapping) {
    const char *a = mapping ? strchr(mapping, ',') : NULL;
    const char *b = a ? strchr(a + 1, ',') : NULL;
    return b ? b + 1 : "";
}

/* `bindings` holds this output name ("lefttrigger" finds "lefttrigger:..." only, at the start or after a comma). */
static inline int pad_automap_has(const char *bindings, const char *output) {
    const size_t n = strlen(output);
    for (const char *p = bindings; p && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : NULL) {
        if (!strncmp(p, output, n) && p[n] == ':') return 1;
    }
    return 0;
}

static inline void pad_automap_add(char *out, size_t size, const char *output, char kind, int index, int limit) {
    if (index >= limit) return; /* the pad has no such button or axis */
    const size_t n = strlen(out);
    if (n < size) snprintf(out + n, size - n, "%s:%c%d,", output, kind, index);
}

/* The mapping to add for an Android joystick (pad_automap_android_guid) with nbuttons buttons and naxes axes, whose
 * mapping now is `existing` (SDL_GetGamepadMappingForID: "GUID,name,bindings", or NULL). Writes the bindings
 * ("a:b22,b:b21,...") to out and says which case it is; PAD_AUTOMAP_KEEP with out "" when nothing is to change: a mapping
 * from SDL's database (a real name: it was made for this pad), one that already has its triggers or B4S's numbered
 * buttons, or a device without the buttons of a gamepad. The caller adds "GUID,*," in front (the name "*": SDL shows the
 * joystick's own name). */
static inline int pad_automap_android(const unsigned char g[16], int nbuttons, int naxes, const char *existing, char *out,
                                      size_t size) {
    static const char *const standard[15] = {"a", "b", "x", "y", "back", "guide", "start", "leftstick", "rightstick",
                                             "leftshoulder", "rightshoulder", "dpup", "dpdown", "dpleft", "dpright"};
    static const char *const numbered[16] = {"y", "b", "a", "x", "leftshoulder", "rightshoulder", "lefttrigger",
                                             "righttrigger", "back", "start", "leftstick", "rightstick", "guide",
                                             "paddle1", "paddle2", "paddle3"};
    const unsigned mask = (unsigned)g[12] | (unsigned)g[13] << 8;
    if (!size) return PAD_AUTOMAP_KEEP;
    out[0] = 0;
    if (!pad_automap_android_guid(g) || nbuttons <= 0) return PAD_AUTOMAP_KEEP;
    if (existing) {
        char name[64];
        pad_automap_name(existing, name, sizeof name);
        const char *bindings = pad_automap_bindings(existing);
        if (strcmp(name, "*")) return PAD_AUTOMAP_KEEP;         /* SDL's database: made for this pad */
        if (strstr(bindings, ":b20,")) return PAD_AUTOMAP_KEEP; /* B4S's own, from a pad like this one */
        if (!(mask == 0xffff && nbuttons >= 36)) {
            /* SDL's automatic mapping: L2/R2 added when the pad has their keys and the mapping no trigger. */
            const int l2 = (mask & 0x8000) && !pad_automap_has(bindings, "lefttrigger");
            const int r2 = (mask & 0x8000) && !pad_automap_has(bindings, "righttrigger") && nbuttons > 16;
            if (!l2 && !r2) return PAD_AUTOMAP_KEEP;
            snprintf(out, size, "%s", bindings);
            const size_t n = strlen(out);
            if (n && out[n - 1] != ',' && n + 1 < size) strcat(out, ",");
            if (l2) pad_automap_add(out, size, "lefttrigger", 'b', 15, nbuttons);
            if (r2) pad_automap_add(out, size, "righttrigger", 'b', 16, nbuttons);
            return PAD_AUTOMAP_TRIGGERS;
        }
        /* mask 0xFFFF with 36 buttons: SDL's a:b0, b:b1 ... are keys the pad may never send; built again below. */
    } else if (nbuttons <= 20) {
        /* No numbered buttons and no face button (else SDL would have mapped it): a remote, a D-pad, a stick alone.
         * Not taken for a gamepad (it would hold port 1 with nothing to press). */
        return PAD_AUTOMAP_KEEP;
    }
    const int all_bits = existing != NULL;
    int lt = 0, rt = 0;
    for (int b = 0; b < 15; ++b) {
        if (mask & 1u << b) pad_automap_add(out, size, standard[b], 'b', b, nbuttons);
    }
    if (mask & 0x8000) { /* L2/R2 keys */
        pad_automap_add(out, size, "lefttrigger", 'b', 15, nbuttons);
        pad_automap_add(out, size, "righttrigger", 'b', 16, nbuttons);
        lt = nbuttons > 15;
        rt = nbuttons > 16;
    }
    for (int i = 0; i < 16; ++i) {
        const int b = 20 + i;
        if (b >= nbuttons) break;
        /* Standard keys the pad also has keep their place; a numbered button is never a second D-pad or L1. */
        if (!all_bits) {
            if (!strcmp(numbered[i], "leftshoulder") && (mask & 1u << 9)) continue;
            if (!strcmp(numbered[i], "rightshoulder") && (mask & 1u << 10)) continue;
            if (!strcmp(numbered[i], "back") && (mask & 1u << 4)) continue;
            if (!strcmp(numbered[i], "start") && (mask & 1u << 6)) continue;
            if (!strcmp(numbered[i], "leftstick") && (mask & 1u << 7)) continue;
            if (!strcmp(numbered[i], "rightstick") && (mask & 1u << 8)) continue;
            if (!strcmp(numbered[i], "guide") && (mask & 1u << 5)) continue;
        }
        pad_automap_add(out, size, numbered[i], 'b', b, nbuttons);
        if (i == 6) lt = 1;
        if (i == 7) rt = 1;
    }
    pad_automap_add(out, size, "leftx", 'a', 0, naxes);
    pad_automap_add(out, size, "lefty", 'a', 1, naxes);
    pad_automap_add(out, size, "rightx", 'a', 2, naxes);
    pad_automap_add(out, size, "righty", 'a', 3, naxes);
    /* Analog triggers only where no button is L2/R2 (a fifth or sixth axis may be a throttle resting half way). */
    if (naxes >= 6 && !lt) pad_automap_add(out, size, "lefttrigger", 'a', 4, naxes);
    if (naxes >= 6 && !rt) pad_automap_add(out, size, "righttrigger", 'a', 5, naxes);
    return all_bits ? PAD_AUTOMAP_ALL_BITS : PAD_AUTOMAP_NUMBERED;
}

#endif
