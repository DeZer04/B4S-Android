# Fitur berikutnya untuk pemain dan tester (11 Desember 2026)

Agen FEATNEXT, branch `feat-next` (worktree `wt-featnext`, dari `static-recomp` c0cf972). Bahan:
[fitur-tambahan-2026-12-08.md](fitur-tambahan-2026-12-08.md), [CHANGELOG.md](../../CHANGELOG.md) sampai 1.2.0, kode
launcher (`app/src/main/java/io/github/dezer04/b4s/`), dan catatan log tester (lokal, tidak di repo).

**Bukan bagian dokumen ini:** optimasi mesin (adviser lain) dan save state (agen lain). Ide yang menyentuh keduanya
ditandai.

## 0. Yang sudah ada sejak 8 Desember

Dari 15 usulan [fitur-tambahan-2026-12-08.md](fitur-tambahan-2026-12-08.md), sebagian besar sudah masuk 1.0-1.2.0:
- kontrol sentuh: opasitas, ukuran semua tombol, getar sentuh, geser layar untuk kamera;
- layanan sesi foreground ("Game running");
- remap gamepad, gamepad OTG murah, "2 pemain: sentuh + gamepad";
- Reset dan Bersihkan, backup save otomatis tiap start, updater dalam aplikasi, "Yang baru", "Panduan game";
- launcher dua bahasa, wizard start pertama, kartu Rekomendasi;
- cheat Kebal, Mati / Unlimited / Trigger.

**Belum ada:** stik mengambang, getar game ke HP, screenshot, tab trofi, overlay ringkas, mulai ulang dari menu,
pemulihan otomatis, makro/turbo, mode kidal, ringkasan sesi, penanda momen untuk tester.

## 1. Daftar berperingkat

Peringkat = manfaat dibagi usaha, dengan bobot pada keluhan nyata di log tester.

**Kolom:**
- **Native:** perlu build `libmain.so` baru (rn4qsla) atau tidak (Java saja).
- **Usaha:** S sampai ~300 baris / 1 hari agen; M sampai ~1000 baris; L lebih.

| # | Fitur | Untuk | Native | Usaha | Risiko | Status |
|---|---|---|---|---|---|---|
| 1 | Ringkasan sesi terakhir + saran setelan | pemain, tester, dev | Java | S-M | rendah | usulan |
| 2 | Stik kiri mengambang | pemain sentuh | Java | S | rendah | **prototipe, dicoba di HP** |
| 3 | Tandai momen (penanda di game.log) | tester, dev | Java | S | sangat rendah | **prototipe, dicoba di HP** |
| 4 | Getar game di HP (rumble ke vibrator) | pemain sentuh | libmain kecil | S | rendah | usulan |
| 5 | Screenshot dari ≡ MENU | pemain, tester | libmain kecil | S | rendah | usulan |
| 6 | Catatan tester + pilihan isi di Kirim Log | tester, dev | Java | S | rendah | usulan |
| 7 | Peringatan cas dan panas sebelum main | pemain HP lemah | Java | S | rendah | usulan |
| 8 | Mulai ulang game dari ≡ MENU | pemain | Java | S | sedang | usulan |
| 9 | Mode kidal dan profil layout sentuh | pemain sentuh | Java | S-M | rendah | usulan |
| 10 | Tombol tahan dan turbo (aksesibilitas) | pemain | Java (sentuh) | M | sedang | usulan |
| 11 | Overlay ringkas (FPS di pojok) | pemain | libmain kecil | S-M | rendah | usulan |
| 12 | Tab Trofi | pemain | Java | M | sedang (lisensi) | usulan |
| 13 | Status patch bahasa di launcher dan log | pemain, dev | Java | S | rendah | usulan |
| 14 | Pemulihan otomatis setelah GPU hilang | pemain HP lemah | Java | M | sedang | usulan |
| 15 | Pintasan ikon aplikasi (Main, Kirim Log) | pemain | Java + XML | S | rendah | usulan |

## 2. Rincian

### 1. Ringkasan sesi terakhir + saran setelan (Java, S-M)

**Masalah nyata:**
- Laporan tester sering hanya "drop parah" atau "lebih lancar".
- Banyak log datang dengan "Statistik performa" mati. Catatan analisis lalu berbunyi "battle tak terdeteksi".
- Pemain tidak tahu apakah preset-nya cocok.

**Pemain dapat:** kartu di Beranda setelah kembali dari game, misalnya:

