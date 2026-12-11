# Cheat "Kebal" (Invincible) and the battle gate (2026-12-11)

The owner asked for an invincibility cheat, "Kebal", next to the gauge cheats (docs/research/cheats.md). The owner also
asked that every battle cheat act in battle only. This note covers both. Everything here was found statically in the
v1.02 image, and the caves were run natively on a PC. Nothing has run on a phone yet.

## Short answer

- **Where the HP is.** A unit's life lives in its status object at `[unit+0x1c98]` (cheats.md calls it `cCharaStatus`):
  - life `+0x3b0`;
  - maximum `+0x3b4`.
- **How a hit lands.** The unit's damage step `0x18afc0` works out the new life. Then it calls slot `+0x248` of the
  unit's vtable. That slot is one 6-instruction wrapper, `0x19fdc0`, shared by uPlayer, uEnemy and 102 other vtables.
  The wrapper tail-jumps to `SetLife` `0x1b2130`. HP costs and drains go through `AddLife` `0x1b2280` instead.
- **How to tell the human players apart.** Use `[status+0x148] & 3`: bit 0 is P1 and bit 1 is P2. Only the player
  status set-up `0x1b18a0` sets these bits (`|= 1 << player number`). AI allies and enemies never have them.
- **The design (a2).** Two caves skip a player's HP loss: one at the hit path (a new 6-byte hook in the wrapper
  `0x19fdc0`) and one at `AddLife` (the existing hook). The game's 53 direct `SetLife` calls are left alone, so a
  script's "kill unit" or "set HP" and a rule that ends a player still work. Those calls also set a unit up at full HP.
  The hit itself (reaction, knock-back, combo) happens as before; only the life stays. A unit the game keeps from dying
  (`[+0x146] & 8`, its own scripted rule) is left to the game.
- **The battle gate.** The game keeps a "mission running" byte at `sGameCtrl +0x81`, set and cleared by aMission. The
  game's own sPlCtrl update returns at once while it is clear. Kebal, 1 Hit Kill and BASARA Unlimited now act only while
  it is set. Sengoku Drive and the Trigger modes run inside that sPlCtrl update, so they were already battle-only.
- **Module impact.** One more function runs under FEX: the wrapper `0x19fdc0`. Neither module has a variant of it or a
  direct B/BL to its lift, so **no new lift is needed**. `check_patches.py --module` passes for the file and for every
  layered stack with both modules (section 8).
- **Commit:** branch `cheat-invincible` in `F:/basara_work/wt-invincible`. libmain still has to be built on rn4qsla:
  loader.c, app_android.c, perf_android.c and bbport_overlay.cpp changed.

## Method

- **The image:** `make_patches.eboot_image` from the game dir, at the same offsets as `build/out/boot-linked.bin`
  (sha f905f2f1).
- **Disassembly:** capstone, with scratch scripts that are not in the repository.
- **Function bounds:** the module's `b4s_recomp_table` (`check_patches.module_tables`).
- **Class names:** from the DTI initialisers. The steps are: the name string, the DTI, the GetDTI slot (vtable index 5),
  the vtable, the constructor, and the singleton's instance pointer.
- **Vtable slots:** from the eboot's relocations (`make_patches.pointer_slots`).

**Verified** below means read in the disassembly. **Inferred** means a reading of the code that was not run or traced
on a phone.

## 1. Where the player's HP lives (verified)

| Field of the unit status | What it is | Evidence |
|---|---|---|
| `+0x3b0` (int) | life | SetLife writes it at `0x1b2175`; uPlayer vtable `+0x238` returns it (`0x19fd80`) |
| `+0x3b4` (int) | maximum | SetMaxLife `0x1b2260`; SetLife clamps to it |
| `+0x3b8` (float) | life scale | SetLifeScale `0x1b23c0` multiplies the maximum and the life by it |
| `+0x3bc` (float) | HP floor ratio, below 0 = none | SetLife, AddLife and `0x1b2e30` keep life ≥ floor × maximum (a story unit that must survive a phase) |
| `+0x3c0`, `+0x3c4` | the damage bar's life and timer | SetLife's dl and cl |
| `+0x140` bit 2 (4) | dead | SetLife sets it below 0 (`0x1b2232`) |
| `+0x146` bit 3 (8) | kept from dying: life stops at 0 | set through `0x1b0810(status, 0x80000)`, 25 call sites, none in player code |
| `+0x148` bits 0-1 | player number bit (P1 1, P2 2) | section 3 |
| `+0x149` & 0x42 | an object that takes % damage | `0x1b5c90`, `0x1b2f6a` |
| `+0x360` | owner unit | SetLife's death path |
| `+0x3e0` | side (faf) | cheats.md |

