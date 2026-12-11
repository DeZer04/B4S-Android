# 2-player split screen: enemy gauges and name plates in the wrong place (2026-12-11, agent SPLITGAUGE, offline)

**Report (owner, screenshot 2712x1220, FPS 12).** In 2-player split screen (top and bottom halves) the gauges over the
enemies' heads (soldier HP bars, officer name + bar) are drawn shifted left and up, away from their owners. The picture
has no black bars and HUD pieces at the screen edges: "Layar lebar" was on. Single player is not reported as wrong.

**Short answer.**

- **Cause (high confidence, reproduced natively):** the "Layar lebar" layer's `--gui-uniform`.
  - The gauges are placed by the world-to-HUD projection `0x1d8bc0`. It returns a point in a design space over the
    player's **viewport**, without the viewport's offset. The gauge layout is drawn inside that viewport, and cGUI
    scales it by the viewport's region / 1920x1080.
  - `--gui-uniform` makes that scale `min(sx, sy)` and sets the design space width to `1080 × W / H` (the slot
    `0x1063e4c`). That width is right for the **full screen** only.
  - A 2-player viewport is the top or bottom half, W x H/2, so it is twice as wide for its height. Its uniform scale
    is the half's `sy`, and every gauge lands at **half its x**, measured from the viewport's left edge. y stays right.
  - At 1060x480, a point at the centre of a half is drawn at (265, 120) instead of (530, 120).
  - The screenshot matches: owners at x ≈ 1430-1720, gauges at x ≈ 710-860 (2712-wide picture), at the usual height
    above the heads. The bars sit 60-80 cm above the head joint by design, so to the eye they float up-left.
