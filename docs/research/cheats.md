# Cheats: 1 Hit Kill, Basara Unlimited, Sengoku Drive Unlimited (2026-12-07)

The three cheats are opt-in. In the launcher they live under Pengaturan › Lanjutan › "Cheat" (master switch, off by
default) with one switch per cheat. In game, the overlay menu (Insert or L3+R3) shows a "Cheat" section in the Game
tab, which switches each cheat live. All three target CUSA01159 update 01.02 only.

## Sources
- **Basara and Drive:** krixsan's PC port, `launcher/basara4_cheats.py` (GPL-2.0-or-later, "Q8Despair / krixsan"). Its
  "infinite_basara" cheat is split in two here; the hooks, their original bytes and the cave logic are his.
- **1 Hit Kill:** this repository (agent CHEAT). The side test was found in the v1.02 eboot; the evidence is below.
- **GoldHEN:** the cheat file for this version (`CUSA01159_01.02.json`) has only gold, coins and points; none of
  these three.

## How it is applied
- `tools/bbprobe/make_cheats.py` writes `patches-cheats.bin` (G3PATCH2: 6 writes, 371 B, base 0x400000). It holds
  every hook and code cave. The bundled copy is `app/src/main/assets/boot/patches-cheats.bin`, md5 `87159c0c`.
- With "Cheat" on, the launcher lays it over the preset's file, after `patches-noshadow.bin`
  (`AppFiles.patchLayers` / `layerPatches`). Off, the file in force is byte-identical to before.
- **Hooks:** a 5-byte `jmp` into a cave in the zero run 0x1063e58..0x1064220 of the text segment. That is after the
  font canary trampoline and the model LOD slots. krixsan's own cave region (0x106f600..) is not used.
- **Caves:** each reads its flag byte and, while it is 0, runs only the instructions the hook replaced.
- **Flags:** `FLAGS = 0x153df00`: +0 1 Hit Kill, +1 Basara, +2 Drive. That is past the end of the eboot's data
  segment (0x153de50), on its last page, which the loader maps read/write. No game code runs there, so FEX sees no
  code change when they flip.
- **Who sets the flags:**
  - `runtime/b4s/loader.c` (`setup_cheats`), once all five hooks are found in the image, from
    `B4S_CHEATS=onehit,basara,drive`. GameActivity sets that from the launcher's switches.
  - The overlay menu flips them through `b4s_cheat_flags()`. The menu's changes are not saved.

## The cheats
| Cheat | Hook (v1.02) | What the cave does while its flag is set |
|---|---|---|
| 1 Hit Kill | `cCharaStatus::AddLife` 0x1b2280 (esi = delta) | for an **enemy** unit, a negative delta becomes −(life + 1): the hit is lethal |
| Basara | `SetBasaraGauge` 0x1b2ae0, `AddBasaraGauge` 0x1b2b70 | a player's BASARA gauge ([+0x3d8]) set to its maximum ([+0x3dc]) |
| Drive | sPlCtrl voltage update 0x74bf0, at 0x74d81 and 0x750fd | each player's Boost (Iki / Sengoku Drive) gauge filled to [+0x65c]; the active Boost timer [+0x5ec] kept at 0 |

**"Enemy" for 1 Hit Kill:**
- The unit's side byte (faf, `[status+0x3e0]`) is 1..4.
- The game's own relation test (IsFriend, 0x5e00: the relation manager's bit table at `[mgr+0xdbf8+8·side]` → bit
  of `[+0x18]`) says neither the unit's side nor the player's side 0 counts the other as a friend. sPlCtrl sets
  every player's status side to 0.
- **Never affected:**
  - a player (`[+0x148] & 3`);
  - a unit the game keeps from damage (`[+0x149] & 0x42`);
  - a unit the game keeps from dying (`[+0x146] & 8`).
- The scripted HP floor (`[+0x3bc]`) that AddLife applies after the cave still holds, so story generals that must
  survive a phase still do.

## Module
- **Variants:** `build/cheatmod/cheatmod_build.sh` lifts all6c-lod with `patches-cheats.bin` added (every preset, the
  menu and LOD files). Result: `librecomp-cheat.so`, 111,733,712 B, md5 `ee3ee720`. Variants: `g_1b2280_p183679fe`,
  `g_1b2ae0_pab57e8c3`, `g_1b2b70_p88635958`, `g_74bf0_p9052bb7d`.