- The status is reached as `[unit+0x1c98]`. The uPlayer vtable `+0x230` (`0x19fd70`) returns it.
- **No class name or property list was found for the status.** There is no `cCharaStatus` string in the image.
- The property names `mLifeMax` and `mLifeNow` exist, but they belong to a gimmick class's property list (registered at
  `0x88f200`), not to unit status.

## 2. Where the HP goes down

### The hit path (verified)

- `0x18afc0` is a unit's damage step. It is called from `0x17f83f` (uPlayer code) and `0x2efffa`.
  - It works out the new life in r12d.
  - A "kill" hit (`0x18b367`) makes it -1.
  - Then it calls `[vtable+0x248]` (`0x18b3cf` with dl 1, `0x18b3df` with dl 0: the damage bar).
  - Then, for some players, it calls AddBasaraGauge (`0x18b40c`).
- 104 vtable slots +0x248 point to `0x19fdc0`, uPlayer (`0x13aaa60`) and uEnemy (`0x133f490`) among them.
  - The wrapper: `mov rdi, [rdi+0x1c98]; test rdi, rdi; je ret; movzx edx, dl; movzx ecx, cl; jmp SetLife`.
  - Nothing calls it directly: 11 `call [reg+0x248]` sites, no data reference.
- The other virtual callers:
  - `0x19d480` and `0x19da80`: uPlayer per-frame life accumulators (regeneration or drain);
  - `0x3ab230`: an enemy set to 5000;
  - four character methods that set a negative life to 0.

### AddLife `0x1b2280` (verified callers, inferred purposes)