- **Not affected:**
  - the 16:9 presets without Layar lebar (krixsan's per-axis scale; native test, all 2-player cases right);
  - the PS4 game itself;
  - single player with Layar lebar.
  - `--gui-center` changes nothing here: the gauge roots have no anchor (Alignment 0).
- **Fix: `make_patches.py --hud-proj-viewport`.** A 56-byte block in `0x1d8bc0` makes the design space the viewport's own
  at the uniform scale. Native test on the v1.02 code: 49 of 49 cases right (8 sizes, full screen, both halves, left,
  right, quarter, empty region). The current layer fails the four half-screen cases.
- **Shipped (section 10, same day).** `0x1d8bc0` has module variants, so the fix needed one more: `g_1d8bc0_p91579c9b`,
  lifted on rn4qsla into both modules with nothing else changed (v8.2 LDAPR `16c8326d…`, ARMv8.0 `29c84551…`; the old
  ones `ed167acf…` / `7f01dce1…` reproduce bit for bit). `AppFiles.widePatch` now writes the block: 13 writes.
  - The lifted variant was run on the host and, as the module's own arm64 objects, under qemu-aarch64: 49 of 49 each.
  - With these modules every wide stack runs `0x1d8bc0` natively. With an older module the layer still works, but that
    function runs under FEX for every gauge every frame, so the APK must carry the new modules.

**Marks.** **[V]** verified here: v1.02 image (disassembly), the .gui data, a native run of the game's function,
`check_patches.py`. **[I]** inferred. **[S]** read from the owner's screenshot. Nothing ran on a phone.

## 1. The code path [V]

**The unit.** `uGUILifeGauge`:

| What | Where |
|---|---|
| DTI | `0x140b3b0` |
| vtable | `0x135c6d0` |
| new + constructor | `0x4753a0` (0x1390 bytes; uBasaraGUI's constructor `0x1d75a0`, then the vtable) |
| layout | `ui\gui\hud\embar` |
| update (+0x48) | `0x4764b0` → `0x476500`, `0x477420`, `0x47a3c0`, `0x47aa70`, `0x47b5d0`, `0x47ba30`, then `0x1d76b0` |
| draw (+0x60) | `0x47bba0` → GUI draw `0x1d77f0` → `0xaea650` |

- [I] One unit per player (`[unit+0x1378]` looks like the player index).
- `[unit+0x137c]` is the sCamera viewport it draws in. `0x4777d7` and `0x47b94b` pass it as the viewport argument.
- `lite-edition-2026-12-09.md` lists the same class as the gauges' unit.

**The anchor point** (`0x477420`; `0x47a3c0` and `0x47aa70` call the same wrapper):

- Starts from a joint of the target (`[obj+0x558]` matrices, `[obj+0x560]` joint table; joint 2, 3, 5, 8, 0x14 or
  0x15 by kind).
- y is raised by 60, 70, 80, 180, 280 or 300 units (cm): constants at `0x10c6fc4`..`0x10c6fd8`, `0x10c7084`, `0x10c708c`.
- Then `0x1d8ae0` (wrapper: also the distance to the camera in z) → `0x1d8bc0`.
- The result goes to the layout root through `0xc281a0` / `0xc281c0` (cGUIInst PosX `+0xb0`, PosY).

**Other callers of `0x1d8bc0`**, the same mapping:

- `uGUICannonGauge` (`0x40ff40`, from `0x40e710`);
- `uGUIMultiGaugeBase`'s virtual at slot `0x13616f0` (`0x49e6a0`);
- `0x47b5d0` (`0x47b958`): only the in-front test (`z > 0`).

**The projection `0x1d8bc0(rdi out, rdx world point, ecx viewport)`:**

- **Viewport fields** at `sCamera (0x1521a90) + vp × 0x1a0`:

  | Offset | Field |
  |---|---|
  | +0x58 | region l, t, r, b (= viewport +0x28, `mRegion`) |
  | +0x38 | camera |
  | +0xd0 | view matrix |
  | +0x110 | projection matrix |

- With a camera, the projection is rebuilt through the camera's vtable +0xa8. clip = point × view × projection, and
  ndc = clip.xy / clip.w.
- **Output:** `x = Dw × (ndc.x + 1) / 2`, `y = Dh × (1 − ndc.y) / 2` (`0x1d8f6f`..`0x1d8fa3`), with no region offset.
- **Design size** (`0x1d8f2d`..`0x1d8f6b`):
  - PS4 code: `Dw = min(1920, r − l)`, `Dh = min(1080, b − t)`;
  - krixsan's resolution patch: 1920 and 1080 (`vminss` → `vmovaps`, `0x1d8f5f`, `0x1d8f6b`);
  - `--gui-uniform`: `Dw` = the float at `0x1063e4c` (`1080 × W / H`), through the rel32 at `0x1d8f5b`.

**Viewport regions** (`0xd90990`, mMode at viewport +0x23):

| mMode | Region |
|---|---|
| 0 | render size |
| 2 / 3 | top / bottom half (2 players) |
| 4 / 5 | left / right half |
| 6-9 | quarters |

Each half of a 1060x480 frame is 1060x240.

**The GUI scale for that draw:**

- `0xaea650` passes `[draw context + 0x134]` to the scale function `0xaea780`. That is the cDraw viewport rect, set by
  `0xa678b0`; sCamera's viewport pass (`0xd93033`) and cGUI's own draw (`0xaeabe6`) use the same field.
- `0xaea780` keeps the rect's size and puts its origin at the global `0x1518ff0` (0, 0). The layout is therefore in
  viewport-local units.
- `sx = rect W / ref W`, `sy = rect H / ref H` (`0xaea8e8`..`0xaea8fd`).
- The reference is rGUI +0x80/+0x84, 1920x1080. The units' layout setup writes it at `0x475a07` (this unit's
  `0x475950`, vtable slot `0x135c700`), `0x40da92`, `0x49e5f2` and `0x40cbe9`: the `SCENE_VIEW_PAT` sites in
  make_patches.
- ResolutionAdjust mode 3 on PS4 is `(max(1, sx), max(1, sy))`.
- krixsan's unclamp at `0xaea909` makes it `(sx, sy)`. `--gui-uniform` makes it `min(sx, sy)` for both axes.

**The layout's roots** (`embar_ps4.gui`, read with the WIDEMENU survey tools):

- `n_GaugeSet00` (gauge, frame, `Name00`, `Icon00`), `n_GaugeObj`, `n_ChemiGaugeSet00`, `n_1P2P`, `n_Help`,
  `n_Amago`.
- All of them ResolutionAdjust 3, Alignment 0. No anchor, so `--gui-center` does not move them.

So the drawn place inside the viewport is `scale × (Dw × (ndc.x + 1) / 2, Dh × (1 − ndc.y) / 2)`. It is right exactly
when `scale.x × Dw = Wv` and `scale.y × Dh = Hv`.

## 2. Each setting, with numbers (a point at the centre of a 2-player half)

| Setting | Render | Each half (Wv x Hv) | Dw x Dh | Mode-3 scale | Centre drawn at | Want |
|---|---|---|---|---|---|---|
| PS4, no patches | 1920x1080 | 1920x540 | 1920 x 540 (`min`) | (1, 1) | (960, 270) | (960, 270) ✓ |
| Kualitas / Seimbang, 16:9 | 960x540 | 960x270 | 1920 x 1080 | (0.5, 0.25) | (480, 135) | ✓ |
| Ringan, 16:9 | 860x480 | 860x240 | 1920 x 1080 | (0.448, 0.222) | (430, 120) | ✓ |
| Super Ringan, 16:9 | 640x360 | 640x180 | 1920 x 1080 | (0.333, 0.167) | (320, 90) | ✓ |
| Ringan + Layar lebar (X6) | 1060x480 | 1060x240 | 2385 x 1080 | 0.222 both | **(265, 120)** | (530, 120) ✗ |
| Seimbang / Kualitas + Layar lebar | 1200x540 | 1200x270 | 2400 x 1080 | 0.25 both | **(300, 135)** | (600, 135) ✗ |
| Layar lebar without `--gui-center` | as above | | | | same as with it | ✗ |
| Layar lebar, single player | 1060x480 | (full) 1060x480 | 2385 x 1080 | 0.444 both | (530, 240) | ✓ |
| Layar lebar + `--hud-proj-viewport` | 1060x480 | 1060x240 | **4770** x 1080 | 0.222 both | (530, 120) | ✓ |

- With Layar lebar, every wide size draws every gauge at `x_true / 2` and the true y. In general
  `x = Hv/1080 × 1080 × W/H × (ndc+1)/2 = (W/2) × (ndc+1)/2`. The 16:9 rows and the PS4 row are right.
- **Without Layar lebar the offset does not happen** [V]:
  - krixsan's resolution patch alone (all presets' files) maps every viewport right;
  - his PC port uses the same writes at 16:9.
