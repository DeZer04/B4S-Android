# Galaxy S26 (radv-xclipse) at 1-2 fps: a texture at a depth target's stencil address sampled as that depth target (2026-12-11)

**Short answer.** The "levels 0+10" (battle) and "levels 0+3" (cutscenes) warnings on a 1-level 1920x1080 D32S8 image
are not a mip pyramid the game builds from depth. One renderer path can only produce them: the **stencil redirect** in
`Rasterizer::BindTextures`. `FindDepthTarget` links whatever image starts at a depth target's *stencil* address to
that target, and every texture binding of that image then gets the depth-stencil image, with the binding's own view
(levels, layers, format). Here the image at that address is a texture of the game with 10 (or 3) mip levels. The
shader samples the depth target instead of the texture, through a view the depth image cannot take: more levels, and
possibly a format with another texel size, because this path skips every compatibility check `FindImage` makes. The
GPU then spends ~780 ms a frame on radv-xclipse only. Adreno 710/730/825 and Mali-G720 logs with the same warnings
keep their frame rate. The 1.1.0 clamp of the view's levels (`92736d8`) did not help: the dev14 view is a valid 0+1,
and frames still take 780 ms.

**Fix (this branch):** `B4S_STENCIL_CHECK` (default `strict`). The redirect happens only when the view can be a
stencil read: its levels and layers fit the depth-stencil image, and its format is one a view of that image takes.
Otherwise the binding keeps the texture the game asked for. One warning line per texture/depth pair (at most 8) names
both images. `B4S_STENCIL_CHECK=off` restores the old behaviour for an A/B test. Needs a libmain rebuild. It was
syntax-checked with the NDK r28c clang but **not run on a phone.**

**Confidence:** high that the redirect path causes the views (from the code). Medium that removing it ends the S26
slowdown: the slowdown starts exactly with these views in 3 of 3 S26 sessions and never without them, but the GPU-side
mechanism is inferred. The effect/pass is **not identified** (section 4).

"Verified" = read in the code or the logs. "Inferred" = reasoned, not measured.

## 1. The logs (verified)

**Tester log** `Xclipse 960 - Samsung SM-S942B (m1s, Exynos 2600)/b4s-log-1.1.1-dev14-20261211-120139.zip`, `game.log`:
Tinggi 720p + Layar lebar 1560x720, shadows 1024, cap 60, radv-xclipse 27.0.0-devel-cc87fdf. env.txt
`BB_FRAME_STATS=1 B4S_SELECT_MEMO=1 B4S_NDRAW_NATIVE=mesh`.

