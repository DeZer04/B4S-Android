"""Writes patches-cheats.bin (G3PATCH2) for the Android loader's --patches: the launcher's opt-in cheats, all hooks and
code caves in one file that the launcher lays over the preset's file (and patches-noshadow.bin) when its "Cheat" switch
is on (B4S, 2026-12-07, agent CHEAT; docs/research/cheats.md). Each cave first reads its own flag byte, so the same
code serves every combination and the in-game overlay can switch a cheat on and off while playing; flag 0 runs exactly
the instruction(s) the hook replaced:
  - onehit (flag 0): "1 Hit Kill". cCharaStatus::AddLife (0x1b2280, esi = delta): a negative delta for a unit of an
    enemy side becomes -(life + 1), so the hit leaves -1 HP, as an ordinary lethal hit. Enemy side: the unit's side
    (faf, [status+0x3e0]) is 1..4 and neither it nor the player's side (0; sPlCtrl sets every player's status to 0)
    count each other as friends in the game's own relation table (the IsFriend of 0x5e00). Never a player
    ([status+0x148] & 3), a unit the game keeps from damage ([+0x149] & 0x42) or from dying ([+0x146] & 8), and the
    scripted HP floor ([+0x3bc], applied by AddLife itself after the cave) still holds.
  - basara (flag 1): "Basara Unlimited", krixsan's infinite_basara 7a/7b: cCharaStatus::SetBasaraGauge (0x1b2ae0) sets
    and AddBasaraGauge (0x1b2b70, every frame per player) keeps a player's BASARA gauge at its maximum ([+0x3dc]).
  - drive (flag 2): "Ulti / Sengoku Drive Unlimited", krixsan's infinite_basara 7c and his timer write: sPlCtrl's
    voltage update (0x74bf0) fills each player's Boost (Iki / Sengoku Drive) gauge ([sPlCtrl+0x654+4p] = [+0x65c]) at
    0x74d81 and keeps the active Boost timer ([+0x5ec]) at 0 at 0x750fd.
B4S, 2026-12-09 (the owner's trigger modes; docs/research/cheats.md "Trigger"): the basara and drive flags take a mode,
0 off, 1 Unlimited (the caves above, unchanged), 2 Trigger. Trigger lets each gauge drain as the game does and fills it
on an event, seen by a cave on the voltage update's per-player step (the drive gauge hook) that compares the game's own
counters with the values it kept from the frame before (TRIGGER_STATE, beside the flags):
  - drive: the player's combo hits went up (the player hit an enemy) or the player's life went down (an enemy hit the
    player), while Sengoku Drive is not running ([sPlCtrl+0x651] = 0): the gauge's pending gain becomes its maximum,
    so the game's own step fills the gauge and plays its "gauge full" cue;
  - basara: the player's kill count went up (the HUD's kill count: soldiers, officers, generals), except during the
    BASARA art that emptied the gauge (the player's action 0x64): SetBasaraGauge(status, maximum), the game's own
    setter.
Below mode 2 the drive gauge cave now goes through the trigger cave's flag test (one word, two bits) on its way to the
replaced instruction. Every v1.02 fact the trigger reads is checked below (TRIGGER_FACTS). The caves keep their entries
(the recompiled module's variants of the hooked functions jump to them); the trigger code lives in the zero run before
CAVE_BASE, after the HUD minimal cave (patches-litehud.bin) and in the SetLife cave's padding.
B4S, 2026-12-11 (the owner's "Kebal"; docs/research/cheat-invincible-2026-12-11.md):
  - invincible (flag 3): "Kebal". A human player's life ([status+0x148] & 3: P1, P2, a unit a player owns) does not go
    down where hits and drains land: the units' virtual SetLife (SET_LIFE_VIRTUAL, a new hook in a 6-instruction
    wrapper that only vtables reach) and AddLife's negative deltas. The game's direct SetLife calls (a unit set up, a
    script's "kill unit" or "set HP", a mode's rule) are left alone, so a story or rule that ends a player still does.
    The hit itself (its reaction, knock-back, the combo) is the game's as before; only the life stays. A unit the game
    keeps from dying ([+0x146] & 8: its own scripted rule) is left to the game, for 1 Hit Kill as before and for Kebal
    too. Each life a cave keeps counts one in LIFE_KEPT (beside the flags; runtime/b4s/perf_android.c logs it).
  - the battle gate: every cave that acts on a unit's status (1 Hit Kill, Kebal, the BASARA gauge's Unlimited) acts only
    while the game's own "mission running" byte is set: sGameCtrl (the instance at SGAME_CTRL) +0x81 (MISSION_ON), set by
    aMission's first state and cleared when the mission ends; the game's sPlCtrl update returns at once while it is clear
    (BATTLE_FACTS), so the Sengoku Drive caves and the trigger, which run inside that update, already had it.
  - to make room the three life caves share their tests (life_main, life_enemy: the 1 Hit Kill side test is the same
    code as before; r8b says whether Kebal may act) and the BASARA caves one helper (player_in_battle); every hook and
    cave entry of the older file is where it was.
The flag bytes are guest data at FLAGS (0x153df00): the eboot's data segment (read/write, 0x12c0000 + 0x27de50) ends
at 0x153de50, and FLAGS lies after that end on the same page, which the loader maps read/write with the segment and
no code or data of the game reaches (the next module starts at 0x1540000). The runtime writes them once the image is
mapped (b4s/loader.c, B4S_CHEATS=onehit,basara,drive; basara_trigger, drive_trigger) and the overlay menu (Insert or
L3+R3) flips them; a page the game never executes, so FEX sees no code change.
The caves live in the zero run 0x1063e11..0x1064220 of the read-only text segment, after krixsan's font canary
trampoline and the model LOD slots (make_patches.py; docs/research/model-lod-patch.md), from CAVE_BASE on. krixsan's own
cave region (0x106f600..0x106f7c8) is fully allocated by basara4_cheats.py and is not touched.
Hooks and their original bytes are krixsan's (Q8Despair / krixsan, launcher/basara4_cheats.py of the PC port,
GPL-2.0-or-later) for 7a/7b/7c and the timer; the onehit hook and every cave's flag test are B4S'. Every site is
verified against the v1.02 image, and the file is refused when a write overlaps a write of the given patch files (the
bundled presets, patches-noshadow.bin, the LOD test files).

    python -I tools/bbprobe/make_cheats.py <game dir> <out patches-cheats.bin>
        [--against app/src/main/assets/boot/patches-*.bin build/lodfix/*.bin] [--list]
        [--pc-repo F:/basara_work/Basara-4-Sumeragi-Native-PC]
"""
import argparse
import glob
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import make_patches  # noqa: E402
import prepare  # noqa: E402