- The 16:9 rows are checked natively in section 4. The PS4 row is the original code read by hand [V].

**Screenshot [S]** (2712x1220 original; Layar lebar on, so 1060x480 or 1200x540):

| Half | Owner on screen | Gauge on screen | x ratio |
|---|---|---|---|
| Top | enemy officer (red, spear) head x ≈ 1720, head top y ≈ 300 | name plate + bar ≈ (860, 205-220) | 0.50 |
| Bottom | soldiers x ≈ 990-1190 and 1430-1640, heads y ≈ 815-880 | red bars x ≈ 495-640 and 710-820, y ≈ 760-822 | ≈ 0.5 |
| Bottom | armoured officer head ≈ (610, 830) | label ≈ (285-300, 730) | ≈ 0.5 |

- In each half y matches the owners. The bars sit one or two head heights above the heads, as in single player:
  that is the 60-80 cm offset.
- Soldiers further right (x ≈ 1780-2440) show no bar in this frame. Bars appear for nearby or hit enemies only.

## 3. Side observations [I]

- **Gauge size in 2-player mode** (cosmetic, separate from the position bug):
  - mode 3 follows the half's rect. With `--gui-uniform` the 2-player gauges are drawn at half their single-player size
    (0.222 vs 0.444 at 1060x480);
  - with krixsan's per-axis scale on the 16:9 presets they are half as tall (0.5 x 0.25);
  - the PS4 clamps both to (1, 1), so its 2-player gauges have the 1-player size.
  - The A/B screenshots in section 7 show it. A fix would be a mode-3 floor at the full screen's scale; not done here.
- The battle HUD (`hud00`: portraits, gauges) is not mode 3: its roots have no ResolutionAdjust. In the screenshot it
  has about its single-player size.

## 4. The fix: `--hud-proj-viewport` [V]

**The block.** In `0x1d8bc0`, `0x1d8f35`..`0x1d8f6f` (58 bytes, 56 used + `66 90`). It replaces the region's int → float
conversion and krixsan's clamp. The region load before it and everything after it stay.

```
vpshufd xmm4,xmm3,0x44 ; vpsubd xmm4,xmm3,xmm4 ; vcvtdq2ps xmm4,xmm4      (0, 0, Wv, Hv)
vdivps  xmm5,xmm4,[rip+0x10b4c98]                                         / (FLT_EPSILON, 1, 1920, 1080) = (0, 0, sx, sy)
vpshufd xmm6,xmm5,0xb4 ; vminps xmm6,xmm5,xmm6                            s = min(sx, sy) in lanes 2, 3
vbroadcastss xmm7,[rip+0x10b4c98] ; vmaxps xmm6,xmm6,xmm7                 s >= FLT_EPSILON (empty region: 0, not NaN)
vdivps  xmm4,xmm4,xmm6 ; vmovhlps xmm1,xmm4,xmm4 ; vpshufd xmm3,xmm4,0xff xmm1 = Dw = Wv/s, xmm3 = Dh = Hv/s
```

