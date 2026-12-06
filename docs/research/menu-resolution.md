# Menus at the game's resolution: the 1920x1080 scene texture (2026-12-07, agent MENURES, offline)

**Question.** On the Poco X6 the title, the main menu and the Free Battle character select run at 15-22 fps with only
57-200 draws a frame. The GPU command thread idles (~6 ms CPU a frame); the presenter waits ~45 ms a frame for the
GPU. The per-pass profile shows most of that GPU time in **1920x1080** targets, which the resolution patch leaves
alone. What are they, and can they follow the render size?

**Answer.** They are one data-defined scene texture, `ui\scene\scene_tex` (an rSceneTexture in `ui\title.arc`), that
the menus render their 3D background into. Its data asks for an absolute 1920x1080, and the game only sizes a scene
texture from the screen when a flag no file sets is on. `make_patches.py --menu-res` makes a 1920-wide scene texture
follow the render size. It is a 19-byte **code** write in a load-time function.

**Status (2026-12-07, later):** the phone test passed (Poco X6, Kualitas: main menu 19.0 → 30.0 fps, layout
correct, approved by the owner). The module now has a variant for that function (**all6c-menu**), and the four
presets carry the write (`0.1.3-dev26`): section 6.

"Verified" = read in the v1.02 image, the game's data or the module. "Inferred" = estimated. "Measured" = phone logs.
Sections 1-5 and 7 were written before the phone run.

## 1. What renders at 1080p (measured: `build/phone-logs/20261206-t23-kq-gp`, Kualitas, 540p)

Screens by their draw count. The names are battle_bench.sh's (title ~83, main menu ~116). The brief's "main menu
(83 draws)" is the title screen in these terms; all three screens have the same 1080p passes.

| Screen (draws/frame) | GPU ms/frame | of it in `pass 1920x1080` rows | fps |
|---|---|---|---|
| title, after the opening movie (83) | 48.8-50.4 | 34.5-38.9 (71-77 %) | 18.7-21.9 |
| main menu, `menu.png` (114-117) | 51.9-57.4 | 41.9-46.2 (80-81 %) | 17.0-19.1 |
| Free Battle character select, `fr-bg_00` movie (200-203) | 59.1-66.5 | 44.0-47.8 (72-74 %) | 14.6-16.9 |
| logos, opening movie (10-23); stage select (411); preparation, 出陣, battle | — | none | — |

**The 1080p rows:**

- `[R8G8B8A8Unorm] depth D32SfloatS8Uint`: 25.6-33.0 ms, 33-55 draws. This is the 3D background: nebula, brush strokes,
  vs `b210e174`/`5025b435`/`699fc65a`/`2ed6c486`.
- `[R8G8B8A8Unorm] depth -`: 6.7-10.3 ms. These are full-screen passes of that scene: vs `d5df186b`, `f842a908`, `19c9b9b5`.
- `[R32Sfloat]`: 2.2-2.7 ms. This is the scene's linear depth: `d5df186b`/`9d863704`, the same shaders the battle runs
  at 960x540.
- `[-] depth D32SfloatS8Uint`: 2.0-2.5 ms. This is its depth-only pre-pass (`ZPrepass`).

So a whole scene pipeline runs at 1080p next to the 960x540 one (the GUI and the main scene).

## 2. Where it comes from (verified)

**The menus' code.** Two menu functions request the camera `st\cam\title\title` and the scene texture
`ui\scene\scene_tex`, at `0x162404` and `0x162b9a`. The scene texture's resource type is rSceneTexture (DTI
`0x1520718`).

Each of them then:

- puts the scene texture on sCamera's viewport 0 (`0xd90060` on sCamera +0x30);
- creates a uImagePlaneFilter (`0xaa06f0`) that draws the texture on the screen (`0xaa0c90` stores it at +0x60).

The menu's 3D background is therefore rendered by viewport 0 into the scene texture, and composited by that filter.

**The data.** `ui\title.arc` → `ui\scene\scene_tex_ps4` (XFS, 2097 B):

```
mHDR 0, mAntiAlias 0, mAttributes 0x10, mWidth 1920, mHeight 1080, mWidthRate 1.0, mHeightRate 1.0
```