- **They run under FEX:** the four hooked functions jump into patch code outside themselves, so the bridge runs them
  under FEX, like the font canary. Native callers that call their lift directly reach the variants.
  - Two of them run every frame per player: AddBasaraGauge and the voltage update.
  - Cost: a few µs a frame, not measured on a phone.
- **check_patches.py --module:** with this module, every bundled preset passes, with the cheats layered on it and
  with patches-noshadow.bin + the cheats layered on it (26 of 26).

## Phone check
- **game.log:**
  - the device line says `cheats: patches-cheats.bin in force; at the start: ...`;
  - the loader prints the flags it set;
  - `Menu: cheat <name> = 0/1 (live)` appears when the menu flips one.
- **On screen:**
  - the BASARA gauge stays full after a BASARA attack;
  - Sengoku Drive does not end;
  - enemy soldiers and generals fall to one hit, while allied units (the NPCs fighting beside the player) take normal
    damage.

## Risks
- Not yet run on a phone.
- Cheats can break story events and trophies; the launcher and the menu say so.
- A unit whose side relation changes mid-battle (betrayal events) follows the relation table at the moment of the hit.

## Update 2026-12-08 (dev43): 1 Hit Kill moved to SetLife; the cheats always in the menu

- **Why 1 Hit Kill did nothing in dev41:** battle damage does not go through AddLife. Probes on the 15
  instructions that write a unit's life from a register (scratchpad `re1hit/make_lifeprof.py`, a FEX-only run on the
  Poco X6 while the owner hit soldiers and a general): `cCharaStatus::SetLife` (0x1b2130, its write at 0x1b2175)
  1,627 times, AddLife's write (0x1b22e2) 3 times. An AddLife cave counter stayed at 0 in native and FEX runs.
- **The hook now:** `SET_LIFE` 0x1b2130 (6 bytes, `mov eax, [rdi+0x3b4]`) jumps to a cave at 0x1064050: with
  the onehit flag on, a lower life for an enemy unit becomes -1 (the same tests as before: no player, not kept from
  damage or dying, a side 1..4 that is no friend of side 0). SetLife's own HP floor (`[+0x3bc]`) still applies after
  the cave. The AddLife hook stays (harmless). `patches-cheats.bin` 7 writes, 521 B, md5 `0ad60b83`.