- The battle is mission `m032` (the only `_ex.arc` lookup between the story's `m503` briefing at line 751 and `m509` at
  11486; inferred to be the Yukimura/Naotora stage from the tester's report).
- Line 9424: `ImageView: 0x105a288000 (D32SfloatS8Uint, 1 levels) asked for levels 0+10; viewed as 0+1`, then the
  `GetBarriers ... barrier for mips 0+10 ... clamped` lines (capped at 8). The first 782-ms frame follows at line 9430.
- **107 frames over 500 ms (median 781 ms), all after line 9424.** The battle has four episodes (frame-stats windows
  at lines 9480-9822, 10011-10502, 10686-10775 and 11071-11320). Between them it runs at 58-60 fps. That matches the
  tester's "about 4 times", and the in-game menu brings 60 fps back.
- In them: `Frame stats: 1.3 FPS, worst frame 819.6 ms ... 0 shader/pipeline compiles ... GPU thread 5.22 us/draw,
  1717 draws/frame, idle 0.2% ... GPU ticks 98.6%`. Each `Stall:` line: GPU thread on the CPU 7-12 ms, 0 images
  registered, 0.8 MB image uploads, waiting for host copies 0.0. The GPU itself takes the time, and nothing is
  created or uploaded.
- 0x105a288000 is a 1920x1080 D32S8 target (`Image write sites`: `size 9437184 1920x1080 fmt 130 tile 0`) in a
  1560x720 battle: a full-HD target outside the main scene, which the resolution patch does not size. The session has
  a second one, 0x1059980000. The CPU writes into both at times (libc memset/memcpy), so their memory is reused.
- `game-prev.log` (35.6 min, same env, other stages): 693 `Stall:` lines, none over 500 ms, no level warning.

**All tester zips** (300 under `F:/log sumeragi/tester/*/*.zip`, `game.log` and `game-prev.log`, read with
`unzip -p`):

| Session | Warning | Frames > 500 ms after it |
|---|---|---|
| Xclipse 960 S26, 1.0 `20261208-230934` (cutscene, effect list `efl_PW021_00` loading) | barrier 0+3 | 62 (median 662 ms) |
| Xclipse 960 S26, 1.0 `20261209-004706` (after `pl019`'s data, before `m523`) | barrier 0+3 | 73 (median 777 ms) |
| Xclipse 960 S26, 1.1.1-dev14 `20261211-120139` (m032) | view 0+10 -> 0+1 | 107 (median 781 ms) |
| Adreno 710 vivo I2219, 1.0 `20261209-102245` (`game-prev.log`, after `pl019`'s data) | barrier 0+3 | 0 |
| Adreno 730 Xiaomi ingres, 1.1.0 `20261209-181709` | view 0+3 -> 0+1 | 0 (25-30 fps before and after, as usual there) |
| Adreno 825 POCO F7, 1.1.0 `20261209-221318` | view 0+3 -> 0+1 | 0 |
| Mali-G720 Infinix X6891, 1.1.1-dev8 `20261210-133101` (m022) | view 0+3 -> 0+1 | 0 |

- **GPU-specific:** the trigger occurs on Adreno and Mali too. The 700+ ms frames happen only on the S26 with
  radv-xclipse, every time it hits the trigger (3 of 3). Every S26 log uses radv-xclipse, so Samsung's own driver on
  the S26 is untested. The A56 (Xclipse 540, Samsung's driver) has no session with the warning.
- The 0+10 case is in this one log only. m032 was also played on an Adreno 642L (two 0.1.3-dev41 sessions) and an
  Adreno 830 (vivo I2401, 1.1.0) with no warning. The trigger depends on where the game's allocator puts the
  texture, not on the stage alone. So a direct Adreno/Mali comparison for the 0+10 texture does not exist.
- The 0+3 view on Adreno 730/825 and Mali-G720 is the same clamped 0+1 view as the S26's dev14 0+10 one. There it
  costs nothing visible.

## 2. Where a 10-level view of a 1-level depth image comes from (verified, code)

- **Not from `FindImage`.** A texture descriptor (T#) at the depth image's own address with more levels goes to
  `ResolveOverlap` -> `ResolveDepthOverlap`: `recreate = cache.resources < requested.resources` ((1,1) < (10,1)
  compares levels first). That makes a new image with all the levels and frees the depth image. A T# of another
  texel size at that address never reaches it (the block-size check returns "pool allocation"). `FindImage` also
  frees a resolved image with fewer levels than asked ("Image overlap resolve failed"), and no log has that warning.
  So `FindImage` cannot hand a 10-level T# a 1-level D32S8 image.
- **From the stencil redirect.** `TextureCache::FindDepthTarget` (texture_cache.cpp): when the depth target has a
  stencil address, the image whose `guest_address` equals it, whatever it is, gets `AssociateDepth(depth)`. Only
  when there is none does it make the 1x1 "format Undefined" placeholder that the `Guest image ... has no usable Vulkan
  format` lines show. `Rasterizer::BindTextures` (vk_rasterizer.cpp, both the memo path and the regular one) then
  replaces every texture binding of an associated image with the depth image (`GetAssociatedDepth`: "it's a stencil
  attachment. Redirect the access to the actual depth-stencil buffer"). The binding keeps its `desc`. `FindTexture`
  makes `image.FindView(desc.view_info)` on the depth image, and `Transit` gets `desc.view_info.range`. Those are the
  two warnings. This is upstream shadPS4's design.
- So the game samples a 10-level texture that starts at the stencil address of the 1920x1080 depth target, and the
  renderer gives it the depth target. A 10-level (or 3-level) T# cannot be a stencil read: a stencil plane has one
  level. The game memory at that address is shared over time. The `0x21c000` stencil planes are pool memory, and the
  depth images themselves are CPU-written at times. On the PS4 the T# reads whatever the game put there.
- **The view format is unchecked too.** The view is made in the T#'s format. `ImageView` turns it into the depth
  format only for R32/D32/R16 (depth aspect) or R8/S8 (stencil aspect). Any other format (RGBA16F, RGBA8, ...) gives
  a colour-format view of a D32S8 image, which is invalid Vulkan. Its texel size can differ from the image's
  4 bytes. 92736d8 made the levels valid, not the format.

## 3. Why only radv-xclipse slows down (inferred)

- The data: the same views are cheap on Turnip (Adreno 710/730/825) and the Mali-G720 driver. On radv-xclipse the GPU
  is busy ~780 ms a frame with ~1700 draws, and was 630-830 ms with 250-650 draws in the 1.0 cutscenes. That is a
  roughly fixed cost per frame, consistent with one pass or a few passes, not a per-draw cost.
- 92736d8 removed the out-of-range levels, and the cost stayed. So the levels were not the cause. What is left in the
  bad view: the depth image read **in the T#'s format**. With an 8-byte format (RGBA16F) over a 4-byte D32 surface,
  RADV's descriptor addresses about twice the surface (up to 16.6 MB over a ~11 MB D32S8 allocation), with the depth
  surface's swizzle and HTILE metadata. Reads past the allocation fault in the GPU's page tables. On the S26, the
  Xclipse kernel driver's fault handling would then cost hundreds of ms a frame (the 1.0 doc's lead, with the format,
  not the levels, as the overrun). Other drivers either clamp such reads or drop the faults cheaply.
- Not verified: the T#'s format and size are not in any log (the warnings print only the depth image), and there is
  no kernel log. A 780x360 RGBA16F texture is a candidate: the dev14 log has such images, half of the 1560x720
  render size, and a 780x360 chain has exactly 10 levels (a bloom/DOF-style downsample chain). It was not tied to
  the stencil address. Other things a broken view can cost on RADV (HTILE decompression on each read-after-write
  barrier, since the partial-range barriers skip the TBR read-after-read elision) are possible but would not explain
  the fixed cost per frame as well.

## 4. Which effect or pass (not identified)

- The depth target: a 1920x1080 D32S8 in a 1560x720 battle. That is a full-HD target, not the main scene (in the
  menus the only such target was the `ui\scene\scene_tex` scene texture, menu-resolution.md, and the 720p preset
  carries `--menu-res`).
- The 10-level texture: unknown. In two of the 0+3 cases the warning comes after a playable character's data loads
  (`actorParam/pl019`), and in one during an effect list's loads (`effect/xls/efl_PW021_00.eco`). That points to a
  character-tied event or attack effect, not a fixed post filter. Not verified.
- The next log names it. The new warning prints the texture (address, format, size, levels), the view and the depth
  target. `BB_GPU_PROFILE=2` (gpu-time.md) gives the pass that costs the 780 ms on the S26 with
  `B4S_STENCIL_CHECK=off`.

## 5. The fix: `B4S_STENCIL_CHECK`

`TextureCache::AssociatedDepthFor(image, view)` (texture_cache.{h,cpp}) replaces `GetAssociatedDepth` at the three
places that redirect a texture binding (vk_rasterizer.cpp: `TexturesBindableOnHelper`, the binding memo path and
the regular path of `BindTextures`):

- `strict` (default): redirect only when `base.level + levels <= depth levels`, `base.layer + layers <= depth layers`,
  and the view format is the depth image's own, or depth-compatible (R32/D32/R16) on an image with a depth aspect, or
  stencil-compatible (R8/S8) on one with a stencil aspect. A real stencil read (R8, 1 level, base 0) passes.
- `levels`: only the levels/layers part (the narrowest change; it covers every case in the logs).
- `0` / `off`: every binding redirected, as before.
- Refused: the binding samples the image the game's T# resolved to. Warning `Stencil read refused
  (B4S_STENCIL_CHECK=strict, levels/layers): texture 0x... (fmt, WxH, N levels) viewed as fmt levels 0+10 layers 0+1
  is at the stencil address of depth target 0x... (D32SfloatS8Uint, 1920x1080, 1 levels); sampled as itself
  (binding n)`. One line per texture/depth pair in a row, at most 8; `n` counts all refusals.

What changes for every GPU (verified by reading, not run): only bindings that already produced the clamp warnings
(`levels`), plus views that would have been invalid (`strict`). In 300 tester zips the first kind is the seven
sessions above. The second leaves no trace in old logs, so the warning line will show its reach. Those scenes now
sample the texture the game asked for, not its depth target, so they should look more like the PS4, not less. The
92736d8 view clamp and the barrier clamp stay, as guards.

Files needing the libmain rebuild: `runtime/gpu/shadps4/video_core/texture_cache/texture_cache.{h,cpp}`,
`runtime/gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp`. Syntax-checked with the NDK r28c clang and the
app build's flags (`-fsyntax-only`, both .cpp files: no errors).

## 6. For the tester now (dev14)

- dev14 has no switch that avoids this. The bad path is in the renderer, so the fix needs a new build.
- Take the leftover lines out of env.txt: keep `BB_FRAME_STATS=1` and drop `B4S_SELECT_MEMO=1` and
  `B4S_NDRAW_NATIVE=mesh`. They are not the cause (the 1.0 sessions had neither and the same slowdown), but they keep
  the next log clean.
- In that battle, the in-game menu and back is the only relief (the tester's own finding). Layar lebar off, or the
  phone's own driver (Driver GPU: Sistem) instead of radv-xclipse, might avoid it. Both are guesses: the first changes
  the render size and so the memory layout, and the second is untested on the S26.
- With the next build: replay the Yukimura/Naotora battle as before and send the log. If it is still slow, one more
  run with `B4S_STENCIL_CHECK=off` and `BB_GPU_PROFILE=2` in env.txt (an A/B test, and the pass that costs the time).

## 7. Reproduction plan (owner, Poco X6)

- `tools/phone/battle_bench.sh` cannot reach it. It drives the Free Battle route to Osaka (first stage, fixed
  presses), and the trigger is not tied to a stage anyway: m032 ran clean on two Adreno phones.
- The X6 (Turnip) would not slow down even when the trigger hits (Adreno 710/730/825 kept their frame rate). What it
  can check is the fix's effect on the trigger: play story chapters with `pl019`'s scenes (the 0+3 cutscenes on the
  Adreno 710 vivo and the S26) or the m032 battle. On dev14 look for `asked for levels`/`barrier for mips 0+`. On the
  new build look for `Stencil read refused` instead, with the picture unchanged or better there. `BB_IMAGE_WATCH=<the
  texture address from that line>` then traces that texture's uses.
- The real test is the S26 tester's next log: no 500-ms frames in m032 with the default, and (if they run it) the
  slowdown back with `B4S_STENCIL_CHECK=off`.

## 8. Open questions

- The T#'s format and size, and the effect that uses it. The new warning answers both.
- Whether radv-xclipse's cost is GPU page faults (needs a kernel log, `logcat -b kernel`, not readable on a stock S26
  without adb access) or something else in that view.
- `FindDepthTarget` associates the image at the stencil address even when the target has no stencil
  (`stencil_addr` is set from the register whatever the stencil format). `strict` refuses stencil-format reads of a
  depth image without a stencil aspect. Whether to stop associating there at all is left for later.
