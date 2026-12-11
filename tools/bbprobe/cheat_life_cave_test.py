"""Runs the life and BASARA caves of a patches-cheats.bin natively on an x86-64 PC (Windows or Linux) and checks them
(B4S, 2026-12-11: "Kebal", the battle gate; docs/research/cheat-invincible-2026-12-11.md).

The cheat file's writes go into one executable block laid out like the boot image from offset 0 (the caves, the hooks,
the flags' page and the game's globals the caves read keep their image offsets, so every rip-relative operand lands where
it does in the game). The game's own SetLife (0x1b2130), AddLife (0x1b2280) and the units' virtual SetLife (0x19fdc0, the
way hits land) are copied from the player's eboot into the block, hooks included, and run on a fake unit and its
status; a second pass puts a stub after the SetLife and AddLife hooks instead, which records the registers handed on. A small thunk turns the host's calling convention into the game's (rdi, esi, dl, cl).
Nothing from the game is written anywhere: the eboot's bytes stay in this process.

    python -I tools/bbprobe/cheat_life_cave_test.py <game dir> [app/src/main/assets/boot/patches-cheats.bin]

Exit status 1 when a check fails.
"""
import ctypes
import mmap
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import make_cheats as mc  # noqa: E402
import make_patches  # noqa: E402

SIZE = (mc.TRIGGER_STATE + 0x1000) // 0x1000 * 0x1000 + 0x10000
THUNK = 0x1000          # the calling convention thunk (offsets below the image's first function are free here)
REGS = 0x1800           # the stub's register record
STATUS = 0x2000         # fake objects (block offsets, addressed by absolute pointers)
GAME_CTRL = 0x3000
ACTOR_CTRL = 0x4000     # the relation manager the 1 Hit Kill test reads (sActorCtrl): 0x10000+ bytes
ENTRIES = 0x18000       # the relation table's per-side entries (+0x18: the friend mask)
UNIT = 0x2800           # a fake unit: +0x1c98 its status
SET_LIFE_END = 0x1b225d
ADD_LIFE_END = 0x1b238d
VIRTUAL_END = 0x19fdd8
FAILS = []


def check(what, got, want):
    if got != want:
        FAILS.append(f'{what}: {got!r}, want {want!r}')
    print(f'  {"ok  " if got == want else "FAIL"} {what}: {got!r}' + ('' if got == want else f' (want {want!r})'))


class Block:
    def __init__(self):
        if sys.platform == 'win32':
            k = ctypes.windll.kernel32
            k.VirtualAlloc.restype = ctypes.c_void_p
            k.VirtualAlloc.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_uint32)
            self.base = k.VirtualAlloc(None, SIZE, 0x3000, 0x40)  # MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE
            if not self.base:
                raise SystemExit('VirtualAlloc failed')
        else:
            self.map = mmap.mmap(-1, SIZE, prot=mmap.PROT_READ | mmap.PROT_WRITE | mmap.PROT_EXEC)
            self.base = ctypes.addressof(ctypes.c_char.from_buffer(self.map))

    def write(self, off, data):
        ctypes.memmove(self.base + off, bytes(data), len(data))

    def read(self, off, n):
        return ctypes.string_at(self.base + off, n)

    def u32(self, off, value=None):
        if value is not None:
            self.write(off, struct.pack('<I', value & 0xFFFFFFFF))
        return struct.unpack('<i', self.read(off, 4))[0]

    def u8(self, off, value=None):
        if value is not None:
            self.write(off, bytes([value]))
        return self.read(off, 1)[0]

    def ptr(self, off, value):
        self.write(off, struct.pack('<Q', value))


