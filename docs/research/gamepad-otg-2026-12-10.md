# USB/OTG gamepads: why they did not work, and the fix (2026-12-10, agent GAMEPAD)

Base: `f7f4491` (static-recomp). Branch `gamepad`: `433d31c` (runtime), `b7b83c4` (app), `996b043` (log lines),
`fb76dbb` (in-game menu), and this doc. Nothing here was run on a phone. The host tests and the libmain builds are
the only runs. [V] = verified (code, build, host test, tester log); [I] = inferred.

Owner's question: "cek kenapa game kita tidak support gamepad OTG, sedangkan di port Quina support OTG".

## Summary

- **Main cause [V, code]:** our runtime only uses pads that SDL calls a *gamepad*, that is, pads with a gamepad mapping.
  - SDL's Android backend makes a mapping by itself only when the pad has one of the A/B/X/Y key codes.
  - Many cheap USB/OTG pads are generic "DirectInput" HID pads with no key layout file of their own. Android gives
    their buttons numbers (`KEYCODE_BUTTON_1..16`), not A/B/X/Y.
  - SDL keeps such a pad as a plain joystick. The runtime never opened it, so no button and **no stick** reached the
    game.
- **More causes [V, code]:**
  - **Keys turn into keyboard keys.** While nobody has opened a pad, SDL turns its keys into keyboard keys: A →
    Return (our OPTIONS), B/Back → Escape, the D-pad → the arrows (our right stick). The testers' logs show those
    "keyboard" presses as pads connect.
  - **No L2/R2 on some pads.** SDL never maps L2/R2 *keys*, so a pad with digital triggers had none.
  - **Numbered pads with 13 or more buttons.** SDL's mask overflows to 0xFFFFFFFF and it maps A/B/X/Y to keys the pad
    never sends.
  - **The wrong pad on port 1.** A second pad, such as an OTG pad next to a Bluetooth one, became Player 2 and looked
    dead in single player.
  - **On the Java side:** cheap pads send their keys with the *keyboard* source. Their Back opened the "Keluar dari
    game?" sheet, and their presses did not hide the touch controls. Any stick noise hid the touch controls.
- **What is not the cause [V]:**
  - The manifest already has `android.hardware.usb.host` and `android.hardware.gamepad` (not required).
  - libmain links the real SDL 3.4.4 with `SDL_JOYSTICK_ANDROID` and `SDL_JOYSTICK_HIDAPI`.
  - SDL 3.4.4 leaves HIDAPI **off** on Android by default, so there is no USB permission dialog. Every pad, USB or
    Bluetooth, is read through Android's own input devices.
  - SDLSurface keeps the focus.
  - No launcher setting turns pads off.
- **Quina's port** never puts a pad through SDL (§4). Its Java code reads Android's key and motion events itself and
  passes the PS4 state to the runtime as a small file. A generic pad's sticks, D-pad and triggers work there at once.
  Its face buttons need the player's own mapping, because Quina's default table only knows the standard key codes.
- **The fix:**
  - The runtime opens every joystick as soon as SDL sees it, and logs it.
  - On Android it gives SDL a mapping for the pads SDL maps badly: numbered buttons in the common PS-style layout,
    L2/R2 keys as triggers, and the 0xFFFFFFFF case.
  - Port 1 goes to the pad the player presses while its own pad had no press.
  - The Java side counts a pad by its device too, hides the touch controls only on a real press, logs every pad with
    what it has, and shows a short notice on connect and disconnect.
  - "Tombol gamepad" and the in-game menu now take numbered buttons.

## 1. The path (input-path.md §1), what changed

- **Before:**
  - `GameActivity.dispatchKeyEvent` / `dispatchGenericMotionEvent` → `SDLActivity` → `SDLSurface.onKey` /
    `SDLGenericMotionListener` → `SDLControllerManager` → JNI `onNativePadDown` / `onNativeJoy` / `onNativeHat` → SDL's
    Android joystick driver.
  - The game's read: `scePadReadState` → `current_gamepad()` → `SDL_GetGamepads()` → `SDL_OpenGamepad` → bindings.
