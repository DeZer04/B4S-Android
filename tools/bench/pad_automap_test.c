/* B4S-Android: host test of the gamepad mappings B4S adds for Android pads (runtime/pcport/pad_automap.h; B4S, 2026-12-10,
 * agent GAMEPAD, docs/research/gamepad-otg-2026-12-10.md). The pads are given as SDL's Android joystick driver describes
 * them: the GUID (bus Bluetooth, the button mask's first 16 bits and the axis mask in its last four bytes), the number of
 * buttons (the highest button bit + 1, 36 for the mask 0xFFFFFFFF) and axes, and SDL's mapping before (its automatic one
 * from SDL_gamepad.c SDL_CreateMappingForAndroidGamepad, one from its database, or none).
 *
 * Built and run by pad_automap_test.sh; exit status 1 when a case differs. */
#include <stdio.h>
#include <string.h>

#include "pad_automap.h"

static int failures, checks;

/* A GUID as SDL_sysjoystick.c Android_AddJoystick makes it (vendor 0x0079, product 0x0006: a DragonRise pad). */
static void android_guid(unsigned char g[16], unsigned button_mask, unsigned axis_mask) {
    memset(g, 0, 16);
    g[0] = 0x05;               /* SDL_HARDWARE_BUS_BLUETOOTH, the driver's choice for every pad */
    g[2] = 0x34; g[3] = 0x12;  /* the CRC of the device's descriptor */
    g[4] = 0x79;               /* vendor */
    g[8] = 0x06;               /* product */
    g[12] = (unsigned char)(button_mask & 0xff);
    g[13] = (unsigned char)(button_mask >> 8 & 0xff);
    g[14] = (unsigned char)(axis_mask & 0xff);
    g[15] = (unsigned char)(axis_mask >> 8 & 0xff);
}

static void check(const char *what, const unsigned char g[16], int buttons, int axes, const char *existing, int want_kind,
                  const char *want, const char *const *contains, const char *const *lacks) {
    char out[1024];
    const int kind = pad_automap_android(g, buttons, axes, existing, out, sizeof out);
    int ok = kind == want_kind && (!want || !strcmp(out, want));
    for (const char *const *c = contains; c && *c; ++c) if (!strstr(out, *c)) ok = 0;
    for (const char *const *c = lacks; c && *c; ++c) if (strstr(out, *c)) ok = 0;
    ++checks;
    if (!ok) {
        ++failures;
        printf("FAIL: %s: kind %d (want %d), \"%s\"%s%s%s\n", what, kind, want_kind, out, want ? " (want \"" : "",
               want ? want : "", want ? "\")" : "");
    } else {
        printf("ok:   %s: kind %d \"%s\"\n", what, kind, out);
    }
}

/* SDL's automatic mapping for a mask (its rules, SDL 3.4.4), as SDL_GetGamepadMappingForID returns it. */
static const char *AUTO_STANDARD_4AXES =
    "05003412790000000600000xxxx00000,*,a:b0,b:b1,x:b2,y:b3,back:b4,start:b6,leftstick:b7,rightstick:b8,"
    "leftshoulder:b9,rightshoulder:b10,dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,leftx:a0,lefty:a1,rightx:a2,righty:a3,"
    "platform:Android";