CAVE_BASE = 0x1063f00                 # code caves (zero run 0x1063e11..0x1064220 of the R+X segment)
CAVE_RUN_END = 0x1064220
LOD_SLOTS_END = make_patches.MODEL_LOD_SLOTS + 24  # what make_patches keeps zero after the LOD slots
FLAGS = 0x153df00                      # four flag bytes after the eboot data segment's end, same page
FLAG_ONEHIT, FLAG_BASARA, FLAG_DRIVE, FLAG_INVINCIBLE = 0, 1, 2, 3
CHEAT_NAMES = ('onehit', 'basara', 'drive', 'invincible')
# B4S, 2026-12-11: the life caves test 1 Hit Kill and Kebal in one dword (their flags are 0 / 1: bit 0 of bytes 0 and 3).
LIFE_FLAGS_MASK = 1 << 8 * FLAG_ONEHIT | 1 << 8 * FLAG_INVINCIBLE
# The battle gate: sGameCtrl's instance pointer (its constructor 0x4b490 stores `this` there) and its "mission running"
# byte. Each fact is checked in the player's eboot before the file is written.
SGAME_CTRL = 0x13fe178
MISSION_ON = 0x81
BATTLE_FACTS = (
    (0x4b673, '488d05fe2a3b01 4c8928', 'sGameCtrl\'s constructor: lea rax, [rip+0x13fe178]; mov [rax], r13 (this)'),
    (0x707e3, '4c8d258ed93801 498b0424 80b88100000000 741b',
     'sPlCtrl update (0x706e0, the voltage update\'s only caller): returns while [sGameCtrl+0x81] is 0'),
    (0x16c00a, '488d0567212901 488b38', 'aMission state 0 (0x16bdc0): rdi = sGameCtrl'),
    (0x16c088, 'c6878100000001', 'aMission state 0: [sGameCtrl+0x81] = 1 (the mission starts loading)'),
    (0x16bb0a, '498b0424 c6808100000000', 'aMission state 6: [sGameCtrl+0x81] = 0'),
    (0x16b7c4, '498b07 c6808100000000', 'aMission +0x70 (leaving the mission): [sGameCtrl+0x81] = 0'),
    (0x17926d, '488d05044f2801 488b00 80b88100000000 741b', 'a uPlayer method tests the same byte'),
    (0x1b18c8, 'b801000000 4488e1 d3e0 0b8348010000 898348010000',
     'the player status set-up (0x1b18a0): [+0x148] |= 1 << player number (P1 bit 0, P2 bit 1)'),
)
# Kebal's counter: one dword per life the caves kept (any human player), after the --trace counters, before TRIGGER_STATE.
LIFE_KEPT = FLAGS + 0x90
MODE_UNLIMITED, MODE_TRIGGER = 1, 2    # the basara and drive flags' values (onehit: 0 / 1)
PAGE = 0x1000
# B4S, 2026-12-09: the caves' entries, as in the file of 2026-12-08 (the module's variants of the hooked functions jump
# to them, so they never move), and the end of that write.
ENTRIES = {'onehit': 0x1063f00, 'basara set': 0x1063f90, 'basara add': 0x1063fc0, 'drive gauge': 0x1063ff0,
           'drive timer': 0x1064030, 'onehit (SetLife)': 0x1064050}
CAVE_END = 0x10640e0                   # patches-litehud.bin's cave starts here (make_patches.LITE_HUD_CAVE)
# The trigger code: TRIGGER_CAVE in the zero run between the model LOD slots and CAVE_BASE; TRIGGER_BASARA after the HUD
# minimal cave (0x10640e0..0x1064204) up to the run's end; the shared exit in the SetLife cave's padding (before
# CAVE_END).
TRIGGER_CAVE = LOD_SLOTS_END           # 0x1063e58..CAVE_BASE
TRIGGER_BASARA = 0x1064204             # ..CAVE_RUN_END
# Per player slot of the voltage update (r14 = 0, 1), 16 bytes: the life maximum, kills, combo hits and life seen at the
# last step. A maximum other than the player's now (0 at the start; the runtime writes 0 when a trigger is switched on)
# takes the player's values without an event, so a new battle, character or level never fires.
TRIGGER_STATE = FLAGS + 0xa0           # 0x153dfa0..0x153dfc0: after the --trace counters (FLAGS + 0x10..0x90)
TRIGGER_SLOT = 16
KRIXSAN_CAVES = (0x106F600, 0x106F7C8)  # basara4_cheats._CAVE_START.._CAVE_LIMIT

# The hooks: image offset -> (bytes replaced, original bytes and what follows, for the check). v1.02.
ADD_LIFE = 0x1b2280        # cCharaStatus::AddLife(status rdi, delta esi, clamp-at-0 dl)
SET_BASARA = 0x1b2ae0      # cCharaStatus::SetBasaraGauge(status rdi, value esi)
ADD_BASARA = 0x1b2b70      # cCharaStatus::AddBasaraGauge(status rdi, delta esi)
VOLT_GAUGE = 0x74d81       # sPlCtrl voltage update (0x74bf0): mov eax, [r15+r14*4+0x654]
VOLT_TIMER = 0x750fd       # the same function: vaddss xmm0, xmm0, [r15+0x5ec]
# B4S, 2026-12-08: battle damage reaches a unit's life through cCharaStatus::SetLife (0x1b2130: life = min(esi,
# [+0x3b4]), the HP floor of [+0x3bc], death below 0), not AddLife. Probes on the 15 instructions that write a life
# from a register, in a battle on the Poco X6 under FEX with soldiers and a general hit: SetLife's write ran 1,627
# times, AddLife's 3 (scratchpad re1hit/make_lifeprof.py; docs/research/cheats.md).
SET_LIFE = 0x1b2130        # cCharaStatus::SetLife(status rdi, life esi, dl, cl)
# B4S, 2026-12-11 (Kebal): the units' virtual SetLife, slot +0x248 of uPlayer's and uEnemy's vtables (0x13aaa60,
# 0x133f490) and of every class derived from them: mov rdi, [rdi+0x1c98] (the unit's status); test rdi, rdi; je ret;
# movzx edx, dl; movzx ecx, cl; jmp SetLife. The hook takes the two zero-extensions (6 bytes). Hits land through it: the
# unit's damage step 0x18afc0 calls [vtable+0x248] (0x18b3cf, 0x18b3df). Nothing calls it directly (vtables only), and
# neither recompiled module has a variant of it or a direct B/BL to its lift: the bridge runs it under FEX.
SET_LIFE_VIRTUAL = 0x19fdcc
SET_LIFE_VIRTUAL_FN = 0x19fdc0
HOOKS = {
    ADD_LIFE: (6, '8b87b0030000 84d2 7418 85c0 7814 89c1 01f1 790e 8b8fb4030000'),
    SET_BASARA: (6, '554889e54157 4156 53 50 89f3 4989fe 41f6864801000003'),
    ADD_BASARA: (6, '554889e54157 4156 53 50 89f3 4989fe 418b8648010000'),
    VOLT_GAUGE: (8, '438b84b754060000 438b8cb7e4050000 01c1'),
    VOLT_TIMER: (9, 'c4c17a5887ec050000 c5f82e05f6bd0201 c4c17a1187ec050000'),
    SET_LIFE: (6, '8b87b4030000 39f0 7d08 8987c0030000'),
    SET_LIFE_VIRTUAL: (6, '0fb6d2 0fb6c9 e959230100 c3'),
}
# The wrapper's first bytes and the damage step's two calls through the vtable slot (checked with BATTLE_FACTS).
LIFE_FACTS = (
    (SET_LIFE_VIRTUAL_FN, '488bbf981c0000 4885ff 740b', 'the virtual SetLife: rdi = [unit+0x1c98]; test; je ret'),
    (0x18b3be, '498b4500 ba01000000 31c9 4c89ef 4489e6 ff9048020000',
     'the damage step 0x18afc0: SetLife(unit, r12d, 1, 0) through [vtable+0x248]'),
    (0x18b3a2, '498b4500 488b8048020000 31d2', 'the damage step: the same slot, called with dl 0 (the damage bar)'),
)
# The game's side relation, read by the onehit cave (v1.02, verified below):
#   0x1b59a6: mov rax, [rip+...] after lea rax, [rip+X]: X = the relation manager's pointer (in .bss);
#   IsFriend (0x5e00): a == b, else (a, b != 5 and a <= 4) [mgr + 0xdbf8 + 8a] -> (b <= 4) bit b of [+0x18].
FRIEND_CALLER_PAT = '48 8d 05 ?? ?? ?? ?? 48 8b 00 8b b7 e0 03 00 00 8b 93 e0 03 00 00 48 89 c7 e8'
IS_FRIEND = ('55 4889e5 b001 39d6 742b 31c0 83fe05 7424 83fa05 741f 83fe04 7f1a 89f0 488bbcc7f8db0000 '
             '4885ff 7409 89d6 e8')