- **The result:**
  - the design space is the viewport's own at the uniform scale;
  - full screen: `Dw = 1080 × W/H`, as the slot gave (2384.9998 vs 2385.0 at 1060x480);
  - a 2-player half: `1080 × W / (H/2)`;
  - viewports narrower than 16:9: `Dh = 1920 × Hv / Wv`.
- **The constants** are the projection's own rodata: ε, 1.0, 1920, 1080 at `0x10b4c98`, the same 16 bytes the clamp and
  the w test read. No slot is needed, and the bytes are the same for every size.
- **Free registers:** xmm4-xmm7 are reloaded or dead after `0x1d8f6f`.
- **No lane divides by zero.**
- **Instruction forms:** each mnemonic with these operand kinds appears in the game's own code, so the lifter handles
  it: vpshufd 0x44/0xff, vpsubd, vcvtdq2ps, vdivps with a rip operand, vminps, vmaxps, vmovhlps. Two exact forms do not
  appear: vpshufd with 0xb4 (an immediate, generic), and vbroadcastss with a rip operand (the game uses it with
  `[rbp-…]`, also in this function). All of them are AVX1, which the PS4's Jaguar has.

**Switch.** `make_patches.py --resolution WxH --gui-uniform --hud-proj-viewport`:

- the block takes the place of the rel32 + slot writes;
- krixsan's two clamp writes are dropped from the same file (the block covers them).
- `--wide-layer` gives 13 writes since section 10 (the block in it; `--hud-proj-slot` rebuilds 1.1.1-dev's 14). The
  size-dependent ones are the 8 render size writes only (`0x1063e4c` is gone).
- Before section 10, `--wide-layer` without the switch was unchanged (`check_wide_layer.py`: AppFiles.widePatch
  identical at 6 sizes).
- Old switches are byte-identical with HEAD's make_patches (Ringan's switches, `--gui-uniform --gui-center
  --hor-plus-motion-camera`, 540p); `--lite-hud` still equals `patches-litehud.bin`.

**Native test.** `tools/bbprobe/hud_proj_test.c`, x86-64 Linux (WSL here):

- It maps the v1.02 image dump and applies the file.
- It points the stack guard slot `0x13fc300` and sCamera `0x1521a90` at a fake camera, with identity matrices (the world
  point = its NDC).
- It calls the game's own `0x1d8bc0`, multiplies by the GUI's mode-3 scale (uniform or per-axis), and checks the drawn
  point against `Wv × (x+1)/2, Hv × (1−y)/2` at 4 points per viewport.

```
current layer (--gui-uniform, slot 2385), 1060x480, uniform:
  ok   full screen; FAIL top half: centre (265.00, 120.00) want (530.00, 120.00); FAIL bottom half (same);
  FAIL left/right half: (329.18, 149.06) want (265.00, 240.00); ok quarter; ok empty region   -> 3 of 7
--hud-proj-viewport, uniform, 1060x480 1200x540 800x360 1600x720 620x280 960x540 860x480 640x360:
  every viewport ok; empty region (0, 0)                                                      -> 49 of 49
16:9 presets (krixsan clamp, per-axis), 960x540 860x480 640x360: every viewport ok            -> 19 of 19
```

Build and run it:

```
cc -O1 -ffp-contract=off -o hud_proj_test tools/bbprobe/hud_proj_test.c
./hud_proj_test <image dump> <patches.bin> uniform|axis [WxH ...]
```

**Module** (`check_patches.py --module F:/basara_work/wt-rcpc/build/out-rcpc/librecomp.so`, boot-linked v1.02):

- **Layered files** as the app loads them: preset + wide layer + cheats + litehud. 7 combinations (Kualitas,
  Seimbang ×2, Ringan, Super Ringan, Tinggi, Ultra Ringan), now and with the fix: **14 of 14 OK**.
- **Now:** 27 functions native, 9 under FEX, as before. `0x1d8bc0` is native (`g_1d8bc0_p9b09ed89`).
- **With the fix:** `0x1d8bc0` moves to "under FEX": it has variants and none matches. The bridge runs it under FEX
  from its entry and from `b4s_recomp_call`, so the fix applies, slowly. No direct B/BL problem.
- **The new bytes hash** to `0x91579c9b` over the function's 0x408 bytes, the same for every preset and size. The
  variant to lift is `g_1d8bc0_p91579c9b`.
- **Lift inputs:** `build/splitgauge/lift-inputs/*+widecode-vp.bin`, 9 files: each preset + the next layer minus the
  size writes. All OK against the current module.

## 5. Why not something smaller