The other 14 stex in the game's arcs are demo images (512x256, 512x512, 1024x512; attributes 0x8 or 0x800). None is
1920 wide, and none has attribute 0x100.

**rSceneTexture** (vtable `0x13e4ec0`; properties +0x100 mHDR … +0x10c mWidth, +0x110 mHeight, +0x114/+0x118 the rates).
Its load, `0xd522b0` (vtable +0x58, the only reference), reads the file and then:

```
d5230b  test byte [rbx+0x109], 1        ; mAttributes & 0x100
d52312  je   d52367                     ; no: keep mWidth x mHeight as given
d52314  lea rax,[rip+sRender]; mov rax,[rax]; mov rax,[rax+0xb8]   ; sRender mScreenSize (the patched render size)
d52325  mWidth  = (W * mWidthRate  + 3) & ~3
        mHeight = (H * mHeightRate + 3) & ~3
d52367  call 0xd523b0                   ; nDraw::Scene (0xd11f40): ZPrepass, depth, colour, ... at mWidth x mHeight
```

**Why the resolution patch misses it:**

- krixsan's patch writes sRender's screen sizes (+0xb8, +0xc0: `0xdbc322`, `0xdbd217`, `0xdbd284`, …).
- The scene texture uses them only on the rate path, and the file asks for an absolute 1920x1080. So its nDraw::Scene
  stays 1920x1080: colour, D32S8, R32F linear depth, and the targets of its filters.