FRIEND_MASK = '83fe04 7e03 31c0 c3 8b4718 0fa3f0 0f92c0 c3'  # 0x91c2f0: bt [obj+0x18], b
FAF = 0x3e0

# B4S, 2026-12-09: what the trigger cave reads and writes, each checked against v1.02 (disassembly notes in
# docs/research/cheats.md "Trigger"). sPlCtrl (the global at 0x13fe4a8; r15 in the voltage update) keeps per player
# index i (uPlayer +0x181c: sPlCtrl +0xb1 ? the player's number : 0, the same as +0x1820 then) the kills (+0x380 + 4i),
# the combo's hits (+0x3d0 + 4i), the Sengoku Drive gauge (+0x654 + 4i, maximum +0x65c) and its gain pending for the
# next step (+0x5e4 + 4i); +0x651 is set while Sengoku Drive runs.
SET_BASARA_GAUGE = SET_BASARA          # called by the trigger with (status, the gauge's maximum)
TRIGGER_FACTS = (
    # the voltage update's per-player step: r12 = sPlCtrl + 0xd0 + 0x20 r14, r14 = 0, 1; rbx = that player (uPlayer)
    (0x74c1b, '4d8da7d0000000 4531f6', 'lea r12, [r15+0xd0]; xor r14d, r14d'),
    (0x74c42, 'e819831300 4889c3', 'call 0x1acf60 (the slot\'s uPlayer); mov rbx, rax'),
    (0x74c7e, '4180bf5106000000', 'cmp byte [r15+0x651], 0: no passive gain while Sengoku Drive runs'),
    # after the hook: the pending gain is added and the gauge kept at its maximum, the "full" cue (0xba) when it
    # reaches it from below, the pending gain cleared; rbx and the caller-saved registers are not read again before the
    # next step sets them (the trigger may use them)
    (0x74d89, '438b8cb7e4050000 01c1 43898cb754060000 418b975c060000 39d1 7d12 85c9 794c 43c784b75406000000000000 eb3e '
              'c5f857c0 c5fa2ac0 438994b754060000 c5fa2aca c5f82ec8 7624 488d0547d54a01 488b38 488bb7b0050300 '
              'baba000000',
     'gauge += pending; clamp to [+0x65c]; vucomiss max, old; the 0xba cue'),
    (0x72180, '80bf5106000000 410f95c0 85f6 0f9fc0 4484c0', 'AddVoltage: no positive gain while [+0x651]'),
    (0x72273, 'f04201b487e4050000', 'AddVoltage: lock add [rdi+r8*4+0x5e4], esi (the pending gain)'),
    (0x789e0, '89f0 c68407e003000001 31c9 80bfb100000000 7403 4889c1 f001948fd8030000 c3',
     'AddHit(sPlCtrl, player, n): hits this frame [+0x3d8 + 4i], i = +0xb1 ? player : 0'),
    (0x715f0, '418b949ed0030000 4103949ed8030000 81fa9f860100 b89f860100 0f47d0 4189949ed0030000',
     'sPlCtrl update: combo [+0x3d0 + 4i] += hits this frame (before it calls the voltage update at 0x719ea)'),
    (0x719ea, 'e801320000', 'sPlCtrl update: call 0x74bf0 (the voltage update)'),
    (0x1b3361, '448bb31c180000', 'kill credit: mov r14d, [attacker+0x181c]'),
    (0x1b3389, '488b00 f042ff84b080030000', 'kill credit: lock inc [sPlCtrl+r14*4+0x380]'),
    (0x46c283, '4c8d351e22f900 498b06 418b8fbc0b0000 8b848880030000', 'uGUIHud: the kill count [sPlCtrl+4i+0x380]'),
    (0x1b19c0, '80b9b100000000 8b4dd4 7403 4489e0 4189871c180000 4589a720180000',
     'uPlayer +0x181c = +0xb1 ? player : 0; +0x1820 = player'),
    (0x19fd70, '488b87981c0000 c3', 'uPlayer vtable +0x230: the cCharaStatus at +0x1c98'),
    (0x19fd80, '488b8f981c0000 b801000000 4885c9 7406 8b81b0030000', 'uPlayer vtable +0x238: life [status+0x3b0]'),
    (0x8142bd, '31f6 ba64000000 4889df e8', 'the BASARA art: action 0x64 (0x177ec0 -> vtable +0x228)'),
    (0x8142f2, '488bbb981c0000 31f6 e8e0e799ff', 'the BASARA art empties the gauge: SetBasaraGauge(status, 0)'),
    (0x19ff69, '8b831c160000 898320160000 4489b31c160000', 'SetAction: the action at uPlayer +0x161c'),
    (0x1b2b48, '418b86dc030000 39c3 0f4fd8 41899ed8030000', 'SetBasaraGauge: [+0x3d8] = min(value, [+0x3dc])'),
)
ART_ACTION = 0x64                      # the player's action while the BASARA art that emptied the gauge runs


class Asm:
    """A few x86-64 instructions at a known image offset: rel8 jumps to labels, rel32 jumps and rip-relative
    operands to image offsets."""

    def __init__(self, at):
        self.at, self.b, self.labels, self.fixups = at, bytearray(), {}, []

    def here(self):
        return self.at + len(self.b)

    def raw(self, text):
        self.b += bytes.fromhex(text)

    def rip(self, before, target, after=''):
        """An instruction whose rip-relative disp32 sits between `before` and `after` (immediates)."""
        b, a = bytes.fromhex(before), bytes.fromhex(after)
        end = self.here() + len(b) + 4 + len(a)
        self.b += b + struct.pack('<i', target - end) + a

    def j8(self, opcode, label):
        self.b += bytes([opcode, 0])
        self.fixups.append((len(self.b) - 1, label))

    def j32(self, opcode, label):
        """The rel32 form of a j8 opcode (jcc: 0f 8x; jmp: e9), for the --trace caves' longer reach."""
        self.b += (b'\xe9' if opcode == JMP8 else bytes([0x0F, opcode + 0x10])) + b'\0\0\0\0'
        self.fixups.append((len(self.b) - 4, label, 4))

    def jmp(self, target):
        self.b += b'\xe9' + struct.pack('<i', target - (self.here() + 5))

    def call(self, target):
        self.b += b'\xe8' + struct.pack('<i', target - (self.here() + 5))

    def jcc(self, opcode, target):
        """B4S, 2026-12-11: the rel32 jcc of a j8 opcode to an image offset (another cave)."""
        self.b += bytes([0x0F, opcode + 0x10]) + struct.pack('<i', target - (self.here() + 6))

    def label(self, name):
        self.labels[name] = len(self.b)

    def bytes(self):
        for pos, label, *size in self.fixups:
            if size:
                self.b[pos:pos + 4] = struct.pack('<i', self.labels[label] - (pos + 4))
                continue
            rel = self.labels[label] - (pos + 1)
            if not -128 <= rel <= 127:
                raise SystemExit(f'cave at {self.at:#x}: short jump to {label} out of range')
            self.b[pos] = rel & 0xFF
        return bytes(self.b)


JE, JNE, JNS, JA, JLE, JGE, JC, JMP8 = 0x74, 0x75, 0x79, 0x77, 0x7E, 0x7D, 0x72, 0xEB


