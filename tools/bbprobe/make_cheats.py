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
The flag bytes are guest data at FLAGS (0x153df00): the eboot's data segment (read/write, 0x12c0000 + 0x27de50) ends
at 0x153de50, and FLAGS lies after that end on the same page, which the loader maps read/write with the segment and
no code or data of the game reaches (the next module starts at 0x1540000). The runtime writes them once the image is
mapped (b4s/loader.c, B4S_CHEATS=onehit,basara,drive) and the overlay menu (Insert or L3+R3) flips them; a page the
game never executes, so FEX sees no code change.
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
FLAGS = 0x153df00                      # three flag bytes after the eboot data segment's end, same page
FLAG_ONEHIT, FLAG_BASARA, FLAG_DRIVE = 0, 1, 2
CHEAT_NAMES = ('onehit', 'basara', 'drive')
PAGE = 0x1000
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
HOOKS = {
    ADD_LIFE: (6, '8b87b0030000 84d2 7418 85c0 7814 89c1 01f1 790e 8b8fb4030000'),
    SET_BASARA: (6, '554889e54157 4156 53 50 89f3 4989fe 41f6864801000003'),
    ADD_BASARA: (6, '554889e54157 4156 53 50 89f3 4989fe 418b8648010000'),
    VOLT_GAUGE: (8, '438b84b754060000 438b8cb7e4050000 01c1'),
    VOLT_TIMER: (9, 'c4c17a5887ec050000 c5f82e05f6bd0201 c4c17a1187ec050000'),
    SET_LIFE: (6, '8b87b4030000 39f0 7d08 8987c0030000'),
}
# The game's side relation, read by the onehit cave (v1.02, verified below):
#   0x1b59a6: mov rax, [rip+...] after lea rax, [rip+X]: X = the relation manager's pointer (in .bss);
#   IsFriend (0x5e00): a == b, else (a, b != 5 and a <= 4) [mgr + 0xdbf8 + 8a] -> (b <= 4) bit b of [+0x18].
FRIEND_CALLER_PAT = '48 8d 05 ?? ?? ?? ?? 48 8b 00 8b b7 e0 03 00 00 8b 93 e0 03 00 00 48 89 c7 e8'
IS_FRIEND = ('55 4889e5 b001 39d6 742b 31c0 83fe05 7424 83fa05 741f 83fe04 7f1a 89f0 488bbcc7f8db0000 '
             '4885ff 7409 89d6 e8')
FRIEND_MASK = '83fe04 7e03 31c0 c3 8b4718 0fa3f0 0f92c0 c3'  # 0x91c2f0: bt [obj+0x18], b
FAF = 0x3e0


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


def set_life_cave(at, mgr, table, mask, trace=False):
    """SetLife (SET_LIFE): a lower life esi for an enemy unit rdi becomes -1, so the hit kills it; SetLife's own HP
    floor ([+0x3bc], applied after the cave) still holds, so story generals that must survive a phase do. The same
    tests as the AddLife cave: no player, not kept from damage or from dying, a side 1..4 that neither counts side 0
    a friend nor is counted one. dl and cl are SetLife's arguments: rcx and rdx are saved on the stack (no call in
    between); eax is loaded by the replaced instruction anyway. trace (a test build only): TRACE+4 counts the lower
    lives that reach the tests, TRACE+0x1c those made lethal."""
    a = Asm(at)
    jj = a.j32 if trace else a.j8
    flag_test(a, FLAG_ONEHIT, jj)
    a.raw('3b b7 b0 03 00 00')           # cmp esi, [rdi+0x3b0]
    jj(JGE, 'orig')                      # not lower: no damage
    if trace:
        count(a, 1)
    a.raw('f6 87 48 01 00 00 03')        # test byte [rdi+0x148], 3: a player
    jj(JNE, 'orig')
    a.raw('f6 87 49 01 00 00 42')        # test byte [rdi+0x149], 0x42: kept from damage
    jj(JNE, 'orig')
    a.raw('f6 87 46 01 00 00 08')        # test byte [rdi+0x146], 8: kept from dying
    jj(JNE, 'orig')
    a.raw('51 52')                       # push rcx; push rdx
    a.raw('8b 87' + struct.pack('<I', FAF).hex())  # mov eax, [rdi+0x3e0]: the unit's side
    a.raw('8d 48 ff')                    # lea ecx, [rax-1]
    a.raw('83 f9 03')                    # cmp ecx, 3
    jj(JA, 'keep')                       # sides 1..4 only
    a.rip('48 8b 0d', mgr)               # mov rcx, [rip+mgr]
    a.raw('48 85 c9')                    # test rcx, rcx
    jj(JE, 'keep')
    a.raw('48 8b 94 c1' + struct.pack('<I', table).hex())  # mov rdx, [rcx+rax*8+table]
    a.raw('48 85 d2')                    # test rdx, rdx
    jj(JE, 'side0')
    a.raw(f'f6 42 {mask:02x} 01')        # test byte [rdx+mask], 1: friend of side 0
    jj(JNE, 'keep')
    a.label('side0')
    a.raw('48 8b 91' + struct.pack('<I', table).hex())  # mov rdx, [rcx+table]: side 0's entry
    a.raw('48 85 d2')                    # test rdx, rdx
    jj(JE, 'enemy')
    a.raw(f'8b 52 {mask:02x}')           # mov edx, [rdx+mask]
    a.raw('0f a3 c2')                    # bt edx, eax
    jj(JC, 'keep')
    a.label('enemy')
    a.raw('be ff ff ff ff')              # mov esi, -1: dead
    if trace:
        count(a, 7)
    a.label('keep')
    a.raw('5a 59')                       # pop rdx; pop rcx
    a.label('orig')
    a.raw('8b 87 b4 03 00 00')           # mov eax, [rdi+0x3b4] (replaced)
    a.jmp(SET_LIFE + 6)
    return a.bytes()