- **New:**
  - The window thread (`bb:window`, `gpu/shim/window.cpp` `PollEvents`) passes SDL's `JOYSTICK_ADDED`/`_REMOVED`
    events to `runtime_pad_sdl_event`. The game's reads also scan every 250 ms (`joy_scan`).
  - Every joystick is opened at once, mapped if needed (`pad_automap.h`), and logged.
  - SDL then lists the mapped pad as a gamepad, and `current_gamepad()` takes it as before.

## 2. Root causes, with evidence

### 2.1 A pad without a gamepad mapping was ignored (main cause) [V]

- **Android:**
  - A generic USB HID pad reports `BTN_TRIGGER..BTN_DEAD` (Linux 288..303).
  - Without a vendor key layout file, Android's `Generic.kl` turns those into `KEYCODE_BUTTON_1..16`. The sticks are
    `AXIS_X/Y` and `Z/RZ` (or `RX/RY`), the D-pad is `AXIS_HAT_X/Y`.
- **SDL Java** (`app/src/main/java/org/libsdl/app/SDLControllerManager.java`):
  - `getButtonMask` (line 400) puts `BUTTON_1..12` at bits 20..31, and `BUTTON_13..16` at `0xFFFFFFFF` ("We're out of
    room", line 480).
- **SDL native** (SDL 3.4.4):
  - `src/joystick/android/SDL_sysjoystick.c` `keycode_to_SDL` numbers `BUTTON_n` as joystick buttons 20..35.
  - `Android_AddJoystick` keeps only the first 16 bits of the mask (and the axis mask) in the GUID.
- **The automatic mapping:**
  - `src/joystick/SDL_gamepad.c` `SDL_CreateMappingForAndroidGamepad` (line 705) returns NULL when none of A/B/X/Y is in
    the mask (line 722: "We don't know what buttons or axes are supported, don't make up a mapping").
  - Android GUIDs hold the device's descriptor CRC and the masks, so SDL's database almost never has an entry for a
    cheap pad.
- **Our runtime** (`runtime/pcport/runtime_pad.c` at f7f4491):
  - Every scan uses `SDL_GetGamepads()`: lines 224 (ports 2..4), 515, 522 and 562 (port 1). Nothing looked at plain
    joysticks.
  - The log said "no gamepad or a port's controller missing; devices re-enumerated: 0 found", as if nothing was
    plugged in.
- **The result:** the whole pad was dead, sticks included, and its first press hid the touch controls (§2.5). That
  left the player with nothing.

The testers' logs (65 extracted sessions):
- Every pad seen has standard key codes, and they all worked: GamePadPlus V3, Xbox One S, Xbox 360 (USB, on a Xiaomi
  2409FPCC4G), Xbox Series X, GameSir X5 Lite.
- No log shows a generic OTG pad, so for the players' reports this cause is inferred from the code [I].
- The phone test in §7 checks it.

### 2.2 The keys of an unopened pad became keyboard keys [V]

- **SDL:** `SDL_sysjoystick.c` `Android_OnPadDown`/`Up` (lines 198-236) send a joystick event only when the joystick is
  open (`item->joystick`). Otherwise they send a *keyboard* key: `button_to_scancode`, lines 173-196.
  - A → Return;
  - B and Back → Escape;
  - Start → Menu;
  - the D-pad → the arrows.
- **Our keyboard defaults:** Return is OPTIONS and the arrows are the right stick (`runtime_pad.c` lines 634, 638).
- **Our runtime:**
  - It opened a pad only inside the game's pad read: once a frame, not during loads or while the in-game menu holds the
    game.
  - It never opened an unmapped pad at all.
- **Evidence:**
  - `up-bd19d4b1/game.log` line 461: "gamepad 4, keyboard 3" in the window where the Xbox One S connected.
  - `up-b4s-log-1.1.1-dev11-lite-20261210-180353/game.log` line 7591: "keyboard 1" as its Xbox 360 connected, during a
    17 s shader stall with no pad reads.
- **The effect:** on an unmapped pad, A opened the game's menu and the D-pad turned the camera ("wrong buttons").

### 2.3 L2/R2 keys were never mapped [V]

- SDL maps the `BUTTON_L2`/`R2` keys as joystick buttons 15/16 (`MISC1`, 16), but its automatic mapping never binds
  them. It makes triggers only from axes, and only with 6 or more axes: `SDL_gamepad.c` lines 793-798.
- The runtime reads L2/R2 as the trigger axes (`runtime_pad.c` line 645).
- So a pad whose triggers are buttons with 4 axes had no L2/R2. That covers many PS3-style clones and pads in D-input
  mode.

### 2.4 The 0xFFFFFFFF button mask [V]

- **The overflow:** a pad that has `BUTTON_13..16` (13 to 16 numbered buttons) gets the mask 0xFFFFFFFF, so all A/B/X/Y
  bits are set.
- **SDL's mapping:** its automatic mapping then binds `a:b0, b:b1, …`. These are keys this pad never sends: it sends
  buttons 20..35.

### 2.5 Smaller causes [V]

- **Port 1 kept its first pad:**
  - `current_gamepad` switches only when port 1 has no pad, or its pad is gone (line 583).
  - Any other pad that a button is pressed on is claimed by auto-join as Player 2 (`port_gamepad`, line 265).
  - So an OTG pad plugged in next to a Bluetooth pad (connected and idle) drove Player 2. It looked dead in single
    player. A gaming phone's built-in controls would do the same.
- **Event source:**
  - `GameActivity.fromGamepad(event.getSource())` (lines 1103, 1106, 1115) looked at the event's source only.
  - Cheap USB pads send their keys with the keyboard source. `GamepadButtons` already knew this (its
    `deviceSources`).
  - Their presses did not hide the touch controls, and their Back key opened the leave sheet instead of reaching the
    game.
- **Stick noise:** any joystick motion event hid the touch controls, the noise of a resting stick included.

### 2.6 Checked and not a cause [V]

- **Manifest:** `android.hardware.usb.host` and `android.hardware.gamepad`, both `required=false`.
  - No `USB_DEVICE_ATTACHED` filter is needed: Android's input devices need no USB permission.
  - With HIDAPI off, nobody asks for one.
- **SDL in libmain:** `runtime/CMakeLists.txt` lines 214-257 (`SDL3::SDL3-static`, `B4S_APP`).
  - The generated `SDL_build_config.h` has `SDL_JOYSTICK_ANDROID 1`, `SDL_JOYSTICK_HIDAPI 1` and `SDL_HAPTIC_ANDROID 1`.
  - The version script exports `JNI_OnLoad`, `SDL_main` and `Java_*`.
  - SDL registers its natives in `JNI_OnLoad`.
- **HIDAPI:** `src/joystick/hidapi/SDL_hidapijoystick_c.h` lines 61-70 make `SDL_HIDAPI_DEFAULT` **false** on Android.
  - The reason given there: "HIDAPI prompts for permissions and acquires exclusive access".
  - Nothing in the runtime sets `SDL_HINT_JOYSTICK_HIDAPI`.
  - The `HIDDeviceManager` Java code (`SDL.setupJNI`, `HIDDeviceManager.acquire` in `SDLActivity.onCreate`) runs, but
    no driver opens a device, so it never asks.
- **Focus:** `SDLSurface` asks for the focus (constructor and `handleResume`), and the touch view is not focusable. Key
  and joystick motion events reach `SDLSurface.onKey` and its motion listener.
- **Touch overlay:** `touch_merge` ORs the buttons and replaces only a stick being touched. A hidden overlay sends a
  released state first (`releaseAll`).
- **Settings:** no launcher switch turns pads off. "Tombol sentuh" only removes the overlay.

## 3. The fix

### 3.1 Runtime (`runtime/pcport/runtime_pad.c`, `runtime/pcport/pad_automap.h`, `runtime/gpu/shim/window.cpp`)

- **Every joystick is opened as it connects** (`joy_scan`, `joy_added`).
  - It runs from the window thread on SDL's `JOYSTICK_ADDED`/`_REMOVED` events, and from the game's reads every 250 ms.
    It runs under the pad lock.
  - An open joystick's keys stay joystick keys: no more Return/Escape/arrows from a pad.
  - It is closed when it goes. At most 16 are tracked.
- **A mapping for the pads SDL maps badly** (Android only; `pad_automap_android`, pure C):
  - **Numbered buttons** (no mapping before, more than 20 buttons): the PS-style generic layout. SDL's own database maps
    the DragonRise "Generic USB Joystick" the same way on Linux:
    - 1 △, 2 ○, 3 ×, 4 □;
    - 5 L1, 6 R1, 7 L2, 8 R2;
    - 9 Select (= TOUCHPAD), 10 Start (= OPTIONS);
    - 11 L3, 12 R3;
    - 13 Home, 14..16 paddles.
    - Standard keys the pad also has (L1/R1, Start, Select, thumbs) keep their place. The D-pad comes from the hat or
      the D-pad keys. The sticks are `a0..a3`.
    - Triggers: the L2/R2 keys or buttons 7/8. Axes 5/6 are used only when no button is a trigger, because a fifth
      axis may be a throttle resting half way.
  - **SDL's automatic mapping without triggers:** `lefttrigger:b15, righttrigger:b16` are added when the pad has L2/R2
    keys.
  - **The 0xFFFFFFFF mask:** standard and numbered bindings both (SDL ORs bindings of one output).
  - **Left alone:**
    - a mapping from SDL's database (a real name);
    - HIDAPI and virtual joysticks;
    - a device with no buttons to press (a remote, a D-pad alone);
    - a second pad of a kind already mapped.
  - The mapping is added with `SDL_AddGamepadMapping("GUID,*,…")`. The name `*` keeps the pad's own name. SDL then sends
    `GAMEPAD_ADDED`, and the scans take it like any other gamepad.
  - `B4S_PAD_AUTOMAP=0` (env.txt) turns this off, for an A/B.
- **Port 1 follows the pad in the player's hands.**
  - A button pressed on another pad (the event watch now sees `JOYSTICK_BUTTON_DOWN` and hat motion from every pad)
    gives port 1 to that pad. That happens only while port 1's own pad has had no press since it became port 1's.
  - Not when a pad is chosen (`BB_GAMEPAD`, `port.1=`), and not once the game has opened user 2..4. In co-op a new
    pad's press still joins as a guest.
  - A pad that auto-join took for a user the game has not opened is taken back.
- **Log lines** (game.log):
  ```
  Runtime: controllers: SDL's HIDAPI driver off (every pad through the system's own drivers; env.txt SDL_JOYSTICK_HIDAPI=1 turns it on)
  Runtime: controller connected: USB Gamepad (vendor 0x0079, product 0x0006; 32 buttons, 4 axes, 0 hats; joystick 12, Android input device): gamepad, B4S's mapping for numbered buttons: 1 triangle, 2 circle, 3 cross, 4 square, 5 L1, 6 R1, 7 L2, 8 R2, 9 TOUCHPAD, 10 OPTIONS, 11 L3, 12 R3 (Tombol gamepad changes them)
  Runtime: gamepad connected: USB Gamepad
  Runtime: gamepad switched to USB Gamepad (a button pressed on it; Xbox One S Controller had no press since it was taken)
  Runtime: controller disconnected: USB Gamepad (joystick 12)
  ```
  - The notes for the other cases:
    - "gamepad, mapped by SDL's controller database";
    - "gamepad, SDL's mapping from its Android key codes" (with "with L2/R2 as buttons (B4S)" when added);
    - "B4S's mapping for every key bit set";
    - "not a gamepad: no mapping, not used";
    - "not used (a virtual controller)".
  - `[PAD_DEBUG] B4S mapping for "…": <the whole mapping string>`.
  - The SDL "buttons" count is SDL's: the highest key bit + 1 (32 for 12 numbered buttons, 36 for the 0xFFFFFFFF case).
- **Headless SDL** (`runtime/b4s/sdl_headless.c`): stubs for the 14 new SDL calls, no joysticks. The adb test binaries
  link as before.

### 3.2 App (`GameActivity.java`, `GamepadButtons.java`, strings)

- **`fromGamepad(InputEvent)`:** the event's source, or its device's sources (not a virtual device).
  - A cheap USB pad's Back now reaches the game (SDL's Back → TOUCHPAD). It no longer opens "Keluar dari game?". The
    phone's own Back and gesture still do.
  - Its presses hide the touch controls.
