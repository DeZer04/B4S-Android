# Isi layar (fit / stretch) and the off-centre "Sama dengan game" picture, 2026-12-09

Branch `fit-stretch` from e21e6c6 (1.1.0 + the BGM fix). Java only: no native change, the staged libmain.so of
e21e6c6 is packaged as it is.

## The two requests

1. The owner: the picture does not fill a 20:9 phone. The game keeps 16:9 with black bars at the sides. "Layar lebar"
   (widescreen, experimental) already fills the screen without stretching (a wider render, more GPU). A plain
   stretch was asked for besides it.
2. The owner, B4S Lite 1.1.0 on the POCO X6 (2712x1220, panel natively 1220x2712): the picture sits in a corner
   ("mojok, tidak berada di tengah"). Resolusi layar "Sama dengan game", surface 640x360
   (build/phone-logs/20261209-lite112-A-full/game.log: `Android surface ready (640x360, generation 1)`, then a
   `configuration changed` to 2712x1220 ROTATION_90; every present VK_SUBOPTIMAL_KHR for the transform only).

## What changed

- **Pengaturan › Grafis › Gambar › Isi layar** (both editions, under Resolusi layar): `Pas (bar hitam)` (default)
  or `Regang penuh`. Prefs key `fit_mode` (0/1). env.txt `B4S_FIT=stretch|fit` (also regang/pas/bars/1/0) wins, as
  B4S_DISPLAY does. The row is dimmed with the reason while Layar lebar is in force (AppFiles.wideSize not null: the
  frame has the screen's shape already) and on a screen no wider than 16:9 (the test Layar lebar uses,
  AppFiles.widerThan16x9). A change asks to close a game running in the background, as the other start-time rows do.
- **The SurfaceView always fills the window** (RelativeLayout MATCH_PARENT, as SDL and every other display mode had
  it). Only the buffer's fixed size differs (GameActivity.surfaceSize):
  - Pas: a buffer of the **screen's shape**. The presenter's letterbox (vk_presenter.cpp FitImage, black bars
    cleared) centres the frame inside it and the compositor scales the whole buffer evenly.
  - Regang penuh: a buffer of the **frame's own shape** (16:9; the 480p and 270p presets are 860x480 and 500x280),
    width a multiple of 16, at most the chosen lines. The frame fills it (at most one line of rounding) and the
    compositor stretches it to the screen.
