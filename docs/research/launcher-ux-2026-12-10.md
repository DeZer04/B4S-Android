# Launcher UX overhaul, phase 1: audit, information architecture, mockups (2026-12-10, agent LAUNCHER-UX)

**Scope (owner's decision):** a full UI/UX overhaul of the launcher. Phase 1 only: this audit, the new information
architecture, the first-run flow, the per-GPU recommendation table, the gamepad/landscape spec, fonts and assets, and
a plan for phase 2. **No app code changed in this phase.** Mockups: one HTML file with three visual directions of a
"Basara theme" (black, blood red, gold), published separately by the coordinator.

**Phase 1b (§10):** the owner chose **direction B, "Zirah Emas"** (Lite = its gold variant) and wants the game's own
Sengoku Basara 4 Sumeragi art in the launcher, taken **only from the player's own game data at prepare time**.

**Sources:** the launcher code at `d90f06e` (`app/src/main/java/io/github/dezer04/b4s/`), `F:/log sumeragi/tester/_STATUS.txt`
(tester results up to 2026-12-10 14:31), `docs/release/malisx2-announce-2026-12-10.md`, `docs/research/launcher-relayout.md`.
No phone was used.

---

## 1. Audit

### 1.1 Screens today

| Screen | Class | What is on it | Who needs it |
|---|---|---|---|
| **Beranda** | `HomePage` (Lite: `LiteEdition`) | art header (the player's own `pic1.png` via `GameArt`, else a drawn backdrop), author line, **Main** (label follows `LauncherActivity.State`: Izinkan Akses File / Pilih File Game / Siapkan Game / Main / Lanjutkan Game), Main Ulang, status line, a 7-row Status block (File game, Driver GPU, Setelan disarankan, Preset grafis, RAM, Update, Versi), Kirim Log, Saweria. Lite: tips card (driver, suggested settings, close apps, 30 FPS) | everyone |
| **Pengaturan** | `SettingsMenu` + `SettingsPage` | 6 sections (Grafis, Performa, Kontrol, Driver GPU, Data game, Lanjutan), **about 60 rows** in total, most with 1-4 lines of description; choices open a `Sheet` | everyone, but most rows only matter to a few |
| **Driver GPU** (section) | `SettingsPage.driverRows`, `DriverManager` | driver choice sheet (Otomatis, Turnip bawaan, installed ones, Driver bawaan HP), Unduh driver (whitebelyash release list; Mali: `recommended()` only), Impor .zip, Hapus | everyone once; then rarely |
| **Data game** (section) | `GamePage`, `SaveManager`, `GameCacheSetting`, `ResetClean` | chosen .pkg rows, 7 buttons (pick .pkg / folder / DLC, change load mode, forget, delete extract), cache, Reset & Bersihkan, save backup/import/reset, Siapkan Ulang | first run; save management |
| **Tentang** | `AboutPage` | version, Cek Update, 12 credit rows, Yang baru, Panduan game, Lisensi, Kirim Log, Laporan Crash, Kode Sumber, Saweria | occasional |
| **Sheets** | `Sheet` | ~45 distinct dialogs: choices, confirmations, errors, the pre-play checks | everyone |
| **Text pages** | `TextPage` | Yang baru, Panduan game, release notes before an update | occasional |
| **Update** | `UpdateFlow` | check, notes, install permission, download, hand-over to the installer | everyone, rarely |

Pengaturan rows by section (from `SettingsPage`): Grafis 14 (Preset, Resolusi game [Kustom], Bayangan, Kualitas bayangan,
Layar lebar, Resolusi layar lebar, HUD minimal, Resolusi layar, Isi layar, Penajam GSR, Film latar menu, Kualitas tekstur,
Frame generation, Impor Lossless.dll), Performa 6, Kontrol 9, Driver GPU 4, Data game ~15, Lanjutan ~12.

### 1.2 Pain points, with examples

**P1. Options are too technical.**
- Descriptions are engineering notes. `Mode latensi rendah`: "Poco X6: delay 112 -> ~50 ms … Mali: hanya G720/G925 ke atas
  (6+ core)". `Bayangan`: "sekitar 120 draw per frame lebih sedikit di Osaka". `Kualitas bayangan`: "512²". The driver
  sheet's first line: "Otomatis (Turnip untuk Adreno 6xx/7xx; driver bawaan HP untuk Adreno 8xx dan GPU lain)".
- **Five settings decide the picture size and they interact:** Preset (render size), Resolusi game (Kustom only),
  Resolusi layar (surface: 720p/540p/1080p/HP/Sama dengan game), Layar lebar + Resolusi layar lebar, Isi layar. Two rows
  go dim with "Tidak berlaku" depending on the others (`fitChoice`, `wideTierChoice`). Testers got it wrong:
  Xiaomi Pad 6 chose Kustom without a patch (= 1080p render) and got 17 fps; G615/G720 testers on JimVulkan r10 chose
  "Resolusi layar HP" and lost the device (kbase 0x88) until 1.1 capped the Mali surface.
- **Three FPS settings interact:** Batas FPS, Mode 30 fps bawaan game, Turunkan FPS saat HP panas. Testers turned the
  game's 30 fps mode on and got slow motion (Infinix X6882 Lite, OPPO CPH2603, POCO F7 "slowmo pakai mode 30 fps").
- **env.txt is a normal row** (Lanjutan › Opsi Pengujian). Testers keep stale lines for days: the G615 tester's own
  `FRAG_SUBGROUP=on, TEX_MEM=high`; X6882's `B4S_BC_TRANSCODE=off`; Xiaomi 15's `B4S_BIG_THREADS=none` long after dev46
  made it useless. The only hint is a small amber line in the row it overrides.
- **"Setelan disarankan" exists but is hidden and partial.** `AppFiles.applyRecommended` sets preset, shadows, 30 FPS,
  latency, surface; it is one row of Beranda's status block (normal app) and does **not** include the driver. The driver
  advice lives elsewhere (`DriverManager.recommended`, `DeviceInfo.gpuProblem`, Lite's tips card) and is only forced on a
  Mali at Main time.
- **Driver names mean nothing to players:** TurnipZ, Turnip Gen8 V37/V39, JimVulkan r10, PanVK faux123 v1.1.9, soulexit,
  malisx2. On an Adreno, "Unduh driver" lists every zip of whitebelyash's releases. **`recommended()` does not know malisx2**
  (the best Mali-G57/G68 driver since 2026-12-10) and faux123 has no download link at all.
- Wrong drivers seen in the logs: Mainline Turnip on a Galaxy A56 (Xclipse 540, code 23), PanVK Bifrost r1 on a G720
  (no physical devices), soulexit on G52 (spiky models), Gen8 V39 on Adreno 825/829/830 (device lost, many times), the
  phone's own Mali driver (crash in `libGLES_mali.so` on X7 Pro, G925, klee). `LauncherActivity.play()` now carries four
  separate guard sheets for these; each was added after a tester hit it.
- **HUD minimal** (Lite default on) hid the objective: POCO F4 Lite tester "gerbang tidak bisa terbuka" (the gate opens
  after a commander falls; the hint was hidden). The row says what it hides, not what you lose.

**P2. Not comfortable in landscape or with a gamepad.**
- The launcher has **no gamepad handling**: only `PauseMenu` (in game), `Sheet` and `TextPage` read `KEYCODE_BUTTON_A/B`.
  Rows and buttons use `Ui.touchBox` (ripple only, no focused state); `Ui.focusBox` exists but only chips and slider
  steps use it, so D-pad focus in Pengaturan is invisible. No shoulder buttons for tabs, no hint of what A/B/X/Y do.
- Landscape exists (rail on the left, settings list beside rows) but rows keep their phone-width text blocks, and a
  `Sheet` is a centred dialog at 92 % width, max 520 dp: on a 360 dp-tall landscape phone a 7-option sheet scrolls inside a
  short window.

**P3. First run is long and unguided.** Today: Izinkan Akses File (system settings) → Pilih File Game (picker) → "File
dipilih" sheet → Siapkan Sekarang → "Cara memuat game" (read / extract) → progress → Main → notification permission
(sheet + system dialog) → GPU guards (Mali driver, Turnip-on-non-Adreno, `gpuProblem`) → memory notice → game. The driver
is chosen only when something is already wrong, and settings never. Failures in the logs, none caught before Main:

| Failure | Testers | Today |
|---|---|---|
| Base .pkg corrupt (size right, a block inflates to -1) | Xiaomi lake G52, Infinix X6739 G77, vivo I2218 + V2318 (SuperPSX copy), POCO F4 Lite | black screen or endless loading; since 1.1.0 a crash notice afterwards ("File game (.pkg) rusak", `CrashReport`) |
| Third-party "Lite" .pkg (9,496,952,832 bytes, dedup inside) | Redmi Note 13 Pro, lake, Redmi Note 9, PowerVR citrine | read mode: missing `game_common.arc`, black screen; extract mode works |
| .pkg moved after picking | itel P661N | `FileNotFoundException` at prepare |
| Incomplete folder (no `sce_module`, boot mismatch) | vivo I2218, POCO F4 | "gagal siap" |
| Phone driver only Vulkan 1.1 | itel P661N, Infinix X6815D, POCO F4 (Android 17) | message at start, after everything else |
| ARMv8.0 CPU (Snapdragon 680) | OPPO CPH2631 | SIGILL on the normal APK; a sheet at Main points to the ARMv8.0 APK |

**P4. It does not look attractive.** Flat `#1A1C23` cards, system sans (`sans-serif-medium`), Feather line icons, a crimson
accent; the same tokens as the sibling Utage port (`Ui.java`). Nothing says Sengoku; the only game identity is the
player's own `pic1.png` when it can be read.

---

## 2. New information architecture

Three tabs stay (Beranda · Pengaturan · Tentang). A full-screen **first-run wizard** comes before them until the game is
ready. Pengaturan gets two levels (**Dasar** default, **Lanjutan** one tap away) and a separate **Diagnostik** page.

**Beranda** (everyone): crest + wordmark, **Main**, three readiness chips (Game · Driver · Setelan, each green/amber and
tappable), the **Rekomendasi untuk HP ini** card while the applied settings differ from it (one tap: Terapkan), update
notice, low-RAM notice, Kirim Log (small). The 7-row status block goes (its rows become the chips and Tentang).

**Pengaturan › Dasar** (everyone; what changes the game you see):

| Row | Control | Saved as (unchanged keys) |
|---|---|---|
| Rekomendasi untuk HP ini (status + Terapkan) | banner | `preset`, `shadows`, `fps_lock`, `driver`, … via `applyRecommended` |
| Profil grafis | 6-step scale, "disarankan" mark (Lite: 4 steps) | `preset` |
| Resolusi | Otomatis / 720p / 1080p / 2K (slot for RES2K; high steps only on strong GPUs) | RES2K's key; Kustom's `patch` stays in Lanjutan |
| Bayangan | switch | `shadows` |
| Layar | Pas / Penuh / Lebar (one 3-way choice) | `fit_mode` + `widescreen` |
| Batas FPS | 20 / 30 / 40 / 60 (+ Kustom in Lanjutan) | `fps_lock` (+ `fps` mirror) |
| HUD minimal | switch, warns "petunjuk misi ikut tersembunyi" | `lite_hud` |
| Tombol sentuh, Gamepad | switch + "Atur" | `touch`, `TouchLayout.*` |
| Driver GPU | one row: in use + recommended mark → Driver page | `driver` |
| Data game & save | one row → Data game page | — |

**Pengaturan › Lanjutan** (players who tune): Kualitas bayangan, Resolusi layar (surface), Resolusi layar lebar,
Kustom preset's resolution patch, Penajam GSR, Film latar menu, Kualitas tekstur, Frame generation + Lossless.dll,
Mode 30 fps bawaan game (with the slow-motion warning in the row), Mode latensi rendah, Turunkan FPS saat panas, Overlay
performa, Peringatan memori, Batas FPS kustom, Kontrol details (opacity, size, haptics, camera swipe, swap ○/×), Cache
data game, Cheat, Orientasi launcher, Cek update otomatis, Lite tips switch.

**Diagnostik** (testers, on request of the developer; reached from the bottom of Lanjutan): Mode aman, Statistik
performa di log, env.txt editor (with a list of active lines and "Hapus semua"), Salin info perangkat, Laporan crash
terakhir, Reset & Bersihkan, Kirim Log. While env.txt has lines, Beranda shows an amber chip "env.txt aktif (n)" so a
stale line is visible.

**Tentang**: version + Cek Update, Yang baru, Panduan game, credits (collapsed to one "Kredit & lisensi" page), source,
Saweria.

Mapping of every current row: Grafis' 14 rows → 5 Dasar + 8 Lanjutan (+ "Impor Lossless.dll" inside Frame generation);
Performa → Batas FPS in Dasar, the rest Lanjutan; Kontrol → 2 Dasar, 7 Lanjutan; Driver GPU → own page; Data game → own
page; Lanjutan's cheat/orientation/update → Lanjutan, Mode aman/log/env.txt/statistics → Diagnostik.

---

## 3. First-run flow

Shown while `state() != READY` on a fresh install (new key `onboarded`); an upgrade whose state is already READY never
sees it. Each step can be left and resumed; Beranda's Main resumes it.

| Step | What the player sees | Checks (existing code) |
|---|---|---|
| **1. Cek HP** | GPU, RAM, Android, free space, one verdict line | `DeviceInfo.cpuSupported` (blocking on the normal APK: link to the ARMv8.0 APK), `systemVulkan`, `gpuName`, `ramMb`, free space |
| **2. Izin file** | why (`/sdcard/B4S`: save, log, driver), one button | `hasFileAccess` |
| **3. File game** | checklist: Game dasar CUSA01159 · Update 01.02 (wajib) · DLC (opsional); or "Pakai folder hasil ekstrak" | `GamePreparer.check` per file; folder: `BootFiles.status` |
| **4. Siapkan** | Baca langsung (default) / Ekstrak, then a progress bar; optional "Periksa isi file" | `gameBytes`, free space; new: block verify |
| **5. Driver GPU** | the recommendation card (§4), Unduh/Pakai inside the wizard, alternatives folded | `DriverManager.recommended` + new table |
| **6. Setelan** | recommended profile summary: Terapkan (default) / Atur sendiri | `applyRecommended` |
| **7. Siap** | notification permission (moved here from the first Main), RAM tip, **Main** | `askNotifications`, `memoryInfo` |

Errors, each with one action:

| Condition | Detection | Message (Indonesian, short) | Action |
|---|---|---|---|
| ARMv8.0 CPU, normal APK | `cpuSupported()` false | "APK ini butuh CPU ARMv8.2. HP ini perlu APK edisi ARMv8.0." | Buka halaman rilis |
| Phone driver Vulkan < 1.3 | `systemVulkan` | Adreno: "Driver HP hanya Vulkan 1.1; Turnip bawaan dipakai." Mali: "Wajib driver PanVK/malisx2" | continue / Unduh |
| PowerVR, unknown GPU | name | "Belum ada driver alternatif; game sangat berat di GPU ini (9 fps di tester)." | Tetap lanjut |
| Wrong file (not CUSA01159, DLC as base, update ≠ 01.02) | `check().problem`, role | "Ini DLC, bukan game dasar." | Pilih lagi |
| Update 01.02 missing | `update() == null` | "Update 01.02 wajib." | Pilih update |
| Third-party "Lite" .pkg | size 9,496,952,832 or b4s-dedup inside | "Paket ini bukan dump lengkap; hanya jalan dengan Ekstrak." | Ekstrak / pilih lain |
| Corrupt base .pkg | **new** verify pass (inflate every block; the reader already reports `inflates to -1`) | "File rusak di blok 422896 (±27,7 GB). Salin/unduh ulang." | Pilih lagi |
| File in cloud / not persistable | `takePersistableUriPermission` fails | "Pindahkan ke memori HP (Download)." | Pilih lagi |
| Low free space for Ekstrak | `getUsableSpace` | "Butuh 30,2 GB, tersedia 12,4 GB." | Baca langsung |
| .pkg moved later | size/open check in `play()` | "File .pkg tidak ditemukan." | Pilih file |

The verify pass reads the whole base (~30 GB): offer it as an option with a time estimate, and run it automatically after
a session ends with the `CrashReport` "rusak" verdict.

---

## 4. "Rekomendasi otomatis" table

One table in code (phase 2: `Recommendation.java`) feeds Beranda's card, the wizard, the Driver page and Lite's tips.
**M** = measured in tester logs (`_STATUS.txt`), **I** = inferred (same family, no B4S log). Preset/FPS are the normal
edition; Lite takes one step lighter (`AppFiles.litePreset`).

| GPU family | Driver (first choice; alternative) | Preset | FPS | Shadows | Notes | Evidence |
|---|---|---|---|---|---|---|
| Adreno 610-619 (SD 680, 720G/732G) | TurnipZ v0.5.0; Turnip bawaan | Super Ringan | 30 | off | SD 680/665 need the ARMv8.0 APK; framegen blocked | **M** CPH2631 TurnipZ 15 min median 30; X3 NFC 55 min median 29 |
| Adreno 620-629 | Otomatis (Turnip bawaan) | Super Ringan | 30 | off | | I |
| Adreno 630-729 (642L, 650, 710, 720) | 710/720: Otomatis; 642L/650: TurnipZ v0.5.0 | Ringan (720: Seimbang) | 30 | on | bundled Turnip lost the device after 6-30 min on 650/642L, mostly when hot | **M** X6, Redmi Note 13 Pro 51 min 30; F4 TurnipZ 44 min; vivo 7 Gen 3 Kualitas 30 |
| Adreno 730-739 (8 Gen 1, 8s Gen 3) | Mainline Turnip v32 / Otomatis | Seimbang | 30 | on | throttles to ~1 GHz; tell the player to cool the phone | **M** F4 GT 76 min |
| Adreno 740-750 | Otomatis | Kualitas | 30 | on | | I |
| Adreno 8xx (810-840) | Turnip Gen8 V37; phone driver (Qualcomm 891.11) | Kualitas (Tinggi on 830) | 30 (+framegen) | on | V39 lost the device on 825, 829, 830; V37 not 100 % on one F7 | **M** Xiaomi 15 V37 17 min 30, vivo 829 V37 30 |
| Mali-G31/G51/G52/G71/G72/G76 (Bifrost) | PanVK faux123 v1.1.9 (import); not malisx2 (Vulkan 1.1 there) | Ultra Ringan | 30 | off | **warn: too weak for battles (3-8 fps)**; never soulexit on G52 | **M** S10+ 3-5 fps, realme 6 3 fps, G52 MC2 7-13 |
| Mali-G57 / G68 / G77 / G78 (Valhall v9) | malisx2 0.7.0; faux123 v1.1.9 | G57 MC2: Super Ringan; G68/G77: Ringan | 30 | off | first session rebuilds shaders (slow-mo then normal) | **M** G57 X6853 20.6 vs 8.9 fps, glitch gone; G68 CPH2603 median 28; G77/G78 I |
| Mali-G610 / G615 / G710 (v10, v11) | G610: faux123 v1.1.9; G615: JimVulkan r10 (or faux123); malisx2 to try | Ringan | 30 (G610: 60 ok) | off | r10: surface ≤ 1080 lines | **M** G610 GT 20 Pro battle 47-50 at 60; G615 D7300 28-30; malisx2 I |
| Mali-G720 / G620 / G715 (v12, 6+ cores) | JimVulkan r10 or malisx2 0.7.0 | Seimbang | 30 | on | never the phone's Mali driver | **M** X7 Pro r10 and malisx2 30; X6891 30; G620/G715 I |
| Mali-G925 (Immortalis, D9500) | PanVK G925 v0.003 | Kualitas | 30 (60: ~46) | on | r10 lost the device in 12 s | **M** 63 min 30 fps |
| Any Mali on its own driver | — | — | — | — | crash at the first frame: block in the wizard | **M** X7 Pro, G925, klee |
| PowerVR (BXM-8-256) | phone driver (no alternative) | Ultra Ringan | 30 | off | **warn: 9 fps, GPU stalls, ANR** | **M** citrine, one session |
| Xclipse 960 | radv-xclipse v1.9.0 | Tinggi | 60 | on | | **M** S26 77 min battle 59.9 |
| Xclipse 540 and other Xclipse | radv-xclipse v1.9.0 (never Turnip) | Seimbang | 30 | on | Samsung driver: no BC, dark backgrounds | A56 system driver **M** (bad); radv I |
| Unknown | Otomatis | Ringan | 30 | off | "belum diuji, kirim log" | — |

Gaps in today's code this table closes: `DriverManager.recommended` lacks malisx2 and has no faux123 entry; Adreno 630-729
gets TurnipZ only on the 7xx list; PowerVR/Xclipse 540 get nothing; `applyRecommended` never sets the driver.

---

## 5. Gamepad and landscape spec

**Buttons (launcher only; `LauncherActivity.dispatchKeyEvent` → new `GamepadNav`):**

| Button | Action |
|---|---|
| D-pad / left stick | move focus (Android focus search; explicit `nextFocus*` where the geometry fails, e.g. rail ↔ rows) |
| ◀ ▶ on a choice row | change the value in place (cycle) without opening the sheet |
| A | activate / open the sheet |
| B | back: close sheet → leave Lanjutan → Beranda tab → nothing (never exits the app) |
| X | show/hide the row's long explanation (Dasar shows one line by default) |
| Y | Terapkan rekomendasi (on Beranda and Pengaturan); elsewhere nothing |
| L1 / R1 | previous / next tab (Beranda · Pengaturan · Tentang) |
| L2 / R2 | previous / next section inside Pengaturan |
| Start | Main (from any tab; opens Beranda first if the game is not ready) |
| Select | Dasar ↔ Lanjutan |

A **hint bar** (Ⓐ Pilih · Ⓑ Kembali · Ⓧ Info · L1/R1 Tab) appears at the bottom while the last input came from a gamepad
(`InputDevice.SOURCE_GAMEPAD`) and hides on the first touch. Keycodes, not labels, decide: on a Nintendo-layout pad the
south button is still A.

**Focus visuals:** every focusable view gets a focused state (extend `Ui.focusBox` to rows, nav items, buttons, chips,
sheet options): 2 dp ring in the theme's gold (Lite: white ring on gold), the row fill one step lighter, a short brush/
banner mark on the leading edge; never colour alone. Focus starts on **Main** (Beranda), on the first row when a section
opens, on the selected option in a sheet; each section remembers its last focused row. Touch leaves focus mode as Android
does.

**Focus order:** Beranda portrait: Main → Main Ulang → chips (left to right) → Rekomendasi → update → Kirim Log → tab
bar. Landscape: rail (top to bottom) → left column (Main, chips) → right column (cards). Pengaturan landscape: rail →
rows; ▶ from the rail enters the rows, ◀ from a row's first column returns.

**Landscape layouts** (landscape or width ≥ 600 dp): Beranda = left 45 % hero + Main + chips, right 55 % cards;
Pengaturan = section rail (~30 %) + rows; wizard = step list left, step content right; sheets become a **side panel**
(right, full height, ~45 % width) instead of a centred dialog; tablets cap content at 960 dp. Touch targets ≥ 48 dp,
text ≥ 12 sp, layouts tested at font scale 1.3.

---

## 6. Fonts and assets

Only SIL OFL 1.1 fonts, bundled in `res/font/` with their `OFL.txt`, **subset to Latin + the symbols we use** (› ✓ ○ × ≡ ·):
the CJK families are several MB per weight unsubset, ~40-90 KB as Latin subsets (pyftsubset).

| Use | Direction A "Tinta & Kuas" | Direction B "Zirah Emas" | Direction C "Panji Perang" |
|---|---|---|---|
| Display (titles, Main) | Yuji Boku (brush) | Shippori Mincho B1 ExtraBold | Dela Gothic One |
| Body | Zen Kaku Gothic New | M PLUS 2 | BIZ UDPGothic |
| Numbers | body face, tabular | body face, tabular | body face, tabular |

**Assets: no Capcom/game artwork, logos or character art** in the APK, repository or mockups. Original motifs only:
a B4S crest drawn for this project (a ring with three blades, kamon-like), ink brush strokes and an ensō (SVG → vector
drawables), seigaiha and kozane (armour-scale) patterns drawn in code, lacquer/gold gradients. Beranda may still show the
player's own `pic1.png` read at run time (`GameArt`), as today; the design must look complete without it.

**The app's logo (B4S, 2026-12-11, owner; agent LOGO).** The owner made the project's own logo: a gold and red kabuto with
a mitsudomoe crest on a flat deep red (`#4E080A`); B4S Lite's is the same kabuto with a "lite" banner on a dark brown
(`#342002`). Not game art: nothing in it is Capcom's.
- **Launcher icon** (each edition its own): an adaptive icon with the logo's own flat colour as the background, the emblem
  on a transparent foreground inside the 66 dp safe circle (horn tips and Lite's banner included, so circle, squircle and
  rounded-square masks leave it whole), and its silhouette as Android 13's themed (monochrome) layer.
- **In the launcher** (`Ui.emblem`, untinted): where the crest stood for the app itself: Beranda's hero without art (the
  gold-ringed medallion, 84 dp inside it), Tentang's header, the landscape rail's head. The crest stays the tinted stand-in
  for the game-art slots (the roster's tiles, the wizard's watermark).
- **Wordmark**: beside or under the emblem the app's name is set in the display face, "BASARA 4" large over "SUMERAGI"
  (Lite: "SUMERAGI LITE") spaced in gold (HomePage.wordmark), never the game's logo, which shows only as art decoded from
  the player's own files (§10.5, the Logo slot).
- They are the only raster images in the APK: `tools/app/make_icons.py` writes them (lossless WebP) from the owner's
  1254 px sources, kept outside the repository, and `tools/app/check_no_game_art.py` allows exactly those files, by path
  and sha256.

---

## 7. Phase 2 plan

**Files**

| File | Change |
|---|---|
| `Ui.java` | new tokens per theme (black, blood red, gold; Lite gold), typefaces from `res/font`, `focusBox` for every control, cut-corner/banner drawables |
| `res/font/*`, `NOTICE.md`, `assets/OFL-*.txt` | subset fonts + licences |
| `res/drawable/` | crest, brush strokes, ensō, pattern tiles |
| **new** `Recommendation.java` | §4 table; `forGpu(name)` → driver (with download), preset, FPS, shadows, warning, evidence |
| `DriverManager.recommended` | read from `Recommendation` (+ malisx2 0.7.0 entry, faux123 "import" entry) |
| `AppFiles.applyRecommended` / `recommendedApplied` | + driver; unchanged keys |
| **new** `FirstRunWizard.java`, `Prechecks.java` | §3; drives existing `pickPackages`, `prepare`, `download`, `applyRecommended` |
| `GamePreparer` / pkg reader | optional verify pass over every compressed block |
| `SettingsPage` → `SettingsBasic` (Dasar) + `SettingsPage` (Lanjutan) + **new** `DiagnosticsPage` | rows move as in §2; builders and keys reused |
| `HomePage`, `LiteEdition` | Beranda per §2; Lite tips merge into the Rekomendasi card |
| `SettingsMenu`, `LauncherActivity` | Dasar/Lanjutan switch, rail, `dispatchKeyEvent` → **new** `GamepadNav`, hint bar |
| `Sheet` | side panel in landscape; focus on the selected option |
| `AboutPage`, `TextPage`, `UpdateFlow` | restyle only |

**Keeping saved settings compatible:** no key is renamed or re-valued. `preset` stays the index into `PRESET_NAMES`
(display order stays `PRESET_ORDER`); `fps_lock`/`fps`, `display`, `widescreen`, `fit_mode`, `wide_tier`, `shadows`,
`shadow_size`, `tex_mem`, `driver`, `lite_hud`, `cheat_*`, `TouchLayout.*` keep their meaning. The 3-way "Layar" choice
writes the existing `fit_mode` + `widescreen`. New keys only: `onboarded`, `ui_level` (Dasar/Lanjutan),
`rec_dismissed_gpu`. The game process (`PauseMenu`, `GameActivity`) reads the same keys and needs no change.

**Risks**
- Weak phones (G52, 3.7 GB RAM) must not pay for the theme: static drawables, no blur, no looping animation, fonts subset.
- Focus traversal in nested `ScrollView`s: test every page with a pad (Poco X6 + Bluetooth pad; X7 Pro landscape).
- RES2K's "Resolusi" row is another agent's: the Dasar slot reads its API behind a null check; merge RES2K first.
- Recommendation table ages fast: keep the evidence column in code comments and in `device.txt` ("rec: … from table v1").
- Strings stay inline Indonesian (as now); no `strings.xml` migration in this overhaul.

**Order:** tokens + fonts → `Recommendation` → Beranda → Pengaturan Dasar/Lanjutan/Diagnostik → Driver page → wizard →
`GamepadNav` + landscape sheets → Lite gold pass → screenshots on X6 (Adreno) and X7 Pro (Mali), portrait and landscape,
touch and pad.

---

## 8. Mockups

One self-contained page (`mockups.html`, ~124 KB, inline CSS/SVG, Google Fonts only, all UI text in Indonesian),
generated by a script so it can be rebuilt (`gen.py` next to it in the session scratchpad). The same screens in each
direction, so only the style differs: Beranda portrait and landscape, wizard steps 3 (File game, with the missing-update
error), 5 (Driver GPU, malisx2 downloading) and 6 (Setelan), Pengaturan Dasar, Pengaturan Lanjutan, Driver GPU, and a
landscape gamepad-focus screen with the hint bar. Example phone: Mali-G57 MC2 (Helio G99), the largest tester group;
every fps figure in the mockups is from `_STATUS.txt`.

| Direction | Look | Strength | Weakness |
|---|---|---|---|
| **A, Tinta & Kuas** | ink brush on sumi black; B4S inside an ensō with a red crest seal; brush-stroke Main and selections; no boxes | calmest and most artistic | organic shapes are hard to keep consistent in long lists; focus is softer; the brush face is only legible at display sizes |
| **B, Zirah Emas** | lacquer panels, gold hairlines with corner brackets, kozane (armour-scale) band, gold-ringed crest, cut-corner red Main plate | closest to the brief; built from simple shape drawables; gold focus ring reads well | the richest look, so it needs restraint (gold only on edges and focus) |
| **C, Panji Perang** | nobori banners in the hero and as the landscape tab rail, flag-shaped Main, square blocks | clearest at a distance and with a pad; cheapest to draw | hardest and least premium; wide display face crowds portrait screens |

**Recommendation: B (Zirah Emas)**, with C's banner-shaped rail considered for landscape. B matches the brief word for
word (black, blood red, gold, serif), its pieces map to Android `GradientDrawable`/layer-lists without bitmaps, and its
Lite variant (gold primary, dark text) is shown in the mockups.

## 9. Questions for the owner before phase 2

1. Which direction: A, B or C (or B with C's landscape rail)? **Answered 2026-12-10: B (§10).**
2. Beranda art: keep showing the player's own `pic1.png` when it can be read, or always the original crest motif?
   **Answered: the game's own art, more of it, from the player's data only (§10).**
3. Dasar as the default for everyone, upgrades included, or only for new installs (upgrades keep today's full list)?
4. Keep the six preset names (Ultra Ringan … Tinggi) or rename the profile scale?
5. Wizard: offer the full .pkg integrity scan (minutes on 30 GB), and run it automatically after a "rusak" crash?
6. Recommendations on first run: apply after one tap (proposed) or automatically?
7. Driver downloads from third-party GitHub repos inside the wizard after a tap: OK? faux123 v1.1.9 has no public
   link: should the app keep "import" only, or may we host a copy (licence check needed)?
8. Gamepad: Start = Main from any tab, Select = Dasar/Lanjutan: OK?
9. env.txt: only in Diagnostik (proposed) or hidden further (e.g. tap the version 5 times)?
10. B4S Lite: keep HUD minimal on by default now that it hid an objective for a tester?

---

## 10. Phase 1b: direction B with the game's own art (owner's decision, 2026-12-10)

**Decision.** Direction B "Zirah Emas" (the owner first named C, then changed to B); B4S Lite is B's gold variant.
The launcher shows real **Sengoku Basara 4 Sumeragi** art, taken only from the player's own CUSA01159 data at prepare
time, with an original fallback for every slot. Mockups (session scratchpad, `launcher-ux/`): `mockups-b.html`
(publishable: every art slot is a labelled placeholder, no game pixels) and `local-preview-b.html` (local only: the
same screens with art decoded from the owner's dump into `local-art/`; never committed, never published). Both are
generated by `gen_b.py`; the decoded art by `tools/extract_local.py`.

### 10.1 The legal line

- **Nothing from the game** in the APK, in git (code, tests, docs, screenshots) or in anything published (mockups,
  release notes, issues, community images).
- Art is decoded **on the phone from the player's own files** (base .pkg, extracted folder) into app-private storage
  (`getFilesDir()/art`; the manifest already has `allowBackup="false"`), never to `/sdcard`, never into "Kirim Log".
- It is deleted with the game data (Reset & Bersihkan, forgetting the game source) and made again when the source
  changes. This extends what `GameArt` already does for `pic1.png`/`icon0.png` (`files/pkg`).
- Decoder tests use synthetic blocks built in the test; an optional test against a local dump path is skipped when
  the path is absent (CI never has it).

### 10.2 Art inventory

Read only, on the owner's PC copy `F:/PS4/CUSA01159/uroot` (base v1.00 merged with 01.02). The update
(`CUSA01159-patch-v1.02/uroot`) holds only `eboot.bin`, `sce_discmap*.plt` and `sce_sys/about/right.sprx`, and
`CUSA01159-base-v1.00` only `eboot.bin`: **every asset below is the base game's own CUSA01159 data**, so all of it is
Sumeragi's. "Sumeragi-only" marks art that plain Basara 4 does not have (the 皇 mark, the new warlords Ashikaga
Yoshiteru, Kyogoku Maria and Sen no Rikyu, the throne scene).

| # | Asset | Path in the dump | Container → pixels | Size (stored → raw) | Sumeragi | Use | Phone decode (estimate) |
|---|---|---|---|---|---|---|---|
| 1 | Key art: Date Masamune vs Ashikaga Yoshiteru | `sce_sys/pic1.png` | PNG in the .pkg entry table (outside the PFS) | 1920×1080 RGB, 3.3 MB | **Sumeragi-only** (Yoshiteru) | Beranda hero | `BitmapFactory`, inSampleSize 2: ~60-120 ms (already done by `GameArt`) |
| 2 | Title background: zodiac wheel, light burst, logo | `sce_sys/pic0.png` | PNG, same place | 1920×1080, 3.0 MB | yes | wizard steps 4-7 | same |
| 3 | Cover: key art + logo | `sce_sys/icon0.png` | PNG | 512², 0.53 MB | yes | app tile, Tentang | ~10 ms (already used) |
| 4 | Logo "戦国BASARA4" | `nativePS4/rom/ui/title.arc` › `ui\tex\jpn\title\title_000_ID_HQ_ps4` | ARC v7 (zlib) → TEX v0x9D, fmt 0x2A "BC3-ID", PS4 micro-tiled | 2048×1024 (logo 1980×784 + a touchpad/© line to crop); 602 KB → 2 MiB | base-game file; the mark is shared with the Basara 4 family | hero logo, part 1 | ~50-100 ms |
| 5 | "SUMERAGI" + 皇 | title.arc › `title_005_ID_HQ_ps4` | same | 1024²; 141 KB → 1 MiB | **Sumeragi-only** | hero logo, part 2 | ~25-50 ms |
| 6 | Zodiac wheel of the title screen | title.arc › `title_007_MM_NOMIP_ps4` | TEX fmt 0x19 = BC4 mask | 1024²; 288 KB → 512 KiB | yes | gold ornament (optional) | ~15-30 ms |
| 7 | Title-menu ornaments: flares, Japan map, fans, rings, byōbu | title.arc › `title_001`, `_008` … `_012` | BC3-ID | 1024²-2048² | yes | optional textures | 25-100 ms each |
| 8 | Full-body character-select art ×40 | `rom/ui/charSelTex.arc` (27.5 MB) › `ui\tex\jpn\charasele_02\charasele_02_00…41_ID_HQ_ps4` | BC3-ID | 2048² each; 354 KB-1.27 MB → 4 MiB | yes: the Sumeragi roster, incl. Yoshiteru (38), Kyogoku Maria (39), Sen no Rikyu (41) | featured warlord (wizard step 6, later a roster page) | ~100-200 ms each; all 40 ≈ 4-8 s |
| 9 | Face portraits ×40 | `rom/ui/config.arc` (9.4 MB; also in battle_prepare/pause/total_result) › `list_face_000…041_ID_HQ_ps4` | BC3-ID | 512² (top half colour, bottom half greyscale); 74-183 KB → 256 KiB | yes | roster strip | ~8-15 ms each; all 40 ≈ 0.5 s |
| 10 | Roster face atlas | title.arc › `charasele_00_00_ID_HQ_ps4` | BC3-ID | 2048²; 1.33 MB | yes | alternative to #9 | ~100 ms |
| 11 | Brush-calligraphy name cards ×40 (name + epithet) | `rom/ui/gallery_his.arc` (69 MB) › `evp000…041_000_ID_HQ_ps4` | BC3-ID | 512×1024; 131-213 KB | yes | optional caption for the featured warlord | ~20-30 ms each |
| 12 | Vertical name labels ×40 | title.arc › `charasele_01_00…41_ID_HQ_ps4` | BC3-ID | 256×1024; ~45 KB | yes | optional | ~10 ms |
| 13 | Menu background movies | `nativePS4/movie/fr-bg_00.mp4` (clan crests), `cs-bg_00.mp4` (Yoshiteru on the throne), `gl-bg_00.mp4` (ink smoke) | MP4, H.264 1920×1080, 15 s | 19-21 MB each | yes; cs-bg is **Sumeragi-only** | header bands of Pengaturan / Driver GPU | `MediaMetadataRetriever.getFrameAtTime`: ~100-300 ms per frame (hardware decoder) |

Indices 026 and 040 are absent in every per-character set: 40 warlords, 000-041.

Not used: textures carrying Japanese text (`title_002/003` menu labels and most of `ui\tex\jpn`), wrong for an
Indonesian UI; 3D menu models (`ui\mod\mode\*`); the 180+ stage and history thumbnails (`hi_stage*`,
`nenpyo_stage*`), a possible "galeri" later.

PC timing (Python/numpy, throwaway script, owner's PC): inflate 1-8 ms per entry; detile + BC3 + YCbCr 26 ms at
512², 106 ms at 1024², 470 ms at 2048². The phone column is an **estimate** for plain Java loops on a Cortex-A78
(two to three times slower on A55-only phones); nothing was measured on a phone.

### 10.3 Formats (verified by decoding the owner's copy)

- **ARC v7**: `"ARC\0"`, u16 version 7, u16 entry count, then 80-byte entries {name[64], u32 type hash, u32 stored
  size, u32 raw size (low 29 bits) + flags, u32 offset}; each entry is one zlib stream. Textures have type hash
  `0x241F5DEB`. The same reader exists in `tools/bbprobe/make_patches.py` (`gui_instance_names`) and
  `tools/shader/spk_pack.py`.
- **TEX v0x9D**: `"TEX\0"`, then three u32: (a) version 12 bits, flags 12, shift 4, dimension 4; (b) mip count 6 bits,
  width 13, height 13; (c) texture count 8 bits, format 8, depth 13. One mip: the pixels start at 0x18; several: one
  u64 offset per mip first.
- **Format 0x2A "BC3-ID"** (every `_ID_HQ` UI texture): BC3 blocks whose channels are **luma in A, Cr in R, Cb in B
  (BT.601, centred on 128), alpha in G**: R = Y + 1.402 Cr, G = Y − 0.344 Cb − 0.714 Cr, B = Y + 1.772 Cb. Checked
  against `icon0.png`: the decoded logo has its colours (blue BASARA, gold laurel, red 4, gold SUMERAGI/皇).
- The BC3 colour block must be decoded **always in 4-colour mode** (the D3D/GNM rule). A BC1-style decoder (Pillow's)
  switches to 3 colours + black when c0 ≤ c1; after the YCbCr step those pixels turn into green specks.
- **Format 0x19** (`_MM_` textures): BC4, one channel (masks).
- **Tiling**: PS4 1D-thin micro-tiling: blocks in 8×8 tiles in Morton (Z) order, tiles row-major; the same for the
  8- and 16-byte blocks seen here, no macro-tiling.
- The renderer's own BC decode/transcode and detiler (`runtime/gpu`, Vulkan compute) work on GPU images inside the
  game process; the launcher should not load them. A small Java decoder (~250 lines) is simpler and testable on the
  JVM. `PkgFileSystem.read(node, pos, …)` already gives positional reads inside the .pkg.

### 10.4 Pipeline: extract at prepare time, store, show, fall back

**When**
- **As soon as the base .pkg is picked** (wizard step 3): `sce_sys/pic0.png`, `pic1.png`, `icon0.png` from the .pkg's
  entry table, outside the PFS (cheap; `checkPicked` already reads `icon0.png` there).
- **At the end of "Siapkan"** (step 4), a last stage "Menyiapkan gambar", budget ≤ 3 s on a mid phone: the logo (#4 +
  #5 composed), the 40 faces (#9), one featured full-body art (#8), the menu movie frames (#13). It never fails the
  preparation: an error writes one line to `prepare.log` and the slot keeps its fallback.
- **Lazily**, one per launcher start on a background thread: the other full-body arts, so the featured warlord can
  change.
- **B4S Lite**: #1-#5 and #9 only (no 2048² art, no movie frames): a short preparation on weak phones.

**Where**: `files/art/` (app-private), WebP: lossy q85 for opaque art, with alpha for the logo; key art 1280×720, logo
≤ 900 px wide, faces 256×128, full-body ≤ 720 px, frames 1280×720. About 2 MB (Lite about 0.8 MB); with all 40
full-body arts about 5 MB. `files/art/manifest.json` holds the source signature (`GameSource.signature()`, or the
folder path and sizes), the extractor version, the files made and each slot's scrim value (below). A mismatch means
extract again; a missing file means the fallback.

**How**
- Input: read mode → `PkgFileSystem.read(node, pos, …)` on `nativePS4/rom/ui/*.arc`: the TOC (8 + 80×n bytes), then
  only the entries needed (1-6 MB per archive, not the 9-69 MB archives); extract or folder mode → `RandomAccessFile`.
- One texture at a time. A 2048² texture is halved while decoding (2×2 average per block row), so the peak is ~4 MB of
  pixels instead of 16 MB.
- The logo is composed with fixed rectangles (title_000 crop 4,0-1984,784; from title_005 SUMERAGI 56,9-966,119 and
  皇 14,134-531,652, placed as on the cover). Exact title-screen placement could come later from the rGUI file
  `ui\gui\title\title_ps4` in the same archive.
- Each entry's name, header (format, size) and raw size are checked against v1.02's; anything else → fallback.
- Movie frames: `MediaMetadataRetriever` on the file (folder or extract mode), or on a `MediaDataSource` over
  `PkgFileSystem` (read mode).
- Data made from our own dedup Lite folder (`lite2`): the big UI archives live in `b4s-dedup` packs and the Java side
  has no dedup reader (only the runtime's C code); the `sce_sys` pictures work, the rest falls back unless a small
  Java dedup reader is added. The third-party "Lite" .pkg (dedup inside, read mode) has the same gap; the game itself
  does not run from it either.

**Fallback**: every slot has a drawn fallback (crest, kozane band, lacquer gradient) and no layout depends on art being
present. Text is never placed straight on art.

### 10.5 Art slots in direction B

| Slot | Screens | Art | Readability | Fallback |
|---|---|---|---|---|
| Hero | Beranda portrait (268 dp tall), landscape left panel | #1 key art, cover-cropped at 50 % 28 % | gradient scrim: 45 % at the top edge, clear at 20-42 %, 78 % at 76 %, solid at the bottom; Main and chips sit below the hero (portrait) or on ≥ 90 % scrim (landscape); no frame around the hero (§10.8), red kozane lace as the edge | emblem medallion + kozane band (phase 1 B hero; the owner's logo since 2026-12-11, §6) |
| Logo | on the hero | #4 + #5 composed, drop shadow | the logo is the only thing on the bright part | "BASARA 4" over "SUMERAGI" (Lite: "SUMERAGI LITE") in Shippori Mincho (2026-12-11; was "B4S" + "Sengoku Basara 4 Sumeragi") |
| Roster strip | Beranda (portrait under the chips; landscape right column) | 6-7 faces (#9) in cut-corner gold frames; Yoshiteru, Kyogoku Maria and Sen no Rikyu tagged BARU; "40 ›" for a later roster page | labels outside the tiles | crest tiles + "muncul setelah disiapkan" |
| Wizard background | steps 4-7 | step 5: #2 pic0; step 6: #8 featured warlord, right-aligned | left-to-right scrim 94 % → 35 %, bottom fade to the page | kozane + crest watermark; step 3 always uses it (no data yet) |
| Header band | Pengaturan (Dasar, Lanjutan), Driver GPU, the gamepad focus rail | #13 frames: cs-bg (Pengaturan), fr-bg (Driver, rail) | 92 % → 35 % left to right + bottom fade; serif title with a text shadow; rows always on solid lacquer panels | red lacquer gradient |
| Ornament (optional) | Tentang, loading | #6 zodiac wheel tinted gold | decorative only | none |

**Contrast rule in code**: after extraction, sample the art's luminance under each text box of the slot and raise the
scrim alpha until the text reaches 4.5:1; store the value per slot in the manifest. The gamepad focus ring (gold,
2 dp + glow) is drawn on solid panels only, never on art.

### 10.6 Phase 2 plan for B with art

On top of §7 (B's tokens, fonts, IA, wizard, gamepad):

| File | Change |
|---|---|
| **new** `art/ArtExtractor.java` | ARC TOC + TEX header, Morton detile, BC3 (4-colour) and BC4 decode, YCbCr → ARGB, block-level downscale, logo composition, WebP out, manifest |
| **new** `art/ArtStore.java` | slot → `Bitmap` or null (= fallback), manifest and signature check, scrim values, delete |
| `GamePreparer`, `LauncherActivity.run` | the "Menyiapkan gambar" stage after a successful preparation; `pic0.png` added to `SMALL_FILES` |
| `LauncherActivity.checkPicked` | `pic0.png`/`pic1.png` copied next to `icon0.png` when the base .pkg is picked |
| `GameArt` | folded into `ArtStore` (the `files/pkg` copies stay readable for compatibility) |
| `HomePage`, `LiteEdition`, `SettingsMenu`, wizard | the slots of §10.5 |
| `ResetClean`, `clearPackages`, `forgetGameFolder` | delete `files/art` |
| JVM tests | synthetic BC3/BC4 blocks (both endpoint orders), detile order, YCbCr; an optional test against a local dump (`B4S_TEST_DUMP`, skipped when unset) |

**Effort**: extractor + store + tests about 2 days; the slots in B's screens about 2 days on top of §7's restyle.

**Order**: §7 tokens and fonts → `ArtExtractor` + tests → `ArtStore` + prepare stage → Beranda hero, logo and roster →
wizard backgrounds → header bands → Lite subset → check on X6 (Adreno) and X7 Pro (Mali): extraction time, memory
peak, portrait and landscape.

**Risks**
- Memory on 3-4 GB phones: one texture at a time, halved while decoding, off the UI thread, stop on `onTrimMemory`.
- Preparation time on G52/G57-class phones (A55 cores): 3 s budget, the rest lazy, Lite subset.
- Other dumps (another region or version, fan "Indo/English" updates replacing UI textures): names, headers and raw
  sizes are checked; anything unexpected → fallback. The only text-bearing texture used is the logo.
- Readability on very bright key art: the measured scrim (§10.5) and the solid panels.
- The legal line breaking by accident: decoded files only under `files/art`; a CI check that no raster image enters
  `app/src/main/res` or `assets` outside an allowlist (launcher icon, vectors).

### 10.7 Questions for the owner (phase 1b)

1. Roster strip: a tap opens a roster page (40 warlords, full-body art, brush names) in phase 2, or decoration only?
2. Featured warlord (wizard step 6, later Tentang): random per start, a fixed one (Ashikaga Yoshiteru), or the
   player's last character (needs reading the save, not done today)?
3. Header bands from the menu movies (cs-bg, fr-bg), or stills only (pic0/pic1, character art)?
4. Lite: skip full-body art and movie frames (proposed), or the same set as the normal edition?
5. Our own dedup Lite folder: accept the fallback for the archive art, or add a Java reader for `b4s-dedup` packs?
6. Logo: our composition of title_000 + title_005 (as in the mockups), or the exact title-screen layout read from the
   rGUI file (more work)?
7. A switch "Gambar dari game" (on by default) for players who want the plain theme or a shorter preparation?

### 10.8 Design rules for phase 2 (owner's feedback on B, 2026-12-10)

- **No outlines on panels and lists.** Cards, setting rows, status chips, check rows, device rows, driver rows, the
  recommendation bar and warning lines are told apart by **fill and spacing only**: the lacquer fill (`#1C1618` →
  `#151113` on the `#0C0A0B` page; the recommendation bar and warning lines keep their green/amber tint) and the gap
  between them (9 dp in the mockups). No 1 dp border and no gold corner brackets on any of them.
- **The art panels have no frame either:** the Beranda hero has no gold frame (only the kozane lace at its lower edge),
  and the landscape art panel has no border.
- **Kept:** buttons (the red Main plate's inner gold line too), tags and badges (BARU, LITE, Disarankan), segment
  controls, and the gamepad focus ring. Focus is a state, not decoration: 2 dp gold ring (Lite: white on gold) plus the
  lighter fill (§5), drawn only on the focused view.
- **In code:** panel and row backgrounds are fill-only `GradientDrawable`s (`Ui.box(c, fill, 0, radius)`, no
  `setStroke`); `Ui.card` and the row builders lose their `BORDER` stroke; `Ui.focusBox` keeps the ring for the focused
  state only. The B4S Lite gold variant follows the same rule.
- This replaces phase 1 B's "gold hairlines with corner brackets" (§8). `mockups-b.html` and `local-preview-b.html`
  show it, and `gen_b.py` produces it on regeneration.