int main(void) {
    unsigned char g[16];

    /* 1. A generic USB pad (DirectInput: BTN_TRIGGER.. -> BUTTON_1..12), a hat, two sticks: SDL made no mapping. */
    android_guid(g, 0x7800 /* the hat's D-pad bits */, 0x000f);
    check("generic USB pad, 12 numbered buttons, hat, 4 axes", g, 32, 4, NULL, PAD_AUTOMAP_NUMBERED,
          "dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,y:b20,b:b21,a:b22,x:b23,leftshoulder:b24,rightshoulder:b25,"
          "lefttrigger:b26,righttrigger:b27,back:b28,start:b29,leftstick:b30,rightstick:b31,leftx:a0,lefty:a1,rightx:a2,"
          "righty:a3,",
          NULL, NULL);

    /* 2. The same pad with 13 buttons (the PS button): getButtonMask's 0xFFFFFFFF, SDL's mapping a:b0 ... */
    android_guid(g, 0xffff, 0x000f);
    {
        static const char *const has[] = {"a:b0,", "a:b22,", "y:b20,", "lefttrigger:b15,", "lefttrigger:b26,",
                                          "righttrigger:b27,", "guide:b32,", "paddle3:b35,", "leftx:a0,", "righty:a3,", NULL};
        static const char *const not_has[] = {"a4", NULL};
        check("13-button pad, mask 0xFFFFFFFF (SDL maps a:b0 the pad never sends)", g, 36, 4,
              "05003412790000000600000ffff0f00,*,a:b0,b:b1,x:b2,y:b3,back:b4,guide:b5,start:b6,leftstick:b7,rightstick:b8,"
              "leftshoulder:b9,rightshoulder:b10,dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,leftx:a0,lefty:a1,rightx:a2,"
              "righty:a3,platform:Android",
              PAD_AUTOMAP_ALL_BITS, NULL, has, not_has);
    }

    /* 3. A standard Android pad whose L2/R2 are keys (BUTTON_L2/R2: buttons 15, 16) and 4 axes: SDL's mapping has no
     *    trigger at all. */
    android_guid(g, 0xffdf, 0x000f);
    check("standard pad, L2/R2 keys, 4 axes: triggers added", g, 17, 4, AUTO_STANDARD_4AXES, PAD_AUTOMAP_TRIGGERS,
          "a:b0,b:b1,x:b2,y:b3,back:b4,start:b6,leftstick:b7,rightstick:b8,leftshoulder:b9,rightshoulder:b10,dpup:b11,"
          "dpdown:b12,dpleft:b13,dpright:b14,leftx:a0,lefty:a1,rightx:a2,righty:a3,platform:Android,lefttrigger:b15,"
          "righttrigger:b16,",
          NULL, NULL);

    /* 4. An Xbox-style pad: analog triggers on the 5th and 6th axes, no L2/R2 keys: nothing to add. */
    android_guid(g, 0x7fdf, 0x003f);
    check("Xbox-style pad, analog triggers", g, 15, 6,
          "05003412790000000600000df7f3f00,*,a:b0,b:b1,x:b2,y:b3,back:b4,start:b6,leftstick:b7,rightstick:b8,"
          "leftshoulder:b9,rightshoulder:b10,dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,leftx:a0,lefty:a1,rightx:a2,"
          "righty:a3,lefttrigger:a4,righttrigger:a5,platform:Android",
          PAD_AUTOMAP_KEEP, "", NULL, NULL);

    /* 5. A DualShock 4 (hid-sony): L2/R2 keys and trigger axes, the guide button, 17 buttons: SDL's mapping stays. */
    android_guid(g, 0xffff, 0x003f);
    check("DualShock 4: L2/R2 keys and trigger axes", g, 17, 6,
          "05003412790000000600000ffff3f00,*,a:b0,b:b1,x:b2,y:b3,back:b4,guide:b5,start:b6,leftstick:b7,rightstick:b8,"
          "leftshoulder:b9,rightshoulder:b10,dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,leftx:a0,lefty:a1,rightx:a2,"
          "righty:a3,lefttrigger:a4,righttrigger:a5,platform:Android",
          PAD_AUTOMAP_KEEP, "", NULL, NULL);

    /* 6. A mapping from SDL's database (a real name): made for this pad, left alone even without triggers. */
    android_guid(g, 0x7800, 0x000f);
    check("SDL database mapping", g, 32, 4, "05003412790000000600000007800f00,Generic Pad,a:b22,b:b21,platform:Android",
          PAD_AUTOMAP_KEEP, "", NULL, NULL);

    /* 7. A HIDAPI pad ('h' where an axis mask would be): its own driver's mapping. */
    android_guid(g, 0, 0);
    g[14] = 'h';
    check("HIDAPI pad", g, 15, 6, NULL, PAD_AUTOMAP_KEEP, "", NULL, NULL);

    /* 8. A virtual joystick ('v'). */
    g[14] = 'v';
    check("virtual joystick", g, 32, 4, NULL, PAD_AUTOMAP_KEEP, "", NULL, NULL);

    /* 9. A device with a D-pad and no button to press (a remote, a stick): not made a gamepad. */
    android_guid(g, 0x7800, 0x0003);
    check("D-pad only, no buttons", g, 15, 2, NULL, PAD_AUTOMAP_KEEP, "", NULL, NULL);

    /* 10. A second pad of a kind B4S mapped already (same GUID): its mapping is there, nothing more. */
    android_guid(g, 0x7800, 0x000f);
    check("second pad of a B4S-mapped kind", g, 32, 4,
          "05003412790000000600000007800f00,*,dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,y:b20,b:b21,a:b22,x:b23,"
          "platform:Android",
          PAD_AUTOMAP_KEEP, "", NULL, NULL);

    /* 11. A numbered pad with 4 buttons and 6 axes: the 5th and 6th axes are L2/R2 (no button for them). */
    android_guid(g, 0x7800, 0x003f);
    {
        static const char *const has[] = {"y:b20,", "x:b23,", "lefttrigger:a4,", "righttrigger:a5,", NULL};
        static const char *const not_has[] = {"b24", "b26", NULL};
        check("4 numbered buttons, 6 axes", g, 24, 6, NULL, PAD_AUTOMAP_NUMBERED, NULL, has, not_has);
    }

    /* 12. A numbered pad with 8 buttons and 6 axes: buttons 7 and 8 are L2/R2, the axes are not (a throttle). */
    {
        static const char *const has[] = {"lefttrigger:b26,", "righttrigger:b27,", NULL};
        static const char *const not_has[] = {"a4", "a5", NULL};
        check("8 numbered buttons, 6 axes", g, 28, 6, NULL, PAD_AUTOMAP_NUMBERED, NULL, has, not_has);
    }

    /* 13. Standard keys next to numbered ones (L1/R1 and Start as keys, faces numbered): the keys keep their place. */
    android_guid(g, 0x7840 | 0x0600, 0x000f); /* start (6), L1 (9), R1 (10), the D-pad */
    {
        static const char *const has[] = {"start:b6,", "leftshoulder:b9,", "rightshoulder:b10,", "a:b22,", NULL};
        static const char *const not_has[] = {"start:b29", "leftshoulder:b24", "rightshoulder:b25", NULL};
        check("numbered faces, L1/R1/Start keys", g, 32, 4, NULL, PAD_AUTOMAP_NUMBERED, NULL, has, not_has);
    }

    /* 14. A Linux evdev GUID (bus USB): never this code's (the runtime only asks on Android anyway). */
    android_guid(g, 0x7800, 0x000f);
    g[0] = 0x03;
    check("Linux USB GUID", g, 32, 4, NULL, PAD_AUTOMAP_KEEP, "", NULL, NULL);

    /* 15. A small buffer: cut, never past its end. */
    {
        char small[24];
        memset(small, 'X', sizeof small);
        android_guid(g, 0x7800, 0x000f);
        const int kind = pad_automap_android(g, 32, 4, NULL, small, 16);
        ++checks;
        if (kind != PAD_AUTOMAP_NUMBERED || strlen(small) >= 16 || small[16] != 'X') {
            ++failures;
            printf("FAIL: small buffer: kind %d, \"%.16s\", guard '%c'\n", kind, small, small[16]);
        } else {
            printf("ok:   small buffer: \"%s\"\n", small);
        }
    }

    /* 16. The helpers. */
    {
        char name[64];
        pad_automap_name("0500,My Pad,a:b0", name, sizeof name);
        const int ok = !strcmp(name, "My Pad") && !strcmp(pad_automap_bindings("0500,My Pad,a:b0"), "a:b0") &&
                       pad_automap_has("a:b0,lefttrigger:a4,", "lefttrigger") &&
                       !pad_automap_has("a:b0,+lefttrigger:a4,", "lefttrigger") && !pad_automap_has("leftx:a0", "left");
        ++checks;
        if (!ok) { ++failures; printf("FAIL: helpers\n"); } else printf("ok:   helpers\n");
    }

    printf("pad_automap: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
