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