- **Data only (the slot):** one float cannot be right for the full screen and a half at the same time.
- **Dropping `--gui-uniform` for the gauges:** the per-axis scale with `Dw = 1920` gives right positions but stretched
  gauges and names (the reason `--gui-uniform` exists, widescreen §3).
- **The GUI scale `0xaea780` instead:** it also has variants, so it needs a lift as well. Changing the scale changes
  every mode-3 layout, not only the projected ones.

So any fix changes a function with module variants, and it needs one lift. The projection is the smallest such change,
and a correct one: one function, every viewport shape.

## 6. Plan to ship it (done the same day: section 10)

1. **Lift on rn4qsla**, as `widemenu_build.sh` did (`build/recomp-widemenu`):
   - `lift.py` src8 with all the current lift inputs + `build/splitgauge/lift-inputs/*+widecode-vp.bin`, `--loader-variants`;
   - objects reused from the last module; only the chunk holding `0x1d8bc0`'s callers (if the rule makes them call it
     through `b4s_recomp_call`, already true) plus `var_*`/`table.c` should rebuild.
   - **Check:** the new module lists `g_1d8bc0_p91579c9b`, still has the 95+ old variants, and `check_patches --module`
     is OK on bundled files, old inputs, new inputs.
   - **Look at the lifted C** of the variant: no `b4s_recomp_call`, reads of `B4S_IMG(0x10b4c98)`, vdivps/vminps/vmaxps
     as plain float ops.
2. **App:** `AppFiles.widePatch` with 13 writes:
   - the block write at `0x1d8f35` (58 bytes, from `make_patches.py --wide-layer --hud-proj-viewport`) in place of the
     `0x1d8f5b` rel32 and the `0x1063e4c` float;
   - its comment, and `yang-baru.txt`.
   - **Ship with the new module:** with an older module, Layar lebar would run `0x1d8bc0` under FEX for every gauge every
     frame.
3. **Tools:**
   - `make_patches.wide_layer` default → the viewport form;
   - `check_wide_layer.py`: `SIZE_DEPENDENT` without `0x1063e4c`, `--lift-inputs` follows AppFiles;
   - run `check_wide_layer.py --layered --module <new module>` (all sizes, both tiers): `0x1d8bc0` native.
4. **Phone:** section 7, R1 vs R2, then the release APK with the module.

## 7. Phone test plan (owner)

**Getting 2 players on Android** [V, `runtime/pcport/runtime_pad.c`]:

- **Ports:**
  - port 1 = on-screen controls + the first gamepad;
  - ports 2-4 = further SDL gamepads (USB OTG or Bluetooth).
  - A port claims a free pad the moment a button is pressed on it (auto-join). The claim logs user N in, and the game
    then opens that user's pad.
- `BB_PAD_FILE` / `BB_PAD_REPLAY` drive port 1 only. Nothing scripted can play player 2.
- **Two gamepads (simplest):**
  - the first pad used is P1;
  - press a button on the second: log `Runtime: controller port 2: <name> auto-joined (Player 2)`.
- **One gamepad + touch:**
  - add a line `port.2=<part of the pad's name>` to `/sdcard/B4S/basara.ini` (the app passes it as `BB_CONFIG` when it
    exists; its `pad.*` lines stay as they are);
  - the pad then belongs to user 2, and P1 plays with the on-screen controls;
  - a gamepad press hides the on-screen controls; touch the screen to show them again;
  - log: `Runtime: controller port 2 -> <name>`, then `controller port 2: <name> connected`;
  - the name is in `Runtime: gamepad connected: ...` or the `[PAD_DEBUG]` scan lines of an earlier log, or in Android's
    Bluetooth list.
  - B4S, 2026-12-11 (owner), later: **Pengaturan › Kontrol › 2 pemain: sentuh + gamepad** does this without basara.ini
    and keeps the on-screen controls up (touch for Pemain 1 or 2, any one pad for the other; `B4S_TOUCH_PORT`,
    `runtime_pad.c` `touch_port`, host test `tools/bench/pad_route_test.sh`). Log: `Runtime: 2 players (touch + gamepad)`.
- **In the game:** player 2 joins by pressing the **touchpad** (= Back/Select on a gamepad) on character select or
  battle preparation (Capcom manual p. 10). 自由合戦 with a stage full of soldiers is the quickest.
- Log line when it worked: `scePadOpen called (user=2, ...)`.

**Files** (`build/splitgauge/phone/`, not in git, made by `make_patches.py` + the app's layering; push to
`/sdcard/B4S/boot/`):