- **"Sama dengan game" no longer sizes the view.** Before: buffer = game size, view = the game's shape, centred with
  `CENTER_IN_PARENT` (the only layout in the app that depended on the window's size and position). Now (Pas): view
  = window, buffer = the game's frame in the screen's shape at the game's height, the presenter's blit stays 1:1
  (X6: 640x360 frame at x=80 in an 800x360 buffer). A frame within 1 % of the screen's shape (Layar lebar) keeps its
  own size (no bars to clear). On a Mali with the guard on, the widened width is rounded up to a multiple of 16.
- **Mali rule kept exactly** (docs/research/mali-0x88-*.md): maliFixedSurface is unchanged (never the screen's own
  size unless B4S_MALI_SURFACE=native or the G925 driver; at most 1080 lines; width a multiple of 16). Regang on a
  Mali uses those lines too (1920x1080). The renderer's backstop (b4s_mali_surface.h) leaves every size here alone
  (all at most 1080 lines on a guarded Mali).
- **Logs.** game.log's device line: `surface: <Resolusi layar> (<WxH> on a <LxS> screen, ..., Pas|Regang penuh ...,
  view the whole window)<Mali note>; fit: bars (Pas)|stretch (Regang penuh)[ from env.txt B4S_FIT][, stretch chosen
  but off: ...]`. logcat: `display resolution <same text>`. game.log, at every layout change of the view after the
  log opened (the rotation from a portrait launcher, a configuration change): `B4S UI: surface view at X,Y WxH in a
  WxH window; <same text>`. device.txt (Kirim Log / Salin Info Perangkat): `display: <Resolusi layar>; fit: ...`.
- Changelog: yang-baru.txt 1.1.1, one Diperbaiki line (centring) and one Ditambah line (Isi layar).
- Not done: a live switch in the in-game ≡ menu. Switching the buffer's size while playing means a surfaceChanged and
  a swapchain recreation mid-game (fragile on the Mali drivers this port already works around); the menu has no
  display rows today. The setting applies at the next start.

## Sizes (buffer = setFixedSize; "window" = no fixed size, the screen's own)

Frame 640x360 (Super Ringan, B4S Lite's default) unless said. Regang with an 860x480 frame (Ringan) in brackets.

| Resolusi layar | POCO X6 2712x1220 (Adreno 710) | POCO X7 Pro 2712x1220 (Mali-G720, JimVulkan r10) | 2400x1080 phone (Adreno) |
|---|---|---|---|
| Sama dengan game, Pas | 800x360 (was 640x360 in a centred 2169x1220 view); 860x480 -> 1066x480 | 800x360; 860x480 -> 1072x480 | 800x360; 860x480 -> 1066x480 |
| Sama dengan game, Regang | 640x360 (860x480) | 640x360 (860x480) | 640x360 (860x480) |
| Resolusi layar HP, Pas | window (2712x1220) | 2400x1080 (Mali rule) | window (2400x1080) |
| Resolusi layar HP, Regang | 2160x1215 (2176x1215) | 1920x1080 (1920x1072) | 1920x1080 (1920x1072) |
| 540p, Pas / Regang | 1200x540 / 960x540 (960x536) | same | 1200x540 / 960x540 (960x536) |
| 720p, Pas / Regang | 1600x720 / 1280x720 (1280x714) | same | 1600x720 / 1280x720 (1280x714) |
| 1080p, Pas / Regang | 2400x1080 / 1920x1080 (1920x1072) | 2400x1080 / 1920x1080 | window / 1920x1080 (1920x1072) |

With Layar lebar in force (X6, Ringan: 1060x480) Isi layar does not apply: Sama dengan game is 1060x480 (within
1 % of the screen's shape), the other modes as before. The X6's 1080p was 2400x1080 before too (1080 lines are
under 95 % of 1220). A 2400x1080 Mali has the same rows as the X7 Pro except the screen's own size is 2400x1080.

Every view is the whole window (2712x1220 or 2400x1080 in landscape).

## The off-centre picture: what was checked

1. **The centred view (applyDisplayResolution, game size).** Computed once in onCreate from getRealMetrics' long and
   short sides, so the size does not depend on the orientation at that moment (2169x1220 either way); the
   `CENTER_IN_PARENT` rule is applied at every layout pass, so in theory the rotation re-centres it (portrait: clamped
   to 1220x1220 at y=746; landscape: 2169x1220 at x=271). Nothing else in the app or SDL changes mSurface's layout
   params. But it was the only display mode whose SurfaceView is not at 0,0 with the window's size: its picture's
   place on the screen rests on SurfaceView moving its layer after the layout (the RenderThread position listener)
   through the portrait-to-landscape start the X6 log shows, and SDL's fullscreen wait also tested
   `realMetrics == mSurface size`, false for it. No code path that puts it in a corner was proven from the code; the
   fix removes the dependency instead: the view is always the window, the centring is in the buffer (the presenter).
2. **A swapchain extent that differs from the fixed size.** The renderer takes `currentExtent` (Android's loader
   reports the buffer size as is for an IDENTITY preTransform; the X6 log: the swapchain kept, only SUBOPTIMAL for
   the transform) and recreates on any window size change (vk_presenter.cpp, `window.GetWidth() !=
   swapchain.GetWidth()`). setFixedSize runs in onCreate before the surface exists, so the first swapchain already
   has the fixed size; no stale extent in the X6 log (no second surfaceChanged). Android's Vulkan swapchain asks for
   SCALE_TO_WINDOW (AOSP swapchain.cpp; the Mali backstop's comment relies on it too), so even a mismatched buffer
   would be scaled, not shown 1:1 in a corner. Nothing to fix.
3. **The presenter's FitImage / blit.** FitImage centres (offset = half the spare width/height) and the blit, GSR
   and frame generation paths all use that rectangle; the bars are cleared black. Pas at the game's size now uses
   that path with bars at 1:1 (the 720p/540p/1080p modes always used it with bars and scaling). Nothing to fix.

## Phone test (the owner's phones)

POCO X6 (B4S Lite, Super Ringan, Sama dengan game), launcher in **portrait** (the owner's case), then landscape:
- Pas: picture centred, equal black bars left and right (about 271 px each). game.log device line: `surface: Sama
  dengan game (tercepat) (800x360 on a 2712x1220 screen, the game's 640x360, Pas: 16:9 in the middle with black
  bars, view the whole window); fit: bars (Pas)`. After the rotation: `B4S UI: surface view at 0,0 2712x1220 in a
  2712x1220 window; ...`. A screenshot shows the bars the same width on both sides.
- Regang penuh: no bars, the picture a little wider (circles slightly oval, about 25 % wider on 20:9). Device line
  `640x360 on a 2712x1220 screen, the game's 640x360, Regang penuh: stretched to the whole screen`; `fit: stretch
  (Regang penuh)`. Same with env.txt `B4S_FIT=stretch` and the setting on Pas (`from env.txt B4S_FIT`).
- Regang with Resolusi layar HP (normal edition): 2160x1215; 720p: 1280x720.
- Touch: the on-screen buttons and the camera swipe zone where they were (they are a full-window view of their own
  and never read the surface's size); ≡ MENU, pause, back to the launcher and in again.
- Layar lebar on: the Isi layar row dimmed, "Tidak berlaku"; the game as with Layar lebar before.
- Performance (Sama dengan game, Pas vs 1.1.0): expected the same fps; the presenter now clears an 800x360 image
  before its 1:1 blit (BB_GPU_PROFILE=1: the display pass should stay well under 0.1 ms).

POCO X7 Pro (Mali-G720, JimVulkan r10): Resolusi layar HP Regang: `1920x1080` in the device line with the Mali note;
a session of battle and a pull of the notification shade without kbase 0x88. Sama dengan game Pas: 800x360 (Super
Ringan) or 1072x480 (Ringan).