def flag_test(a, flag, jump=None):
    """cmp byte [rip+FLAGS+flag], 0; je orig."""
    a.rip('80 3d', FLAGS + flag, '00')
    (jump or a.j8)(JE, 'orig')


def unlimited_test(a, flag):
    """B4S, 2026-12-09: cmp byte [rip+FLAGS+flag], 1; jne orig: the Unlimited caves act on mode 1 only (2 = Trigger)."""
    a.rip('80 3d', FLAGS + flag, f'{MODE_UNLIMITED:02x}')
    a.j8(JNE, 'orig')


# B4S, 2026-12-07 (--trace, a test build only): the onehit cave counts what it sees in dwords on the flags' page, which
# runtime/b4s/perf_android.c prints every 5 s with B4S_CHEAT_TRACE=1: the damage calls with the flag on, then where
# each one left (a player, kept from damage, kept from dying, a side outside 1..4, no relation manager, a friend, an
# enemy hit made lethal), and the sides seen (0..7, 7 = 7 and up).
TRACE = FLAGS + 0x10
TRACE_NAMES = ('damage', 'player', 'protected', 'nodie', 'side_out', 'no_mgr', 'friend', 'enemy')
TRACE_SIDES = TRACE + 4 * len(TRACE_NAMES)


def count(a, k):
    """inc dword [rip+TRACE+4k] (changes the flags: only where nothing tests them after)."""
    a.rip('ff 05', TRACE + 4 * k)


def onehit_cave(at, mgr, table, mask, trace=False, any_side=False):
    """AddLife: delta esi = min(delta, -(life + 1)) for an enemy unit (above). Uses eax, ecx (AddLife's own scratch) and
    rdx, saved on the stack (dl is AddLife's argument). trace: the counters above. any_side (a test build only): every
    unit that is no player and not kept from damage or dying, the side test left out."""
    a = Asm(at)
    jj = a.j32 if trace else a.j8  # the counters make the cave too long for rel8
    if trace:
        count(a, 0)                      # every AddLife that reaches the cave (the flag and the sign tested after)
    flag_test(a, FLAG_ONEHIT, jj)
    a.raw('85 f6')                       # test esi, esi
    jj(JNS, 'orig')                    # not damage
    if trace:                            # the sides: damage with the flag on
        a.raw('8b 87' + struct.pack('<I', FAF).hex())  # mov eax, [rdi+0x3e0]
        a.raw('83 f8 07')                # cmp eax, 7
        a.raw('76 05')                   # jbe +5
        a.raw('b8 07 00 00 00')          # mov eax, 7
        a.rip('48 8d 0d', TRACE_SIDES)   # lea rcx, [rip+sides]
        a.raw('ff 04 81')                # inc dword [rcx+rax*4]
    exits = []

    def leave(label, k):
        if not trace:
            return 'orig'
        exits.append((label, k))
        return label
    a.raw('f6 87 48 01 00 00 03')        # test byte [rdi+0x148], 3: a player (P1, P2, tag partner)
    jj(JNE, leave('x_player', 1))
    a.raw('f6 87 49 01 00 00 42')        # test byte [rdi+0x149], 0x42: kept from damage by the game
    jj(JNE, leave('x_protected', 2))
    a.raw('f6 87 46 01 00 00 08')        # test byte [rdi+0x146], 8: kept from dying (life stays at 0)
    jj(JNE, leave('x_nodie', 3))
    if not any_side:
        a.raw('8b 87' + struct.pack('<I', FAF).hex())  # mov eax, [rdi+0x3e0]: the unit's side (faf)
        a.raw('8d 48 ff')                # lea ecx, [rax-1]
        a.raw('83 f9 03')                # cmp ecx, 3
        jj(JA, leave('x_side', 4))     # faf 1..4 only (0: the player's side; 5 and up: none / neutral)
        a.rip('48 8b 0d', mgr)           # mov rcx, [rip+mgr]: the relation manager
        a.raw('48 85 c9')                # test rcx, rcx
        jj(JE, leave('x_mgr', 5))
    a.raw('52')                          # push rdx
    if not any_side:
        a.raw('48 8b 94 c1' + struct.pack('<I', table).hex())  # mov rdx, [rcx+rax*8+table]: the unit side's entry
        a.raw('48 85 d2')                # test rdx, rdx
        jj(JE, 'side0')
        a.raw(f'f6 42 {mask:02x} 01')    # test byte [rdx+mask], 1: friend of side 0
        jj(JNE, 'friend')
        a.label('side0')
        a.raw('48 8b 91' + struct.pack('<I', table).hex())  # mov rdx, [rcx+table]: side 0's entry
        a.raw('48 85 d2')                # test rdx, rdx
        jj(JE, 'enemy')
        a.raw(f'8b 52 {mask:02x}')       # mov edx, [rdx+mask]
        a.raw('0f a3 c2')                # bt edx, eax: side 0 counts the unit's side a friend
        jj(JC, 'friend')
    a.label('enemy')
    a.raw('5a')                          # pop rdx
    if trace:
        count(a, 7)
    a.raw('8b 87 b0 03 00 00')           # mov eax, [rdi+0x3b0]: life
    a.raw('f7 d0')                       # not eax: -(life + 1)
    a.raw('39 c6')                       # cmp esi, eax
    jj(JLE, 'orig')                    # the hit is already that large
    a.raw('89 c6')                       # mov esi, eax
    jj(JMP8, 'orig')
    a.label('friend')
    a.raw('5a')                          # pop rdx
    if trace:
        count(a, 6)
        jj(JMP8, 'orig')
        for label, k in exits:
            a.label(label)
            count(a, k)
            jj(JMP8, 'orig')
    a.label('orig')
    a.raw('8b 87 b0 03 00 00')           # mov eax, [rdi+0x3b0] (the replaced instruction)
    a.jmp(ADD_LIFE + 6)
    return a.bytes()


def life_set_cave(at, main):
    """B4S, 2026-12-11: SetLife (SET_LIFE; status rdi, new life esi), every caller: life_main with r8b = 0, so only 1 Hit
    Kill acts here (Kebal acts on the hits, at the units' virtual SetLife: life_virtual_cave). The 53 direct callers are
    the game's own settings of a life (a unit set up at its maximum, a script's "kill unit" or "set HP", a mode's rule),
    which Kebal leaves alone. r8 is free (SetLife loads r8d itself after the cave); then the replaced instruction.
    SetLife's own HP floor ([+0x3bc]) and death (below 0) apply after the cave."""
    a = Asm(at)
    a.raw('45 31 c0')                    # xor r8d, r8d: no Kebal on this path
    a.call(main)
    a.raw('8b 87 b4 03 00 00')           # mov eax, [rdi+0x3b4] (replaced)
    a.jmp(SET_LIFE + 6)
    return a.bytes()


def life_virtual_cave(at, main):
    """B4S, 2026-12-11: the units' virtual SetLife (SET_LIFE_VIRTUAL, uPlayer and uEnemy vtable +0x248: rdi the unit's
    status [unit+0x1c98], esi, dl, cl), the way a hit lands (the damage step 0x18afc0 calls it, the lethal "kill" hits
    with -1 too) and the player's per-frame life drains: life_main with r8b = the Kebal flag. Then the replaced
    zero-extensions and on to SetLife (whose cave runs 1 Hit Kill as for any caller)."""
    a = Asm(at)
    a.rip('44 8a 05', FLAGS + FLAG_INVINCIBLE)  # mov r8b, [rip+invincible]
    a.call(main)
    a.raw('0f b6 d2')                    # movzx edx, dl (replaced)
    a.raw('0f b6 c9')                    # movzx ecx, cl (replaced)
    a.jmp(SET_LIFE)                      # the wrapper's own tail jump
    return a.bytes()