> Sesi terakhir: 31 menit · FPS 28 (terendah 22) · kecepatan game 100 % · GPU macet 0 · HP panas: CPU ditahan
> 1,0 GHz. Saran: preset Ringan [Terapkan].

**Cara kerja:**
- Baris `[perf] big cores: limit … MHz, now … MHz; X fps, mean frame Y ms; game speed Z%` selalu ada di game.log,
  sekali per detik, tanpa flag apa pun.
  - Contoh: log Xiaomi 15 1.2.0 punya 2.282 baris untuk 39 menit.
- Detik dengan fps 0 (latar belakang, menu dibuka) dibuang.
- `last_crash.txt` sudah memuat cara sesi berakhir dan "gpu stall: N times".
- `SessionSummary.java` (baru) membaca game.log sekali di thread latar saat launcher kembali (`LauncherActivity`
  onResume, setelah `CrashReport`), lalu menyimpan hasilnya di prefs.
- `HomePage` menampilkan kartunya.
- Saran memakai tangga preset yang sudah ada (`Recommendation`, `AppFiles.PRESET_*`). Aturannya: p10 di bawah 80 % dari
  batas FPS selama lebih dari 5 menit battle → satu langkah lebih ringan.
- Satu baris yang sama ditambahkan ke caption Kirim Log (`LogShare`), jadi angka ikut terbawa walau log tidak dibuka.

**Risiko:**
- game.log bisa 6-7 MB. Bacalah sebagai stream, satu kali, di thread latar.
- Format baris perf bisa berubah. Siapkan tes host dengan potongan log (buatan sendiri, bukan log tester).
- Saran bisa salah di HP yang ditahan panas. Kalau big core ditahan, sebut panas dulu, baru preset.

**Uji:**
- Host: parser dijalankan pada log 1.2.0 milik sendiri dari Poco X6.
- HP: main 5 menit, keluar, lalu kartu tampil dengan angka yang sama dengan `bench_clean.py`.

### 2. Stik kiri mengambang (Java, S): prototipe

Lihat bagian 3.

**Langkah berikutnya:**
- dead zone kecil yang terlihat di layar;
- pilihan "ikuti jari" (basis ikut bergeser bila ibu jari keluar lingkaran);
- tampilkan juga di Pengaturan › Dasar.

### 3. Tandai momen (Java, S): prototipe

Lihat bagian 3.

**Langkah berikutnya:**
- `tools/phone/bench_clean.py` mencetak setiap `TESTER MARK` dengan 10 detik baris perf di sekitarnya;
- caption Kirim Log menyebut "N tanda";
- tombol gamepad (misalnya Select ditahan 1 detik) untuk menandai tanpa membuka menu;
- nyala bawaan di build `-dev` untuk tester.

### 4. Getar game di HP (libmain kecil + Java, S)

**Masalah:** pemain sentuh adalah mayoritas. Getaran game (`scePadSetVibration`) sekarang hanya ke gamepad
(`runtime/pcport/runtime_pad.c` `pad_vibration`), jadi pukulan, BASARA dan ledakan terasa "datar".

**Cara kerja:**
- `pad_vibration`: saat tidak ada gamepad untuk handle itu (atau port sentuh di mode 2 pemain), simpan dua nilai
  motor dan waktunya di atomik.
- `app_android.c`: tambah `nativeRumble()` (pola `nativeTakeMenuRequest`).
- `GameActivity`: baca nilai itu setiap ~33 ms selama game di depan, lalu panggil `Vibrator` dengan
  `VibrationEffect.createOneShot(…, amplitude)`. Kalau HP tidak bisa mengatur amplitudo, pakai durasi saja. Berhenti saat
  menu dibuka atau saat jeda.
- Pengaturan › Kontrol "Getar game di HP" (mati bawaan) dan slider kekuatan, juga di ≡ MENU › Kontrol.

**Risiko:**
- Baterai, dan getar yang mengganggu. Batasi 20 Hz.
- Panggilan binder di thread UI: kecil pada 20 Hz, dan `FrameGate` tidak terlibat.

**Uji:** battle di Poco X6. `dumpsys vibrator_manager` menunjukkan efek yang diputar, game.log mencatat jumlahnya per
menit.

### 5. Screenshot dari ≡ MENU (libmain kecil + Java, S)

**Cara kerja:**
- Fiturnya sudah ada di native, `VideoCore::RequestScreenshot(GameOnly)` (`runtime/gpu/shim/bbgpu.cpp:543`), tapi
  hanya dipicu F12 (`bbport_overlay.cpp:1685`).