def thunk():
    """Host ABI (Windows: rcx, rdx, r8, r9; SysV: rdi, rsi, rdx, rcx) -> the game's: target, status rdi, value esi,
    dl = flags & 0xff, cl = flags >> 8. Saves every register the host wants kept and puts known values in rbx, rbp,
    r12-r15 (the stub records them)."""
    win = sys.platform == 'win32'
    code = bytes.fromhex('53 55 41 54 41 55 41 56 41 57 57 56 48 83 ec 08'.replace(' ', ''))  # 8 pushes + 8: aligned
    if win:
        code += bytes.fromhex('48 89 c8 48 89 d7 44 89 c6 44 89 ca 44 89 c9 c1 e9 08'.replace(' ', ''))
    else:  # rdi target, rsi status, edx value, ecx flags
        code += bytes.fromhex('48 89 f8 48 89 f7 89 d6 89 ca c1 e9 08'.replace(' ', ''))
    for reg in ('48 bb', '48 bd', '49 bc', '49 bd', '49 be', '49 bf'):  # mov rbx/rbp/r12-r15, imm64
        code += bytes.fromhex(reg.replace(' ', '')) + struct.pack('<Q', 0x5EED0000 + len(code))
    code += bytes.fromhex('ff d0 48 83 c4 08 5e 5f 41 5f 41 5e 41 5d 41 5c 5d 5b c3'.replace(' ', ''))
    return code