def basara_set_cave(at):
    """SetBasaraGauge: value esi = max ([+0x3dc]) for a player (krixsan's 7a)."""
    a = Asm(at)
    flag_test(a, FLAG_BASARA)
    a.raw('f6 87 48 01 00 00 03')        # test byte [rdi+0x148], 3
    a.j8(JE, 'orig')
    a.raw('8b 87 dc 03 00 00')           # mov eax, [rdi+0x3dc]
    a.raw('85 c0')                       # test eax, eax
    a.j8(JLE, 'orig')
    a.raw('89 c6')                       # mov esi, eax
    a.label('orig')
    a.raw('55 48 89 e5 41 57')           # push rbp; mov rbp, rsp; push r15
    a.jmp(SET_BASARA + 6)
    return a.bytes()


def basara_add_cave(at):
    """AddBasaraGauge: gauge [+0x3d8] = max, delta 0, for a player (krixsan's 7b)."""
    a = Asm(at)
    flag_test(a, FLAG_BASARA)
    a.raw('f6 87 48 01 00 00 03')        # test byte [rdi+0x148], 3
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


def drive_gauge_cave(at):
    """Voltage update: player r14's Boost gauge = max and no negative add pending (krixsan's 7c)."""
    a = Asm(at)
    flag_test(a, FLAG_DRIVE)
    a.raw('41 8b 87 5c 06 00 00')        # mov eax, [r15+0x65c]: the gauge's maximum
    a.raw('85 c0')                       # test eax, eax
    a.j8(JLE, 'orig')
    a.raw('43 89 84 b7 54 06 00 00')     # mov [r15+r14*4+0x654], eax
    a.raw('43 83 bc b7 e4 05 00 00 00')  # cmp dword [r15+r14*4+0x5e4], 0
    a.j8(JGE, 'orig')
    a.raw('43 c7 84 b7 e4 05 00 00 00 00 00 00')  # mov dword [r15+r14*4+0x5e4], 0
    a.label('orig')
    a.raw('43 8b 84 b7 54 06 00 00')     # mov eax, [r15+r14*4+0x654] (the replaced instruction)
    a.jmp(VOLT_GAUGE + 8)
    return a.bytes()


