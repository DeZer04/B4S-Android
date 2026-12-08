# Fitur tambahan untuk B4S: belajar dari Utage (8 Desember 2026)

Tujuan: B4S harus "memanjakan pemain" seperti Utage (SB3Utage, sesama port milik DeZer04). Dokumen ini membandingkan
fitur keduanya, lalu mengusulkan fitur baru untuk B4S secara berurutan.

**Cara kerja:**
- Riset baca-saja. Tidak ada kode yang diubah, tidak ada build, tidak ada HP yang dipakai.
- `F:\basara_work\U3Wii-Android` hanya dibaca (worktree sesi lain).
- Port PC krixsan, rilis PC v2.1.2 dan port Razz hanya dibaca. Arsip data game tidak dibuka.
- Riset web untuk bagian "apa yang dicari pemain".

**Singkatan path:**

| Singkatan | Path lengkap |
|---|---|
| `U:` | `F:\basara_work\U3Wii-Android\app\src\main\java\io\github\dezer04\sb3utage\` |
| `U3/` | `F:\basara_work\U3Wii-Android\` |
| `B:` | `F:\basara_work\B4S-Android\app\src\main\java\io\github\dezer04\b4s\` |
| tanpa awalan (`runtime/…`, `docs/…`) | relatif ke repo B4S |
| `KX/` | `F:\basara_work\Basara-4-Sumeragi-Native-PC\` (port PC krixsan) |
| `RZ/` | `F:\basara_work\razz-basara4\` |

## Ringkasan

1. **Di mana B4S sudah setara atau lebih kuat dari Utage:**
   - impor game dari `.pkg` plus DLC;
   - manajer driver GPU: unduh dari GitHub, daftar Mali;
   - "Setelan disarankan" per GPU;
   - save data: impor save PS4 yang sudah didekripsi dan save port PC;
   - laporan crash dengan aksi pintar;
   - Kirim Log;
   - peringatan CPU, GPU dan memori sebelum main.
2. **Di mana Utage jauh lebih memanjakan:**
   - kontrol sentuh: opasitas, skin, ikon aksi, kamera dengan geser layar, stik mengambang, getar yang bisa
     dimatikan;
   - remap gamepad dan "gamepad = Pemain 2";
   - updater dalam aplikasi dan "What's New";
   - game tetap hidup saat pindah aplikasi (layanan foreground);
   - patch terjemahan;
   - "Reset dan Bersihkan";
   - overlay yang bisa diatur;
   - perekam video dan save state;
   - UI dalam dua bahasa.
3. **Yang paling dicari pemain Basara 4 Sumeragi** (bagian 3):
   - co-op 2 pemain lokal (split screen resmi);
   - bahasa Inggris (game hanya Jepang, patch PS4 yang ada belum menerjemahkan menu);
   - cheat anti-grind (43 trofi yang semuanya grinding);
   - pemasangan DLC dan update yang mudah;
   - preset untuk HP lemah.
4. **Kabar baiknya: sebagian besar fondasi native sudah ada di B4S, tinggal UI-nya.**

   | Fondasi | Di mana |
   |---|---|
   | Remap tombol `pad.<input>=` dari `basara.ini` | `runtime/pcport/runtime_pad.c:593-600,660-670` |
   | Port 2–4 untuk split screen dengan auto-join | `runtime/pcport/runtime_pad.c:78-88` |
   | Screenshot | `runtime/gpu/shim/bbport_overlay.cpp:1588-1591`, `runtime/gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp:472-528` |
   | Pencatatan trofi | `runtime/pcport/runtime_services.c:454-459` |
   | Overlay file mod `BB_MODS_DIR` | `runtime/pcport/runtime_file.c:202-208` |

5. **Usulan:**
   - 15 fitur berperingkat (bagian 4);
   - 5 quick win yang hampir semuanya Java (bagian 5);
   - yang tidak disarankan, dengan alasannya (bagian 6).

---

## 1. Tabel fitur Utage vs B4S

**Status:**
- **Ada:** setara atau lebih.
- **Sebagian:** ada tapi lebih sedikit dari Utage.
- **Tidak ada.**
- **T/R:** tidak relevan untuk game PS4 ini.

**Ukuran kode Utage (baris):**

| File | Baris | File | Baris |
|---|---|---|---|
| SettingsMenu | 1941 | GameActivity | 1823 |
| TouchControlsView | 1609 | LauncherActivity | 1496 |
| TouchIcons | 677 | TouchSkins | 631 |
| GamePatch | 623 | ReleaseNotes | 573 |
| LogShare | 537 | SaveData | 501 |
| DevTools | 499 | GpuDrivers | 413 |
| LayoutEditor | 413 | GameRecorder | 395 |
| Updater | 371 | GamepadButtons | 226 |
| GameSessionService | 100 | Tr | 59 |

Ditambah `U3/runtime/src/settings_overlay.cpp` 2527 baris. Total Java Utage 18.954 baris di 41 file.

**Ukuran kode B4S (baris):**

| File | Baris | File | Baris |
|---|---|---|---|
| LauncherActivity | 1195 | SaveImport | 920 |
| SettingsPage | 891 | GameActivity | 793 |
| TouchControlsView | 766 | SaveData | 641 |
| PauseMenu | 433 | LayoutEditorActivity | 242 |
| LogShare | 203 | | |

Ditambah `runtime/gpu/shim/bbport_overlay.cpp` 1825 baris.

### 1a. Launcher dan langkah awal

| Fitur Utage | File Utage | B4S | Bukti B4S / catatan |
|---|---|---|---|
| Layar awal: gambar game, judul, tombol Main | `U:LauncherActivity.java:343-418`, `U:DiscArt.java:33-139` | Ada | `B:HomePage.java:46-98`; gambar dari `.pkg` pemain (`B:GameArt.java:21-50`) |
| Tab Patch / Game / About, potret dan lanskap | `U:LauncherActivity.java:426-511` | Ada | Beranda / Pengaturan / Tentang (`B:LauncherActivity.java:71-73,251-276`) |
| Profil perangkat otomatis di start pertama | `U:DeviceProfile.java:36-74` | Sebagian | "Setelan disarankan" hanya ditawarkan di Beranda, satu ketukan, tidak otomatis (`B:HomePage.java:234-254`, `B:AppFiles.java:296-343`) |
| Izin akses file dua langkah | `U:LauncherActivity.java:851-881` | Ada | `B:LauncherActivity.java:352-368` |
| Peringatan GPU lama / Game Mode Performance | `U:LauncherActivity.java:792-845` | Ada | Cek CPU ARMv8.0, Mali-G52 + soulexit, GPU, memori (`B:LauncherActivity.java:906-1048`) |
| Langsung masuk game dari ikon | `U:LauncherActivity.java:168-169,1025-1076` | Tidak ada | |
| Splash kredit saat game mulai | `U:Credits.java:89-125` | Tidak ada | Tidak perlu |
| Tombol dukungan (Saweria) | `U:LauncherActivity.java:68-86` | Tidak ada | Keputusan owner |

### 1b. Impor game dan pemeriksaan

| Fitur Utage | File Utage | B4S | Bukti B4S / catatan |
|---|---|---|---|
| Pilih file game: file browser sendiri dan SAF | `U:FileBrowser.java:52-131`, `U:LauncherActivity.java:1235-1286` | Ada | SAF multi-pilih `.pkg` (`B:LauncherActivity.java:373-392,520-615`) |
| Ekstrak sekali atau baca langsung | `U:LauncherActivity.java:1302-1375` | Ada | `B:LauncherActivity.java:684-709` |
| Cek ID game | `U:AppFiles.java:589-632` | Ada | CUSA01159, 01.02, SHA boot-linked (`B:LauncherActivity.java:855-875,912-921`) |
| Laporan file game rusak | `U:DamagedFile.java:49-146` | Tidak ada | |
| DLC | (Wii tidak punya DLC) | Ada, B4S lebih | `B:GameActivity.java:80-88`, `B:AppFiles.java:687-693` |

### 1c. Patch terjemahan

| Fitur Utage | File Utage | B4S | Bukti B4S / catatan |
|---|---|---|---|
| Katalog patch online, unduh yang bisa dilanjutkan, cek SHA-256 | `U:PatchCatalog.java:32,137-257`, `U3/patches.json` | Tidak ada | |
| Patch dibangun dari dump pemain (VCDIFF, delta update) | `U:GamePatch.java:297-530`, `U:Vcdiff.java` | Tidak ada | Fondasinya ada: `BB_MODS_DIR` mengganti file `/app0` (`runtime/pcport/runtime_file.c:202-208,336-341`) |
| Ganti bahasa instan tanpa pasang ulang | `U:HomePage.java:390-396` | Tidak ada | |
| Patcher web untuk Dolphin/Wii | `U3/docs/patcher/index.html` | T/R | |

### 1d. Grafis dan performa

| Fitur Utage | File Utage | B4S | Bukti B4S / catatan |
|---|---|---|---|
| Preset dengan ★ disarankan | `U:SettingsMenu.java:1055-1104` | Ada | 5 preset + Kustom (`B:SettingsPage.java:303-330`) |
| Resolusi 3D dan resolusi output | `U:SettingsMenu.java:403-466` | Ada | Lewat preset dan "Resolusi layar" (`B:SettingsPage.java:84-92`) |
| Upscaler FSR / SGSR | `U:SettingsMenu.java:403-466` | Sebagian | Hanya penajam GSR (`B:SettingsPage.java:94-96`) |
| Batas FPS | `U:SettingsMenu.java:950-1006` | Ada | 30 / 60 eksperimental (`B:SettingsPage.java:392-413`) |
| Kecepatan game 110–200 % | `U3/runtime/src/hle/basara_frameskip.cpp` | T/R | Lihat bagian 6 |
| Kontrol panas | `U3/runtime/src/thermal.cpp` | Ada | "Turunkan FPS saat HP panas" (`B:SettingsPage.java:120-121`) |
| Sustained performance | `U:SettingsMenu.java:950-1006` | Sebagian | Hanya lewat env.txt (`B:SettingsPage.java:125-127`) |
| Kurangi efek, matikan kabut | `U:SettingsMenu.java:403-466` | Ada | Di dalam preset Ringan/Super Ringan (`README.md:43-56`) |
| Warna layar dan FXAA | `U:SettingsMenu.java:287-317` | Tidak ada | |
| Impor dan hapus driver GPU | `U:GpuDrivers.java:161-214` | Ada, B4S lebih | Unduh dari GitHub dan daftar Mali (`B:DriverManager.java:171-351`) |
| Driver dikembalikan otomatis kalau start crash | `U:GpuDrivers.java:224-260` | Sebagian | Ditawarkan manual di lembar crash (`B:LauncherActivity.java:1107-1157`) |
| Setelan turun otomatis setelah GPU device lost | `U:GpuDrivers.java:87-119` | Sebagian | Sama, manual |

### 1e. Overlay dan menu jeda

| Fitur Utage | File Utage | B4S | Bukti B4S / catatan |
|---|---|---|---|
| Overlay performa: gaya Bar/Minimal, pilih item, grafik frame, bantuan "arti angka" | `U:SettingsMenu.java:221-258,326`, `U3/runtime/src/settings_overlay.cpp:1543-1805` | Sebagian | Satu bar, item tetap (`runtime/gpu/shim/bbport_overlay.cpp:1253-1340`) |
| Menu jeda (tombol Back atau ikon roda gigi) | `U:GameActivity.java:1528-1807` | Ada | 4 bagian: Cheat / Performa / Kontrol / Umum (`B:PauseMenu.java:35,112-113`) |
| Semua setelan di menu jeda, dengan tanda "⟳ Restart" | `U:SettingsMenu.java:1653-1709` | Sebagian | Hanya cheat, HUD, layout, pindai ulang (`B:PauseMenu.java:248-299`) |
| Mulai ulang game dari menu | `U:GameActivity.java:896-923` | Tidak ada | Hanya "Keluar game" |
| Save state 5 slot | `U:GameActivity.java:1022-1130`, `U3/runtime/src/hle/savestate.cpp` (1515) | Tidak ada | Lihat bagian 6 |
| Perekam video | `U:GameRecorder.java` (395), `U3/aurora/lib/recorder.cpp` (675) | Tidak ada | |
| Screenshot | Utage tidak punya | Sebagian | Tersembunyi di F12 keyboard (`runtime/gpu/shim/bbport_overlay.cpp:1588-1591`) |
| Trofi | Utage tidak punya (Wii) | Sebagian | Ada notifikasi di game, tidak ada daftar (`runtime/gpu/shim/bbport_overlay.cpp:1365-1448`) |

### 1f. Kontrol sentuh

| Fitur Utage | File Utage | B4S | Bukti B4S / catatan |
|---|---|---|---|
| Tombol sentuh multi-jari | `U:TouchControlsView.java:984-1274` | Ada | DualShock 4 lengkap (`B:TouchControlsView.java:75-99`) |
| Opasitas 0–100 % (0 % = tak terlihat tapi tetap jalan) | `U:TouchControlsView.java:290` | Tidak ada | Tetap 0,55 (`B:TouchControlsView.java:128`) |
| Editor layout: geser, cubit, snap ke garis, slider ukuran dan opasitas | `U:LayoutEditor.java:53-369` | Sebagian | Geser, cubit, sembunyikan; tanpa snap dan opasitas (`B:LayoutEditorActivity.java:71-116`) |
| Skin tombol: folder, impor zip, gambar sendiri | `U:TouchSkins.java` (631) | Tidak ada | |
| Ikon per aksi; simbol PS/Xbox | `U:TouchGlyphs.java`, `U:TouchIcons.java`, `U:TouchControlsView.java:316-342` | Tidak ada | Hanya label PS |
| Getar saat sentuh yang bisa dimatikan | `U:SettingsMenu.java:1469-1585` | Sebagian | Selalu menyala (`B:TouchControlsView.java:257-260`) |
| Stik kiri mengambang | `U:TouchControlsView.java:1173-1198` | Tidak ada | |
| Geser layar kanan untuk kamera, sensitivitas, invert | `U:TouchControlsView.java:1181-1251` | Tidak ada | |
| Tombol makro (dua tombol sekaligus) | `U:TouchControlsView.java:1343-1382` | Tidak ada | |
| Tukar ○ / × | `U:TouchControlsView.java:446-462` | Ada | `B:TouchControlsView.java:242-247` |
| Layout per orientasi, mode potret | `U:TouchControlsView.java:516-640` | T/R | Game hanya lanskap |

### 1g. Gamepad

| Fitur Utage | File Utage | B4S | Bukti B4S / catatan |
|---|---|---|---|
| Remap tombol gamepad | `U:GamepadButtons.java:72-125` | Tidak ada di UI | Runtime sudah membaca `pad.<input>=` (`runtime/pcport/runtime_pad.c:593-600,660-670`) |
| Gamepad sebagai Pemain 2 (sentuh = P1) | `U3/runtime/src/virtual_remote.cpp:30-41` | Tidak ada | Runtime punya port 2–4 dengan auto-join (`runtime/pcport/runtime_pad.c:78-88`); tab Controllers ImGui tidak pernah tampil di Android (`runtime/gpu/shim/bbport_overlay.cpp:66-73,941-998`) |
| Getaran game ke gamepad / HP | `U:GameActivity.java:542-584` | Sebagian | Ke gamepad saja (`runtime/pcport/runtime_pad.c:1373-1378`) |
| Pindai ulang kontroler | Utage tidak punya | Ada | `B:PauseMenu.java:276` |
| Pad "longgar" (aplikasi key mapper) | `U:GameActivity.java:750-883` | Tidak ada | Butuh SDL Java yang ditambal |

### 1h. Cheat dan mod

| Fitur Utage | File Utage | B4S | Bukti B4S / catatan |
|---|---|---|---|
| Cheat dasar: HP, Basara, Boost, uang, buka semua | `U:SettingsMenu.java:1211-1250` | Sebagian | 3 cheat: 1 Hit Kill, Basara, Drive (`B:SettingsPage.java:358-386`, `B:PauseMenu.java:248-264`) |
| Cheat tambahan: koban, level, senjata, dan lain-lain | `U:SettingsMenu.java:1257-1304`, `U3/runtime/src/cheats_extra.cpp` | Tidak ada | Krixsan punya uang, medali, inro, toishi, tamahagane (`KX/launcher/basara4_cheats.py:236-332`) |
| Kode Gecko | `U:GeckoCodes.java` | T/R | Format Wii |
| Mod tekstur: folder, urutan, impor zip | `U:TexturePacks.java`, `U:TextureImport.java:37-157`, `U:SettingsMenu.java:593-858` | Tidak ada di UI | `BB_MODS_DIR` hanya satu folder, dipakai untuk film menu (`B:AppFiles.java:601-631`) |
| Alat pembuat tekstur (dump) | `U:TextureTools.java` | Tidak ada | |

### 1i. Save data

| Fitur Utage | File Utage | B4S | Bukti B4S / catatan |
|---|---|---|---|
| Backup, impor, mulai baru | `U:SaveData.java:101-220` | Ada, B4S lebih | Bisa impor save PS4 yang sudah didekripsi dan save port PC (`B:SaveManager.java:57-303`, `B:SaveImport.java:39-55`) |
| Batalkan impor terakhir | `U:SaveData.java:158-179` | Sebagian | Backup otomatis bisa dipilih lewat Impor |
| Salinan otomatis diam-diam dan pemulihan otomatis | `U:SaveData.java:278-327` | Sebagian | Save di `/sdcard` selamat dari uninstall; backup otomatis hanya sebelum impor/reset (`README.md:85-106`) |

### 1j. Update, info, log

| Fitur Utage | File Utage | B4S | Bukti B4S / catatan |
|---|---|---|---|
| Updater dari GitHub Releases, update wajib, catatan versi | `U:Updater.java:33-311`, `U:UpdateReceiver.java` | Tidak ada | `PLAN.md:230` "Not done: the updater" |
| What's New (catatan rilis di aplikasi) | `U:ReleaseNotes.java:35-546` | Tidak ada | `docs/research/launcher-relayout.md:88-89` |
| Kredit dan lisensi | `U:Credits.java:36-58` | Ada | `B:AboutPage.java` |
| Laporan crash | `U:CrashReport.java:168-266` | Ada, B4S lebih | Aksi pintar (`B:LauncherActivity.java:1107-1157`) |
| Bagikan log dengan pilih sesi | `U:LogShare.java:226-321` | Sebagian | Satu zip, tanpa pilih sesi (`B:LogShare.java:36-156`) |
| Kirim log ke Telegram (dua langkah) | `U:LogShare.java:357-439` | Tidak ada | |
| Log per sesi (20 terakhir) | `U:AppFiles.java:345-420` | Sebagian | game.log dan game-prev.log |
| Salin info perangkat | `U:LogShare.java:161-222` | Ada | `B:LogShare.java:186-195` |

### 1k. Alat dan sistem

| Fitur Utage | File Utage | B4S | Bukti B4S / catatan |
|---|---|---|---|
| env.txt: kartu opsi, tempel dari clipboard, kedaluwarsa setelah 3 start | `U:DevTools.java:32-316` | Sebagian | Editor teks saja (`B:SettingsPage.java:856-890`) |
| Reset dan Bersihkan: setelan, cache shader, env.txt, log | `U:DevTools.java:328-498` | Sebagian | Hanya "Hapus Cache Data Game" (`B:SettingsPage.java:202-207`) |
| UI dua bahasa EN/ID | `U:Tr.java:19-58`, `U3/app/src/main/assets/lang/id.txt` (1176) | Tidak ada | Teks Indonesia ditulis langsung di kode; `strings.xml` hanya `app_name` |
| Layanan sesi foreground (game dijeda tetap hidup) | `U:GameSessionService.java:16-25` | Tidak ada | Manifest B4S tanpa `<service>` (`app/src/main/AndroidManifest.xml`) |
| Aksesibilitas | Minim di kedua port | Sama | |

---

## 2. Yang B4S punya dan Utage tidak (jangan sampai hilang saat menyalin)

- **Impor `.pkg`:** dibaca langsung atau diekstrak sekali, termasuk DLC (`B:GamePage.java:48-94`; package `pkg`).
- **Driver GPU:**
  - daftar unduhan dari GitHub;
  - daftar PanVK pilihan untuk Mali;
  - tawaran ganti driver untuk Mali-G52 (`B:DriverManager.java:234-247`, `B:LauncherActivity.java:942-962`).
- **Impor save:** dari Apollo atau Save Wizard (PS4, sudah didekripsi) dan dari port PC (`B:SaveImport.java:39-55`).
- **Lembar crash dengan aksi pintar:** Pakai Turnip, Driver bawaan HP, Mode aman (`B:LauncherActivity.java:1107-1157`).
- **Opsi lain:** Mode aman, frame generation, mode latensi rendah, cache data game, peringatan memori.
- **Pindai ulang kontroler** di menu jeda.

---

## 3. Apa yang dicari pemain Basara 4 Sumeragi

Diurutkan dari bukti terkuat.

1. **Co-op 2 pemain lokal (split screen).**
   - Fitur resmi game: layar dibagi atas/bawah, dan Pemain 2 masuk dengan menekan **touchpad** di layar pilih karakter
     atau persiapan battle (manual Capcom hlm. 10: https://game.capcom.com/manual/basara4sumeragi/ps4_manual.pdf).
   - Disebut di README port PC (`KX/README.md:35`, `KX/CHANGELOG.md:83`).
   - Ada keluhan terbuka:
     - "Player 2 not working": https://github.com/razzconnect/basara4-native-pc/issues/5
     - permintaan split kiri/kanan: https://github.com/razzconnect/basara4-native-pc/issues/23
2. **Bahasa Inggris.**
   - Game hanya dirilis dalam bahasa Jepang.
   - **Patch PS4 Indra Constantine:**
     - cerita dan cutscene 100 %, menu 0 %;
     - status "Discontinued/BETA", "FREE & Not For SALE";
     - https://www.indrasundanese.com/2022/12/11/sengoku-basara-4-sumeragi-aniversary-edition-patch-english-ps4/
   - Patch PS3 MrGredy tidak jalan di PS4.
   - **Seorang pemain Android meminta patch Inggris langsung ke DeZer04:** https://github.com/DeZer04/B4S-PS3/issues/1
3. **Cheat anti-grind.**
   - Ada 43 trofi; yang paling langka semuanya grinding: bingo, semua inscription, senjata 1–7 untuk 40 karakter,
     100 jam (https://www.exophase.com/game/%E6%88%A6%E5%9B%BDbasara4-%E7%9A%87-ps4/trophies/).
   - **Cheat yang sudah ada:**
     - GoldHEN punya 5 cheat uang/poin (https://github.com/GoldHEN/GoldHEN_Cheat_Repository/blob/main/json/CUSA01159_01.02.json);
     - krixsan menambah nyawa tak terbatas dan Basara (`KX/launcher/basara4_cheats.py:126-233`).
4. **DLC dan update 01.02 yang mudah dipasang.**
   - Razz issue #3 dan #15. B4S sudah unggul di sini.
5. **Preset untuk HP lemah dan cache shader** (Razz issue #2, #7, #15). B4S sudah unggul di sini.
6. **Backup save.** Game hanya punya satu slot autosave (https://game.watch.impress.co.jp/docs/review/1093311.html).
7. **Hal kecil:** tombol keluar, screenshot, menyembunyikan overlay, opsi kamera (Razz issue #13, #17).

**Pesaing.** `lxnis/sengoku-basara-4-android` adalah port Android lain:
- FEXCore + Turnip, hanya Adreno;
- 720p/540p, sampai 60 fps;
- punya grup Telegram;
- https://github.com/lxnis/sengoku-basara-4-android

Kelebihan B4S yang harus ditonjolkan:
- dukungan Mali;
- impor `.pkg` dan DLC;
- impor save;
- dan, kalau usulan di bawah dikerjakan, kenyamanan seperti Utage.

---

## 4. Usulan fitur, berurutan

**Ukuran:**
- **S:** sampai sekitar 300 baris, Java saja, 1–2 hari kerja agen.
- **M:** 300–1000 baris, atau perlu sedikit native.
- **L:** lebih dari 1000 baris, atau perlu RE eboot / modul baru.

### 1. Kontrol sentuh yang nyaman (M, Java saja)

**Pemain dapat:**
- slider opasitas 0–100 % (0 % = tak terlihat tapi tetap jalan, untuk rekam layar);
- getar sentuh bisa dimatikan;
- ukuran semua tombol sekaligus;
- stik kiri mengambang (ibu jari di mana saja di sisi kiri);
- **geser layar kanan untuk memutar kamera**, dengan sensitivitas dan invert;
- ikon aksi pada tombol (serang, lompat, BASARA…) selain simbol PS;
- snap ke garis di editor layout.

**Kenapa penting:**
- Kebanyakan pemain Android main dengan layar sentuh.
- Tombol B4S sekarang tiruan DualShock 4 yang opasitasnya tetap 0,55 (`B:TouchControlsView.java:128`) dan getarnya
  selalu menyala (`B:TouchControlsView.java:257-260`).
- Game aksi 3D sangat bergantung pada kamera; dengan stik kanan sentuh, ibu jari kanan tidak bisa menyerang sambil
  memutar kamera.

**Cara Utage (file yang bisa disalin polanya):**
- `U:TouchControlsView.java:290` (opasitas);
- `U:TouchControlsView.java:1173-1251` (stik mengambang, kamera geser, sensitivitas);
- `U:TouchControlsView.java:1343-1382` (makro);
- `U:LayoutEditor.java:340-369` (slider ukuran dan opasitas);
- `U:TouchControlsView.java:943-955` (snap, dipakai mode edit layout);
- `U:TouchGlyphs.java` dan `U:TouchIcons.java` (ikon vektor, 854 baris).

**Yang B4S perlu:**
- Java saja: `B:TouchControlsView.java`, `B:TouchLayout.java`, `B:LayoutEditorActivity.java`, ditambah baris di
  `B:SettingsPage.java` (Kontrol) dan `B:PauseMenu.java` (Kontrol).
- Kamera geser cukup mengisi `rx/ry` yang sudah dikirim ke `runtime_pad_set_touch`
  (`runtime/pcport/runtime_pad.c:1224-1230`).

**Risiko:**
- Utage membuat kamera geser jadi digital karena kamera Utage tidak analog. Di SB4 PS4 stik kanan analog, jadi
  sensitivitas harus dicoba di HP.
- Label aksi harus dicek dengan layar bantuan kontrol di game; jangan menebak.

### 2. Game tetap hidup saat pindah aplikasi (S, Java saja)

**Pemain dapat:** membalas WhatsApp lalu kembali ke battle tanpa game tertutup.

**Kenapa penting:**
- Game ini memakai beberapa GB RAM. Android menutup proses cache lebih dulu.
- Utage mencatat HyperOS di Poco X6 menutup game yang dijeda "dalam hitungan detik", tiga kali dalam satu malam,
  sebelum layanan ini ada (`U:GameSessionService.java:16-20`).
- B4S sudah punya "Lanjutkan Game" (`B:HomePage.java:95-100`). Tanpa layanan foreground, tombol itu jarang berguna.

**Cara Utage:**
- `U:GameSessionService.java` (100 baris): `specialUse`, notifikasi "Game running" yang membuka game lagi, berhenti
  saat aplikasi digeser dari Recents.
- Manifest: `U3/app/src/main/AndroidManifest.xml:28-31,84-92`.

**Yang B4S perlu:**
- service di proses `:game`;
- izin `FOREGROUND_SERVICE` dan `FOREGROUND_SERVICE_SPECIAL_USE`;
- mulai di `onResume` pertama `B:GameActivity.java`, berhenti di `onDestroy`.

**Risiko:**
- Di HP 8 GB proses masih bisa dimatikan saat memori sangat sempit; ini mengurangi, tidak menghapus.
- Audio dan presenter B4S sudah berhenti di latar (commit 66356e2), jadi tidak ada biaya baterai tambahan.

### 3. Panduan menu Jepang di dalam aplikasi (S, Java + teks)

**Pemain dapat:** halaman "Panduan game" (Tentang, atau menu jeda) berisi:
- istilah menu utama dengan arti Indonesia/Inggris (自由合戦 = Free Battle, 出陣 = berangkat, 戦国創世 = mode cerita, dan
  seterusnya);
- cara menyelesaikan layar judul (touchpad dua kali);
- cara Pemain 2 masuk (touchpad = Back/Select di gamepad);
- arti ikon BASARA dan Sengoku Drive.

**Kenapa penting:**
- Menu game 0 % diterjemahkan, bahkan dengan patch Inggris yang ada.
- Pemain baru B4S tersendat di layar judul: game butuh touchpad, bukan ○, dan dua kali.

**Cara Utage:** tidak ada padanan langsung. Lembar teks Utage (`U:ReleaseNotes.java` untuk kartu dan strip,
`U:Sheet.java`) bisa dipakai sebagai pola tampilan.

**Yang B4S perlu:** satu halaman Java plus berkas teks di `assets`. Isinya ditulis tim.

**Risiko:**
- Hanya istilah pendek dan penjelasan buatan sendiri. Jangan menyalin teks panjang dari game, manual atau wiki.
- Owner atau agy perlu memeriksa terjemahan istilah.

### 4. Update dalam aplikasi dan catatan rilis (M, Java saja + keputusan hosting)

**Pemain dapat:**
- "Versi baru tersedia" dengan catatannya, satu ketukan untuk unduh dan pasang;
- halaman "Yang baru" sekali setelah setiap update;
- update wajib untuk build yang rusak.

**Kenapa penting:**
- Tester sekarang mencari tautan Pixeldrain di chat, dan build dev keluar beberapa kali sehari.
- Tautan lama dihapus (dev24–dev34 dihapus 2026-12-07).
- `PLAN.md:230` mencatat updater belum dibuat.

**Cara Utage:**
- `U:Updater.java:33-311`:
  - GitHub Releases API;
  - SHA-256 dari `digest` aset;
  - `PackageInstaller`;
  - komentar `basara-min-version` untuk update wajib di `:160-172`.
- `U:UpdateReceiver.java` (33 baris).
- `U:ReleaseNotes.java:35-546`: daftar versi dengan kartu Ditambah / Diperbaiki / Masalah, tampil sekali per build
  (`:407-423`).

**Yang B4S perlu:**
- Java saja, plus izin `REQUEST_INSTALL_PACKAGES`.
- **Keputusan owner: dari mana daftar versi dibaca.** Repo `PotatoRecomp/B4S-Android` privat, dan token **tidak
  boleh** ada di APK. Pilihannya:
  - repo rilis publik terpisah;
  - satu file JSON publik (versi, URL, SHA-256, catatan) yang menunjuk ke Pixeldrain.
- Catatan rilis bisa diambil dari `CHANGELOG.md` dan `docs/release/*.md` lalu dimasukkan ke `assets`.

**Risiko:**
- Pasang-timpa hanya bisa dengan sertifikat yang sama. Sekarang semua build memakai debug key yang sama. Sebelum
  rilis publik, tentukan kunci rilis sekali, karena mengganti kunci memaksa pemain uninstall (save di `/sdcard` aman).
- Tautan Pixeldrain bisa hilang.

### 5. Remap gamepad dan co-op 2 pemain (remap S, Java saja; Pemain 2 M, Java + sedikit native)

**Pemain dapat:**
- **Remap:** pilih aksi, tekan tombol gamepad. Ini juga menyelesaikan pad murah dengan tata letak aneh.
- **Pemain 2:**
  - opsi "Gamepad = Pemain 2" (sentuh untuk P1, gamepad untuk P2);
  - dengan dua gamepad, daftar "Pemain & kontroler" di menu jeda yang menunjukkan pad mana untuk pemain mana;
  - petunjuk "Pemain 2 masuk dengan tombol Back/Select (= touchpad)".

**Kenapa penting:**
- Co-op adalah fitur resmi yang paling sering ditanyakan di port PC (bagian 3).
- B4S sudah membawa logika port 2–4 dari krixsan (`runtime/pcport/runtime_pad.c:78-88`) dan Back→touchpad
  (`runtime/pcport/runtime_pad.c:641`), tapi tidak ada UI, dan belum pernah dicoba di Android.

**Cara Utage:**
- `U:GamepadButtons.java:72-125`: tekan untuk memetakan; tombol yang sudah dipakai ditukar.
- `U3/runtime/src/virtual_remote.cpp:30-41`: sentuh + pad untuk P2.

**Yang B4S perlu:**
- **Remap:** Java menulis baris `pad.<input>=<nama tombol SDL>` ke `/sdcard/B4S/basara.ini`. Runtime sudah
  membacanya (`runtime/pcport/runtime_pad.c:660-670`), berlaku saat start berikutnya. Tidak perlu native.
- **Pemain 2:** port 1 sekarang mengambil pad yang terakhir dipakai (`runtime/pcport/runtime_pad.c:463-465`). Perlu
  flag native kecil, misalnya `B4S_TOUCH_P1=1`, agar port 1 hanya menerima sentuhan dan pad pertama jatuh ke port 2.
- **Daftar port:** fungsi JNI kecil untuk daftar port. Tab ImGui di `runtime/gpu/shim/bbport_overlay.cpp:941-998`
  sudah berisi logikanya.

**Risiko:**
- **Performa:** split screen menggambar dua viewport, dan B4S dibatasi biaya CPU per draw (`README.md:36-37`).
  Di Poco X6 fps kemungkinan turun banyak. Beri label eksperimental dan sarankan untuk HP kelas Adreno 740+.
- Split kiri/kanan butuh RE (Razz #23), jadi jangan dijanjikan.

### 6. Folder mod dan patch bahasa (M untuk pengelola mod; L untuk terjemahan sendiri)

**Pemain dapat:**
- **Tahap 1:** folder `/sdcard/B4S/mods/<nama>/` yang bisa dicentang dan diurutkan, plus "Impor mod (.zip)". Pemain
  yang punya patch Inggris atau mod tekstur sendiri bisa memakainya tanpa menimpa file game.
- **Tahap 2:** terjemahan buatan tim (Indonesia, lalu Inggris), seperti "Full Patch Indo" di Utage.

**Kenapa penting:** bahasa adalah permintaan terbesar (bagian 3), dan terjemahan adalah ciri khas Utage.

**Cara Utage:**
- tahap 1: `U:TexturePacks.java` (290), `U:TextureImport.java:37-157` (zip aman: zip-slip, batas jumlah dan ukuran),
  `U:SettingsMenu.java:593-858`;
- tahap 2:
  - `U:PatchCatalog.java` (katalog, unduh, SHA);
  - `U:GamePatch.java:36-58,297-530` (format `.patch` berisi selisih saja, dibangun dari file milik pemain);
  - `U:Vcdiff.java`;
  - `U3/patches.json`.

**Yang B4S perlu:**
- **Tahap 1:**
  - Java untuk UI;
  - native kecil agar `BB_MODS_DIR` menerima beberapa folder berurutan. Sekarang satu folder
    (`runtime/pcport/runtime_file.c:202-208`) dan dipakai film menu (`B:AppFiles.java:601-631`).
  - Alternatifnya, Java menggabungkan folder-folder itu ke satu folder sebelum start.
- **Tahap 2:** RE format teks MT Framework (pesan di arsip `.arc`) dan cakupan font. Lalu terjemahan (alur agy seperti
  Utage), dan format patch delta seperti Utage.

**Risiko:**
- **Jangan pernah** menyertakan, meng-host atau menautkan unduhan file game atau patch pihak ketiga. Patch Indra
  sendiri berbentuk PKG berisi file game yang diubah, dan syaratnya "not for sale".
- Belum dicek: apakah PKG patch Indra bisa dipilih sebagai paket update 01.02 di B4S. Kalau eboot di dalamnya beda,
  cek SHA boot gagal (`B:LauncherActivity.java:855-875`) dan modul `librecomp.so` tidak cocok. Owner bisa mencobanya
  dengan salinan miliknya sendiri.
- Mod tekstur besar menambah RAM, terutama di Mali yang menyimpan BC terdekompresi.

### 7. Tab Trofi (S–M, Java saja)

**Pemain dapat:** daftar 43 trofi berisi ikon, terkunci atau terbuka, tanggal terbuka, dan "x dari 43".

**Kenapa penting:**
- Trofi SB4 semuanya grinding, jadi pemain ingin melihat kemajuan.
- Runtime sudah mencatat trofi ke `/sdcard/B4S/user/trophies/CUSA01159/unlocked.txt` dan menampilkan notifikasi
  (`runtime/pcport/runtime_services.c:454-459,545-563`).
- Komentar runtime menyebut "the launcher's Achievements tab", tapi tab itu belum ada di B4S maupun krixsan.

**Cara Utage:** tidak ada (Wii tidak punya trofi). Tampilannya bisa memakai kartu `B:Ui.java` / `B:Sheet.java`.

**Yang B4S perlu:**
- Java membaca `unlocked.txt`.
- Java membaca `sce_sys/trophy/trophy00.trp` dari `.pkg` pemain lewat pembaca PKG yang sudah ada. Gambar `TROPnnn.PNG`
  tidak terenkripsi, sama seperti cara runtime membacanya (`runtime/pcport/runtime_services.c:480-505`).
- Nama dan grade hanya dari `trophies.tsv` kalau pemain menyediakannya; tanpa itu tampil "Trofi #N".

**Risiko:**
- Nama trofi ada di TROPCONF yang terenkripsi dengan kunci trofi PS4 milik pemain. Kunci dan teks nama **tidak boleh**
  dibundel.
- Cheat menyalakan trofi tanpa usaha; tandai trofi yang terbuka saat cheat aktif kalau perlu.

### 8. Tombol screenshot (S, Java + satu fungsi JNI)

**Pemain dapat:**
- tombol "Screenshot" di menu jeda, dan opsi tombol kamera di layar sentuh;
- gambar langsung muncul di Galeri (`Pictures/B4S`).

**Kenapa penting:**
- Pemain suka berbagi momen BASARA.
- Fiturnya sudah jadi di native tapi hanya bisa dipicu tombol F12 keyboard.

**Cara Utage:** Utage tidak punya screenshot. Yang terdekat adalah "Save On-Screen Textures".

**Yang B4S perlu:**
- JNI `nativeScreenshot()` yang memanggil `VideoCore::RequestScreenshot(GameOnly)`, seperti F12
  (`runtime/gpu/shim/bbport_overlay.cpp:1588-1591`).
- Hasil PNG ditulis ke `user/screenshots` (`runtime/gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp:451-454,472-528`).
  Java menyalinnya ke MediaStore.

**Risiko:**
- Gambar berukuran render (misalnya 960x540 di Kualitas), sebelum GSR (`vk_presenter.cpp:1339-1342`, file yang sama).
  Jelaskan itu di teks tombolnya.
- Readback sekali per tekan; biayanya kecil.

### 9. Cheat anti-grind (M, generator patch + varian modul + UI)

**Pemain dapat:**
- uang 9.999.999 yang tidak berkurang;
- medali Tenka;
- Inro (poin pertumbuhan);
- Toishi;
- Tamahagane.

Semuanya sebagai sakelar di Lanjutan › Cheat dan di menu jeda, di samping 1 Hit Kill, Basara dan Drive.

**Kenapa penting:**
- Grinding adalah keluhan utama game ini (trofi, senjata 1–7 untuk 40 karakter).
- Capcom bahkan menjual DLC "buka semua".

**Cara Utage:** `U:SettingsMenu.java:1211-1304` (uang dengan angka, "Set Now", More Cheats), `U3/runtime/src/cheats.cpp`,
`U3/runtime/src/cheats_extra.cpp`. Sumber B4S sendiri tetap krixsan:
- `KX/launcher/basara4_cheats.py:236-332`: 7 cheat; byte asli dicek sebelum ditulis di `:368-375`.
- `docs/research/cheats.md`: cara B4S memasang cave dan flag.

**Yang B4S perlu:**
- tambah ke `tools/bbprobe/make_cheats.py` dengan byte flag baru;
- flag ke `B4S_CHEATS`;
- varian modul `librecomp` untuk fungsi yang di-hook, karena fungsi itu lari di FEX (`docs/research/cheats.md:49-58`);
- baris UI.

**Risiko:**
- **Lisensi:** data GoldHEN (Q8Despair) ada di repo GPL-3.0, dan kepala file krixsan menyebut GPL-2.0-or-later
  sementara README-nya MIT. Cek sebelum dikirim.
- Cheat yang dipakai untuk trofi atau cerita bisa merusak pengalaman, jadi tetap matikan secara bawaan dengan
  peringatan.
- Hanya untuk v1.02.

### 10. Backup save otomatis setiap main (S, Java saja)

**Pemain dapat:**
- salinan save otomatis setiap kali game dimulai, 10 terakhir disimpan;
- "Batalkan impor terakhir";
- "Pulihkan backup" dengan tanggal dan jam.

**Kenapa penting:**
- SB4 hanya punya satu slot autosave.
- Port ini masih eksperimental: crash saat menyimpan bisa merusak satu-satunya save.

**Cara Utage:** `U:SaveData.java:278-327` (`latest.zip`, salin dan pulihkan otomatis), `U:SaveData.java:158-179`
(batalkan impor).

**Yang B4S perlu:**
- memakai mesin backup yang sudah ada: `B:SaveData.java` (`KEEP_AUTO` di `:59`), `B:SaveManager.java`;
- dipanggil di awal `B:GameActivity.java` sebelum runtime mulai.

**Risiko:**
- Save sekitar 3,7 MB, jadi biaya ruangnya kecil.
- Jangan menyalin saat game sedang menulis. Lakukan sebelum runtime start saja.

### 11. Reset dan Bersihkan, dan Opsi Pengujian yang aman (S, Java saja)

**Pemain dapat:** satu lembar centang berisi:
- reset setelan;
- hapus cache shader/pipeline;
- hapus env.txt;
- hapus log.

**Di Opsi Pengujian:**
- "Tempel dari clipboard" untuk baris `KEY=VALUE` yang dikirim tim;
- baris uji kedaluwarsa sendiri setelah 3 kali start.

**Kenapa penting:**
- Cache pipeline yang rusak pernah membuat setiap start crash. Penyelesaian sementaranya dulu menyuruh tester
  mengganti `BB_GPU_USER_DIR` lewat env.txt.
- env.txt yang tertinggal mencemari uji (catatan sesi 2026-12-06).
- B4S sekarang hanya punya "Hapus Cache Data Game" (`B:SettingsPage.java:202-207`).

**Cara Utage:** `U:DevTools.java:328-498` (Reset dan Clear) dan `U:DevTools.java:32-316` (kartu opsi, tempel,
`env_runs_left`).

**Yang B4S perlu:**
- Java saja: folder GPU dari `BB_GPU_USER_DIR` (`B:GameActivity.java:135`), env.txt, log.
- Hitung start di `B:GameActivity.java`.

**Risiko:** hapus cache shader berarti start berikutnya lebih lama. Beri tahu di teks.

### 12. Pemulihan otomatis setelah masalah (S–M, Java saja)

**Pemain dapat:**
- start pertama langsung memakai "Setelan disarankan" untuk GPU-nya;
- setelah GPU device lost, start berikutnya menurunkan satu langkah (preset lebih ringan, lalu bayangan mati, lalu
  30 fps) dengan pesan;
- driver custom yang membuat start crash dikembalikan ke Otomatis.

**Kenapa penting:**
- Kesan pertama di HP lemah sekarang ditentukan bawaan Kualitas (`B:AppFiles.java:78-94`).
- Tester sering tidak tahu harus mengubah apa.

**Cara Utage:** `U:DeviceProfile.java:36-74` (sekali per instalasi), `U:GpuDrivers.java:87-119` (turun langkah
setelah device lost), `U:GpuDrivers.java:224-260` (penanda start, kembali ke driver sistem).

**Yang B4S perlu:**
- memakai `AppFiles.applyRecommended` (`B:AppFiles.java:324-331`) di start pertama;
- membaca penanda device lost yang sudah ditulis runtime (`gpu_stall.txt`, `B:CrashReport.java`);
- satu penanda start di `B:GameActivity.java`.

**Risiko:** perubahan otomatis bisa mengejutkan. Selalu tampilkan apa yang diubah dan sediakan "Kembalikan".

### 13. Menu jeda yang lebih lengkap (M, Java + sedikit JNI)

**Pemain dapat:**
- "Mulai ulang game" yang menyebut setelan yang menunggu restart;
- setelan yang bisa langsung berlaku tanpa keluar (HUD sudah, cheat sudah, batas FPS kalau runtime mengizinkan);
- tombol screenshot (usulan 8) dan daftar pemain (usulan 5).

**Kenapa penting:**
- Sekarang mengubah preset berarti keluar ke launcher, lalu ke Pengaturan, lalu Main lagi.
- Utage menaruh semua setelan di menu jeda.

**Cara Utage:** `U:GameActivity.java:896-923` (`confirmRestart`, `restartGame` lewat launcher di proses baru),
`U:SettingsMenu.java:1653-1709` (tanda "⟳ Restart" dan hitungannya).

**Yang B4S perlu:**
- `B:PauseMenu.java`: bagian Grafis yang memanggil baris yang sama dengan `B:SettingsPage.java`;
- restart lewat `LauncherActivity`;
- JNI kecil untuk batas FPS live, kalau `B4S_FRAME_CAP` bisa dibaca ulang.

**Risiko:** preset B4S berupa file patch yang dimuat saat start, jadi preset tetap butuh restart. Jangan menjanjikan
perubahan langsung.

### 14. Overlay performa yang bisa diatur (S–M, Java + native kecil)

**Pemain dapat:**
- gaya Bar atau Minimal (angka FPS besar di pojok);
- pilih item (FPS, CPU, GPU, RAM, suhu, grafik frame);
- lembar "Arti angka" yang muncul pertama kali overlay dinyalakan.

**Cara Utage:** `U:SettingsMenu.java:221-258,326`, `U3/runtime/src/settings_overlay.cpp:1543-1805` (bitmask
`kOverlay*`).

**Yang B4S perlu:** bitmask lewat env/JNI ke `Hud()` (`runtime/gpu/shim/bbport_overlay.cpp:1253-1340`), dan baris
di `B:SettingsPage.java` dan `B:PauseMenu.java`.

**Risiko:** kecil.

Sekalian perbaiki teks yang salah: Pengaturan menyebut overlay di "Pojok kiri atas" (`B:SettingsPage.java:117`),
padahal bar digambar di tengah atas (`runtime/gpu/shim/bbport_overlay.cpp:1169,1277`).

### 15. Launcher dalam bahasa Inggris (M, Java saja)

**Pemain dapat:** pilihan bahasa UI Otomatis / Indonesia / English.

**Kenapa penting:**
- Peminat SB4 internasional (petisi, Steam, issue di B4S-PS3).
- Pesaing `lxnis` berbahasa Inggris.
- Semua teks B4S ditulis langsung dalam bahasa Indonesia di kode.

**Cara Utage:**
- `U:Tr.java:19-58` (59 baris): teks sumber jadi kunci, file pasangan `TAB`, teks yang tidak ketemu tetap teks
  sumber;
- `U3/app/src/main/assets/lang/id.txt` (1176 baris);
- tombol ID/EN di `U:LauncherActivity.java:601-609`.

**Yang B4S perlu:**
- bungkus semua teks dengan `Tr.t(...)`;
- file `assets/lang/en.txt` (Indonesia → Inggris);
- satu baris pilihan bahasa.

**Risiko:** setiap teks baru harus ditulis dua kali. Agen perlu aturan "tambahkan ke en.txt" di `docs/DEVELOPMENT.md`.

---

## 5. Quick win untuk build berikutnya (hampir semuanya Java)

Kelimanya tidak menyentuh `libmain.so` atau `librecomp.so`, jadi bisa ikut build Java berikutnya. Uji di HP:
Poco X6 dan satu Mali.

1. **Opasitas, getar dan ukuran tombol sentuh** (bagian dari usulan 1).
   - Slider opasitas 0–100 % (`B:TouchControlsView.java:128` sudah punya field-nya).
   - Sakelar "Getar saat sentuh" (`B:TouchControlsView.java:260`).
   - "Ukuran semua tombol" di `B:LayoutEditorActivity.java`.
   - Tambahkan juga di menu jeda › Kontrol.
2. **Layanan sesi foreground** (usulan 2): `GameSessionService` baru, dua izin di manifest, panggilan start/stop di
   `B:GameActivity.java`.
   - Uji: buka battle, pindah ke WhatsApp 2 menit, kembali.
3. **Remap gamepad dan petunjuk Pemain 2** (bagian dari usulan 5).
   - Lembar "Tekan tombol" seperti `U:GamepadButtons.java` yang menulis `pad.<input>=` ke `/sdcard/B4S/basara.ini`;
     runtime sudah membacanya.
   - Tambah teks "Pemain 2: sambungkan gamepad kedua, tekan Back/Select di layar pilih karakter".
   - Belum termasuk mode sentuh = P1.
4. **"Yang baru" dan "Panduan game"** (usulan 3, dan bagian catatan rilis dari usulan 4).
   - Dua halaman teks dari `assets`, dibuka dari Tentang.
   - "Yang baru" tampil sekali per `versionCode`.
   - Isi diambil dari `CHANGELOG.md` dan `docs/release/0.1.4.md` bagian A.
5. **Reset dan Bersihkan, plus backup save setiap main** (usulan 10 dan 11).
   - Lembar centang: hapus cache shader, reset setelan, hapus env.txt, hapus log.
   - `SaveData` membuat backup otomatis sebelum runtime start.

**Hampir quick win:** tombol screenshot (usulan 8). Java-nya kecil, tapi butuh satu fungsi JNI, jadi ikut build
native berikutnya.

---

## 6. Fitur Utage yang tidak disarankan untuk B4S (sekarang)

| Fitur | Alasan |
|---|---|
| Save state (`U3/runtime/src/hle/savestate.cpp`, 1515 baris) | Utage menyimpan RAM Wii dan thread HLE yang diparkir. Di B4S itu berarti memori tamu PS4 bergigabyte, keadaan FEX dan modul native, dan keadaan GPU/Vulkan: desain baru dari nol, bukan port |
| Kecepatan game 110–200 % dan FPS tanpa batas | Cutscene SB4 bisa hang pada fps tinggi (https://github.com/shadps4-emu/shadPS4/issues/4205). Krixsan juga masih memakai watchdog untuk cutscene yang membeku (`KX/CHANGELOG.md:29-30`). Batas 30/60 yang ada sudah cukup |
| Perekam video dalam aplikasi | L: readback presenter dan sadapan audio di runtime, pada HP yang sudah dibatasi GPU/CPU. Perekam layar bawaan HP dengan opasitas tombol 0 % (quick win 1) sudah menutup kebutuhan |
| Kode Gecko, mode potret, pilihan renderer, alat dump tekstur | Khusus Wii, atau tidak cocok untuk game lanskap dengan satu renderer Vulkan |
| Toggle efek krixsan (`effect_*`, `skip_intro`, `debug_camera`, ultrawide) | Dideklarasikan di `KX/gpu/shim/bbport_settings.h:42-65` tapi tidak ada jalur yang menerapkannya. Jangan diiklankan tanpa diverifikasi |
| Discord Rich Presence, telemetri | Tidak diimplementasikan di hulu, dan nilainya kecil di Android |

---

## 7. Keputusan yang perlu dari owner

1. **Hosting daftar versi untuk updater** (usulan 4): repo rilis publik, atau satu JSON publik yang menunjuk ke
   Pixeldrain. Juga kunci tanda tangan rilis sebelum rilis publik.
2. **Kanal dukungan:** tombol "Kirim Log ke Telegram" seperti Utage (`U:LogShare.java:357-439`) butuh nama grup atau
   akun B4S. Begitu juga tombol Saweria.
3. **Bahasa:** mulai dari pengelola mod (tahap 1) saja, atau sekalian merencanakan terjemahan sendiri (tahap 2, L).
4. **Lisensi cheat:** data cheat GoldHEN berlisensi GPL-3.0 (usulan 9).
5. **Co-op:** boleh diiklankan sebagai eksperimental untuk HP kelas atas?

## 8. Catatan kecil yang ditemukan

- `B:SettingsPage.java:117` "Pojok kiri atas" tidak cocok dengan posisi bar di tengah atas
  (`runtime/gpu/shim/bbport_overlay.cpp:1277`).
- `docs/research/cheats.md` sudah usang:
  - menyebut "6 writes, 371 B" (`:15`), padahal `patches-cheats.bin` sekarang 657 B;
  - menyebut cheat ada di tab Game overlay (`:4`), padahal sekarang di bagian Cheat `B:PauseMenu.java`.
- Rilis PC v2.1.2 tidak sengaja ikut membawa save milik orang lain (`user\savedata\1\CUSA01159\…`), sebuah log, dan
  path `game_dir` developer (`basara.ini:70`). Jangan ada berkas dari paket itu yang masuk ke APK atau repo B4S.