- **Hiding the touch controls:**
  - They hide on a pad key *press* (not the release of a key held over the menu).
  - Or on real motion: the left stick, the hat or a trigger past half way.
  - Z/RZ/RX/RY are not counted: on a generic pad they can be triggers resting at −1.
  - A touch brings them back (as before).
- **`watchPads()`:** an `InputDeviceListener`. Every gamepad or joystick device is written to game.log when it is
  present at the start, connects or goes. The line holds:
  - name, vendor, product, external or built in;
  - sources;
  - "A/B/X/Y" or "no A/B/X/Y", the number of numbered `BUTTON_n` keys, L2/R2 keys;
  - its joystick axes, controller number and device id.

  Example:
  ```
  B4S UI: gamepad connected: "USB Gamepad" (vendor 0x0079, product 0x0006, external; sources gamepad joystick keyboard; keys: no A/B/X/Y, numbered BUTTON_n x12; axes X Y Z RZ HAT_X HAT_Y; controller 1; device 7)
  ```
  - While playing, an external pad shows a short notice: `game_pad_connected` "Gamepad tersambung: %1$s" /
    "Gamepad connected: %1$s", and `game_pad_disconnected` "Gamepad terputus: %1$s" / "Gamepad disconnected: %1$s".
  - The disconnect notice is skipped when the USB device is still attached 0.7 s later. That case is SDL's HIDAPI
    taking a pad over, only with `SDL_JOYSTICK_HIDAPI=1`.