def stub(at):
    """Records rdi, rsi, rdx, rcx, rbx, rbp, r12..r15 at REGS, then returns (from the hooked function)."""
    a = mc.Asm(at)
    for k, enc in enumerate(('48 89 3d', '48 89 35', '48 89 15', '48 89 0d', '48 89 1d', '48 89 2d', '4c 89 25',
                             '4c 89 2d', '4c 89 35', '4c 89 3d')):
        a.rip(enc, REGS + 8 * k)
    a.raw('c3')
    return a.bytes()


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    game = sys.argv[1]
    cheats = sys.argv[2] if len(sys.argv) > 2 else str(Path(__file__).resolve().parents[2] /
                                                           'app/src/main/assets/boot/patches-cheats.bin')
    image = make_patches.eboot_image(game)
    _, writes = mc.read_writes(cheats)
    b = Block()
    run = ctypes.CFUNCTYPE(ctypes.c_int64, ctypes.c_uint64, ctypes.c_uint64, ctypes.c_int32, ctypes.c_int32)(
        b.base + THUNK)
    b.write(THUNK, thunk())

    def layout(real):
        b.write(mc.SET_LIFE_VIRTUAL_FN, image[mc.SET_LIFE_VIRTUAL_FN:VIRTUAL_END])
        for at, end in ((mc.SET_LIFE, SET_LIFE_END), (mc.ADD_LIFE, ADD_LIFE_END)):
            b.write(at, image[at:end] if real else b'\xcc' * (end - at))
            if not real:
                b.write(at + 6, stub(at + 6))
        for at, end in ((mc.SET_BASARA, mc.SET_BASARA + 0x90), (mc.ADD_BASARA, mc.ADD_BASARA + 0xd0)):
            b.write(at, b'\xcc' * (end - at))
            b.write(at + 6, bytes.fromhex('89f0 415f 5d c3'))  # mov eax, esi; pop r15; pop rbp; ret (the cave's frame)
        for off, data in writes:
            b.write(off, data)

    # sGameCtrl, the relation manager (sActorCtrl: +0x10848 = 0, so SetLife leaves +0x3c4 alone), the side entries:
    # side 0 (the players) counts sides 0 and 2 friends; side 1 counts none; side 2 counts side 0.
    b.ptr(mc.SGAME_CTRL, b.base + GAME_CTRL)
    b.ptr(0x13fd650, b.base + ACTOR_CTRL)
    b.ptr(ACTOR_CTRL + 0x10848, 0)
    for side, mask in ((0, 0b101), (1, 0), (2, 0b001)):
        b.ptr(ACTOR_CTRL + 0xdbf8 + 8 * side, b.base + ENTRIES + 0x40 * side)
        b.u32(ENTRIES + 0x40 * side + 0x18, mask)

    def unit(player=0, side=0, life=1000, top=1000, nodie=False, protected=0, floor=-1.0):
        b.write(STATUS, bytes(0x400))
        b.ptr(UNIT + 0x1c98, b.base + STATUS)
        b.u32(STATUS + 0x148, player)
        b.u8(STATUS + 0x149, protected)
        b.u8(STATUS + 0x146, 8 if nodie else 0)
        b.u32(STATUS + 0x3b0, life)
        b.u32(STATUS + 0x3c0, life)
        b.u32(STATUS + 0x3b4, top)
        b.write(STATUS + 0x3bc, struct.pack('<f', floor))
        b.u32(STATUS + 0x3e0, side)
        b.u32(STATUS + 0x3dc, 300)  # the BASARA gauge's maximum
        b.u32(STATUS + 0x3d8, 10)

    def flags(onehit=0, basara=0, drive=0, kebal=0, mission=1, ctrl=True):
        b.write(mc.FLAGS, bytes([onehit, basara, drive, kebal]))
        b.u8(GAME_CTRL + mc.MISSION_ON, mission)
        b.ptr(mc.SGAME_CTRL, b.base + GAME_CTRL if ctrl else 0)

    def set_life(value, dl=0, cl=0):
        run(b.base + mc.SET_LIFE, b.base + STATUS, value, dl | cl << 8)
        return b.u32(STATUS + 0x3b0)

    def hit(value, dl=1, cl=0):
        """the units' virtual SetLife, as the damage step calls it: (unit, life, dl, cl)"""
        run(b.base + mc.SET_LIFE_VIRTUAL_FN, b.base + UNIT, value, dl | cl << 8)
        return b.u32(STATUS + 0x3b0)

    def add_life(delta, dl=0):
        run(b.base + mc.ADD_LIFE, b.base + STATUS, delta, dl)
        return b.u32(STATUS + 0x3b0)

    def dead():
        return bool(b.u8(STATUS + 0x140) & 4)

    def kept():
        return b.u32(mc.LIFE_KEPT)

    print('== Kebal: the game\'s virtual SetLife (a hit) and AddLife with the caves')
    layout(real=True)
    b.u32(mc.LIFE_KEPT, 0)
    for name, f in (('a hit (virtual SetLife)', lambda: hit(400)), ('AddLife', lambda: add_life(-600))):
        flags()
        unit(player=1)
        check(f'{name}, every cheat off: P1 takes the hit', f(), 400)
        flags(kebal=1)
        unit(player=1)
        check(f'{name}, Kebal: P1 keeps its life', f(), 1000)
        unit(player=2)
        check(f'{name}, Kebal: P2 keeps its life', f(), 1000)
        unit(player=3)
        check(f'{name}, Kebal: a unit of both players keeps its life', f(), 1000)
        unit(player=0, side=0)
        check(f'{name}, Kebal: an ally (no player bit) takes the hit', f(), 400)
        unit(player=0, side=1)
        check(f'{name}, Kebal: an enemy takes the hit', f(), 400)
        flags(kebal=1, mission=0)
        unit(player=1)
        check(f'{name}, Kebal outside a mission: P1 takes the hit', f(), 400)
        flags(kebal=1, ctrl=False)
        unit(player=1)
        check(f'{name}, Kebal without sGameCtrl: P1 takes the hit', f(), 400)
        flags(kebal=1)
        unit(player=1, nodie=True)
        check(f'{name}, Kebal, P1 kept from dying by the game: the game\'s rule', f(), 400)
    flags(kebal=1)
    unit(player=1)
    check('a hit, Kebal: a lethal "kill" hit (-1) on P1', (hit(-1), dead()), (1000, False))
    unit(player=1)
    check('a hit with the damage bar (dl 0, cl 1), Kebal: P1 keeps its life', hit(300, dl=0, cl=1), 1000)
    unit(player=1, life=500)
    check('a hit, Kebal: P1 healed', hit(900), 900)
    unit(player=1, life=500)
    check('AddLife, Kebal: P1 healed', add_life(250), 750)
    unit(player=1)
    check('AddLife, Kebal: a lethal drain on P1 (clamp at 0)', (add_life(-5000, dl=1), dead()), (1000, False))
    unit(player=1)
    check('the game\'s own SetLife call, Kebal: P1 set lower (a script\'s "set HP")', set_life(400), 400)
    unit(player=1)
    check('the game\'s own SetLife call, Kebal: P1 killed (a script\'s "kill unit")', (set_life(-1), dead()), (-1, True))
    flags()
    unit(player=1, nodie=True)
    check('a hit, off: a lethal hit on P1 kept from dying', (hit(-50), dead()), (0, False))
    unit(player=1)
    check('a hit, off: a lethal hit on P1', (hit(-50), dead()), (-1, True))
    k0 = kept()
    flags(kebal=1)
    unit(player=1)
    hit(100)
    add_life(-100)
    hit(1200)
    set_life(100)
    check('LIFE_KEPT counts the two lives kept (not the heal, not the game\'s own SetLife)', kept() - k0, 2)

    print('== 1 Hit Kill (with the battle gate)')
    for name, f in (('SetLife', lambda: set_life(900)), ('a hit', lambda: hit(900)),
                    ('AddLife', lambda: add_life(-100))):
        flags(onehit=1)
        unit(side=1)
        check(f'{name}, 1 Hit Kill: an enemy (side 1) dies', (f(), dead()), (-1, True))
        unit(side=2)
        check(f'{name}, 1 Hit Kill: a friend of the players (side 2) takes the hit', f(), 900)
        unit(side=1, protected=0x40)
        check(f'{name}, 1 Hit Kill: an enemy kept from damage takes the hit', f(), 900)
        unit(side=1, nodie=True)
        check(f'{name}, 1 Hit Kill: an enemy kept from dying takes the hit', f(), 900)
        unit(side=5)
        check(f'{name}, 1 Hit Kill: a neutral unit (side 5) takes the hit', f(), 900)
        unit(player=1, side=0)
        check(f'{name}, 1 Hit Kill: P1 takes the hit', f(), 900)
        flags(onehit=1, mission=0)
        unit(side=1)
        check(f'{name}, 1 Hit Kill outside a mission: the enemy takes the hit', f(), 900)
        flags(onehit=1, kebal=1)
        unit(side=1)
        check(f'{name}, both on: the enemy dies', f(), -1)
        unit(player=1)
        check(f'{name}, both on: P1 ' + ('takes the game\'s own setting' if name == 'SetLife' else 'keeps its life'), f(),
              900 if name == 'SetLife' else 1000)
    flags(onehit=1)
    unit(side=1, life=1000, floor=0.5)
    check('SetLife, 1 Hit Kill: the scripted HP floor (50 %) still holds', set_life(900), 500)

    print('== registers handed on to the rest of the function (stubs)')
    layout(real=False)
    for kebal in (0, 1):
        flags(onehit=1, kebal=kebal)
        for name, at, obj in (('SetLife', mc.SET_LIFE, STATUS), ('AddLife', mc.ADD_LIFE, STATUS),
                              ('a hit (virtual SetLife, then SetLife)', mc.SET_LIFE_VIRTUAL_FN, UNIT)):
            unit(player=1 if kebal else 0, side=1)
            b.write(REGS, bytes(80))
            run(b.base + at, b.base + obj, -7, 0x0201)
            r = struct.unpack('<10Q', b.read(REGS, 80))
            check(f'{name} ({"Kebal, P1" if kebal else "1 Hit Kill, an enemy"}): rdi, dl, cl, rbx, rbp, r12-r15 kept',
                  (r[0] == b.base + STATUS, r[2] & 0xff, r[3] & 0xff,
                   all((r[4 + k] >> 32) == 0 and (r[4 + k] & 0xFFFF0000) == 0x5EED0000 for k in range(6))),
                  (True, 1, 2, True))

    print('== BASARA Unlimited (stub after the hook returns the value or delta the cave hands on)')
    for name, at, value in (('SetBasaraGauge', mc.SET_BASARA, 20), ('AddBasaraGauge', mc.ADD_BASARA, 5)):
        add = at == mc.ADD_BASARA
        for basara, mission, player, want in ((1, 1, 1, 0 if add else 300), (1, 1, 2, 0 if add else 300),
                                              (1, 0, 1, value), (1, 1, 0, value), (2, 1, 1, value), (0, 1, 1, value)):
            flags(basara=basara, mission=mission)
            unit(player=player)
            got = run(b.base + at, b.base + STATUS, value, 0) & 0xFFFFFFFF
            gauge = b.u32(STATUS + 0x3d8)
            check(f'{name}: mode {basara}, mission {mission}, player bits {player}', (got, gauge),
                  (want, 300 if add and want == 0 else 10))

    print(f'{len(FAILS)} failed' if FAILS else 'all checks passed')
    sys.exit(1 if FAILS else 0)


if __name__ == '__main__':
    main()