- There is no "fit to the screen" step for scene textures. The rtex loader has one (`0xd51700`: it halves a render
  target texture while it is larger than sRender's screen), and that is the step krixsan's mip-loop fix
  (`0xd51736`) protects below 540p.

**Not the cause:**

- **The movie target** `movie\RenderTargetTexture` (1920x1080 in `ui\aTitle.arc` and loose). It is an rtex, so the
  rtex loader already fits it to 960x540 at 540p. The launcher's `menu_target` mod sets the same size directly.
- **`effect\e2d\scr\st_com\fade_ps4`** (1920x1080 rtex): fitted the same way.
- **The four `--scene-views` sites**: cGUI layout sizes, not render targets (make_patches.py).
- **uScreenSpace targets** (`DepthTarget`, `TempColor`, `0xb46f3f`): square, mTextureSize x mTextureSize.
- **The 1080p `image upload R8Unorm`** in the character select (~1 ms): the movie decoder's luma plane, not a target.

## 3. The patch: `--menu-res` (with any `--resolution`)

One write of 19 bytes at image offset `0xd5230b`, in place of the test and the sRender load:

```
d5230b  81 bb 0c 01 00 00 80 07 00 00   cmp  dword [rbx+0x10c], 1920   ; mWidth == 1920?
d52315  75 50                           jne  d52367                     ; no: keep the size (as before)
d52317  48 8b 05 f2 f9 7c 00            mov  rax, [rip+0x7cf9f2]        ; = [0x1521d10], the sRender pointer
d5231e  (unchanged: mov rax,[rax+0xb8]; size = screen x rate, rounded up to 4)
```

**What it does:**

- A full-HD scene texture now takes the render size: 960x540, 860x480, 1280x720, or 1920x1080 without a resolution
  patch.
- Its rates are 1.0, so it equals the screen, as it did on the PS4. That restores the relation the game was made
  with: on the PS4, scene texture = screen = 1920x1080.
- The 512-1024 px demo textures keep their sizes.
- The game's own 0x100 "from the screen" path is no longer tested. No stex in v1.02 sets it, so nothing that runs
  changes.

make_patches finds the site by its code (`STEX_SIZE_PAT`, one site) and reads the je target and the sRender pointer
from it. It reports `menu scene texture at the render size (code 0xd5230b, sRender pointer 0x1521d10)`.
`--menu-res` without `--resolution` is an error.

**UI and layout (verified statically):**

- **The viewport.** `0xd90990` makes a viewport's region the size of its scene texture, read from one of the scene's
  own targets (`stex+0x128` → `+0x530`). Viewport 0 therefore renders the whole 960x540 texture, not a quarter of a 1080p one.
- **The camera.** The camera's aspect comes from that region (16:9 either way).
- **uImagePlaneFilter.** Its draw (`0xaa0ce0`) samples the texture object (`stex+0xe0`, the scene's colour target).
  It has no 1920/1080/1280/720 constant.
- **No other user of the texture:**
  - No arc entry refers to `scene_tex` or `RenderTargetTexture`: all 6,224 `rom/**/*.arc` were searched,
    decompressed.
  - Only the two menu functions request the type: the DTI's references are those two and the class's registration.
  - The title object's +0x3c8 field (the texture) is only stored and released elsewhere.
- **The GUI** (menu text, cursor glows) draws in the 960x540 passes with cGUI's screen-rect scale and the 2D effect
  fix (inferred from the profile). The patch does not touch it.
- **Anything that assumed "scene texture = screen"** was off by 2x until now. With the patch it is consistent again.

**The module (verified in `librecomp.so` all6c, md5 `b3ae278c…`; all6c-menu has a variant, section 6):**

- `0xd522b0` is in the module without variants. Its patched bytes fail the original's hash, so the bridge unmaps it
  (`recomp_bridge.cpp` Unmap): its entry stays guest code, and `b4s_recomp_call` finds no native copy. Both run the
  patched bytes under FEX.
- The danger case (other native code calling the stale lift directly) does not arise:
  - the image has no `call`/`jmp` to `0xd522b0` (only its vtable slot `0x13e4f18`);
  - the module has **0** B/BL to its lift (`0x55d7e78`). For comparison, `0xd523b0` has 1 direct BL (from
    `0xd522b0`'s lift), and the scan finds it.
- `check_patches.py --module` still reports it as a failure (no variant) and now prints that count.
- **Cost:** one FEX run of a ~60-instruction function each time the scene texture loads (entering the title/menu
  arcs). Its callees stay native. Nothing per frame.

## 4. Files and checks

**Commands** (the game folder is yours, outside git; output in `build/menures/`, which `sync_assets.sh` does not copy):

```sh
G=F:/PS4/CUSA01159/uroot
python -I tools/bbprobe/make_patches.py $G build/menures/patches-540p-shadow512-menu.bin --resolution 540p --shadow-size 512 --menu-res
python -I tools/bbprobe/make_patches.py $G build/menures/patches-540p-shadow512-mobile-menu.bin --resolution 540p --shadow-size 512 \
    --no-water-reflection --motion-blur simple --menu-res
python -I tools/bbprobe/make_patches.py $G build/menures/patches-480p-shadow512-mobile-max-menu.bin --resolution 480p --shadow-size 512 \
    --no-water-reflection --motion-blur off --skip-filters dof,bokeh,bloom,godrays --menu-res
python -I tools/bbprobe/make_patches.py $G build/menures/patches-720p-menu.bin --resolution 720p --menu-res
```

| File (= preset + menu fix) | Writes | SHA-256 |
|---|---|---|
| `patches-540p-shadow512-menu.bin` (Kualitas) | 17, 209 B | `c8919970215d8de10acff6a32e3a9280b93c8c3afd708854dec49555e9b579d0` |
| `patches-540p-shadow512-mobile-menu.bin` (Seimbang) | 20, 221 B | `8dcbd28173c7f67c8af377f0446e0ebe59306449b165899a1275de5a6393a799` |
| `patches-480p-shadow512-mobile-max-menu.bin` (Ringan) | 28, 240 B | `5c5d54b638659b5c19c711a2297e3a57850ce16a6f6d44919aa81a1459b35175` |
| `patches-720p-menu.bin` (Tinggi) | 15, 199 B | `3705bf65750bed40c1e71ce81081d46c16701aa18d037fa21b874774511674e2` |

**Checks:**

- **The other switches are unchanged.** Without `--menu-res`, make_patches reproduces the bundled Kualitas, Seimbang,
  Ringan, Tinggi and noshadow files byte for byte.
- **The loader.** `check_patches.py` passes all four files: the write lies in the text segment, over no relocation.
- **The module.** `check_patches.py --module`, for example on Kualitas:

  ```
  patches-540p-shadow512-menu.bin: 17 writes, 209 B, base 0x400000; module: 8 functions native, 1 under FEX (0xc328e0); ...
    FAIL module functions without a variant: 0xd522b0 (0xd522b0: 0 direct B/BL to its lift in the module, so every call runs the patch under FEX)
  ```

  It is the same for the other three. A synthetic write into `0xd523b0` reports `1 direct B/BL ... at 0x55d8188`.
- **The bundled files** are unchanged: 18 files, `check_patches.py --module` exit 0.
- **Game data.** `check_bundled.py` passes `assets/boot` and also the four test files (47-52 B coincide with the
  original, longest run 3).
- **The patched code** was disassembled after applying the file (section 3's listing).

**Tool changes:**

- `make_patches.py`: `--menu-res`, `STEX_SIZE_PAT`, `menu_res_patch`.
- `check_patches.py`: `direct_branches()` prints how many module B/BL reach a function that has no variant. This is
  informational; the exit status is unchanged.

## 5. Expected saving (inferred from section 1)

At 960x540 the scene texture has 1/4 of the pixels. Its passes are full-screen and fill-bound (heavy pixel shaders,
attachment load/store), so about 25-35 % of their time should remain. Their draws and the CPU side do not change.

| Screen | GPU now | 1080p rows | Expected GPU | Expected fps (30 cap) |
|---|---|---|---|---|
| title (83) | 48.8-50.4 ms | 34.5-38.9 | **~21-25 ms** (−25 to −29) | 30 |
| main menu (116) | 51.9-57.4 ms | 41.9-46.2 | **~20-27 ms** (−30 to −35) | 30 |
| character select (200) | 59.1-66.5 ms | 44.0-47.8 | **~26-35 ms** (−29 to −36) | ~28-30 |

The scene texture's targets also shrink from ~35-45 MB (RGBA8 + D32S8 + R32F + filter temporaries at 1080p) to about
a quarter (inferred). Battle, preparation and stage select are unaffected: they have no scene texture.

## 6. In the presets (2026-12-07, agent MENUVAR)

The presets were gated on `check_patches.py --module`, which needs a variant for every function a patch changes. Done
as planned: a module variant for `0xd522b0`, then the presets regenerated with `--menu-res`.

**The module, all6c-menu** = all6c + one variant. Built on rn4qsla in `~/ag/menuvar` (outputs there, game-derived):

- **Lift:** all6c's own command (`~/ag/recomp/lift/out/all6c/lift.time`): lifter `src8`, `--funcs all --image
  boot-linked.bin --loader-variants`, `--patches` the 16 patch files of 12-02 (byte-identical to today's bundled
  ones). The only change: section 4's four `-menu` files added to `--patches`.
- **Against `out/all6c`:**
  - the 177 chunks are byte-identical;
  - one new variant, `g_d522b0_p865b1767` (243 B hashed, FNV-1a `0x865b1767`, label: the four `-menu` files);
  - the 67 old variants are unchanged (their labels also list the `-menu` files, which give them the same bytes).
- **One variant for every size.** The four files write the same 19 bytes, so it serves 480p, 540p and 720p. It
  differs from the original lift only in the three patched instructions; 0 escapes.
- **The original stays.** `g_d522b0` stays in `b4s_recomp_table` for unpatched images (Kustom's other files).
- **Build:** src8's `build_module.sh`, `EXCLUDE="0xdbec30 0xdbed20"` as all6c. all6c's objects were reused for the
  unchanged sources, so only 12 objects were compiled (`table.c` and the renumbered `var_057..067.c`), 0 warnings.
- **`librecomp.so`:**
  - 111,555,920 B (all6c: 111,553,392);
  - md5 `3f25212ea8968a60bb049b87178d9024`;
  - SHA-256 `c9fee289febac91d8b4f126218654e135989fdaf109313657e569f80fb64aacc`.
- **Symbols:** every function symbol has all6c's size; one function more (51,417). `b4s_recomp_variants` has 68
  entries for 27 offsets.

**The presets.** Section 4's commands, written into `build/out/` under the presets' names (byte-identical to the
`-menu` files), then `sync_assets.sh`:

- Kualitas: `patches-540p-shadow512.bin`, 17 writes, 505 B.
- Seimbang: `patches-540p-shadow512-mobile.bin`, 20 writes, 565 B.
- Ringan: `patches-480p-shadow512-mobile-max.bin`, 28 writes, 712 B.
- Tinggi: `patches-720p.bin`, 15 writes, 463 B.
- `patches-noshadow.bin` is unchanged: it touches no function of the fix.
- **Kustom.** Its list is unchanged, but its 540p-shadow512 and 720p entries are the Kualitas and Tinggi files, so
  they carry the fix too. Its other files (540p, 540p-shadow1024, 540p-views, 480p) do not.

**Checks** (`check_patches.py --module` with all6c-menu):

- **The four `-menu` files, the 18 bundled files and the four presets + the noshadow layer:** OK. Kualitas has 9
  functions native, Seimbang 12, Ringan 18 and Tinggi 7; `0xc328e0` is under FEX, as in every file (the canary cave).
- **The old module:** with all6c, the four new presets fail (no variant). The APK must ship all6c-menu.
- **`check_bundled.py`:** passes (Kualitas 47 B coincide with the original, longest run 3).

**APK:** `build/apk-test/b4s-0.1.3-dev26.apk` (code 47), SHA-256 `76fb6e28…e790b`. It holds dev25's libmain (md5
`1b190141…`), all6c-menu and these presets (each checked against the APK's contents).

**What the phone run should show** (Kualitas, game.log):

- `Patches: 17 writes, 209 bytes from …/patches-540p-shadow512.bin`. With shadows off: 31 writes, 315 bytes.
- `recomp: 68 patched variants for 27 offsets: 11 use a variant: … 0xd522b0 (patches-480p-shadow512-mobile-max-menu.bin
  …) …, 16 the original, 0 match none (FEX)`. dev25 showed 67 variants for 26 offsets and 10 use a variant.
- `recomp: 2 functions differ from the loaded image …: 0xdbe380 0xdbe990`: the label waits only, as without the fix.
  With all6c and the test file it was 3, with `0xd522b0`.
- The other presets use 14 (Seimbang), 20 (Ringan) and 9 (Tinggi) variants.

**Still to do when publishing.** The release asset `recomp-all6c` and the SHA-256 in `fetch_deps.sh` and
DEVELOPMENT.md (`0a2bf574…`) are all6c. A fresh clone would therefore bundle all6c with these presets. That runs
`0xd522b0` under FEX: correct, just not native. Upload all6c-menu as the module asset and update both.

**Since `0.1.3-dev27` the APK ships all6c-sr** (graphics-presets.md §10): all6c-menu plus three variants of the
sRender init functions for the 360p Super Ringan file (`0xdbc2e0`, `0xdbcad0`, `0xdbd080`). It was built the same way
in `~/ag/superringan`, and the `0xd522b0` variant is unchanged. Upload all6c-sr, not all6c-menu, as the module asset.

## 7. Phone test plan (for the main session; no taps)

Run on 2026-12-07 with the test files (result: status at the top). From dev26 on, the presets carry the fix: no push
or restore. Section 6 lists the lines to expect.

- **Setup:** the current APK, Kualitas, shadows on, apps closed, Do Not Disturb.
- **How the test file is loaded.** menu_bench.sh has no `PATCH=`, so the B arm puts the test file in Kualitas' place on
  the phone. **Always restore it**: the app only reinstalls bundled files after an APK update.

```sh
export MSYS_NO_PATHCONV=1
SERIAL=<ip:port>
ADB="F:/android-sdk/platform-tools/adb.exe -s $SERIAL"
K=/sdcard/B4S/boot/patches-540p-shadow512.bin

# A: as shipped (per-pass profile, then fps without the profile)
SERIAL=$SERIAL bash tools/phone/menu_bench.sh mr-a-prof 40 B4S_PRESET=kualitas BB_GPU_PROFILE=2
SERIAL=$SERIAL bash tools/phone/menu_bench.sh mr-a 40 B4S_PRESET=kualitas

# B: Kualitas + the menu fix
$ADB push build/menures/patches-540p-shadow512-menu.bin $K
SERIAL=$SERIAL bash tools/phone/menu_bench.sh mr-b-prof 40 B4S_PRESET=kualitas BB_GPU_PROFILE=2
SERIAL=$SERIAL bash tools/phone/menu_bench.sh mr-b 40 B4S_PRESET=kualitas
# the whole route: title, main menu, character select, stage select, preparation, battle (look + no regression)
SERIAL=$SERIAL COOL=40 SYSSTAT=1 bash tools/phone/battle_bench.sh mr-b-route 60 B4S_PRESET=kualitas BB_GPU_PROFILE=2

# restore (always), and check: 18f4f765eb1aaad62ae4c0e7353f1e2ecf6cc44d24c0c84d0f17c3fb0f224e6c
$ADB push app/src/main/assets/boot/patches-540p-shadow512.bin $K
$ADB shell sha256sum $K
```

**Optional, the other render sizes** (same push/restore with the preset's own file and `B4S_PRESET`):

- `patches-480p-shadow512-mobile-max-menu.bin` over `patches-480p-shadow512-mobile-max.bin` (`ringan`);
- `patches-720p-menu.bin` over `patches-720p.bin` (`tinggi`).

### What to read

**game.log, B arms:**

- `Patches: 17 writes, 209 bytes from /storage/emulated/0/B4S/boot/patches-540p-shadow512.bin` (A: 16 writes,
  190 bytes).
- `recomp: 3 functions differ from the loaded image ...: 0xd522b0 0xdbe380 0xdbe990`, and `3 differ` in the entries
  line. A has 2: the label waits.
- `67 patched variants ... 10 use a variant, 16 the original, 0 match none (FEX)`, as in A.

**Per screen, 1080p time against the total:**

```sh
awk '/^GPU stats/ {d=$5} /^GPU profile: [0-9.]+ ms\/frame/ {t=$3}
     /^GPU profile by target set/ {p=1; h=0; next} p && /^  / {if (/pass 1920x1080/) h+=$1; next}
     p {printf "draws %s: %.1f ms/frame, 1080p passes %.1f ms\n", d, t, h; p=0}' build/phone-logs/mr-b-prof/game.log
```

- **B:** `1080p passes 0.0 ms` on every screen. The rows reappear as `pass 960x540 [R8G8B8A8Unorm] depth
  D32SfloatS8Uint` with ~33-55 draws, a second `960x540 [R32Sfloat]` begin, and `960x540 [-] depth`.
- **Totals:** near section 5's figures.

**Bench lines:**

- `mr-b`'s fps (main menu) against `mr-a`'s; draws/frame stay the same.
- `mr-b-route`:
  - per-screen GPU stats fps in game.log for the title (83), main menu (116) and character select (~200);
  - the battle's fps and draws within noise of earlier Kualitas runs;
  - no 1080p rows anywhere.

- battle_bench's 自由合戦 check (`menu_check.py`) matches the white menu text over the background. If the softer
  background makes it misread the menu once, rerun `mr-b-route`; `menu.png` shows the result either way.

**Screenshots** (`menu.png`; `mr-b-route`'s `menu.png`, `prep.png`, `battle.png`), for the owner:

- the nebula and brush-stroke background fills the screen: not a quarter, not offset, not stretched;
- it is slightly softer than A;
- the menu text, cursor glow and highlights are in place;
- the transition into the character select has no black or frozen frame.

**Decision:**

- **Adopt** (module variant, then the presets: section 6) if all of these hold:
  - B has no 1080p rows;
  - the menu holds ≥ 28 fps (A: 17-22);
  - the look is approved;
  - the route reaches battle with battle unchanged.
- **If the background is wrong** (quarter, offset, black), keep `--menu-res` out and send the screenshot. Nothing else
  changes: it is one write in one function.

## 8. Not verified

- Every ms and fps figure in section 5 (no phone run).
- The look at 960x540.
- That no other path draws into the scene texture with a fixed 1920x1080 assumption. Statically there is none
  (section 3).
- DLC content: no add-on arcs on this PC; a 1920-wide stex there would follow the render size, like native.
- Returning from a battle to the menus, which reloads the arcs. It is the same load path, under FEX.