def drive_timer_cave(at):
    """Voltage update: the active Boost timer stays 0 (krixsan's vxorps in place of the add)."""
    a = Asm(at)
    flag_test(a, FLAG_DRIVE)
    a.raw('c5 f8 57 c0')                 # vxorps xmm0, xmm0, xmm0
    a.jmp(VOLT_TIMER + 9)
    a.label('orig')
    a.raw('c4 c1 7a 58 87 ec 05 00 00')  # vaddss xmm0, xmm0, [r15+0x5ec] (the replaced instruction)
    a.jmp(VOLT_TIMER + 9)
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
    ap.add_argument('--trace', action='store_true', help='a test build: the player-hit cave counts what it sees (TRACE)')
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
    mgr, table, mask, is_friend, leaf = relation(bp, image)

    # The flags: after the data segment's end, on its last page (mapped read/write with it, unused by the game).
    segs = segments(a.game)
    data = [p for p in segs if p['flags'] & 2]
    end = data[0]['vaddr'] + data[0]['memsz'] if len(data) == 1 else None
    if end is None or not end <= FLAGS < FLAGS + len(CHEAT_NAMES) <= (end + PAGE - 1) // PAGE * PAGE:
        raise SystemExit(f'flags at {FLAGS:#x}: not after the data segment\'s end on its last page ({end})')
    if any(p['vaddr'] <= FLAGS < p['vaddr'] + p['memsz'] for p in segs):
        raise SystemExit(f'flags at {FLAGS:#x}: inside a segment')

    caves, writes, at = [], [], CAVE_BASE
    for name, build, hook_at, length in (
            ('onehit', lambda c: onehit_cave(c, mgr, table, mask), ADD_LIFE, 6),
            ('basara set', basara_set_cave, SET_BASARA, 6),
            ('basara add', basara_add_cave, ADD_BASARA, 6),
            ('drive gauge', drive_gauge_cave, VOLT_GAUGE, 8),
            ('drive timer', drive_timer_cave, VOLT_TIMER, 9),
            ('onehit (SetLife)', lambda c: set_life_cave(c, mgr, table, mask, a.trace), SET_LIFE, 6)):
        code = build(at)
        caves.append((name, at, code, hook_at))
        writes.append((hook_at, hook(hook_at, at, length)))
        at += (len(code) + 15) // 16 * 16
    if a.any_side or a.trace_addlife:
        # B4S, 2026-12-07 (test builds): every hook and cave stays where the bundled file has it (the module's
        # variants of the hooked functions jump to those addresses); the onehit cave's place holds a jmp to the test
        # cave, after the others.
        test = onehit_cave(at, mgr, table, mask, a.trace_addlife, a.any_side)
        name, place, code, hook_at = caves[0]
        jump = Asm(place)
        jump.jmp(at)
        caves[0] = (name, place, jump.bytes() + b'\xcc' * (len(code) - 5), hook_at)
        caves.append(('onehit (test)', at, test, None))
        at += (len(test) + 15) // 16 * 16
    blob = b''.join(code + b'\xcc' * (((len(code) + 15) // 16 * 16) - len(code)) for _, _, code, _ in caves)
    cave_end = CAVE_BASE + len(blob)

    # The cave region: zero in the image, in the read-only text segment, after the LOD slots, before the run's end,
    # under no relocation and pointed at by none.
    seg0 = [p for p in segs if p['vaddr'] <= CAVE_BASE and cave_end <= p['vaddr'] + p['filesz']]
    if len(seg0) != 1 or seg0[0]['flags'] & 2 or not seg0[0]['flags'] & 1:
        raise SystemExit('caves: not in the read-only, executable segment')
    if not LOD_SLOTS_END <= CAVE_BASE or cave_end > CAVE_RUN_END or any(image[LOD_SLOTS_END:CAVE_RUN_END]):
        raise SystemExit(f'caves {CAVE_BASE:#x}..{cave_end:#x}: not inside the zero run after the LOD slots')
    slots = make_patches.pointer_slots(a.game)
    if any(CAVE_BASE - 8 < s < cave_end for s in slots) or any(CAVE_BASE <= t < cave_end for t in slots.values()):
        raise SystemExit('caves: a relocation slot covers or points into them')
    writes.insert(0, (CAVE_BASE, blob))

    # No overlap with krixsan's caves or with any write of the files the launcher lays this one over (or lifts with).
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
    for o, b in writes:
        for s, e, what in spans:
            if o < e and s < o + len(b):
                raise SystemExit(f'write {o:#x}+{len(b)} overlaps {what} ({s:#x}..{e:#x})')

    bp.write_patches(a.out, writes)
    print(f'{a.out}: {len(writes)} writes, {sum(len(b) for _, b in writes)} B; caves {CAVE_BASE:#x}..{cave_end:#x}, '
          f'flags {FLAGS:#x} ({", ".join(f"+{i} {n}" for i, n in enumerate(CHEAT_NAMES))}); side relation: manager '
          f'pointer {mgr:#x}, IsFriend {is_friend:#x} (entries +{table:#x}, mask +{mask:#x} at {leaf:#x}); checked '
          f'against {len(against)} patch files')
    for name, at, code, hook_at in caves:
        print(f'  {name}: ' + (f'hook {hook_at:#x} -> ' if hook_at is not None else 'from the onehit cave: ')
              + f'cave {at:#x} ({len(code)} B)')
    if a.list:
        try:
            import capstone
        except ImportError:
            print('  (no capstone: no listing)')
            return
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        for name, at, code, _ in caves:
            print(f'  -- {name}')
            for i in md.disasm(code, at):
                print(f'  {i.address:#x}: {i.bytes.hex():<26} {i.mnemonic} {i.op_str}')
        for o, b in writes[1:]:
            i = next(md.disasm(b, o))
            print(f'  hook {o:#x}: {b.hex()}  {i.mnemonic} {i.op_str}')


if __name__ == '__main__':
    main()