- JNI `nativeScreenshot()`.
- ≡ MENU: "Ambil screenshot" menutup menu, frame berikutnya ditangkap, lalu Java menyalin PNG ke MediaStore
  `Pictures/Basara 4 Sumeragi`.

**Juga untuk:**
- Kirim Log: screenshot terakhir ikut di zip, kalau tester mau;
- save state (agen lain): gambar kecil per slot.

**Risiko:** gambar berukuran render (540p di Kualitas). Sebutkan di teks tombol.

**Uji:** HP, cek file di Galeri.

### 6. Catatan tester + pilihan isi di Kirim Log (Java, S)

**Masalah:** keterangan tester datang lewat chat dan terpisah dari zip ("macet di loading tinggal masuk map").

**Cara kerja:** `LogShare` membuka lembar dengan:
- kotak teks "Apa yang terjadi?", disimpan sebagai `catatan.txt` di zip;
- centang "sertakan screenshot terakhir" (dari usulan 5);
- pilihan sesi: terakhir atau sebelumnya (game.log / game-prev.log).

**Risiko:** teks pribadi ikut terbagi. Tulis jelas bahwa isinya ikut dikirim.

**Uji:** buka zip hasil share di PC.

### 7. Peringatan cas dan panas sebelum main (Java, S)

**Masalah:** saran yang berulang di catatan tester: "jangan main sambil dicas", "HP didinginkan". Big core ditahan
1,0-1,3 GHz di banyak log.

**Cara kerja:**
- `ACTION_BATTERY_CHANGED` (sticky, tanpa izin): status cas dan suhu baterai;
- `PowerManager.getCurrentThermalStatus()`;
- saat Main ditekan, kalau HP dicas dan baterai ≥ 40 °C, atau status panas ≥ MODERATE, tampilkan catatan yang tidak
  memblokir, seperti peringatan memori yang sudah ada (`LauncherActivity`), sekali per sesi;
- sakelar di Pengaturan › Performa di samping "Peringatan memori";
- nilainya juga dicatat di device.txt.

**Risiko:** mengganggu. Tampilkan sekali dan sediakan "jangan tampilkan lagi".

**Uji:** Poco X6 selalu dicas (stay-awake), jadi catatan harus muncul. Uji juga dengan dicabut.

### 8. Mulai ulang game dari ≡ MENU (Java, S)

**Pemain dapat:** "Mulai ulang" di footer menu, untuk setelan yang baru berlaku di start berikutnya (preset,
bayangan, driver, HUD).

**Cara kerja:**
- jalur keluar yang sudah ada (`GameActivity.confirmLeave`);
- penanda di prefs, lalu `LauncherActivity` membuka game lagi (extra `autostart` sudah ada untuk tes).

**Risiko:**
- Progres sejak autosave terakhir hilang. Sebutkan di dialog.
- Waktu matinya proses `:game` sebelum start baru harus ditunggu.

**Juga untuk:** save state memakai jalur restart yang sama.

**Uji:** HP, ganti preset di launcher lalu Mulai ulang. game.log baru memakai preset baru.

### 9. Mode kidal dan profil layout sentuh (Java, S-M)

**Cara kerja:**
- `TouchLayout`: transformasi cermin (x → 1-x untuk setiap kontrol, stik kiri ↔ kanan, D-pad pindah ke kanan);
- tiga profil bernama (misalnya Sendiri / 2 pemain / Tablet) di `LayoutEditorActivity`;
- satu prefs per profil.

**Risiko:** kecil. Kamera geser harus ikut pindah ke kiri (`CAMERA_LEFT_EDGE`).

**Uji:** screenshot editor.

### 10. Tombol tahan dan turbo (Java untuk sentuh, M)

**Untuk:** pemain dengan tangan cepat lelah, dan grinding panjang (43 trofi grinding).

**Cara kerja:**
- di editor layout, per tombol: "Tahan" (sekali ketuk = ditekan sampai diketuk lagi) dan "Turbo" (ditekan-dilepas
  10×/detik selama disentuh);
- di `TouchControlsView`, bit yang dikirim lewat `onTouchState`;
- gamepad: menyusul (perlu remap di runtime).

**Risiko:**
- Turbo di menu bisa melompati pilihan.
- Latch pad runtime (`B4S_PAD_BUFFERED`) harus melihat setiap tekan. Uji dengan baris "Pad input".

**Uji:** `BB_FRAME_STATS=1`, baris "Pad input": tekanan diterima sama dengan dilihat game.

### 11. Overlay ringkas (libmain kecil, S-M)