def life_add_cave(at, main):
    """B4S, 2026-12-11: AddLife (ADD_LIFE; status rdi, delta esi, clamp-at-0 dl): a negative delta (an HP cost or drain,
    a burn, a hit on the unit's mount) goes to life_main, with r8b = the Kebal flag, as the life it would leave
    (life + delta) and comes back as the delta to that decision (unchanged, 0 for Kebal, -(life + 1) for 1 Hit Kill: the
    old AddLife cave's result). eax and r8 are free (the replaced instruction loads eax; AddLife never reads r8)."""
    a = Asm(at)
    a.rip('f7 05', FLAGS, struct.pack('<I', LIFE_FLAGS_MASK).hex())  # test dword [rip+flags], onehit | invincible
    a.j8(JE, 'orig')
    a.raw('85 f6')                       # test esi, esi
    a.j8(JNS, 'orig')                    # not damage
    a.raw('8b 87 b0 03 00 00')           # mov eax, [rdi+0x3b0]: life
    a.raw('01 c6')                       # add esi, eax: the life after the hit
    a.rip('44 8a 05', FLAGS + FLAG_INVINCIBLE)  # mov r8b, [rip+invincible]
    a.call(main)
    a.raw('2b b7 b0 03 00 00')           # sub esi, [rdi+0x3b0]: back to a delta
    a.label('orig')
    a.raw('8b 87 b0 03 00 00')           # mov eax, [rdi+0x3b0] (replaced)
    a.jmp(ADD_LIFE + 6)
    return a.bytes()


def life_main(at, enemy, in_battle):
    """B4S, 2026-12-11: what the life caves call with rdi a unit's status, esi the life the game is about to give it and
    r8b nonzero where Kebal may act. A lower life, while a mission runs (in_battle: [sGameCtrl+0x81]) and the game does
    not keep the unit from dying ([+0x146] & 8, its own scripted rule): for a human player ([+0x148] & 3) with r8b set it
    stays at the life the unit has (and LIFE_KEPT counts one); any other unit goes to life_enemy (1 Hit Kill).
    Clobbers rax and the flags only."""
    a = Asm(at)
    a.raw('3b b7 b0 03 00 00')           # cmp esi, [rdi+0x3b0]
    a.j8(JGE, 'ret')                     # not lower: no damage
    a.raw('f6 87 46 01 00 00 08')        # test byte [rdi+0x146], 8: kept from dying by the game
    a.j8(JNE, 'ret')
    a.call(in_battle)                    # ZF: no mission running
    a.j8(JE, 'ret')
    a.raw('f6 87 48 01 00 00 03')        # test byte [rdi+0x148], 3: a human player (P1 bit 0, P2 bit 1)
    a.jcc(JE, enemy)
    a.raw('45 84 c0')                    # test r8b, r8b: Kebal on, on this path
    a.j8(JE, 'ret')
    a.rip('ff 05', LIFE_KEPT)            # inc dword [rip+LIFE_KEPT]
    a.raw('8b b7 b0 03 00 00')           # mov esi, [rdi+0x3b0]: the life stays
    a.label('ret')
    a.raw('c3')                          # ret
    return a.bytes()


def life_enemy(at, mgr, table, mask):
    """B4S, 2026-12-11: life_main's second half, 1 Hit Kill (the SetLife cave's tests of 2026-12-08, unchanged): with its
    flag on, a lower life for a unit the game does not keep from damage ([+0x149] & 0x42), of a side 1..4 that neither
    counts side 0 a friend nor is counted one, becomes -1. rcx and rdx (SetLife's cl, dl) are saved on the stack."""
    a = Asm(at)
    a.rip('80 3d', FLAGS + FLAG_ONEHIT, '00')  # cmp byte [rip+onehit], 0
    a.j8(JE, 'ret')
    a.raw('f6 87 49 01 00 00 42')        # test byte [rdi+0x149], 0x42: kept from damage
    a.j8(JNE, 'ret')
    a.raw('51 52')                       # push rcx; push rdx
    a.raw('8b 87' + struct.pack('<I', FAF).hex())  # mov eax, [rdi+0x3e0]: the unit's side
    a.raw('8d 48 ff')                    # lea ecx, [rax-1]
    a.raw('83 f9 03')                    # cmp ecx, 3
    a.j8(JA, 'keep')                     # sides 1..4 only
    a.rip('48 8b 0d', mgr)               # mov rcx, [rip+mgr]
    a.raw('48 85 c9')                    # test rcx, rcx
    a.j8(JE, 'keep')
    a.raw('48 8b 94 c1' + struct.pack('<I', table).hex())  # mov rdx, [rcx+rax*8+table]
    a.raw('48 85 d2')                    # test rdx, rdx
    a.j8(JE, 'side0')
    a.raw(f'f6 42 {mask:02x} 01')        # test byte [rdx+mask], 1: friend of side 0
    a.j8(JNE, 'keep')
    a.label('side0')
    a.raw('48 8b 91' + struct.pack('<I', table).hex())  # mov rdx, [rcx+table]: side 0's entry
    a.raw('48 85 d2')                    # test rdx, rdx
    a.j8(JE, 'enemy')
    a.raw(f'8b 52 {mask:02x}')           # mov edx, [rdx+mask]
    a.raw('0f a3 c2')                    # bt edx, eax
    a.j8(JC, 'keep')
    a.label('enemy')
    a.raw('83 ce ff')                    # or esi, -1: dead
    a.label('keep')
    a.raw('5a 59')                       # pop rdx; pop rcx
    a.label('ret')
    a.raw('c3')                          # ret
    return a.bytes()


IN_BATTLE = 9                            # player_in_battle's second entry: the battle gate alone (its first test's size)


def player_in_battle(at):
    """B4S, 2026-12-11: ZF clear when status rdi is a human player's ([+0x148] & 3) and a mission runs ([sGameCtrl+0x81]);
    the BASARA caves' gate. Its second entry (at + IN_BATTLE) is the battle gate alone, life_main's. Clobbers rax."""
    a = Asm(at)
    a.raw('f6 87 48 01 00 00 03')        # test byte [rdi+0x148], 3
    a.j8(JE, 'ret')
    if len(a.b) != IN_BATTLE:
        raise SystemExit('player_in_battle: its second entry moved')
    a.rip('48 8b 05', SGAME_CTRL)        # mov rax, [rip+sGameCtrl]
    a.raw('48 85 c0')                    # test rax, rax
    a.j8(JE, 'ret')
    a.raw(f'80 b8 {MISSION_ON:02x} 00 00 00 00')  # cmp byte [rax+0x81], 0
    a.label('ret')
    a.raw('c3')                          # ret
    return a.bytes()


def basara_set_cave(at, gate):
    """SetBasaraGauge: value esi = max ([+0x3dc]) for a player (krixsan's 7a). Mode 1 only. B4S, 2026-12-11: in a
    mission only (player_in_battle)."""
    a = Asm(at)
    unlimited_test(a, FLAG_BASARA)
    a.call(gate)                         # a human player's status, a mission running
    a.j8(JE, 'orig')
    a.raw('8b 87 dc 03 00 00')           # mov eax, [rdi+0x3dc]
    a.raw('85 c0')                       # test eax, eax
    a.j8(JLE, 'orig')
    a.raw('89 c6')                       # mov esi, eax
    a.label('orig')
    a.raw('55 48 89 e5 41 57')           # push rbp; mov rbp, rsp; push r15
    a.jmp(SET_BASARA + 6)
    return a.bytes()