| File | What |
|---|---|
| `splitgauge-A-now-ringan-1060x480.bin` | what 1.1.1-dev14 builds: Ringan + Layar lebar + cheats + litehud (byte-identical) |
| `splitgauge-B-fix-ringan-1060x480.bin` | the same with `--hud-proj-viewport`: what the app builds since section 10 (byte-identical) |
| `splitgauge-C-nocenter-ringan-1060x480.bin` | A without `--gui-center` |
| `splitgauge-D-fix-nocenter-ringan-1060x480.bin` | B without `--gui-center` |
| `splitgauge-A-now-seimbang-1200x540.bin`, `splitgauge-B-fix-seimbang-1200x540.bin` | Seimbang |

**Runs** (POCO X6 / X7 Pro, 2712x1220; a fresh game start each; the same stage; screenshots in split battle and one in
single player):

- R1, today's layer:

  ```
  B4S_PRESET=ringan
  B4S_WIDE=1
  B4S_WIDE_TIER=same
  ```

- R2, the fix: R1's lines +

  ```
  B4S_PATCH_FILE=/sdcard/B4S/boot/splitgauge-B-fix-ringan-1060x480.bin
  ```

- R3, `--gui-center` off: R1 + `B4S_PATCH_FILE=/sdcard/B4S/boot/splitgauge-C-nocenter-ringan-1060x480.bin`.
  Gauges should be exactly as in R1; only the LeftTop menus and banners move back left.
- R4 (optional): R1 + `B4S_PATCH_FILE=.../splitgauge-D-fix-nocenter-ringan-1060x480.bin`.
- R5, 16:9 control: `B4S_PRESET=ringan`, `B4S_WIDE=0`, no `B4S_PATCH_FILE`. 860x480 with bars; gauges over the heads
  expected.
- Seimbang pair: `B4S_PRESET=seimbang`, `B4S_WIDE=1`, `B4S_WIDE_TIER=same`, with and without
  `B4S_PATCH_FILE=/sdcard/B4S/boot/splitgauge-B-fix-seimbang-1200x540.bin` (1200x540).

Notes:

- `B4S_PATCH_FILE` replaces the app's whole layered file: the shadow layers do not apply, the cheats and HUD minimal
  are in it.
- The file's size must be the one the app picks for the surface. With other phones or tiers, ask for files of that
  size.
- With the 1.1.1-dev14 modules, R2/R4 run `0x1d8bc0` under FEX: do not judge fps or stutter from them.
- **With an APK carrying the modules of section 10**, R1 (no `B4S_PATCH_FILE`) already has the fix, and both files run
  `0x1d8bc0` natively: the old variant stays in the module. So the clean A/B, fps included, is R1 vs R1 +
  `B4S_PATCH_FILE=/sdcard/B4S/boot/splitgauge-A-now-ringan-1060x480.bin`. Log: `recomp: 96 patched variants ...`, and
  `0x1d8bc0 (g_1d8bc0_p91579c9b)` among the variants used without the file, `g_1d8bc0_p9b09ed89` with it.

**Log check:**

- `B4S: B4S_PATCH_FILE=... replaces the launcher's patch file`;
- `Patches: 68 writes` (B), 69 (A);
- the device line `wide 1060x480 (Layar lebar, env.txt B4S_WIDE; tier same ...)`;
- `recomp: ... patched variants ...`: in R1 `0x1d8bc0 (g_1d8bc0_p9b09ed89)` is among the variants used; in R2 it is not,
  and "match none (FEX)" is one higher.

**What to look at:**

- In both halves, every soldier's red bar and every officer's name plate sits right over its owner, across the whole
  width of the half.
  - R1: at half the owner's x, at the right height.
  - Numeric check: an enemy at x ≈ 2000 of 2712 → R1 bar at ≈ 1000, R2 at ≈ 2000.
- The `1P2P` marker over the other player's character, if shown.
- Single player in R2: the same as R1 (bars over heads).
- Gauge size in 2P vs 1P (section 3): smaller in R1/R2, flattened in R5.

## 8. Open questions

- Phone confirmation of R1/R2/R5 (none of this ran on a phone).
- ~~The lift~~: done (section 10). The lifted C maps the block 1:1 onto the header's helpers, and it runs right on the
  host and as arm64 under qemu.