**Pemain dapat:** gaya "Minimal", hanya angka FPS di pojok. Bar sekarang menutup tengah atas.

**Cara kerja:** bitmask `B4S_HUD_STYLE` ke `Hud()` (`runtime/gpu/shim/bbport_overlay.cpp`, `b4s/perf_android.c`
`b4s_hud_set`), plus pilihan di Pengaturan dan ≡ MENU › Performa.

**Risiko:** kecil. Overlay di Mali pernah menggambar garis (dev40). Uji di Mali juga.

### 12. Tab Trofi (Java, M)

**Cara kerja:**
- runtime sudah menulis `<user>/trophies/CUSA01159/unlocked.txt` (`runtime/pcport/runtime_services.c:454-511`);
- Java menampilkan "x dari N" dan ikon dari paket pemain lewat pembaca `.pkg` yang ada.

**Risiko:** nama trofi terenkripsi di TROPCONF. Jangan bundel nama atau kunci. Tanpa `trophies.tsv` milik pemain,
tampilkan "Trofi #N".

### 13. Status patch bahasa di launcher dan log (Java, S)

**Masalah nyata:**
- Tester memakai update 01.02 hasil modifikasi (patch Inggris / Indonesia buatan komunitas). Paket itu lolos cek dan
  jalan (log Xiaomi 15, 1.2.0).
- Launcher dan device.txt tidak menyebutnya. Dev tidak tahu apakah bug datang dari paket yang diubah.

**Cara kerja:** `GameSource` / `GamePreparer` membandingkan ukuran dan content ID update dengan ciri update resmi 01.02.
Kalau beda: "Update 01.02 (diubah)" di Beranda › status dan di device.txt.

**Batas:**
- Tidak ada unduhan, tautan, atau nama patch pihak ketiga di aplikasi.
- Tahap berikutnya (mod folder longgar, `BB_MODS_DIR` banyak folder) perlu native kecil.

**Uji:** paket resmi vs paket buatan uji (header saja), di tes host `GameSource`.

### 14. Pemulihan otomatis setelah GPU hilang (Java, M)

**Cara kerja:**
- `CrashReport` sudah membedakan device lost (kode 23), SIGKILL, crash native;
- start berikutnya menawarkan satu langkah lebih ringan otomatis (preset, lalu bayangan, lalu batas FPS), dengan
  "Kembalikan";
- driver yang membuat start crash dua kali dikembalikan ke Otomatis.

**Risiko:** perubahan yang mengejutkan. Selalu tampilkan apa yang diubah.

**Uji:** `B4S_TEST_DEVICE_LOST` (env uji, belum ada) atau log rekaman.

### 15. Pintasan ikon aplikasi (Java + XML, S)

**Pemain dapat:** tekan lama ikon untuk memilih "Main", "Kirim Log", "Pengaturan".

**Cara kerja:**
- `res/xml/shortcuts.xml` statis;
- `LauncherActivity` membaca extra (autostart sudah ada).

**Risiko:** rendah. Lite punya package sendiri, jadi butuh file per flavor (`app/src/lite/res/xml`).

**Uji:** tekan lama ikon di HP.

## 3. Prototipe yang dibuat dan uji di Poco X6

**Branch dan build:**
- Branch `feat-next`. Commit dba22ce (stik), 77eeb6b (tanda), c8f7877 (baris log stik).
- Java saja. `libmain.so` tetap 1.2.0 (sha256 `20bd9b51…`, diambil dari APK rilis).
- APK uji `1.2.0-featnext1`, versionCode 131, kunci rilis, dua edisi.
- `check_strings.py --aapt2 none`: OK, 1465 string di kedua bahasa.

**Uji di HP:** Poco X6, Lite, 11 Desember 23:13-23:24, kunci HP dipegang FEATNEXT. Save dibackup dulu ke
`local/phone-backup/20261211-231326-featnext` (5 file, md5 sama). Setelah uji, APK rilis Lite 1.2.0 dipasang kembali.

### Fitur 1: Stik kiri mengambang

**Cara kerja:**
- Sakelar "Stik kiri mengambang" (`touch_float_stick`, mati bawaan) ada di Pengaturan › Kontrol dan ≡ MENU › Kontrol.
  Di menu game sakelar ini langsung berlaku.
- Jari yang mendarat di area kosong kiri bawah memindahkan dasar stik ke bawah jari, dengan simpangan mulai dari nol:
  - area: 40 % lebar dari kiri, di bawah 30 % tinggi;
  - tidak berlaku di tombol, D-pad, atau stik kanan yang dipindah pemain.