- **Tombol gamepad:** `keyButton` now takes `BUTTON_1..16` under the names the runtime's mapping gives them (1 → `y`,
  2 → `b`, 3 → `a`, 4 → `x`, …, 13 → `guide`, 14..16 → `paddle1..3`). A generic pad with another layout can be fixed
  there. Its about text (`pad_sheet_about`, both languages) says how numbered pads are mapped.
- **The in-game menu and its sheets** (`PauseMenu.gamepadKey`, `Sheet.inGame`): they took only `BUTTON_A/B` and
  `THUMBL/R`. A generic pad (L3+R3 = its buttons 11+12 opens the menu through the runtime's mapping) could open it but
  not press or close anything. `GamepadButtons.standardKey` now gives its numbered keys the same places: 3 = A,
  2 = B, 11/12 = L3/R3. The D-pad and sticks move the focus through Android's own joystick navigation, as before.
- **`tools/app/check_res_presets.py`:** its stub `BuildConfig` gained `PGO = false`. The PGO round's field broke the
  offline compile of both editions at f7f4491. That was not this change.

## 4. Quina's port, compared (prose; no code taken)

Quina's port (`quinaaa/sengoku-basara-4-android`; `lxnis/sengoku-basara-4-android` is the same history, v0.4.1) is built
on zFitness's gow3_android launcher and runtime, with B4S-Android's .pkg reader and cheats. Its pad handling comes
from gow3_android's `PadBridge` and `PadMapping` (GPL-2.0-or-later). They were read in `F:/basara_work/ref-quina/`,
outside this repository.

- **No SDL for pads.** The game activity overrides `dispatchKeyEvent` and `dispatchGenericMotionEvent`. Every event
  from a gamepad or joystick device goes to a Java bridge. The bridge keeps the set of PS4 buttons held, the sticks,
  the triggers and the hat.
  - On each change it writes them as one line of tokens to a state file ("cross l1 up lx=… ly=… rx=… ry=… l2=… r2=…"),
    by an atomic rename. Axis changes are coalesced to 8 ms.
  - The runtime's pad-file reader polls that file every 20 ms. It is the same mechanism as our `BB_PAD_FILE`.
  - The bridge's own comment says it plainly: there is no SDL gamepad to open in the game's process. Rumble comes back
    the same way, as a file.
- **The mapping is Android's, not SDL's.**
  - Sticks: `AXIS_X/Y` and `AXIS_Z/RZ`.
  - Triggers: the larger of `LTRIGGER`/`BRAKE` and of `RTRIGGER`/`GAS`.
  - D-pad: the hat or the D-pad keys.
  - Buttons: the Linux scan code is preferred when it is in the gamepad range 304..318 (BTN_SOUTH..BTN_THUMBR), else
    the Android key code (`BUTTON_A/B/X/Y`, L1..R2, thumbs, Start, Select, D-pad).
  - A fix for Sony pads swaps scan codes 307/308 (hid-playstation's triangle/square) unless the player mapped them.
- **Player mapping:** a mapping screen stores "scan:n", "key:n" or "axis:n:±" → PS4 button. Any key the pad sends can
  be bound, numbered ones included.
- **Why OTG "just works" there:**
  - Nothing has to recognise the pad first. Any Android input device with joystick axes moves the sticks, the hat moves
    the D-pad, and standard keys press buttons from the first event.
  - A generic numbered pad's face buttons are *not* in their default table either. On such a pad the player maps them
    once in their screen.
  - Ours needed an SDL gamepad mapping before *anything* of the pad reached the game.
- **What theirs lacks** (not a reason to copy it):
  - Every change goes through the file system. It is polled at 20 ms, with no press latch.
  - Rumble works through a second file that Java polls every 40 ms.
  - Player 2 gets a second bridge and file, and the second-lowest controller number is Player 2 when their "2 Players"
    switch is on.
- **What we keep:** our path stays SDL's. That keeps the press latch between reads (input-path.md), the
  `nativeNoteInputTime` latency counting, SDL's rumble, the co-op ports and the L3+R3 menu. The new mapping layer
  covers what Quina's bridge got for free from reading Android's events directly.

## 5. Host tests [V]

- **`tools/bench/pad_automap_test.sh`** (new, pure C, < 1 s; local WSL Ubuntu 24.04, gcc 13.3): `pad_automap: 16
  checks, 0 failed`. The cases:
  - a generic 12-button pad with hat and 4 axes (the exact mapping string);
  - a 13-button pad (0xFFFFFFFF);
  - a standard pad with L2/R2 keys (triggers added);
  - Xbox-style and DualShock 4 pads (left alone);
  - SDL's database, HIDAPI, virtual (left alone);
  - a D-pad-only device (no mapping);
  - a second pad of a mapped kind;
  - 4 and 8 numbered buttons with 6 axes (axis triggers only without trigger buttons);
  - standard L1/R1/Start keys next to numbered faces;
  - a Linux GUID;
  - a small buffer (cut, no overflow);
  - the helpers.
- **`tools/bench/pad_latch_test.sh`** (unchanged test, the runtime with the new code and the headless SDL):
  - `latch: 27 checks, 0 failed; presses received 12, seen 12, kept 8, missed 0`;
  - `plain: 27 checks, 0 failed; presses received 12, seen 4, kept 0, missed 8`.
  - The same as input-path.md §4. It compiles without warnings, and the `__ANDROID__` branch passes a syntax check.
- **Java:** `tools/app/check_res_presets.py` compiles every app source for both editions (OK, both). `check_strings.py`
  passes: OK, aapt2 compiles and links both res folders, 1242 strings, every new name in both languages.

## 6. Builds [V]

- **Where:** rn4qsla, WSL, workspace `~/ag/gamepad`. Its `src/B4S-Android/{runtime,tools,patches}` come from
  `git archive` of `996b043`. `third_party` (FEX, deps) is a link to the shared tree, and the patches are the same as
  the shared tree's.
- **How:** `tools/app/build_native_linux.sh`, NDK r28c, `CPU=v82` and `CPU=v80`, `JOBS=12`, under
  `flock -x ~/ag/b4s-ps4.buildlock`. librecomp is not rebuilt: use the current module.
- **Copies:** with `SHA256SUMS`, in this worktree's `build/out-gamepad/{arm64,armv80}` (not in git).

| File | Size | sha256 |
|---|---:|---|
| `arm64/libmain.so` (v8.2) | 21,263,488 | `113e33cfe247731410c3693766acd3da886fb8d87a6e4e24321e8e5ef0fcf08b` |
| `arm64/unstripped/libmain.so` | 166,178,088 | `d2cd73b7f30c7737c82191a4527c44980e46c9206501cd76ae47f2d33318c7eb` |
| `armv80/libmain.so` (ARMv8.0) | 21,293,632 | `ed3d89d41ac5391f7398c8b82dec807d9bafb2dedfb142907aa59710218c2616` |
| `armv80/unstripped/libmain.so` | 166,235,248 | `eeab488c7977d4da6111db55907807780719caee90e58a05f181b77a466eae01` |

- **The first pass** (from `433d31c`, before the log-line commit) built clean in 247 s (v8.2) and 239 s (v8.0). The
  final pass from `996b043` relinked in 8-9 s (ccache).
- **Warnings:** no new ones in the changed files. The one in `runtime_pad.c` is the old `_GNU_SOURCE` redefinition.
- **Hook libraries:** rebuilt too, sources unchanged. They are in the folders with their sums.
- **Strings:** both stripped libraries hold the new ones:
  - `Runtime: controllers: SDL's HIDAPI driver %s`;
  - `Runtime: controller connected: %s (vendor 0x%04x, …; joystick %u, %s)`;
  - `gamepad, B4S's mapping for numbered buttons…`;
  - `Runtime: gamepad switched to %s…`.
- **Exports:** 85 `Java_*`, as before.
- **APK:** stage these over the current `build/app-native` libmain (v8.2) and the ARMv8.0 folder's (v8.0). The app's
  Java changes are in the same branch (`b7b83c4`, `fb76dbb`).

## 7. Phone test plan (owner's Poco X6 with a USB-C OTG pad; not run)

Use the APK with this round's libmain (v8.2). Send the logs with Kirim Log after each step group, then run:

```
grep -E "controllers: SDL|controller (dis)?connected|gamepad (connected|disconnected|present|switched)|^Pad input|B4S mapping" game.log
```

1. **Start with no pad.**
   - Expect `Runtime: controllers: SDL's HIDAPI driver off (...)` once.
   - The touch controls work as before.
2. **Hot-plug the OTG pad at the title screen** (before the boot movie if possible, and once more in a battle).
   - Within about 3 s (SDL polls Android's devices every 3 s), expect three lines:
     - `B4S UI: gamepad connected: "<name>" (vendor …, product …; sources …; keys: …; axes …)`;
     - `Runtime: controller connected: <name> (…; Android input device): gamepad, <how it is mapped>`;
     - `Runtime: gamepad connected: <name>`.
   - The notice "Gamepad tersambung: <name>" shows.
   - Note the vendor/product, the "keys:" part and the mapping note. Generic pads say "no A/B/X/Y, numbered BUTTON_n
     xN" and "B4S's mapping for numbered buttons".
3. **Every button,** in the menus and in a battle:
   - △○×□, L1/R1, L2/R2, L3/R3, Start (OPTIONS), Select (TOUCHPAD: the left touchpad click), both sticks, the D-pad.
   - The `Pad input` lines should count them under "gamepad" with "keyboard 0".
   - A face button in the wrong place means a pad with another layout: set it in Pengaturan › Kontrol › Tombol gamepad
     (press the pad's button there), restart the game and check again.
   - Report the pad's name and the order you found.
   - L3+R3 opens the in-game menu. The D-pad moves, × presses, ○ closes (also on a generic pad).
4. **The touch controls:**
   - The first pad press hides them; a touch brings them back.
   - Then put the pad down untouched for a minute: they must stay visible (stick noise no longer hides them).
5. **The pad's Back/Select** goes to the game as TOUCHPAD. It must not open "Keluar dari game?". The phone's own back
   gesture still opens it.
6. **Unplug during a battle,** then plug in again:
   - "Gamepad terputus: <name>" shows, and `controller disconnected` is logged.
   - Touch takes over after a touch.
   - After re-plugging, the pad drives the game again without a restart.
7. **Two pads, single player (if a Bluetooth pad is at hand):**
   - Connect the Bluetooth pad first and do not touch it. Plug in the OTG pad and press only that one.
   - Expect `gamepad switched to <OTG pad> (a button pressed on it; <BT pad> had no press since it was taken)`, and the
     OTG pad drives Player 1.
8. **A/B of the cause:** env.txt `B4S_PAD_AUTOMAP=0`, then start the game with the same pad.
   - A generic pad is "not a gamepad: no mapping, not used" again, and does nothing.
   - Delete the line afterwards.
9. **Optional:** env.txt `SDL_JOYSTICK_HIDAPI=1` with an Xbox/PlayStation USB pad.
   - Android asks once for USB access. The connect line says "SDL HIDAPI" after "Izinkan".
   - "Batal" leaves it as an Android input device.
   - Only for comparing; the default stays off.
10. **Regression:** a pad with standard keys (Xbox, DualShock, the testers' GamePadPlus or GameSir) works as before.
    - Its connect line says "SDL's mapping from its Android key codes" or "SDL's controller database".
    - Holding a button through a menu's auto-repeat is unchanged.
    - L3+R3 still opens the in-game menu.

## 8. Risks and open questions

- **The layout is a guess.** The PS-style layout fits the DragonRise family and its clones. A Logitech-style D-input
  pad (1 □, 2 ×, 3 ○, 4 △) usually has an Android key layout file of its own and does not reach this code. If it does,
  its faces are rotated until the player sets them in Tombol gamepad.
- **Axes:** the right stick is assumed on the third and fourth sorted axes (`Z/RZ` or `RX/RY`). A pad with 5 axes
  where `RX` is a throttle would put the right stick wrong. The Java log line lists the axes, so a report tells.
  Remapping axes is not offered.
- **Remap names:** Tombol gamepad's names for `BUTTON_n` hold only for pads that get B4S's numbered mapping. A pad with
  A/B/X/Y keys *and* extra numbered keys would see "y" mean its Y key, not its button 1. Rare.
- **Who holds port 1:**
  - Port 1 goes over only while its pad had no press. Two players who both have pads and press within the first
    seconds of single player get "the first pad pressed is Player 1".
  - In co-op, once the game opens user 2, nothing moves.
- **Window-thread hook:** `runtime_pad_sdl_event` takes the pad lock on the window thread for the scan (a few SDL
  calls). The lock order stays pad lock → SDL's joystick lock everywhere. The event watch never takes the pad lock.
- **Still slow:** SDL itself sees a new Android device only every 3 s (`ANDROID_JoystickDetect`). Asking SDL to poll
  from the Java listener was left out: it would run SDL's joystick code on the UI thread, possibly before the subsystem
  is up.
- **Open:**
  - The owner's own OTG pad's name, vendor/product and "keys:" line. With them a pad can be given an exact mapping if
    the default is wrong.
  - Whether any tester has a generic pad. No tester log so far shows one.
  - Whether `SDL_JOYSTICK_HIDAPI=1` is worth offering (DualShock touchpad, light bar, gyro over USB) against its USB
    permission dialog and exclusive access.
