# Launcher re-layout like the Utage launcher (2026-12-06, agent LAYOUT, offline)

**Goal:** the start screen laid out like the owner's other launcher (U3Wii-Android, SB3Utage): a home page with
the game's art and a big Main button, settings grouped by section with sheets, and an About page. First pass:
the core features only; nothing the old launcher did is dropped, and every setting keeps its stored key.

**Status:** built into `0.1.3-layout` (build 43), `build/apk-test/b4s-0.1.3-layout.apk`. Compiled and packaged
here; **not run on a phone yet** (no adb in this pass), so every layout statement below is from the code, not
from a screenshot.

## 1. The three pages

The old screen was a hero card (icon, title, Main) with three tabs under it: Game, Pengaturan, Tentang. Now
there are three pages: a pill bar at the top in portrait (Beranda · Pengaturan · Tentang, with icons), a rail on
the left in landscape. The pages keep their views and only lay them out again when the phone turns, as Utage's
launcher does (a preparation's sheet carries on).

| Page | Class | What is on it |
|---|---|---|
| **Beranda** | `HomePage` (new) | the game's art as a 16:9 header (icon and title over it), "Port Android oleh DeZer04", **Main** (its icon and label follow the state: choose files / prepare / play / continue), **Main Ulang** while a game runs in the background, the one-line state, a **Status** block, "Ada masalah? Kirim Log" |
| **Pengaturan** | `SettingsMenu` (new frame) + `SettingsPage` (the rows) | six sections with icons: a 3x2 grid in portrait (the rows under it), a list on the left in landscape (the rows beside it, each side scrolling on its own); each row a card as in Utage's menu; choices open a sheet (`Sheet`) as before |
| **Tentang** | `AboutPage` | version header, credits (unchanged list + Feather icons), Lisensi & Kredit Lengkap (NOTICE.md), **Kirim Log**, **Laporan Crash Terakhir** (new), Kode Sumber, the no-game-data note |

Beranda's **Status** block (each row opens its place in Pengaturan):

| Row | Shows | Tap |
|---|---|---|
| File game | folder `CUSA01159`, or `.pkg: game dasar ✓/✗ · update 01.02 ✓/✗ · DLC n`, and whether it is ready (read in place / extracted) or needs preparing; green when ready, amber otherwise | Pengaturan > Data game |
| Driver GPU | the driver in use (Turnip bawaan / driver bawaan HP / the custom one), Otomatis or chosen, the GPU's name ("Memeriksa GPU…" until the launcher's one-off GLES query is done; the page refreshes when it is) | Pengaturan > Driver GPU |
| Preset grafis | preset (and Kustom's resolution), frame rate mode, surface size, Penajam GSR, frame generation; **env.txt B4S_PRESET / B4S_DISPLAY in amber** when they override | Pengaturan > Grafis |
| RAM tersedia | available / total; amber with the advice to close other apps under 3 GB or with the system's low-memory flag: the same test as the notice before Main (`LauncherActivity.memoryLow`, `MEMORY_WARN_BYTES`) | reads it again |
| Versi aplikasi | `B4S-Android v… (build …)`, librecomp.so size, Mode aman | Tentang |

### Game art (no game data in the APK or the repository)

`GameArt` reads the PS4 background `sce_sys/pic1.png` and the icon `sce_sys/icon0.png` **at run time from the
player's own files**: the read mode's small files next to the index (`files/pkg/app0/sce_sys/`, which
`GamePreparer.SMALL_FILES` already copied), the game folder `/sdcard/B4S/CUSA01159/sce_sys/`, or the chosen base
game `.pkg` through the existing pkg reader (`PkgFileSystem`, as the icon was read before). The copies stay in
the app's private files (`files/pkg/pic1.png`, `files/pkg/icon0.png` = `AppFiles.iconFile`). They are looked for
again only when the chosen files or the file access change, and decoded off the main thread at about the
screen's width. Without them, a stand-in drawn in code (a dark crimson glow and a ring) and the app's own mark
show instead. The APK has no PNG at all (checked: `unzip -l`).

## 2. Where each old setting went

Same builders, same keys, same sheets; only the place (and the row's look: a card, as in Utage) changed.

| Old place | Setting (key) | New place |
|---|---|---|
| Pengaturan > Grafis | Preset grafis (`preset`) | Pengaturan > **Grafis** > Preset |
| Pengaturan > Grafis | Resolusi game, Kustom only (`patch`) | Grafis > Preset |
| Pengaturan > Grafis | Resolusi layar (`display`) | Grafis > Gambar (now also says when env.txt B4S_DISPLAY wins) |
| Pengaturan > Grafis | Penajam gambar (Snapdragon GSR) (`gsr`, agent PRESENT) | Grafis > Gambar |
| Pengaturan > Grafis | Film latar menu di resolusi game (`menu_target`) | Grafis > Gambar |
| Pengaturan > Grafis | Frame generation (eksperimen) (`framegen`) and Impor Lossless.dll (agent FRAMEGEN) | Grafis > Frame generation |
| Pengaturan > Grafis | Mode latensi rendah (`low_latency`, agent PRESENT) | **Performa** > Frame rate (it is about frames queued and input lag) |
| Pengaturan > Grafis | Frame rate (`fps`) | Performa > Frame rate |
| Pengaturan > Lanjutan | Mode 30 fps bawaan game (`game_fps30`) | Performa > Frame rate |
| Pengaturan > Performa | Turunkan FPS saat HP panas (`thermal_gov`) | Performa > Panas dan memori |
| Pengaturan > Performa | Peringatan memori sebelum main (`memory_warn`) | Performa > Panas dan memori |
| (env.txt only) | B4S_SUSTAINED=1 (sustained performance mode) | shown in Performa as an amber line when env.txt sets it; still not a setting of its own |
| Pengaturan > Kontrol | Tombol sentuh di layar (`touch`), Tukar ○ dan × (`swap_confirm`) | **Kontrol** |
| Pengaturan > Grafis | Driver GPU (`driver`) with its sheet (choices, Unduh, Impor, Hapus) | **Driver GPU**: the same row and sheet, plus Unduh driver…, Impor driver (.zip), Hapus driver… as rows of their own, and a line with the GPU, the phone's Vulkan version and the bundled Turnip's file |
| Game tab | the chosen .pkg files, Pilih File .pkg, Ganti Cara Memuat, Hapus Pilihan File, Hapus Folder Hasil Ekstrak | **Data game** (GamePage, now a card in the section) |
| Game tab | Siapkan Ulang / Buat Ulang boot-linked.bin | Data game > Pemeliharaan > Siapkan Ulang Game (the same `prepare(true)`; the duplicate buttons in the file card are gone) |
| Pengaturan > Sistem | Siapkan Ulang Game | Data game > Pemeliharaan |
| Pengaturan > Performa | Mode aman (`safe_mode`) | **Lanjutan** > Pemecahan masalah |
| Pengaturan > Sistem | Kirim Log, Salin Info Perangkat | Lanjutan > Pemecahan masalah (Kirim Log also on Beranda and Tentang) |
| Pengaturan > Performa | Statistik performa di log (`gpu_stats`) | Lanjutan > Pengujian |
| Pengaturan > Sistem | Opsi Pengujian (env.txt) | Lanjutan > Pengujian; the row now lists the active lines (up to six) |
| Pengaturan > Sistem | Folder data | under Data game and Lanjutan |

No key was renamed, no default changed, no migration: an old install shows its own choices. The game process
reads the same preferences as before (GameActivity is untouched by this pass).

## 3. What is new

- `HomePage.java`, `SettingsMenu.java`, `GameArt.java`.
- `res/drawable`: `ic_home`, `ic_info`, `ic_sliders`, `ic_graphics`, `ic_performance`, `ic_gpu`, `ic_folder`,
  `ic_tool`, `ic_share` (Feather, MIT; the same files as Utage's where it has them) and `ic_controls`, `ic_play`
  (Utage's own). NOTICE.md lists them with Feather's license.
- `Ui`: `icon()`, buttons with an icon, `label()` that finds the text after an icon, `PENDING_BG`.
- `LauncherActivity`: the page shell (pill bar / rail, `showTab`, `openSettings`), `memoryInfo` / `memoryLow`
  shared by the notice before Main and Beranda, Beranda refreshed once the GPU's name is known.
- Tentang: version header, **Laporan Crash Terakhir** (CrashReport's `last_crash.txt` and the tail of game.log, with
  Kirim Log), Kirim Log.
- Release notes: **none in the repository**, so Tentang has no "Catatan rilis" yet (Utage reads its own
  ReleaseNotes list; a `docs/` or assets file would be needed first).

Files changed: `LauncherActivity.java`, `SettingsPage.java`, `GamePage.java`, `AboutPage.java`, `Ui.java`,
`NOTICE.md`. Files added: the three classes and eleven drawables above, this document.

## 4. Next steps (not in this pass)

1. **Layout editor** for the on-screen buttons (Utage's `LayoutEditor`, per orientation).
2. **Cheat / patch catalog** (Utage's `PatchCatalog`, `GeckoCodes`; for B4S: the PC port's patch generator outputs).
3. **Texture import** (Utage's `TextureImport`, `TexturePacks`).
4. **Save manager** (Utage's `SaveData`: back up, import, start over; B4S saves are in `/sdcard/B4S/user/`).
5. Release notes page once the project keeps notes per version; an in-game settings menu (Utage's pause menu
   reuses `SettingsMenu`; B4S's game process has none yet).
6. PKGFAST's game-data cache setting, when it lands: Data game, before Pemeliharaan (a comment marks the place).

## 5. Checklist for the owner (each screen)

1. **Beranda, first start (no files):** the drawn stand-in header and the app's mark; Main says "Izinkan Akses
   File" or "Pilih File Game" with a folder icon; Status: File game amber, Driver GPU shows "Memeriksa GPU…" and
   then the driver within a second.
2. **Pick the .pkg files** with Main: after the result sheet, the header shows the game's icon and its PS4
   background within a few seconds (read from the base .pkg); Main says "Siapkan Game" (tool icon).
3. **Prepare, then Beranda:** Main says "Main" with the play icon; File game is green ("Siap · dibaca langsung
   dari .pkg").
4. **RAM row:** with many apps open it turns amber under 3 GB; tap it after closing apps, it reads again; Main
   still shows the memory notice as before.
5. **Turn the phone:** Beranda becomes header + Main on the left, Status on the right; the rail on the left.
6. **Pengaturan:** the 3x2 grid in portrait, the list in landscape; each section's rows; change a preset, a
   toggle, the driver: the value changes, and Beranda's Status follows.
7. **env.txt:** add `B4S_PRESET=ringan` and `B4S_DISPLAY=game` in Lanjutan > Opsi Pengujian: the env.txt row lists
   them, Grafis' Preset and Resolusi layar rows say env.txt wins, Beranda's preset row shows them in amber.
8. **Driver GPU:** Unduh driver… lists the GitHub builds; Impor driver (.zip) opens the picker; Hapus appears
   once a driver is installed.
9. **Data game:** the .pkg list, Pilih File .pkg Lagi, Ganti Cara Memuat, Hapus Pilihan File; Siapkan Ulang Game
   runs the preparation sheet.
10. **Tentang:** version header, credits, Lisensi & Kredit Lengkap shows NOTICE.md, Laporan Crash Terakhir says
    "Belum ada" or shows the last report; Kirim Log opens the share sheet.
11. **Main Ulang / Lanjutkan Game:** leave a game in the background, come back: "Lanjutkan Game" and Main Ulang.
12. **Old install:** install over 0.1.3a; every setting keeps its value (preset, driver, toggles).