- Gauge size in 2-player mode (section 3): keep it, or add a mode-3 floor at the full-screen scale (would also change
  the 16:9 presets' 2P look).
- Other world-anchored 2D not using `0x1d8bc0`: none was traced. The lock-on marker is listed as a user of this
  projection in widescreen §3; check it in the R2 screenshots.
- 2-player with the 1080p / 2K wide variants (2400x1080, 3200x1440): the same formula, covered by the native test's
  arithmetic, not run.

## 9. Files

- `tools/bbprobe/make_patches.py`: `hud_proj_viewport_patch()`, `--hud-proj-viewport` (with `--gui-uniform` or
  `--wide-layer`), `gui_uniform_patches(..., viewport)`, `wide_layer(..., viewport)`. The `--lite-hud` overlap check
  also covers the next layer.
- `tools/bbprobe/hud_proj_test.c`: the native test (needs the player's own image dump, not in git).
- `build/splitgauge/` (not in git): `wide-*.bin` (layers now and `-vp`), `full-*.bin` (test files), `layered/` (14 app
  stacks), `lift-inputs/` (9), `phone/` (6), `check_patches_*.txt`, `hud_proj_test.txt`.
- First commit: `AppFiles.java`, the bundled `patches-*.bin`, the module and libmain unchanged. Section 10 (second
  commit): `AppFiles.widePatch`, `--wide-layer`'s default (`--hud-proj-slot` for the old layer), `check_wide_layer.py`,
  the changelogs, and two new modules outside git. The bundled `patches-*.bin` and libmain stay unchanged.

## 10. Shipped: the two modules and the 13-write layer (2026-12-11, the owner's go-ahead) [V]

**Lift** (rn4qsla, `~/ag/splitgauge`, script `sg_build.sh`):

- Stages: setup, lift, repro, module, verify, hosttest, export.
- The build lock `~/ag/b4s-ps4.buildlock` was held for the lift (08:21-08:22) and the builds (08:23).
- The lifter and inputs are af64190e's: a copy of widemenu's `src8`, the same command, the patch sets
  base/sr/new/bundled/wide/wide2.
- Added: 7 of the 9 `+widecode-vp` inputs (`wide3`).
  - 2K's and Kentang's were left out on purpose. They would also add variants of `0xdbc2e0`/`0xdbcad0`/`0xdbd080`
    (2K's sRender init) and `0x16b010` (Kentang's battle start block). Both run under FEX today, once, and were not asked
    for.
  - The block's bytes are the same over every preset, so 7 inputs give the same variant.
- **Compared with `~/ag/widemenu/out`** (the lift every shipped module since af64190e was built from):
  - 214 of 276 files identical, all 177 chunks among them;
  - a new `var_037.c` (`g_1d8bc0_p91579c9b`); the old `var_037..094.c` are `var_038..095.c`, each byte-identical;
  - `table.c`: one more variant entry and declaration. Otherwise only the label strings (they list the input file
    names) and the order of a few declarations differ;
  - `coverage.md`, `funcs.txt`, `manifest.jsonl` differ; none is compiled.

**Builds.** The objects of the shipped builds were copied (`~/ag/rcpc/v82rcpc`, `~/ag/jobcrash/recomp/v80`), with their
`flags.txt` paths rewritten. The script is this tree's `build_module.sh` (= rcpc's) with the same flags: `RELR=0`,
`EXCLUDE="0xdbec30 0xdbed20"`, `NOINLINE="0x71bd0 0x179f90"`, NDK r28c, `-O2 -g0`.

- **Repro of the old lift first: bit-identical**, v8.2 `ed167acf…` and v8.0 `7f01dce1…`.
- **The new lift:** only `table.o` and `var_037..095.o` compile, plus v8.0's `zz_glue.o` (its old glue.c text; the
  repro shows the bytes are the same).
- `var_038..095.o` have the same code and data as the repro's `var_037..094.o` (58 of 58). Only the file name differs.

| Module | MARCH | Size | Unstripped | sha256 |
|---|---|---:|---:|---|
| shipped v8.2 | armv8.2-a+rcpc | 111,858,864 | 113,624,984 | `ed167acfa70f1c9dd24a552e4185591fdb5a2b86398e1fbf49bb35618605d621` |
| **new v8.2** | armv8.2-a+rcpc | 111,904,208 | 113,670,328 | `16c8326d6e407bc7a926521b76bb7d43b1e3816cfe53eff65b76c7d1acf93cdf` |
| shipped v8.0 | armv8-a | 111,875,856 | 113,643,856 | `7f01dce1040effc70ce0e7f32a43831b7a5d5d548eba54161387858725e6e43a` |
| **new v8.0** | armv8-a | 111,921,232 | 113,689,456 | `29c845519a7628d6afb2c1d74c17f6db00cc32c67e964c49096e3eb298b44ef4` |

Both against the shipped one (`check_patches.module_tables`, `llvm-nm`):

- table functions 51,345 → 51,345; the originals' sizes and hashes are equal;
- variants **95 → 96**, over the same 44 offsets. Only `0x1d8bc0` gains one: (0x408, `0x91579c9b`) next to
  `0x328f49c1` and `0x9b09ed89`;