def basara_add_cave(at, gate):
    """AddBasaraGauge: gauge [+0x3d8] = max, delta 0, for a player (krixsan's 7b). Mode 1 only. B4S, 2026-12-11: in a
    mission only (player_in_battle)."""
    a = Asm(at)
    unlimited_test(a, FLAG_BASARA)
    a.call(gate)                         # a human player's status, a mission running
    a.j8(JE, 'orig')
    a.raw('8b 87 dc 03 00 00')           # mov eax, [rdi+0x3dc]
    a.raw('85 c0')                       # test eax, eax
    a.j8(JLE, 'orig')
    a.raw('89 87 d8 03 00 00')           # mov [rdi+0x3d8], eax
    a.raw('31 f6')                       # xor esi, esi
    a.label('orig')
    a.raw('55 48 89 e5 41 57')           # push rbp; mov rbp, rsp; push r15
    a.jmp(ADD_BASARA + 6)
    return a.bytes()


def drive_gauge_cave(at, trigger):
    """Voltage update: player r14's Boost gauge = max and no negative add pending (krixsan's 7c), with the drive flag at
    mode 1. B4S, 2026-12-09: then on to the trigger cave (every mode: it leaves at once unless a flag is at mode 2)."""
    a = Asm(at)
    unlimited_test(a, FLAG_DRIVE)
    a.raw('41 8b 87 5c 06 00 00')        # mov eax, [r15+0x65c]: the gauge's maximum
    a.raw('85 c0')                       # test eax, eax
    a.j8(JLE, 'orig')
    a.raw('43 89 84 b7 54 06 00 00')     # mov [r15+r14*4+0x654], eax
    a.raw('43 83 bc b7 e4 05 00 00 00')  # cmp dword [r15+r14*4+0x5e4], 0
    a.j8(JGE, 'orig')
    a.raw('43 c7 84 b7 e4 05 00 00 00 00 00 00')  # mov dword [r15+r14*4+0x5e4], 0
    a.label('orig')
    a.jmp(trigger)                       # the trigger cave, which runs the replaced instruction on its way out
    return a.bytes()


def drive_timer_cave(at):
    """Voltage update: the active Boost timer stays 0 (krixsan's vxorps in place of the add). Mode 1 only."""
    a = Asm(at)
    unlimited_test(a, FLAG_DRIVE)
    a.raw('c5 f8 57 c0')                 # vxorps xmm0, xmm0, xmm0
    a.jmp(VOLT_TIMER + 9)
    a.label('orig')
    a.raw('c4 c1 7a 58 87 ec 05 00 00')  # vaddss xmm0, xmm0, [r15+0x5ec] (the replaced instruction)
    a.jmp(VOLT_TIMER + 9)
    return a.bytes()


JBE = 0x76


def trigger_cave(at, basara, leave):
    """B4S, 2026-12-09: the trigger modes (module docstring), at the voltage update's per-player step (VOLT_GAUGE):
    r15 sPlCtrl, r14 the slot (0, 1), rbx that slot's uPlayer (TRIGGER_FACTS). rax, rcx, rdx, rsi, rdi and r8-r11 are
    free here (the game's next instructions set them before reading them), and so is rbx after the step; the stack is
    16-byte aligned (the function calls at this depth). Leaves through `leave` (the replaced instruction and the jump
    back) or, for a kill with basara at mode 2, through `basara` (trigger_basara_cave)."""
    a = Asm(at)
    a.rip('0f b7 0d', FLAGS + FLAG_BASARA)  # movzx ecx, word [rip+basara flag]: cl basara, ch drive
    a.raw('66 f7 c1 02 02')              # test cx, 0x202: a flag at mode 2 (Trigger)
    a.j8(JE, 'orig')
    a.raw('48 8b b3 98 1c 00 00')        # mov rsi, [rbx+0x1c98]: the player's cCharaStatus
    a.raw('48 85 f6')                    # test rsi, rsi
    a.j8(JE, 'orig')
    a.raw('8b 83 1c 18 00 00')           # mov eax, [rbx+0x181c]: the player's index i (kills, combo, gauge)
    a.raw('83 f8 01')                    # cmp eax, 1
    a.j8(JA, 'orig')
    a.raw('45 8b 84 87 80 03 00 00')     # mov r8d, [r15+rax*4+0x380]: kills
    a.raw('45 8b 8c 87 d0 03 00 00')     # mov r9d, [r15+rax*4+0x3d0]: the combo's hits
    a.raw('44 8b 9e b0 03 00 00')        # mov r11d, [rsi+0x3b0]: life
    a.rip('48 8d 3d', TRIGGER_STATE)     # lea rdi, [rip+state]
    a.raw('4a 8d 3c f7')                 # lea rdi, [rdi+r14*8]
    a.raw('4a 8d 3c f7')                 # lea rdi, [rdi+r14*8]: slot r14 (TRIGGER_SLOT = 16)
    a.raw('8b 96 b4 03 00 00')           # mov edx, [rsi+0x3b4]: the life maximum
    a.raw('3b 17')                       # cmp edx, [rdi]
    a.j8(JE, 'drive')
    a.raw('89 17')                       # mov [rdi], edx: another player, battle or level (or the runtime's 0):
    a.raw('31 d2')                       # xor edx, edx    take its values, no event (ZF: "not above" below)
    a.j8(JMP8, 'saves')
    a.label('orig')
    a.jmp(leave)
    a.label('drive')
    a.raw('f6 c5 02')                    # test ch, 2: drive at mode 2
    a.j8(JE, 'basara')
    a.raw('41 80 bf 51 06 00 00 00')     # cmp byte [r15+0x651], 0: Sengoku Drive runs (it drains its own gauge)
    a.j8(JNE, 'basara')
    a.raw('44 3b 4f 08')                 # cmp r9d, [rdi+8]: hits up, the player hit an enemy
    a.j8(JA, 'fill')
    a.raw('44 3b 5f 0c')                 # cmp r11d, [rdi+12]: life down, an enemy hit the player
    a.j8(JGE, 'basara')
    a.label('fill')
    a.raw('41 8b 97 5c 06 00 00')        # mov edx, [r15+0x65c]: the gauge's maximum
    a.raw('41 89 94 87 e4 05 00 00')     # mov [r15+rax*4+0x5e4], edx: as pending gain (the game fills and cues)
    a.label('basara')
    a.raw('44 3b 47 04')                 # cmp r8d, [rdi+4]: kills up
    a.label('saves')
    a.raw('44 89 47 04')                 # mov [rdi+4], r8d
    a.raw('44 89 4f 08')                 # mov [rdi+8], r9d
    a.raw('44 89 5f 0c')                 # mov [rdi+12], r11d
    a.j8(JBE, 'orig')
    a.raw('f6 c1 02')                    # test cl, 2: basara at mode 2
    a.j8(JE, 'orig')
    a.jmp(basara)
    return a.bytes()


def trigger_basara_cave(at, leave):
    """B4S, 2026-12-09: a kill with basara at mode 2 (trigger_cave; rbx the uPlayer, rsi its status): the BASARA gauge
    to its maximum through the game's own SetBasaraGauge, unless the player is in the BASARA art that emptied it."""
    a = Asm(at)
    a.raw(f'83 bb 1c 16 00 00 {ART_ACTION:02x}')  # cmp dword [rbx+0x161c], 0x64: the BASARA art
    a.j8(JE, 'out')
    a.raw('48 89 f7')                    # mov rdi, rsi
    a.raw('8b b6 dc 03 00 00')           # mov esi, [rsi+0x3dc]: the gauge's maximum
    a.raw('e8')                          # call SetBasaraGauge (it keeps r14, r15)
    a.b += struct.pack('<i', SET_BASARA_GAUGE - (a.here() + 4))
    a.label('out')
    a.jmp(leave)
    return a.bytes()