- 47 callers. Most of them heal: items in `0x1a6e50` and positive constants.
- The negative ones are HP costs and drains:
  - `0x1c1dc0` (`neg esi`, clamp at 0);
  - `0x71d290` (-100, clamp at 0: a hit on the unit's mount);
  - `0x60c510`, `0x67f7c0`, `0x682b60`;
  - computed deltas without the clamp in unit code.
- The 12-08 probe ran AddLife 3 times in a battle (cheats.md), SetLife 1,627 times.

### The game's own direct SetLife calls (verified callers, inferred purposes)

53 callers. All but one pass dl 1, cl 0.

| Kind | Callers |
|---|---|
| set-up at the maximum | `0x157bf0`, `0x157f70`, `0x1580f0` (after SetMaxLife) |
| -1, a kill (16 sites) | the script command at `0x970c10` (it also calls Kill `0x1ae800`); a rule in the uPlXXX action handler (vtable +0x1c0, `0x81a980` → `0x81d3b0`): the player dies when a per-player record in `sGameCtrl+0x3dda0` reaches state 4 during action 0x15 (purpose not identified); enemies' own code (`0x21f000` … `0x394d60`); `0x1a2640` when a resource fails to load |
| "set HP" | `0x972080`, `0x9721d0` (with the script area's `[+0x148]` flag writes) |
| others | a group set `0x95d090`, a restore `0x9b93f0` / `0x9b95e0`, one class's burn `0x2da220` (stops at 0), copies of another unit's life `0x654cc0` / `0x660860` |

### Other writers of the life (verified)

- **SetMaxLife `0x1b2260`:** lowers the life to a new maximum.
- **SetLifeScale `0x1b23c0`:** keeps the ratio.
- **`0x1b2e30`:** damage by a player attacker. It returns unless the attacker has the player bits, so its victims are not
  players.
- **`0x1b5c90`:** % damage for `[+0x149] & 0x42` objects.
- **Kill / remove `0x1ae800`:** life -1 and the dead flags, 39 callers.
  - `0x179520` skips players.
  - `0x158650` removes a unit group by id.
  - `0x7d8c0` (sPlCtrl) removes a slot's partner unit.

### Instant kills

- **Lethal "kill" hits** come through the hit path: Kebal keeps them off. *Verified.*
- **Grab attacks:** *inferred* to be hits as well.
- **Falls and out-of-bounds:** no player-specific path found. *Inferred:* there is none, or it is a direct call (then the
  game's).
- **Burn and poison ticks:** AddLife or the per-frame virtual calls. *Inferred.*

## 3. Human players versus AI (verified)

- **Who sets the player bits:** `0x1b18a0` at `0x1b18c8..0x1b18d8`: `mov eax, 1; shl eax, cl(player); or eax,
  [rbx+0x148]; mov [rbx+0x148], eax`. Its callers:
  - sPlCtrl's slot characters (`0x78280`, `0x7d6a0`);
  - uPl036's companion (`0x79bf80`, with the owner's number);
  - uGUISetUpLvUp's menu status (`0x4ff090`, player 1, outside battle).
- **No other writer** sets bits 0-1: the `or` writes to `+0x148` set 0x100, 0x200, 0x4000, 0x800, 0x400000 or
  0x8000000 << n.
- **The game's own test for "a player"** is the same: `test byte [+0x148], 3` (`0x1b2e8a`, `0x1795e8`, krixsan's BASARA
  hooks).
- **P2 in split screen** has bit 1, so both players are covered. A companion unit a player owns counts as that player.
- **AI allies and enemies** are set up by `0x1b1b50` without these bits.

## 4. Designs compared

| Design | Functions touched | Scripted events, story deaths, non-HP defeats | Both players | Verdict |
|---|---|---|---|---|
| (a1) skip a player's loss at **every** SetLife (+ AddLife) | none new (the hooks of 12-08) | **breaks them**: the script's "kill unit" and "set HP" and the rule at `0x81d3b0` reach a player only through direct SetLife | yes | first draft, replaced |
| **(a2) skip at the hit path** (the wrapper `0x19fdc0`) + AddLife | one new (`0x19fdc0`, FEX, no lift) | **kept**: direct SetLife, Kill, SetMaxLife and the HP floor stay the game's; a unit kept from dying is skipped | yes | **chosen** |
| (b) refill to the maximum every frame (the voltage update's per-player step, already hooked) | none new | kept | yes | rejected: SetLife kills at once below 0, so a hit larger than the life kills before the next frame's refill |
| (c) "Trigger" (HP refilled on an event, as the gauges) | as (a2) or (b) | as (a2) | yes | not built: as Trigger it needs (b)'s refill and has (b)'s flaw; as a mode of (a2) it would only refill early. Can follow if the owner wants one |

## 5. The battle gate (verified, timing inferred)

- **sGameCtrl** (DTI name):
  - constructor `0x4b490`;
  - instance pointer at `0x13fe178` (`lea rax, [rip+…]; mov [rax], r13` at `0x4b673`);
  - created at boot, so it always exists.
- **Its byte `+0x81`** is written only by aMission's code. aMission's vtable starts at `0x12ef0d0` (GetDTI at +0x28).
  - **Set to 1** at `0x16c088`, in state 0 of aMission's state machine (vtable +0x40, `0x16b900`, a switch on
    `[sGameCtrl+0xd0]`). That is the mission's first update, before loading finishes.
  - **Cleared to 0** in three places:
    - `0x16bb0e`, state 6;
    - `0x16c9e6`, from state 3 through `0x16c710`;
    - `0x16b7c7`, aMission +0x70 when the mission is left. That step also copies sPlCtrl's battle counters into
      sGameCtrl (`0x58cc0`).
- **The game reads it itself:**
  - the sPlCtrl update `0x706e0` returns at `0x707f5` while it is 0;
  - a uPlayer method `0x179260`;
  - `0x14f4b0`, `0x54baa0`, `0x96db90`, `0x96e1c0`.
- **The caves read it** as `mov rax, [rip+0x13fe178]; test rax, rax; je no; cmp byte [rax+0x81], 0`.
- **What it does not exclude:**
  - an event or cutscene inside a mission, where the flag stays 1;
  - the gap between state 3 and the result screen (not traced).
- **Story scenes between battles, menus, the gallery and the set-up screens** run outside aMission (*inferred* from the
  flag's writers), so the gate is clear there.

## 6. The gauge cheats outside battle (the owner's second question)

- **Sengoku Drive (Unlimited, timer) and both Trigger modes** (verified): their caves are inside the voltage update
  `0x74bf0`. Its only caller, `0x719ea`, is in the sPlCtrl update, which returns while the mission byte is 0. They could
  not act outside a battle before this change either.
- **BASARA Unlimited (SetBasaraGauge and AddBasaraGauge, any caller):**
  - 19 and 21 callers, all in unit code: spawn set-up, items, arts, the hit step.
  - The only player-bit status found outside a battle is uGUISetUpLvUp's, and its class calls neither function.
  - So no leak was found, but nothing ruled one out. The gate now makes it certain: Unlimited acts only for a human
    player's status while a mission runs.
- **1 Hit Kill:** the same gate.
- **Save data, records, rankings:**
  - The gauges are status and sPlCtrl fields.
  - At mission end `0x58cc0` copies 39 sPlCtrl fields into sGameCtrl. None of them is the Drive gauge (+0x654..+0x65c)
    or the combo (+0x3d0).
  - The kill count (+0x380) is among them: the results count what the player did with the cheats, as with any play.
  - Other save paths were not traced.
- **Trophies:** the runtime records them on the phone (`runtime_services.c`). A cheat can make a grinding trophy easier
  in battle. No cave runs outside battle.

## 7. The file

`tools/bbprobe/make_cheats.py` writes it to `app/src/main/assets/boot/patches-cheats.bin`:

- 9 writes, 723 B (891 B on disk);
- md5 `630f77a13c4543ad53d93ab5ab8a3edf`;
- sha256 `1967056c3dd36d6fe3c4c4f58a74257cd0c87f191eee9f4513d816723815090c`.

| Write | Contents |
|---|---|
| `0x1063e58..0x10640e0` | the trigger cave (unchanged but for its way-out address) and these caves: AddLife (53 B at its old entry `0x1063f00`), the 1 Hit Kill side test (`life_enemy`, the 12-08 code), the BASARA caves with the gate, the Drive caves, SetLife (19 B at `0x1064050`), the trigger's way out, `life_main`, `player_in_battle`, Kebal's cave (23 B at `0x10640c4`) |
| `0x1064204..0x1064220` | the trigger's BASARA part (its way-out address moved) |
| seven hooks | the six of 12-08, byte for byte, plus `0x19fdcc`: `jmp 0x10640c4; nop` in place of the two zero-extensions |

**The flags and the counter:**
- the flags are at `0x153df00`: +0 onehit, +1 basara, +2 drive, **+3 invincible** (0 or 1);
- `LIFE_KEPT` at `0x153df90` counts each life Kebal kept;
- the HUD minimal flag stays at +8, the trace counters at +0x10..0x90, the trigger state at +0xa0.

**How the life caves work:**
- They share `life_main`. r8b says whether Kebal may act on that path: SetLife 0, the wrapper and AddLife the flag.
- 1 Hit Kill behaves as before, behind the gate. Through AddLife the end result is the same as before: the life goes to
  -1.

**What `make_cheats.py` checks before it writes the file:** the new hook's bytes, the 8 battle gate facts
(`BATTLE_FACTS`) and the 3 Kebal facts (`LIFE_FACTS`).

**Test options:**
- `--trace` now stops with a message: its counted SetLife cave no longer fits. Before this change it already failed with
  "does not fit".
- `--any-side` and `--trace-addlife` behave as before.

## 8. Module impact (verified with `check_patches.py --module`)

Both modules were checked: `wt-splitgauge/build/out-splitgauge/arm64/librecomp.so` and
`wt-rcpc/build/out-rcpc/librecomp.so`.

| Function | Changed by | Variants in the module | Direct B/BL to its lift | Runs |
|---|---|---|---|---|
| `0x74bf0`, `0x1b2130`, `0x1b2280`, `0x1b2ae0`, `0x1b2b70` | the hooks of 12-07/12-09 (bytes unchanged) | 1 each | 0 | FEX, as before |
| `0x19fdc0` | the new hook | none | 0 (both modules) | FEX from its entry and from `b4s_recomp_call` (bridge rule `LeaveCaveJumpersToFex`) |

- **The file alone:** "0 functions native, 6 under FEX", OK with both modules.
- **Cost:** each hit already entered FEX once, at SetLife. It now enters one call earlier, at the wrapper. The number of
  FEX entries stays the same.

| Stack | splitgauge | rcpc |
|---|---|---|
| 22 presets × ±noshadow + cheats + litehud, plus the 25 bundled files | 69 of 69 OK | 69 of 69 OK |
| `tools/app/check_wide_layer.py --layered` (18 wide stacks) | OK | check_patches OK; the script fails because `0x1d8bc0` is not native: rcpc lacks the 12-11 HUD projection variant. The old cheat file fails the same way (18 of 18), so the cause is not this change |
| `tools/app/check_shadow_layer.py --layered` (174 stacks: presets, Kustom × shadow size × bias × wide, each + cheats + litehud) | 174 of 174 OK | 174 of 174 OK |

## 9. Runtime and UI

- **`runtime/b4s/loader.c`:**
  - `CHEAT_COUNT 4`. `B4S_CHEATS` takes `invincible`.
  - It finds Kebal by the hook at `0x19fdcc` and its cave's first instruction (`mov r8b, [rip+flags+3]`). An older file
    keeps the flag at 0, and its five hooks still load the other cheats.
  - `b4s_cheat_invincible()`.
  - The start line adds `invincible N (Kebal in this file); …; in battle only (sGameCtrl +0x81)`.
- **`runtime/b4s/app_android.c`:**
  - `nativeCheats` returns bits 6-7 for invincible and bit 9 when the session has Kebal.
  - `nativeSetCheat(3, mode)`.
  - Log: `Menu: cheat invincible = 1 (on, live)`.
- **`runtime/b4s/perf_android.c`:** every 5 s in which the count went up while Kebal is on, it logs `cheat: Kebal on: N
  hits on the players left their life as it was in the last 5 s (M since the start)`.
  - With `B4S_CHEAT_TRACE=1` and a Trigger mode on, the line also gives `; slot 0 life L of M`. Those are the trigger
    cave's per-frame copies, at the flags + 0xa0.
- **`runtime/gpu/shim/bbport_overlay.cpp`:** a checkbox "Invincible", shown only with a file that has it.
- **App:**
  - `AppFiles.CHEAT_KEYS` adds `invincible` (`CHEAT_INVINCIBLE = 3`, a switch).
  - ≡ MENU › Cheat shows "Kebal" Mati / Nyala when the session has it (`GameActivity.CHEATS_INVINCIBLE`).
  - Pengaturan › Lanjutan › Cheat saat game dimulai lists it.
  - Strings `opt_cheat_invincible_name` / `_about` in ID and EN.
  - The changelogs (both `yang-baru.txt` and `CHANGELOG.md`) under 1.1.1 Added.

## 10. Tests (PC and this machine's WSL)

- **`tools/bbprobe/cheat_life_cave_test.py` (new):**
  - It runs the game's own SetLife, AddLife and the wrapper `0x19fdc0`, copied from the player's eboot with the hooks,
    natively on x86-64. It runs on Windows (VirtualAlloc) and on Linux (mmap). The objects are fake.
  - **74 of 74 checks pass** on Windows and on WSL Ubuntu, covering:
    - Kebal for P1, P2 and both-player units, but not for allies or enemies;
    - outside a mission, without sGameCtrl, and for a unit kept from dying;
    - lethal and "kill" hits, the damage bar, heals;
    - the game's own SetLife (a script's "set HP" and "kill unit" still apply);
    - the LIFE_KEPT counter;
    - 1 Hit Kill on all three paths, with the side test, the HP floor and the gate;
    - registers handed on (rdi, dl, cl, rbx, rbp, r12-r15);
    - BASARA Unlimited by mode, gate and player bit.
  - The bundled file of 12-09 fails its 16 Kebal checks, as it should.
- **`tools/bbprobe/cheat_trigger_cave_test.c`:**
  - It now sets up sGameCtrl and adds the BASARA Unlimited "no mission" check.
  - **188 of 188 checks pass** with gcc and clang at -O1 and -O2, with -Wall -Wextra and no warnings, in this PC's WSL
    Ubuntu 24.04.
- **The C and C++ sources:** the NDK r28c clang `-fsyntax-only -Wall -Wextra` for aarch64-android29 reports no errors or
  warnings. libmain itself was not built.
- **Java:** `:app:compileNormalReleaseJavaWithJavac :app:compileLiteReleaseJavaWithJavac` OK.
  `tools/app/check_strings.py --aapt2 none` OK (1393 strings).

## 11. Phone test plan (Poco X6, single player)

1. **Build.**
   - libmain on rn4qsla, with the changed `loader.c`, `app_android.c`, `perf_android.c` and `bbport_overlay.cpp`.
   - The APK, with the new `patches-cheats.bin` and the Java.
   - With an old libmain the file still works for the old cheats. Kebal stays off and hidden.
2. **Scripted run (Kebal on at start, life read out):** `tools/phone/battle_bench.sh kebal 180 B4S_CHEATS=invincible,drive_trigger B4S_CHEAT_TRACE=1`.
   - The env.txt line beats the launcher's B4S_CHEATS (GameActivity applies env.txt last).
   - The bench never moves the player. *Inferred:* the enemies of the Osaka free battle reach and attack it within the
     180 s. The control run below shows whether they do.
   - **The start line:** `B4S: cheats (patches-cheats.bin): flags at image offset 0x153df00: … invincible 1 (Kebal in this
     file); trigger modes in this file; in battle only (sGameCtrl +0x81) (B4S_CHEATS=invincible,drive_trigger; …)`.
   - **The bridge line:** `recomp: 6 patched functions jump into patch code outside them … 0x19fdc0 (jump at 0x19fdcc to
     0x10640c4) …`.
   - **Proof:**
     - every 5 s in battle, `cheat: Kebal on: N hits on the players left their life as it was …; slot 0 life L of M`
       with **L = M on every line**;
     - N > 0 at least once;
     - `battle.png` shows a full HP bar;
     - no game over.
   - **The check on the PC:**
     - `grep -E 'B4S: cheats|0x19fdc0|cheat: Kebal' build/phone-logs/kebal/game.log` shows the lines above;
     - `grep -o 'slot 0 life [0-9-]* of [0-9]*' build/phone-logs/kebal/game.log | awk '$4 != $6'` prints nothing.
       This assumes the player starts the free battle at full life. If not, check that L never goes down.
3. **Control run:** `tools/phone/battle_bench.sh kebal-off 180 B4S_CHEATS=drive_trigger B4S_CHEAT_TRACE=1`.
   - It prints `cheat: Kebal off: 0 hits …; slot 0 life L of M`.
   - L should fall below M once the player is hit. That shows the readout works and that the idle player does get hit.
4. **By hand:**
   - ≡ MENU › Cheat › Kebal Nyala and then Mati, in battle. The log shows `Menu: cheat invincible = 1 (on, live)`, and
     the HP bar stops or starts dropping.
   - Kebal must not act in menus. The log has no Kebal line outside battle.
   - A story battle with a scripted defeat or event: it should still play out.
   - 2 players: P2's bar stays full.
   - A burn or poison hit and a grab, if the stage has them.
   - Regression: 1 Hit Kill (enemies fall to one hit, allies do not); BASARA and Drive Unlimited and Trigger.

## 12. Open questions and risks

- **Not run on a phone.** Whether every hit on a player goes through `0x18afc0` and the wrapper is inferred from the
  code. The 12-08 probe saw SetLife carry the battle damage, but not from which caller.
- **The rule at `0x81d3b0` is not identified.** It kills the player in action 0x15 when a per-player record in
  `sGameCtrl+0x3dda0` reaches state 4. Kebal leaves it alone. If it turns out to be a gameplay instant kill (a lost duel
  or a fall), the owner may want it blocked: its call at `0x81d73b` is a direct SetLife.
- **Uncovered paths:** a direct SetLife the game uses for damage to a player (none found), and Kill `0x1ae800` on a
  player. Both stay the game's.
- **Drive Trigger with Kebal on:** "an enemy hit the player" no longer fills the gauge, because the life no longer drops.
  "The player hit an enemy" still does.
- **Records and trophies:** they follow from what the player does in battle, as with the other cheats. Not a leak.