- **Module:** `build/cheatmod/cheatmod_build.sh` again with the new file: `librecomp-cheat-v3.so` md5 `9250c301`,
  111,735,232 B, a variant for 0x1b2130 (`check_patches.py --module`: every bundled preset, alone and with the cheats
  and noshadow layered, 56 of 56 OK; no direct B/BL to SetLife's lifts).
- **Checked on the Poco (owner, dev43, native):** enemies fall to one hit; the player's character does not. Allies
  not checked yet.
- **Since dev43 the launcher lays the cheat file over every preset** (`AppFiles.patchLayers`); the cheats start off
  unless "Cheat saat game dimulai" picks them, and the in-game menu (PauseMenu, tab Cheat) switches them live.
- Test tooling kept in make_cheats.py: `--trace` (counters on the SetLife cave), `--trace-addlife`, `--any-side`;
  `B4S_CHEAT_TRACE=1` prints 32 counters every 5 s (`runtime/b4s/perf_android.c`).

## Update 2026-12-09: Trigger mode for BASARA and Sengoku Drive

**The owner's request:** "Basara Unlimited" and "Sengoku Drive Unlimited" keep their gauge full all the time. Each now
also has a **Trigger** mode: the gauge drains as the game does when it is used, then fills again on an event.
- **Sengoku Drive** ("ulti", 戦極ドライブ, the Boost / Iki gauge): full when the player hits an enemy or an enemy hits
  the player.
- **BASARA gauge** (for BASARA技): full when the player defeats one enemy: a soldier, an officer or a general.

The names match the existing cheats ("Ulti / Sengoku Drive Unlimited", "Basara Unlimited") and the in-app guide
(`panduan-game.txt`: 戦極ドライブ is the gauge that fills while fighting and runs down while active). No other mapping
fits the game's terms better.

Each of the two cheats now has three modes: **Mati / Unlimited / Trigger** (flag byte 0 / 1 / 2). Unlimited is the same
code as before, now tested for mode 1. 1 Hit Kill stays a switch (0 / 1).

### The events (v1.02, verified in the disassembly)

`make_cheats.py` checks each fact's bytes in the player's eboot (`TRIGGER_FACTS`, 19 entries) before it writes the file.
sPlCtrl is the global at 0x13fe4a8 (r15 in the voltage update). Its per-player fields use the index
i = uPlayer `+0x181c`, which is `sPlCtrl[+0xb1] ? player : 0` (written at 0x1b19cf; `+0x1820` holds the player number).

| Event | What the game keeps | Evidence |
|---|---|---|
| The player hits an enemy | combo hits `sPlCtrl[+0x3d0 + 4i]` | AddHit 0x789e0 (`lock add [+0x3d8 + 4i]`, the hits of this frame). The hit handler 0x190e60 calls it when the attacker's status is a player (0x190fed, 0x1910f0, 0x1911be). The sPlCtrl update 0x706e0 adds the frame's hits to the combo at 0x715f0, and later calls the voltage update at 0x719ea. uGUIHit reads `[+0x3d0 + 4i]` (0x45af5a) |
| An enemy hits the player | life `[status+0x3b0]` goes down | uPlayer vtable `+0x230` returns the status `[+0x1c98]` (0x19fd70), `+0x238` returns the life (0x19fd80) |
| The player defeats an enemy | kills `sPlCtrl[+0x380 + 4i]` | The kill credit 0x1b3330 takes the attacker from the damage info (directly, a projectile's owner or the owner unit). It uses i = `[attacker+0x181c]` and does `lock inc` at 0x1b338c. It is called from the three death paths: 0x1941dd, 0x194641, and 0x1b3298 (in the damage function 0x1b2e30), plus 0x2f173b. The HUD's kill counter reads the same field (uGUIHud 0x46c294); it is capped at 9999 (0x7125e) |
| Sengoku Drive running | `sPlCtrl[+0x651]` | AddVoltage (0x72180) refuses any positive gain while it is set. The voltage update's passive gain skips it (0x74c7e) and ends Drive by clearing it (0x75133) |
| The BASARA art | the player's action `[+0x161c]` = 0x64 | The art's start (0x814270) asks for action 0x64 (0x177ec0 → vtable `+0x228` → SetAction 0x19ff40, which stores the action at `+0x161c`). Then it empties the gauge with SetBasaraGauge(status, 0) (0x8142fb) |

The game's own Sengoku Drive gain comes from AddVoltage (callers at 0x1818a0, 0x18b452, 0x18fc9d, 0x19c1f8, 0x1c3fc1,
0x68a897, 0x8154d2, 0x8155b8, 0x8181a6) and from three adds inside sPlCtrl. One of them is a passive gain from the
player's equipment (`[[0x13fed10] + 0xa8 + 0x120 i]`). The trigger uses the counters above instead of "any gain", so an
item that charges the gauge by itself does not turn Trigger into Unlimited.

### Why a cave on the existing per-frame hook

AddHit, the kill credit, AddVoltage and SetLife's callers are native in the 1.1 module, and the module has no variants
for them. A hook on any of them would need a new lift.

The drive gauge hook (0x74d81) already leaves the voltage update for a cave. It runs once per player per frame, inside
the sPlCtrl update, after the combo update. So the trigger lives in caves behind that hook and adds **no new hook**:
- every hook's bytes and every cave entry are the same as in the file of 2026-12-08;
- the module's variants still match;
- `check_patches.py --module` lists the same five functions under FEX as before.

### How the trigger works

- **The drive gauge cave (0x1063ff0):** at mode 1, it runs krixsan's 7c as before. Then it always jumps to the trigger
  cave, which leaves at once unless BASARA or Drive is at mode 2. The flags are read as one word: `test cx, 0x202`.
- **Per player slot:** r14 is 0 or 1, and the slot's uPlayer is rbx. The trigger reads:
  - the status, the index i, the kills, the combo hits and the life;
  - its state from the last step, at `0x153dfa0 + 16 * slot` (the life maximum, kills, hits and life).

  It leaves without reading anything when the status is null or i > 1. A life maximum other than the stored one (0 at
  the start) makes it take the current values with no event. That covers:
  - the first step;
  - a new battle, character or level;
  - the runtime's re-arm: `b4s_cheat_set` writes 0 there before it switches a cheat to Trigger, so nothing from the
    time before fires.
- **Drive (mode 2):** when the hits went up or the life went down, and `[+0x651]` is 0, the gauge's pending gain
  `[+0x5e4 + 4i]` becomes the gauge's maximum. The game's own step right after the cave adds it, clamps the gauge to
  the maximum and plays the "gauge full" cue (0xba) when it reached the maximum from below.
- **BASARA (mode 2):** when the kills went up and the player's action is not 0x64, the cave calls the game's own
  `SetBasaraGauge(status, [status+0x3dc])` from the voltage update. The stack is 16-byte aligned there, and the call is
  made from the trigger's BASARA part at 0x1064204. The setter keeps the game's item states: a sealed gauge (state
  0x1d) stays 0.
- **Events during the active state are dropped, not deferred.** The state is saved every step:
  - hits and damage while Sengoku Drive runs do not fill the gauge afterwards;
  - kills made during the BASARA art (action 0x64) do not refill it.

  After use, the next hit, hit taken or kill fills the gauge again.
- **Kept the same as before:**
  - eax gets the instruction the hook replaced, on the way out (0x10640d1, in the SetLife cave's padding);
  - rbx and the caller-saved registers are not read by the game before its next step sets them.
- **Suspected, not verified:** a character's BASARA art might switch to another action id partway through. Then kills
  after the switch would fill the gauge before the art ends. That is harmless: Unlimited already keeps the gauge full
  during arts, and the owner's dev43 check had it full after a BASARA attack. Action 0x65 is not gated. It is the art
  path that does not empty the gauge (0x814270 with esi = 1).
- **Shared mode (sPlCtrl `+0xb1` = 0):** one gauge, one combo and one kill count serve both players. With two players,
  a kill or a hit by either one fills both players' BASARA gauges, or the one Sengoku Drive gauge.

### The file

- `patches-cheats.bin`: 8 writes, 717 B (869 B on disk). md5 `b047c3ca59b389e58535ab03b6716f74`, sha256
  `ed6e5b85cfa8cc34ed6f5027e420e29080e813bf88578f8c3e145c4503d36d58`.

  | Write | Contents |
  |---|---|
  | `0x1063e58..0x10640e0` | the trigger cave (166 B), then the six caves at their old entries, the way out after the SetLife cave, 0xcc between |
  | `0x1064204..0x1064220` | the trigger's BASARA part (28 B), after the HUD minimal cave |
  | the six hooks | unchanged |
- Reproduce it with `python -I tools/bbprobe/make_cheats.py <game dir> app/src/main/assets/boot/patches-cheats.bin`.
  `--list` prints the disassembly. The script refuses a write that overlaps the bundled files (patches-litehud.bin
  among them), the LOD test files, the "Layar lebar" layer or krixsan's cave region.
- `make_patches.py --lite-hud` still writes the bundled patches-litehud.bin byte for byte next to the new file.

### Runtime and UI

- **Loader (`runtime/b4s/loader.c` `setup_cheats`):**
  - `B4S_CHEATS` takes `basara_trigger` and `drive_trigger` beside `onehit,basara,drive`.
  - It finds the trigger cave by its first instructions. If an older file lacks it, the loader logs so and falls back to
    Unlimited.
  - `b4s_cheat_set(which, mode)` clamps the mode, re-arms the trigger state and stores the flag.
  - `b4s_cheat_trigger()` tells the menus whether there is a third mode.
  - Log: `B4S: cheats (patches-cheats.bin): flags at image offset 0x153df00: onehit 0, basara 2 (trigger), drive 1
    (unlimited); trigger modes in this file (...)`.
- **JNI (`runtime/b4s/app_android.c`):**
  - `nativeCheats()` returns two bits per cheat (onehit, basara, drive), plus bit 8 when the file has Trigger.
  - `nativeSetCheat(int which, int mode)`.
  - Log: `Menu: cheat drive = 2 (trigger, live)`.
- **ImGui menu (`bbport_overlay.cpp` CheatSection):** a combo Off / Unlimited / Trigger for BASARA and Drive.
- **In-game ≡ MENU › Cheat (`PauseMenu`):**
  - "Gauge BASARA" and "Ulti / Sengoku Drive" are a card with three pills, Mati / Unlimited / Trigger. They apply at
    once and are not saved.
  - The D-pad moves along the pills.
  - 1 Hit Kill stays a switch.
- **Launcher (Pengaturan › Lanjutan › Cheat saat game dimulai, `SettingsPage`):** the two rows show their mode and open
  a sheet with the three modes.
  - The mode is saved in `cheat_<key>_mode`. Before that pref exists, the old switch `cheat_<key>` counts as Unlimited.
  - `AppFiles.cheatList` writes the `_trigger` tokens.

### Tests (PC and build host)

- **check_patches.py against the 1.1 module** (`build/app-native/jniLibs/arm64-v8a/librecomp.so`): every bundled file
  passes (22 of 22). For the cheats file: "0 functions native, 5 under FEX", the same as before.
  - 36 layered files also pass: 18 preset files × with and without patches-noshadow.bin, each + cheats + litehud.
  - `tools/app/check_wide_layer.py --layered` passes: the "Layar lebar" sizes + cheats + litehud. The per-frame
    functions stay native.
- **`tools/bbprobe/cheat_trigger_cave_test.c`:** it runs the file's caves natively on x86-64 Linux, built with gcc and
  clang at -O1 and -O2, on a fake sPlCtrl, uPlayer and status. It checks:
  - off;
  - Unlimited (krixsan's semantics);
  - Drive Trigger: a hit, damage, a heal, a combo reset, Sengoku Drive running and after it, a new life maximum,
    re-arm, a full gauge, per-slot state, shared mode;
  - BASARA Trigger: a kill, the art, after the art, a kill reset, with Drive at Unlimited, both at Trigger;
  - SetBasaraGauge through the basara set cave at every mode;
  - registers, the stack, and SetBasaraGauge entered with an aligned stack.
- **Host test result:** all 185 checks pass with gcc and clang at -O1 and -O2 (-Wall -Wextra: no warnings) on rn4qsla
  (WSL Ubuntu, x86-64).
- **libmain:** built from `~/ag/x88/src` (its `runtime/` matches HEAD 6d69a50 by md5: 1,728 files) plus loader.c,
  app_android.c and bbport_overlay.cpp, in `~/ag/cheattrig` on rn4qsla with the combo2 cmake/ninja line.
  - Warnings: 280, the same as the x88 build. None are new, and none are in the touched files.
  - Stripped: 21,161,792 B, sha256 `1ca6b7ceaece2838cf4edfa160205980446dbb067c37563c8c3c03e36a98fbb4`.
  - The JNI symbols `nativeCheats` and `nativeSetCheat` are present, and so are `b4s_cheat_set` and `b4s_cheat_trigger`.
  - The Java side compiles (Gradle `compileNormalReleaseJavaWithJavac`). The APK needs this libmain: `nativeSetCheat`
    now takes an int mode.

### Phone check

- **game.log:**
  - the `B4S: cheats ... basara N (...), drive N (...)` line;
  - `Menu: cheat basara = 2 (trigger, live)` after a switch in ≡ MENU.
- **Drive Trigger:**
  - hit an enemy: the Drive gauge fills at once, with the game's "full" sound;
  - get hit by an enemy: it fills;
  - use Sengoku Drive: it runs its normal time and drains; hits during it do not refill it; the first hit after it ends
    does.
- **BASARA Trigger:**
  - defeat one soldier: the gauge is full;
  - use the BASARA art: the gauge empties and stays empty through the art; the next kill fills it;
  - officers and generals count too.
- **No fill** in menus, cutscenes and the briefing.
- **Unlimited** still keeps each gauge full.
- **Mode switches** in ≡ MENU apply at once. Switching to Trigger mid-battle does not fill a gauge by itself.

## Update 2026-12-11: Kebal (Invincible) and the battle gate

The details are in [cheat-invincible-2026-12-11.md](cheat-invincible-2026-12-11.md). In short:
- **Kebal** is flag +3 (0 / 1). Hits and drains do not lower a human player's life (`[status+0x148] & 3`). It works
  through a seventh hook at `0x19fdcc`, in the units' virtual SetLife `0x19fdc0` (the hit path), and through the
  AddLife cave.
- **The game's own direct SetLife calls** (scripts, rules, set-up) are left alone.
- **The battle gate:** 1 Hit Kill, Kebal and BASARA Unlimited act only while sGameCtrl `+0x81` (mission running) is
  set. Sengoku Drive and the Trigger modes were already inside the sPlCtrl update, which that byte gates.
- **The file:** the six hooks of 12-09 and every cave entry are unchanged, and the life caves share their code. 9 writes,
  723 B, md5 `630f77a1`.
- **Module:** `0x19fdc0` runs under FEX. Neither module has a variant of it or a direct B/BL to it, so no new lift is
  needed.