def trigger_leave(at):
    """B4S, 2026-12-09: the trigger caves' way out: the instruction the drive gauge hook replaced, and back."""
    a = Asm(at)
    a.raw('43 8b 84 b7 54 06 00 00')     # mov eax, [r15+r14*4+0x654] (the replaced instruction)
    a.jmp(VOLT_GAUGE + 8)
    return a.bytes()


def hook(at, cave, length):
    """jmp rel32 to the cave, nop to the replaced instructions' end."""
    return b'\xe9' + struct.pack('<i', cave - (at + 5)) + b'\x90' * (length - 5)


def relation(bp, image):
    """(manager pointer offset, table offset, mask offset) of the game's side relation, checked against v1.02."""
    sites = bp.find(image, FRIEND_CALLER_PAT)
    if not sites:
        raise SystemExit('side relation: its caller was not found')
    found = set()
    for s in sites:  # lea rax, [rip+mgr] (7 B); ...; call IsFriend at +25 (its rel32 at +26)
        found.add((s + 7 + struct.unpack_from('<i', image, s + 3)[0], s + 30 + struct.unpack_from('<i', image, s + 26)[0]))
    if len(found) != 1:
        raise SystemExit(f'side relation: {len(found)} different callers ({found})')
    mgr, is_friend = found.pop()
    want = bytes.fromhex(IS_FRIEND.replace(' ', ''))
    if image[is_friend:is_friend + len(want)] != want:
        raise SystemExit(f'side relation: IsFriend at {is_friend:#x} differs')
    table = struct.unpack_from('<I', image, is_friend + 33)[0]                  # mov rdi, [rdi+rax*8+table]
    leaf = is_friend + 49 + struct.unpack_from('<i', image, is_friend + 45)[0]  # call: the bit test
    leaf_want = bytes.fromhex(FRIEND_MASK.replace(' ', ''))
    if image[leaf:leaf + len(leaf_want)] != leaf_want:
        raise SystemExit(f'side relation: the friend mask test at {leaf:#x} differs')
    return mgr, table, image[leaf + 10], is_friend, leaf


def segments(game):
    _, _, ph, _, _ = prepare.parse_self((Path(game) / 'eboot.bin').read_bytes())
    return [p for p in ph if p['type'] == make_patches.PT_LOAD]