- Saat jari diangkat, stik kembali ke tempatnya (tempat dari layout pemain).

**Hasil di main menu game:**

| Uji | Gerakan | Hasil |
|---|---|---|
| A: mati | sentuh (700,450), geser ke (850,450) | tidak ada yang terjadi: stik diam di tempatnya, pilihan menu tetap 戦国創世・極 |
| Nyalakan dari ≡ MENU › Kontrol | | game.log: `B4S UI: touch: floating left stick on` |
| B: nyala | gerakan yang sama | dasar stik digambar di (700,450) dengan knob ke kanan, stik di tempat asal hilang selama ditahan. Game menerima stik ke kanan: pilihan menu berputar beberapa item (ditahan ~1 s, berulang). Setelah jari diangkat, stik kembali ke tempatnya |
| D-pad, stik nyala | tekan panah kanan D-pad | D-pad tetap D-pad (panah menyala, stik tidak pindah), menu bergerak |
| Persisten | | Pengaturan › Kontrol di launcher menunjukkan sakelar nyala (ditulis proses game) |

**Ditemukan dan diperbaiki (c8f7877):** baris log awal "floating left stick off/on" yang ditulis di `onCreate` hanya masuk
logcat, karena log game belum dibuka. Baris pertama sekarang ditulis saat layout pertama surface, sama seperti baris
`surface view at`.
- Sudah dikompilasi (kedua edisi).
- **Belum dipasang di HP.**

### Fitur 2: Tandai momen

**Cara kerja:**
- Sakelar Pengaturan › Diagnostik › "Tandai momen di menu game" (`tester_marks`, mati bawaan).
- Kalau nyala, ≡ MENU › Umum mendapat kartu "Tandai momen ini" dengan 5 pil: Tersendat / Gambar / Suara / Kontrol /
  Lainnya.

**Hasil di HP:** dua ketukan (Kontrol, lalu Gambar). Toast "Tanda #1 (Kontrol) dicatat di game.log", kartu menunjukkan
"2 tanda di game ini". Di game.log, tepat setelah `Menu: open (the game waits)`:

```
B4S UI: TESTER MARK #1: controls; the menu opened at 23:18:39 (18 s ago), 3 min 19 s into this game
B4S UI: TESTER MARK #2: picture; the menu opened at 23:18:39 (22 s ago), 3 min 19 s into this game
```

"3 min 19 s" cocok dengan start game 23:15:20.

**Lain-lain:**
- Tidak ada error baru di game.log. Satu-satunya `[ERROR]` adalah baris recomp biasa.
- Game ditutup dengan Keluar game (`onDestroy (finishing true …)`).
- Kedua sakelar dan level Pengaturan (Dasar) dikembalikan seperti semula sebelum APK rilis dipasang lagi.

**Catatan untuk koordinator:**
- `/sdcard/B4S-Lite/env.txt` di HP masih berisi baris uji agen lain: `BB_PAD_FILE`, `B4S_GPU_STATS=1`,
  `BB_FRAME_STATS=1`, `B4S_FPS_LIMIT=60`, `B4S_CPU_STATS=1`, `B4S_JOB_GUARD=0`. Tidak diubah oleh FEATNEXT.
- Screenshot hanya di `build/phone-featnext/` di worktree (gitignored, berisi gambar game, tidak untuk repo).

## 4. Tiga yang dikerjakan berikutnya

1. **Ringkasan sesi + saran (1).**
   - Java saja, dan memakai baris perf yang selalu ada.
   - Setiap sesi tester menjadi angka tanpa harus menyalakan "Statistik performa". Dari catatan log tester, ini
     kekurangan yang paling sering.
   - Pemain dapat saran preset yang konkret.
2. **Getar game di HP (4).**
   - Pemain sentuh adalah mayoritas, dan game aksi ini terasa jauh lebih hidup dengan getar.
   - Perubahan native kecil (satu atomik dan satu getter JNI).
   - Bisa ikut build libmain berikutnya milik adviser optimasi, jadi tidak perlu build sendiri.
3. **Screenshot dari ≡ MENU + catatan di Kirim Log (5 + 6).**
   - Satu JNI kecil membuka screenshot yang sudah ada di native.
   - Ditambah kotak "Apa yang terjadi?" di Kirim Log, laporan tester datang dengan gambar, kata-kata dan tanda
     (fitur 3) dalam satu zip.
   - Gambar yang sama juga bisa dipakai agen save state untuk thumbnail slot.