- exports and imports unchanged (v8.2 still declares `b4s_recomp_needs_lrcpc`);
- **unstripped symbols:**
  - added: `g_1d8bc0_p91579c9b`, and `b4s_nan32` (the header's cold x86-NaN helper behind `b4s_divps`, local to
    `var_037.o`, used by no other variant before);
  - the linker's `__CortexA53843419_*` erratum veneers change names with the layout.

**The lifted C of the variant** (read on rn4qsla; generated code, never in git). The block is a 1:1 mapping onto the
header's helpers:

| x86 | lifted C |
|---|---|
| vpshufd (0x44 / 0xb4 / 0xff) | `b4s_pshufd`, generic immediate |
| vpsubd | `b4s_psubd` |
| vcvtdq2ps | `b4s_cvtdq2ps` |
| vdivps with the rip operand | `b4s_divps(x4, b4s_ldv128(B4S_IMG(0x10b4c98)))`: a memcpy load, alignment does not matter |
| vminps / vmaxps | `b4s_minps` / `b4s_maxps`, `x < y ? x : y` (x86: the second operand when unordered) |
| vbroadcastss | `b4s_bcast32(b4s_ldu32(B4S_IMG(0x10b4c98)))` |
| vmovhlps | `b4s_v_2u64(x4.u64[1], x4.u64[1])` |

- There is no `b4s_recomp_call` and no escape in the block. The constants are read from the image at run time.
- The rest of the function is the same lift as the two other variants: escape checks on the aligned stack stores, and
  the camera's vtable call through `b4s_recomp_call`.
- arm64 object: 8 `ldapr` (v8.2) / 8 `ldar` (v8.0) TSO loads, 7 `fdiv`.
- Nothing odd found.

**Tests of the lifted code** (`sg_lifted_test.c`: the boot image mapped at `0x800000000` with the patch file, a fake
sCamera, the variant called through a `B4SRecompCtx` the way a recompiled caller does, rsp/rax checked on return; the
same cases as `hud_proj_test.c`):

| Test | Result |
|---|---|
| host x86-64, clang 18, the variant's C: `g_1d8bc0_p91579c9b` | 49 of 49 |
| host x86-64: `g_1d8bc0_p9b09ed89` (1.1.1-dev) with its slot | 3 of 7 (the same 4 half-screen failures as the game's own x86 code, section 4) |
| the arm64 `var_037.o` of each module build, linked static with the harness, qemu-aarch64 on rn4qsla | 49 of 49 (v8.2 and v8.0) |

**check_patches --module**, both new modules:

- widemenu's 70 lift inputs + `wide3`: OK;
- this note's 20 layered stacks and phone files: OK, `0x1d8bc0` native in every one, the same 9 under FEX as before;
- `check_wide_layer.py --layered --module` at 1060x480, 1200x540, 800x360, 1600x720, 620x280, 2400x1080 and
  3200x1440, tiers same and lower, each module: OK.
  - 18 stacks per run, with and without noshadow, Kentang and 2K included.
  - The per-frame functions are native. The only FEX entries are the old ones (caves, sRender init, Kentang's
    `0x16b010`).

**App and tools** (this commit):

- `AppFiles.widePatch`: 13 writes (753 B). The block at `0x1d8f35` replaces the `0x1d8f5b` rel32 and the `0x1063e4c`
  float.
- `make_patches.py --wide-layer`: the same bytes (`check_wide_layer.py`: identical at 10 sizes, 1060x480 to 3200x1440;
  only the 8 size writes differ between sizes). `--hud-proj-slot` rebuilds the 1.1.1-dev layer.
- `check_wide_layer.py`: `SIZE_DEPENDENT` without the slot.
- `yang-baru` (both languages) and `CHANGELOG.md`: a line under 1.1.1 › Diperbaiki / Fixed.
- `check_strings.py`: OK. Java compiles for both editions (Gradle 9.1 offline, `compileNormalReleaseJavaWithJavac`,
  `compileLiteReleaseJavaWithJavac`).

**Files** (not in git):

- `build/out-splitgauge/{arm64,armv80}/librecomp.so` (stripped), with `SHA256SUMS`, the build logs, the check outputs,
  `lift.out`, and the scripts in `build/out-splitgauge/scripts/`.
- Build trees, the unstripped modules and the lift: `~/ag/splitgauge` on rn4qsla.
- **The APK must take both modules:** `arm64` → the v8.2 APK, `armv80` → the ARMv8.0 one.