def read_writes(path):
    d = Path(path).read_bytes()
    if d[:8] not in (b'G3PATCH2', b'BBPATCH2'):
        raise SystemExit(f'{path}: not a patch file')
    base, count = struct.unpack_from('<QQ', d, 8)
    pos, out = 24, []
    for _ in range(count):
        off, n = struct.unpack_from('<QQ', d, pos)
        out.append((off, d[pos + 16:pos + 16 + n]))
        pos += 16 + n
    return base, out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game')
    ap.add_argument('out')
    ap.add_argument('--against', nargs='*', default=None,
                    help='patch files whose writes the cheats must not overlap (default: the bundled ones and '
                         'build/lodfix/*.bin)')
    ap.add_argument('--list', action='store_true', help='print the caves (capstone, when installed)')
    ap.add_argument('--pc-repo', default='F:/basara_work/Basara-4-Sumeragi-Native-PC')
    ap.add_argument('--trace', action='store_true',
                    help='(no longer built: since 2026-12-11 the SetLife cave holds Kebal and the counted cave does not '
                         'fit; LIFE_KEPT counts the lives Kebal keeps)')
    ap.add_argument('--trace-addlife', action='store_true', help='a test build: the AddLife onehit cave counts (TRACE)')
    ap.add_argument('--any-side', action='store_true', help='a test build: onehit without the side test')
    a = ap.parse_args()

    sys.path.insert(0, str(Path(a.pc_repo) / 'launcher'))
    import basara4_patches as bp  # noqa: E402

    image = make_patches.eboot_image(a.game)
    for at, (length, original) in HOOKS.items():
        want = bytes.fromhex(original.replace(' ', ''))
        if image[at:at + len(want)] != want:
            raise SystemExit(f'hook {at:#x}: the v1.02 bytes differ ({image[at:at + len(want)].hex()})')
    for at, original, what in TRIGGER_FACTS:
        want = bytes.fromhex(original.replace(' ', ''))
        if image[at:at + len(want)] != want:
            raise SystemExit(f'trigger: {what} at {at:#x}: the v1.02 bytes differ ({image[at:at + len(want)].hex()})')
    for at, original, what in BATTLE_FACTS + LIFE_FACTS:
        want = bytes.fromhex(original.replace(' ', ''))
        if image[at:at + len(want)] != want:
            raise SystemExit(f'battle gate: {what} at {at:#x}: the v1.02 bytes differ ({image[at:at + len(want)].hex()})')
    if a.trace:
        raise SystemExit('--trace: the counted SetLife cave no longer fits (2026-12-11: Kebal); LIFE_KEPT counts instead')
    mgr, table, mask, is_friend, leaf = relation(bp, image)

    # The flags and the trigger's state: after the data segment's end, on its last page (mapped read/write with it,
    # unused by the game).
    segs = segments(a.game)
    data = [p for p in segs if p['flags'] & 2]
    end = data[0]['vaddr'] + data[0]['memsz'] if len(data) == 1 else None
    state_end = TRIGGER_STATE + 2 * TRIGGER_SLOT
    if end is None or not end <= FLAGS < FLAGS + len(CHEAT_NAMES) <= LIFE_KEPT < LIFE_KEPT + 4 <= TRIGGER_STATE \
            < state_end <= (end + PAGE - 1) // PAGE * PAGE:
        raise SystemExit(f'flags at {FLAGS:#x}: not after the data segment\'s end on its last page ({end})')
    if any(p['vaddr'] <= x < p['vaddr'] + p['memsz'] for p in segs
           for x in (FLAGS, LIFE_KEPT, TRIGGER_STATE, state_end - 1)):
        raise SystemExit(f'flags at {FLAGS:#x}: inside a segment')

    # The caves at their entries (ENTRIES never move), the trigger's code before them and in the SetLife cave's padding,
    # then its BASARA part after the HUD minimal cave. B4S, 2026-12-11: the code every entry shares after its own cave:
    # life_enemy after the AddLife cave, then after the SetLife cave the trigger's way out, life_main and the BASARA
    # caves' gate. Every block has a fixed size, so one pass with placeholder targets gives the addresses.
    def build(enemy, main_at, gate, leave, virtual):
        setlife = life_set_cave(ENTRIES['onehit (SetLife)'], main_at)
        addlife = life_add_cave(ENTRIES['onehit'], main_at)
        return [  # (name, cave, code, hook site or None, replaced bytes)
            ('trigger', TRIGGER_CAVE, trigger_cave(TRIGGER_CAVE, TRIGGER_BASARA, leave), None, 0),
            ('onehit (AddLife)', ENTRIES['onehit'], addlife, ADD_LIFE, 6),
            ('life enemy', enemy, life_enemy(enemy, mgr, table, mask), None, 0),
            ('basara set', ENTRIES['basara set'], basara_set_cave(ENTRIES['basara set'], gate), SET_BASARA, 6),
            ('basara add', ENTRIES['basara add'], basara_add_cave(ENTRIES['basara add'], gate), ADD_BASARA, 6),
            ('drive gauge', ENTRIES['drive gauge'], drive_gauge_cave(ENTRIES['drive gauge'], TRIGGER_CAVE), VOLT_GAUGE,
             8),
            ('drive timer', ENTRIES['drive timer'], drive_timer_cave(ENTRIES['drive timer']), VOLT_TIMER, 9),
            ('onehit (SetLife)', ENTRIES['onehit (SetLife)'], setlife, SET_LIFE, 6),
            ('trigger leave', leave, trigger_leave(leave), None, 0),
            ('life main', main_at, life_main(main_at, enemy, gate + IN_BATTLE), None, 0),
            ('player in battle', gate, player_in_battle(gate), None, 0),
            ('Kebal (virtual SetLife)', virtual, life_virtual_cave(virtual, main_at), SET_LIFE_VIRTUAL, 6),
        ]
    sizes = {name: len(code) for name, _, code, _, _ in build(0, 0, 0, 0, 0)}
    enemy = ENTRIES['onehit'] + sizes['onehit (AddLife)']
    leave = ENTRIES['onehit (SetLife)'] + sizes['onehit (SetLife)']
    main_at = leave + sizes['trigger leave']
    gate = main_at + sizes['life main']
    virtual = gate + sizes['player in battle']
    caves = build(enemy, main_at, gate, leave, virtual)
    main_end = CAVE_END
    if a.any_side or a.trace_addlife:
        # B4S, 2026-12-07 (test builds): every hook and cave stays where the bundled file has it (the module's
        # variants of the hooked functions jump to those addresses); the onehit cave's place holds a jmp to the test
        # cave, after the others (past CAVE_END: such a build cannot have patches-litehud.bin beside it, --against).
        # B4S, 2026-12-11: the test cave is the AddLife cave of 2026-12-07 (1 Hit Kill only, no battle gate).
        test = onehit_cave(CAVE_END, mgr, table, mask, a.trace_addlife, a.any_side)
        name, place, code, hook_at, length = caves[1]
        jump = Asm(place)
        jump.jmp(CAVE_END)
        caves[1] = (name, place, jump.bytes() + b'\xcc' * (len(code) - 5), hook_at, length)
        caves.append(('onehit (test)', CAVE_END, test, None, 0))
        main_end = CAVE_END + (len(test) + 15) // 16 * 16
    blob = bytearray(b'\xcc' * (main_end - TRIGGER_CAVE))
    limit = TRIGGER_CAVE
    for name, at, code, _, _ in sorted(caves, key=lambda c: c[1]):
        nxt = min([c[1] for c in caves if c[1] > at] + [CAVE_BASE if at < CAVE_BASE else main_end])
        if at < limit or at + len(code) > nxt:
            raise SystemExit(f'cave {name} at {at:#x} ({len(code)} B): does not fit before {nxt:#x}')
        blob[at - TRIGGER_CAVE:at - TRIGGER_CAVE + len(code)] = code
        limit = at + len(code)
    basara = trigger_basara_cave(TRIGGER_BASARA, leave)
    caves.append(('trigger basara', TRIGGER_BASARA, basara, None, 0))
    writes = [(TRIGGER_CAVE, bytes(blob)), (TRIGGER_BASARA, basara)]
    writes += [(hook_at, hook(hook_at, at, length)) for _, at, _, hook_at, length in caves if hook_at is not None]

    # The cave region: zero in the image, in the read-only text segment, after the LOD slots, before the run's end,
    # under no relocation and pointed at by none.
    slots = make_patches.pointer_slots(a.game)
    for o, b in writes[:2]:
        seg0 = [p for p in segs if p['vaddr'] <= o and o + len(b) <= p['vaddr'] + p['filesz']]
        if len(seg0) != 1 or seg0[0]['flags'] & 2 or not seg0[0]['flags'] & 1:
            raise SystemExit(f'caves at {o:#x}: not in the read-only, executable segment')
        if o < LOD_SLOTS_END or o + len(b) > CAVE_RUN_END or any(image[o:o + len(b)]):
            raise SystemExit(f'caves {o:#x}..{o + len(b):#x}: not inside the zero run after the LOD slots')
        if any(o - 8 < s < o + len(b) for s in slots) or any(o <= t < o + len(b) for t in slots.values()):
            raise SystemExit(f'caves at {o:#x}: a relocation slot covers or points into them')

    # No overlap with krixsan's caves or with any write of the files the launcher lays this one over or beside (the
    # bundled ones, patches-litehud.bin among them, and the app's "Layar lebar" layer), or lifts with.
    against = a.against
    if against is None:
        root = Path(__file__).resolve().parents[2]
        against = sorted(glob.glob(str(root / 'app/src/main/assets/boot/patches-*.bin')) +
                         glob.glob(str(root / 'build/lodfix/*.bin')))
        against = [p for p in against if Path(p).name != Path(a.out).name]
    spans = [(KRIXSAN_CAVES[0], KRIXSAN_CAVES[1], "krixsan's cave region")]
    for p in against:
        base, other = read_writes(p)
        if base != bp.EBOOT_BASE:
            raise SystemExit(f'{p}: base {base:#x}, not {bp.EBOOT_BASE:#x}')
        spans += [(o, o + len(b), Path(p).name) for o, b in other]
    bp.RESOLUTION_SIZES.setdefault('1060x480', make_patches.render_size(1060, 480))
    spans += [(o, o + len(b), 'the "Layar lebar" layer')
              for o, b in make_patches.wide_layer(bp, image, a.game, '1060x480')]
    for o, b in writes:
        for s, e, what in spans:
            if o < e and s < o + len(b):
                raise SystemExit(f'write {o:#x}+{len(b)} overlaps {what} ({s:#x}..{e:#x})')

    bp.write_patches(a.out, writes)
    print(f'{a.out}: {len(writes)} writes, {sum(len(b) for _, b in writes)} B; caves {TRIGGER_CAVE:#x}..{main_end:#x} '
          f'and {TRIGGER_BASARA:#x}..{TRIGGER_BASARA + len(basara):#x}, flags {FLAGS:#x} '
          f'({", ".join(f"+{i} {n}" for i, n in enumerate(CHEAT_NAMES))}; basara and drive: 1 Unlimited, 2 Trigger), '
          f'Kebal\'s counter {LIFE_KEPT:#x}, trigger state {TRIGGER_STATE:#x}..{state_end:#x}; battle gate '
          f'[[{SGAME_CTRL:#x}]+{MISSION_ON:#x}] (sGameCtrl, mission running); side relation: manager pointer {mgr:#x}, '
          f'IsFriend {is_friend:#x} (entries +{table:#x}, mask +{mask:#x} at {leaf:#x}); {len(TRIGGER_FACTS)} trigger '
          f'and {len(BATTLE_FACTS) + len(LIFE_FACTS)} battle gate and Kebal facts checked; checked against {len(against)} patch files and the '
          f'"Layar lebar" layer')
    for name, at, code, hook_at, _ in caves:
        print(f'  {name}: ' + (f'hook {hook_at:#x} -> ' if hook_at is not None else '')
              + f'cave {at:#x} ({len(code)} B)')
    if a.list:
        try:
            import capstone
        except ImportError:
            print('  (no capstone: no listing)')
            return
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        for name, at, code, _, _ in caves:
            print(f'  -- {name}')
            for i in md.disasm(code, at):
                print(f'  {i.address:#x}: {i.bytes.hex():<26} {i.mnemonic} {i.op_str}')
        for o, b in writes[2:]:
            i = next(md.disasm(b, o))
            print(f'  hook {o:#x}: {b.hex()}  {i.mnemonic} {i.op_str}')


if __name__ == '__main__':
    main()
