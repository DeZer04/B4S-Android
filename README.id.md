<p align="center">
  <img src="app/src/main/res/drawable-xxxhdpi/b4s_emblem.webp" alt="Logo Basara 4 Sumeragi" width="160">
</p>

<h1 align="center">Basara 4 Sumeragi</h1>

<p align="center">
  <b>Sengoku Basara 4 Sumeragi (PS4) di HP Android: port fan tidak resmi untuk arm64.</b>
</p>

<p align="center">
  <a href="https://github.com/PotatoRecomp/B4S-Android/releases/latest"><img alt="Rilis terbaru" src="https://img.shields.io/github/v/release/PotatoRecomp/B4S-Android?label=rilis"></a>
  <a href="https://github.com/PotatoRecomp/B4S-Android/releases"><img alt="Unduhan" src="https://img.shields.io/github/downloads/PotatoRecomp/B4S-Android/total?label=unduhan"></a>
  <a href="LICENSE"><img alt="Lisensi: GPL-2.0-or-later" src="https://img.shields.io/badge/lisensi-GPL--2.0--or--later-blue"></a>
  <img alt="Android 11+, arm64" src="https://img.shields.io/badge/Android-11%2B%20%C2%B7%20arm64-3DDC84?logo=android&logoColor=white">
</p>

<p align="center">
  <a href="https://saweria.co/deozz"><img alt="Dukung di Saweria" src="https://img.shields.io/badge/%E2%98%95%20Saweria-Dukung%20DeZer04-f2a31a?style=for-the-badge"></a>
  <a href="https://paypal.me/dezerox"><img alt="Dukung lewat PayPal" src="https://img.shields.io/badge/PayPal-Dukung%20DeZer04-0070ba?style=for-the-badge&logo=paypal&logoColor=white"></a>
</p>

<p align="center">
  <a href="README.md">English</a> · <b>Bahasa Indonesia</b>
</p>

> [!IMPORTANT]
> **Ini port fan tidak resmi.** Tidak berafiliasi dengan dan tidak didukung oleh Capcom maupun Sony Interactive
> Entertainment. "Sengoku BASARA" adalah merek dagang Capcom.
>
> **Tidak ada file game di sini.** Kamu butuh salinan game milikmu sendiri (PS4, Jepang, CUSA01159) beserta update
> 01.02-nya. Jangan pernah mengunggah atau membagikan file game di issue, pull request, atau di mana pun di proyek ini.

**Isi:** [Unduh](#unduh-dan-pasang) · [Yang baru](#yang-baru-di-120) · [Fitur](#fitur) ·
[HP](#hp-yang-didukung-dan-perkiraan-performa) · [Preset](#preset-grafis) ·
[Driver GPU](#driver-gpu) · [Mulai cepat](#mulai-cepat) · [FAQ](#masalah-dan-faq) · [Save](#save) ·
[Cara kerja](#cara-kerja) · [Build](#build-dari-source) · [Dokumentasi](#dokumentasi) ·
[Kredit](#kredit-dukungan-dan-lisensi)

## Unduh dan pasang

APK ada di **[halaman Releases](https://github.com/PotatoRecomp/B4S-Android/releases/latest)**, masing-masing dengan
SHA-256-nya. **Halaman unduh, [dezer04.github.io/B4S-Android](https://dezer04.github.io/B4S-Android/)**, dibuka di HP
yang akan dipakai main, memilih sendiri satu dari empat APK yang cocok (edisinya dari GPU HP, ARMv8.0 dari CPU-nya)
dan menautkannya dari rilis terbaru.

| APK | Apa itu |
|---|---|
| `b4s-<versi>-android-arm64.apk` | **Basara 4 Sumeragi**, aplikasi biasa. Pilih ini kecuali salah satu baris di bawah lebih cocok untuk HP-mu. |
| `b4slite-<versi>-android-arm64.apk` | **Basara 4 Sumeragi Lite**, aplikasi terpisah yang lebih ringan untuk HP lemah: folder datanya sendiri (`/sdcard/B4S-Lite`), HUD minimal menyala, setelan saran yang lebih ringan dan hanya preset ringan. Terpasang di samping aplikasi biasa. |
| `b4s-<versi>-android-armv8.0.apk` | **Edisi ARMv8.0** dari aplikasi biasa (mulai 1.2.0), untuk CPU tanpa instruksi baru yang dipakai APK biasa: CPU ARMv8.0 seperti Snapdragon 460/662/665/680/685 dan Helio G35/G37, serta Exynos 9820/9825/990 milik Samsung (Galaxy S10, Note10, S20). Launcher memberi tahu kalau HP-mu butuh edisi ini. Bisa dipasang di atas aplikasi biasa, dan sebaliknya. |
| `b4slite-<versi>-android-armv8.0.apk` | **Edisi ARMv8.0 dari Lite** (mulai 1.2.0), untuk CPU yang sama. Bisa dipasang di atas Lite, dan sebaliknya. |

- **Syarat:** Android 11 atau lebih baru, HP arm64, dan GPU dengan driver Vulkan 1.3 (untuk sebagian besar GPU
  launcher bisa mengunduhnya, lihat [Driver GPU](#driver-gpu)).
- **Update** dipasang langsung di atas versi yang ada, sejak 1.0, dan save serta setelan tetap aman. Aplikasi
  mengecek rilis baru di GitHub sendiri (Tentang › Cek Update). Masih pakai build uji 0.1.x? Uninstall dulu (1.0
  mengganti kunci tanda tangan); save di `/sdcard/B4S` tetap ada.
- **Nama baru:** mulai 1.2.0 aplikasinya bernama **Basara 4 Sumeragi**, bukan lagi B4S (Lite: Basara 4 Sumeragi
  Lite). Package, folder data (`/sdcard/B4S`, `/sdcard/B4S-Lite`), nama file APK, save dan setelan tidak berubah.

## Yang baru di 1.2.0

1.2.0 (versionCode 131) adalah rilis sesudah 1.1.0; build uji 1.1.1-devN mengarah ke rilis ini, dan 1.1.1-dev18 adalah
kandidat rilisnya. Daftar lengkapnya ada di [CHANGELOG.md](CHANGELOG.md) (bahasa Inggris) dan di halaman "Yang baru" di
launcher.

- **Nama dan logo baru:** Basara 4 Sumeragi (Lite: Basara 4 Sumeragi Lite). Package, folder dan save tidak berubah.
- **Tampilan launcher baru**, dalam Bahasa Indonesia atau English: gambar dari file game milikmu sendiri di Beranda,
  kartu **Rekomendasi untuk** GPU-mu yang memasang driver dan preset teruji dengan satu ketukan, Pengaturan dua
  tingkat (Dasar dan Lanjutan), halaman Driver GPU dan Diagnostik, dan **panduan awal 7 langkah**; launcher bisa
  dipakai dengan gamepad.
- **Gamepad USB/OTG** dengan tombol bernomor sekarang bisa dipakai, otomatis dipetakan seperti gamepad PS, dan
  **2 pemain** bisa main dengan layar sentuh + gamepad (layar terbagi).
- **Kontrol lebih responsif:** mode latensi rendah di semua GPU, geseran stik dan layar sentuh langsung dikirim.
- **Batas FPS Otomatis (maks 30 / maks 60)** dan Batas FPS kustom dari 15 sampai 60; preset **Kentang**, **1080p** dan
  **2K** (eksperimen); setelan Kualitas bayangan, Resolusi layar lebar dan Isi layar.
- **Cheat Kebal**; semua cheat sekarang hanya aktif saat battle.
- **Lebih cepat:** kode game hasil rekompilasi memakai LDAPR (POCO X6: FPS battle naik 2-5 %), dan `libmain.so`
  dibangun dengan ThinLTO dan PGO dari data main tester.
- **Perbaikan:** kode 139 setelah main lama; musik latar yang hilang setelah lagu berganti; suara yang telat setelah
  pindah aplikasi atau membuka ≡ MENU, atau makin telat saat main lama; tombol sentuh yang membeku setelah pindah
  aplikasi; kode 23 dengan Turnip di Adreno 8xx; "tidak merespons" saat GPU macet (PowerVR, Mali-G52); 1-2 fps di
  beberapa battle di Galaxy S26; bayangan 512/1024 yang berbintik.
- **Driver:** rekomendasi disusun ulang dari sekitar 560 sesi tester di 46 HP, per GPU dan chip (lihat
  [Driver GPU](#driver-gpu)).
- **APK ARMv8.0** untuk kedua edisi, untuk CPU lama.

## Fitur

- **Launcher dengan panduan awal.** Pemasangan baru dipandu 7 langkah: Cek HP, Izin file, File game, Siapkan,
  Driver GPU, Setelan, Siap. Langkah yang sudah beres lanjut sendiri.
- **File game milikmu, dibaca langsung.** Pilih game dasar, update 01.02 dan DLC (kalau ada) sebagai file `.pkg`,
  atau pakai folder `CUSA01159` hasil ekstrak. Tidak perlu disalin atau dibongkar dulu (ada juga pilihan Ekstrak).
- **Bahasa Indonesia atau English** (tombol ID / EN di Beranda). Dalam bahasa Inggris preset memakai nama Inggris:
  Quality, Balanced, Light, Super Light, Ultra Light, Potato, High. Log dan `env.txt` tetap memakai nama Indonesia.
- **Preset grafis** dari 270p sampai 2K, masing-masing dengan Bayangan aktif/mati, Kualitas bayangan, Layar lebar
  (eksperimen) dan Isi layar. Lihat [Preset grafis](#preset-grafis).
- **Batas FPS:** 30 secara bawaan, **Otomatis (maks 30)** dan **Otomatis (maks 60)**, atau angka sendiri dari 15
  sampai 60, dengan refresh rate layar yang menyesuaikan. Bisa diganti saat main di ≡ MENU › Performa. Kecepatan game
  tetap normal.
- **Rekomendasi per GPU.** Launcher tahu driver GPU, preset dan bayangan yang teruji untuk keluarga GPU-mu dan
  memasangnya dengan satu ketukan; halaman Driver GPU mengunduh driver yang disarankan.
- **Gamepad**, termasuk gamepad USB/OTG, bahkan yang murah dengan tombol bernomor (dipetakan otomatis). Tombol bisa
  diatur ulang di Pengaturan › Kontrol › Gamepad, gamepad kedua untuk Pemain 2, dan launcher juga bisa dipakai
  dengan gamepad.
- **Kontrol layar sentuh** dengan transparansi dan ukuran yang bisa diatur, editor tata letak, getar, dan geser layar
  untuk memutar kamera.
- **Menu dalam game** (tombol ≡ MENU, atau L3+R3): performa, kontrol, HUD minimal dan cheat, tanpa keluar dari game.
- **Save:** backup, impor (dari aplikasi ini, save PS4 yang sudah didekripsi, atau port PC) dan reset, dengan backup
  otomatis. Lihat [Save](#save).
- **Log:** Kirim Log mengemas log game, info HP dan setelan, serta laporan crash terakhir dalam satu zip untuk
  dibagikan.
- **Update** dari dalam aplikasi, dicek dengan SHA-256 dan tanda tangan rilisnya.
- **Frame generation** (eksperimen, tidak ada di Lite): 30 fps asli ditampilkan sebagai 60, memakai `Lossless.dll`
  dari salinan Lossless Scaling milikmu sendiri; file itu tidak pernah disertakan atau diunduh.

<!-- Tangkapan layar, disembunyikan sampai filenya ada: owner menambahkan docs/img/home.png, settings.png, driver.png
     dan wizard.png (hanya tangkapan layar launcher, diambil dengan Pengaturan › Lanjutan › Gambar dari game dimatikan,
     supaya tidak ada gambar game di dalamnya; tools/app/check_no_game_art.py butuh entri ALLOW untuk masing-masing),
     lalu menghapus komentar ini dan memasang lagi "[Tangkapan layar](#tangkapan-layar) ·" di baris Isi.

## Tangkapan layar

| Beranda | Pengaturan | Driver GPU | Panduan awal |
|:---:|:---:|:---:|:---:|
| <img src="docs/img/home.png" alt="Beranda" width="200"> | <img src="docs/img/settings.png" alt="Pengaturan" width="200"> | <img src="docs/img/driver.png" alt="Halaman Driver GPU" width="200"> | <img src="docs/img/wizard.png" alt="Panduan awal" width="200"> |
-->

## HP yang didukung dan perkiraan performa

HP arm64 apa pun dengan Android 11+ dan driver Vulkan 1.3 bisa mencoba. Lancar tidaknya terutama tergantung GPU dan
drivernya. Kira-kira, dari tabel di bawah: GPU flagship dan menengah atas bertahan 30 fps saat battle (sebagian 60),
Adreno 610/618 dan Mali-G57 MC2 sekitar 20-25 fps di preset paling ringan, dan GPU Mali Bifrost (G52, G76) serta
PowerVR BXM-8-256 tetap di sekitar atau di bawah 10 fps.

**Diukur dengan build 0.1.3-dev45 sampai 1.1.0 (sampai 2026-12-09).** FPS battle dari log tester dan uji kami
sendiri, hanya sesi yang sampai battle dan tidak crash. Battle = median fps selama 45+ detik dengan 600+ draw per frame; Low = 10 %
paling lambat. Batas 30 fps kecuali disebut lain.

| HP (GPU) | Driver | Preset | Battle | Low |
|---|---|---|---|---|
| Galaxy S26 (Xclipse 960) | radv-xclipse v1.9.0 | Tinggi + bayangan, batas 60 fps | 60 | 30 |
| Infinix GT 20 Pro (Mali-G610, Dimensity 8200) | PanVK faux123 | Ringan, batas 60 fps | 51 | 41 |
| Xiaomi 15 (Adreno 830, 8 Elite) | Mainline Turnip | Kualitas + bayangan | 30 | 30 |
| POCO X7 Pro (Mali-G720, Dimensity 8400) | JimVulkan PanVK r10 | Seimbang + bayangan | 30 | 30 |
| POCO X6 (Adreno 710, 7s Gen 2) | Turnip bawaan | Seimbang + bayangan | 30 | 22 |
| POCO F4 GT (Adreno 730, 8 Gen 1) | Mainline Turnip | Seimbang + bayangan | 28 | 23 |
| realme GT Master (Adreno 642L, 778G) | Turnip bawaan | Seimbang | 27 | 25 |
| POCO F4 (Adreno 650, 870) | TurnipZ v0.5.0 | Seimbang | 27 | 24 |
| Infinix X6882 (Mali-G57, Helio G99) | PanVK faux123 | Super Ringan | 12-14 | 10 |
| Galaxy S10+ (Mali-G76, Exynos 9820) | PanVK faux123 | Ultra Ringan | 4.5 | 4 |

**Hasil tester yang lebih baru (1.1.0 dan build uji 1.1.1 sebelum kandidat rilis, sampai 2026-12-10).** Median battle dan 10 % paling lambat (Low)
kalau lognya mencatat, dari [lowend-2026-12-10.md](docs/research/lowend-2026-12-10.md) dan
[turnip-gen8-sparse-2026-12-10.md](docs/research/turnip-gen8-sparse-2026-12-10.md).

| HP (GPU) | Driver | Preset | Battle | Low | Catatan |
|---|---|---|---|---|---|
| POCO F7 (Adreno 825, 8s Gen 4) | Turnip Gen8 V37, sparse buffer mati | Tinggi + bayangan, batas 60 fps | 42 | 34 | 35,7 menit tanpa GPU berhenti (sparse mati adalah bawaan mulai 1.2.0) |
| OPPO CPH2631 (Adreno 610, Snapdragon 680) | TurnipZ v0.5.0 | Super Ringan | 24.9 | 19 | dengan memo pemilihan pipeline, sekarang bagian dari Kentang |
| realme RMX3999 (Mali-G57 MC2, Dimensity 6300) | PanVK faux123 | Ultra Ringan (Lite) | 21 | 16 | |
| Infinix X6853 (Mali-G57 MC2, Helio G99) | malisx2 0.7.0 | Super Ringan | 20.6 | | 8,9 fps dengan PanVK faux123, setelan sama |
| POCO X3 NFC (Adreno 618, 732G) | TurnipZ v0.5.0 | Super Ringan + Layar lebar | 20 | | core cepat CPU tertahan di 1209 MHz |
| Xiaomi, Helio G81 Ultra (Mali-G52 MC2) | PanVK faux123 | Ultra Ringan (Lite) | 8 | 2 | terlalu lemah untuk battle |
| Xiaomi, MT6855 (PowerVR BXM-8-256) | driver bawaan HP | Super Ringan + bayangan | 11 | 5 | GPU macet, "tidak merespons" |

**Masalah yang diketahui (1.2.0):**

- GPU Mali Bifrost (G52, G76) dan PowerVR terlalu lambat untuk battle, bahkan di Kentang.
- Snapdragon 778G (Adreno 642L) masih bisa kehilangan GPU di beberapa adegan, terutama saat panas: belum ada driver
  yang bersih di sana, dan Turnip bawaan (rekomendasinya) yang paling sedikit masalahnya.
- GPU PowerVR belum punya driver alternatif; driver bawaan HP bisa macet.
- Snapdragon 8 Gen 1 (Adreno 730) cepat panas dan turun ke sekitar 1 GHz: kalau fps turun, dinginkan HP sebentar.
- Pembacaan tombol tepat waktu (`B4S_INPUT_JIT`) mati secara bawaan sampai terbukti di lebih banyak HP; baris
  `B4S_INPUT_JIT=1` di `env.txt` menyalakannya.
- Sesi pertama setelah ganti driver tersendat 1-2 menit selama shader disusun ulang.
- Mode 30 fps bawaan game memperlambat game setiap kali HP turun di bawah 30 fps: pakai Batas FPS biasa.

## Preset grafis

Nama Indonesia dipakai di launcher berbahasa Indonesia, di log dan di `env.txt` (`B4S_PRESET=`); launcher berbahasa
Inggris memakai nama Inggrisnya.

| Preset (nama Inggris) | Ukuran render | Yang dipangkas |
|---|---|---|
| 2K (eksperimen) (2K (experimental)) | 1440p | tidak ada, bayangan 2048²; latar 3D menu di 1080p. Sangat berat. Untuk kelas Snapdragon 8 Gen 3 / 8 Elite, Dimensity 9300 ke atas, Exynos 2500 ke atas, dengan RAM 12 GB; di Mali hanya dengan driver PanVK G925. Tidak ada di Lite |
| 1080p | 1080p | tidak ada, bayangan 2048². Untuk Snapdragon 8 Gen 2 ke atas, Dimensity 9xxx, Exynos 2400 ke atas, dengan RAM 8 GB. Tidak ada di Lite |
| Tinggi (High) | 720p | tidak ada, bayangan 2048² (hanya flagship) |
| Kualitas (Quality) | 540p | bayangan 512² |
| Seimbang (Balanced) | 540p | + motion blur lebih sederhana, pantulan air seperempat layar |
| Ringan (Light) | 480p | + motion blur, DOF, bokeh, bloom, god rays, kabut panggung; tingkat efek sedang; anisotropi 4x |
| Super Ringan (Super Light) | 360p | seperti Ringan dengan tingkat efek rendah |
| Ultra Ringan (Ultra Light) | 270p | Super Ringan di 270p, untuk HP di bawah Helio G99 |
| Kentang (Potato) | 270p | + efek lebih dari 30 m, lapisan warna layar panggung dan bayangan mati, detail efek dan panggung lebih rendah, memo pemilihan pipeline menyala (untuk Mali-G52, G57 MC2, G76 dan Adreno di bawah 630) |
| Kustom (Custom) | pilihanmu | daftar resolusi lama |

Lite menampilkan Seimbang, Ringan, Super Ringan, Ultra Ringan dan Kentang. Setiap preset juga punya:

- **Bayangan** aktif atau mati, dan **Kualitas bayangan**: Otomatis, Rendah (512²), Sedang (1024²) atau Tinggi
  (2048²).
- **Layar lebar** (eksperimen): gambar memenuhi layar 20:9 tanpa gepeng, dengan pilihan Resolusi layar lebar yang
  lebih ringan; atau **Isi layar** › Regang penuh.
- **Frame generation** (eksperimen, dengan `Lossless.dll` milikmu sendiri): tidak tersedia di Adreno 6xx, Mali
  Bifrost dan Mali-G57, karena di sana malah memperburuk.
- Di Mali dengan PanVK, tekstur BC dikompres ulang untuk GPU-nya (sekitar 550-800 MB memori GPU lebih hemat).

## Driver GPU

Tabel rekomendasi launcher (`Recommendation.java`, tabel 4, 2026-12-11) memilih driver untuk GPU-mu, dan untuk chip-mu
kalau sebuah driver gagal di sebagian chip dengan GPU yang sama; driver pertama di setiap baris adalah yang disarankan.
Pengaturan › Driver GPU mengunduhnya, atau mengimpor `.zip` driver yang kamu punya. Kata status sama dengan di launcher:
*Teruji di HP tester*, *Bisa dicoba*, *Cadangan*, *Tidak disarankan*, *Tidak bisa*. Preset adalah saran aplikasi
biasa; Lite menyarankan satu tingkat lebih ringan dan tanpa bayangan. Saran Batas FPS adalah 30 di semua GPU.

**Adreno (Qualcomm)**

| GPU | Driver yang disarankan | Pilihan lain | Preset |
|---|---|---|---|
| Adreno 8xx (8 Elite, 8 Gen 5, 8s Gen 4) | Turnip Gen8 V37 (teruji) | Mainline Turnip v32 (bisa dicoba); driver Qualcomm bawaan HP (bisa dicoba); TurnipZ v0.5.0 di 810/829/830/840 (bisa dicoba); Turnip Gen8 V39 (tidak disarankan: GPU berhenti di 825 dan 830) | Kualitas, bayangan aktif |
| Adreno 740 ke atas (7xx) | Turnip bawaan, "Otomatis" (teruji) | TurnipZ v0.5.0 (bisa dicoba) | Kualitas, bayangan aktif |
| Adreno 730-739 (8 Gen 1, 8s Gen 3) | Mainline Turnip v32 (teruji di 730, bisa dicoba di 735) | Turnip bawaan (bisa dicoba); TurnipZ v0.5.0 (bisa dicoba) | Seimbang, bayangan aktif; ada peringatan chip cepat panas |
| Adreno 650 | TurnipZ v0.5.0 (teruji) | Turnip bawaan (cadangan) | Ringan, bayangan aktif |
| Adreno 642L (778G) | Turnip bawaan, "Otomatis" (bisa dicoba: belum ada driver yang bersih di sana, ini yang paling sedikit masalahnya) | TurnipZ v0.5.0 (tidak disarankan: GPU berhenti dua kali dalam semenit) | Ringan, bayangan aktif; ada peringatan soal panas |
| Adreno 630-729, model lain (710, 720, ...) | Turnip bawaan (teruji) | TurnipZ v0.5.0 kalau GPU-nya ada di daftarnya (bisa dicoba) | Ringan, bayangan aktif |
| Adreno 620-629 | Turnip bawaan (teruji) | TurnipZ v0.5.0 (bisa dicoba) | Kentang |
| Adreno 610-619 (Snapdragon 680, 720G, 732G) | TurnipZ v0.5.0 (teruji) | Mainline Turnip v32 di 618 (teruji); Turnip bawaan (cadangan) | Kentang |
| Adreno di bawah 600 | | tidak ada driver Vulkan 1.3: tidak bisa | |

**Mali (Arm).** Driver Mali bawaan HP *tidak bisa* dipakai di Mali mana pun: crash di frame pertama. Turnip hanya untuk
Adreno.

| GPU | Driver yang disarankan | Pilihan lain | Preset |
|---|---|---|---|
| Mali-G925 (Dimensity 9500) | PanVK G925 v0.003 (teruji) | JimVulkan mali-panvk r10 (tidak disarankan: GPU berhenti dalam hitungan detik) | Seimbang, bayangan aktif |
| Mali-G57, G68, G77, G78 | malisx2 0.7.0 (teruji di G57 dan G68, bisa dicoba di G77 dan G78) | PanVK faux123 v1.1.9 (cadangan) | G57 MC1/MC2: Kentang; 3 core atau kurang: Super Ringan; selain itu Ringan; bayangan mati |
| Mali-G610 | malisx2 0.7.0 (teruji) | PanVK faux123 v1.1.9 (teruji); JimVulkan r10 (tidak disarankan: tidak bisa mulai) | Ringan, bayangan mati |
| Mali-G615, G720 | malisx2 0.7.0 (bisa dicoba) | JimVulkan mali-panvk r10 (teruji di G720 dan G615 MC2, bisa dicoba di G615 MC6); G615: PanVK faux123 v1.1.9 (cadangan) | G720 dengan 6+ core: Seimbang, bayangan aktif; selain itu Ringan (Super Ringan dengan 2 core), bayangan mati |
| Mali-G310, G510, G620, G710, G715 | malisx2 0.7.0 (bisa dicoba) | JimVulkan r10 (bisa dicoba) | Ringan (Super Ringan dengan 2 core), bayangan mati |
| Mali-G610 / G710 di Dimensity 8000, 8100 dan 9000 | PanVK faux123 v1.1.9 (bisa dicoba) | malisx2 (tidak bisa: driver kernel Mali chip ini terlalu lama untuknya); JimVulkan r10 (G610: tidak disarankan; G710: bisa dicoba) | Ringan, bayangan mati |
| Mali-G6xx/G7xx lain (G725, ...) | JimVulkan r10 (bisa dicoba) | | Ringan, bayangan mati (Seimbang dengan bayangan kalau 6+ core) |
| Mali Bifrost (G31, G51, G52, G71, G72, G76) | PanVK faux123 v1.1.9 (teruji) | JimVulkan r10 (tidak disarankan: Android menutup game karena memori kurang); malisx2 (tidak bisa: di sini hanya Vulkan 1.1) | Kentang; ada peringatan GPU terlalu lemah untuk battle (3-8 fps) |
| Mali lain | PanVK faux123 v1.1.9 (bisa dicoba) | | ada peringatan belum ada tester yang mencoba GPU ini |

PanVK faux123 v1.1.9 diunduh dari rilis faux123 sendiri; `.zip` yang sudah kamu punya tetap bisa diimpor di
Pengaturan › Driver GPU.

**Xclipse (Samsung) dan lainnya**

| GPU | Driver yang disarankan | Pilihan lain | Preset |
|---|---|---|---|
| Xclipse 950, 960 | radv-xclipse v1.9.0 (teruji; Galaxy S26: Tinggi di 60 fps) | driver Samsung bawaan (tidak disarankan: tanpa tekstur BC, latar gelap) | belum ada yang dipasang |
| Xclipse lain | radv-xclipse v1.9.0 (bisa dicoba) | driver Samsung bawaan (tidak disarankan) | belum ada yang dipasang; minta kirim log |
| PowerVR | driver bawaan HP (bisa dicoba; belum ada alternatif) | | tidak ada; ada peringatan game sangat berat di sini (9 fps di HP tester) |
| GPU tidak dikenal | Turnip bawaan, "Otomatis" (bisa dicoba) | | tidak ada; minta kirim log |

## Mulai cepat

1. **Pasang** APK yang cocok untuk HP-mu (lihat [Unduh dan pasang](#unduh-dan-pasang)) lalu buka.
2. **Ikuti panduan awal:** pilih bahasa, lalu
   1. *Cek HP*: GPU, RAM, versi Android dan ruang kosong, serta apakah HP-mu butuh APK ARMv8.0;
   2. *Izin file*: izinkan akses ke semua file (save, log dan driver ada di `/sdcard/B4S`);
   3. *File game*: pilih file `.pkg` game dasar dan update 01.02 dari salinan game milikmu (DLC opsional), atau folder
      `CUSA01159` hasil ekstrak yang lengkap;
   4. *Siapkan*: "Baca langsung" (disarankan) atau Ekstrak; bisa juga memeriksa `.pkg` dari file yang rusak;
   5. *Driver GPU*: driver yang disarankan untuk GPU-mu, diunduh dan dipilih langsung di situ;
   6. *Setelan*: pasang setelan yang disarankan, atau atur sendiri;
   7. *Siap*: izinkan notifikasi (notifikasi "Game berjalan" menjaga game tetap hidup saat kamu pindah aplikasi).
3. **Di Beranda**, kartu **Rekomendasi untuk &lt;GPU-mu&gt;** menunjukkan driver dan preset yang teruji dan apa saja
   yang kamu ubah darinya; **Terapkan** memasangnya lagi dengan satu ketukan.
4. **Tutup aplikasi lain** sebelum main: battle jadi tersendat kalau memori kurang.
5. **Ada masalah?** Ketuk **Ada masalah? Kirim Log** di Beranda (juga ada di Pengaturan › Lanjutan › Diagnostik dan di
   Tentang). Zip-nya berisi log game, info HP dan setelannya, laporan crash terakhir dan, setelah GPU macet, shader
   yang terlibat. Bagikan ke aplikasi apa pun, kirim ke Telegram pengembang ([t.me/deoexp](https://t.me/deoexp)),
   atau lampirkan di [issue GitHub](https://github.com/PotatoRecomp/B4S-Android/issues/new/choose). Untuk laporan
   FPS, nyalakan dulu *Statistik performa di log* di Diagnostik.

## Masalah dan FAQ

**"Renderer atau game berhenti karena error (kode 23)"**: GPU berhenti merespons (Vulkan device lost) atau driver
menolak sesuatu. Pakai driver yang disarankan untuk GPU-mu (Pengaturan › Driver GPU) dan dinginkan HP yang panas.
Turnip hanya untuk Adreno: kalau dipilih di Mali atau Xclipse, game langsung berhenti. Mode aman tidak membantu di
sini. Penyebab yang sudah diperbaiki: Turnip di Adreno 8xx (1.2.0), JimVulkan r10 di Mali saat panel notifikasi
ditarik (1.1.0).

**Game tertutup sendiri setelah main lama (kode 139)**: crash di kode game. 1.2.0 memperbaiki dua titik crash
JobThread yang terlihat di 1.1.0. Kalau masih terjadi, kirim log.

**"Game dihentikan paksa oleh sistem (sinyal 9)" atau "Android menutup game karena memori HP penuh"**: Android
mematikan game, biasanya karena memori atau aplikasi pembersih/penghemat baterai. Tutup aplikasi lain (Terbaru ›
Hapus semua) atau restart HP, pakai preset yang lebih ringan, dan izinkan notifikasi "Game berjalan". Di HP dengan
RAM 8 GB, Android tetap bisa menutup game di latar belakang.

**Layar hitam, lalu "File game (.pkg) rusak"**: sebagian `.pkg` tidak bisa dibaca, biasanya karena unduhan atau
salinan belum selesai. Salin ulang file `.pkg` game dasar (cocokkan hash-nya kalau ada) lalu pilih lagi di
Pengaturan › Data game. Langkah Siapkan di panduan awal bisa memeriksa seluruh `.pkg` sebelum main.

**Tersendat di sesi pertama setelah ganti driver (atau setelah update)**: shader disusun ulang untuk driver baru; 1-2
menit pertama tersendat, setelah itu normal. Jangan tutup game saat loading pertama. Kalau game crash saat mulai atau
gambar rusak setelah update, Pengaturan › Data game › Reset & Bersihkan menghapus cache shader.

**"CPU HP ini butuh APK ARMv8.0"**: pasang `b4s-<versi>-android-armv8.0.apk` dari halaman Releases (untuk Lite:
`b4slite-<versi>-android-armv8.0.apk`). Bisa dipasang di atas aplikasi yang sudah ada; save dan setelan tetap.

## Save

Save ada di `/sdcard/B4S/user/savedata/1/CUSA01159/CUSA011590000` (`BSR4_SUMERAGI.DAT`, dengan `param.bin` dan ikon di
`CUSA011590000.sce_sys`), susunan yang sama dengan port PC; Lite menyimpan miliknya sendiri di bawah `/sdcard/B4S-Lite`.
Uninstall aplikasi tidak menghapusnya.

Pengaturan › Data game › Save data punya tiga aksi:

- **Backup Save:** zip di Download dengan manifest (ukuran dan SHA-256 setiap file), siap dibagikan.
- **Impor Save:** dari zip, file atau folder. Yang diterima:
  - zip Backup Save dari aplikasi ini (pemulihan penuh);
  - save PS4 yang **sudah didekripsi**: folder "copy to USB" Apollo Save Tool `PS4/APOLLO/…` atau zip-nya, atau folder
    atau zip hasil dekripsi Save Wizard;
  - folder `user` port PC di tingkat mana pun, atau zip-nya;
  - `BSR4_SUMERAGI.DAT` saja.

  Save PS4 yang terenkripsi (`PS4/SAVEDATA/…`) ditolak: dekripsi dulu di PS4, misalnya dengan Apollo Save Tool.
- **Reset Save:** menghapus save.

Aplikasi membackup save sendiri setiap game dimulai (kalau save berubah) dan sebelum impor atau reset
(`/sdcard/B4S/backup`, 10 terbaru dari tiap jenis disimpan); Impor Save › Backup otomatis mengembalikannya. Tidak ada
yang berubah selama game berjalan. Setiap aksi menulis satu baris ke `/sdcard/B4S/logs/savedata.log`, yang ikut di
Kirim Log. Detail (bahasa Inggris): [savedata-backup-import.md](docs/research/savedata-backup-import.md).

## Cara kerja

- **Kode game:** kode x86-64 game direkompilasi lebih dulu (ahead of time) ke arm64 (`librecomp.so`,
  `tools/recomp`). Mulai 1.2.0, baca memorinya memakai instruksi ARMv8.2 LDAPR yang lebih ringan (APK ARMv8.0 tetap
  memakai modul lama). **FEXCore** (FEX-Emu) menjalankan apa pun yang tidak ada di modul, dan semuanya saat Mode aman.
- **Library sistem:** library sistem PS4 ditulis ulang per fungsi (`runtime/pcport`, dari Basara-4-Sumeragi-Native-PC
  karya krixsan).
- **Renderer:** renderer turunan shadPS4 (`runtime/gpu`) menerjemahkan perintah GPU dan shader game ke Vulkan 1.3:
  Turnip di Adreno, Mesa PanVK atau malisx2 di Mali, radv-xclipse atau driver Samsung di Xclipse.
- **Build:** `libmain.so` (runtime dan renderer) dibangun dengan **ThinLTO dan PGO**, kodenya disusun dari profil yang
  dikumpulkan HP tester saat bermain.
- **Launcher** (Java): membaca game langsung dari file `.pkg` milikmu atau folder hasil ekstrak, membuat file boot di
  HP, menyarankan setelan dan driver per GPU, dan mengirim log.

## Build dari source

Panduan lengkap (bahasa Inggris): [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) (prasyarat, build Windows dan Linux/WSL,
build ARMv8.0 dan PGO, uji di HP, flag environment). Di Windows, dengan Android NDK r28c, CMake, Ninja, JDK 17+,
Gradle 9.1, Android SDK 35, Python 3 dan `gh`:

```
git clone https://github.com/PotatoRecomp/B4S-Android.git
cd B4S-Android
bash tools/deps/fetch_deps.sh            # FEX + patch, deps, ext, Turnip bawaan, libdeflate
bash tools/deps/fetch_deps.sh recomp     # librecomp.so dari rilis recomp-all6c (gh auth login dulu)
bash tools/fex/build_fexcore.sh          # FEXCore untuk Android (Git Bash)
powershell -File tools\app\build_apk.ps1 -Mode all -Version <versi> -Code <versionCode> -Edition both -Online
```

- `-Edition both` membangun APK biasa dan Lite ke `build\apk\`; `-Online` membiarkan Gradle mengunduh yang dibutuhkan
  saat pertama kali. Tanpa `-Signing <file>`, APK ditandatangani dengan debug key milikmu.
- Di Linux atau WSL, `tools/app/build_native_linux.sh` membangun library native (juga `CPU=v80` untuk APK ARMv8.0,
  `LTO=thin` dan `PGO=...`); lihat DEVELOPMENT.md §5 untuk pengemasan.
- Aset rilis `recomp-all6c` lebih lama dari modul di APK rilis: fungsi yang tidak ada di dalamnya berjalan di bawah
  FEXCore (tetap benar, hanya lebih lambat).
- **Jangan pernah commit file game** atau apa pun yang dibuat darinya (DEVELOPMENT.md §6 dan §11). Perubahan di file
  yang diambil dari proyek lain ditandai `B4S:` beserta tanggalnya.

## Dokumentasi

Sebagian besar dokumen berbahasa Inggris; yang berbahasa Indonesia ditandai.

- **Mulai dari sini:** [CHANGELOG.md](CHANGELOG.md) · [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) ·
  [NOTICE.md](NOTICE.md) · [docs/PLAN.md](docs/PLAN.md) (rencana port awal) ·
  [checklist rilis](docs/release/CHECKLIST.md) · [updater dalam aplikasi](docs/release/UPDATER.md)
- **Kode game dan CPU:** [rencana rekompilasi statis](docs/research/static-recomp-plan.md) ·
  [progres (Indonesia)](docs/research/static-recomp-progress.md) · [jembatan runtime](docs/research/recomp-bridge.md) ·
  [LDAPR](docs/research/rcpc-2026-12-10.md) · [build ARMv8.0 (Indonesia)](docs/research/armv80-2026-12-10.md) ·
  [ThinLTO dan PGO](docs/research/pgo-thinlto-2026-12-10.md) · [crash JobThread](docs/research/jobcrash-2026-12-10.md)
- **Renderer dan driver GPU:** [renderer di Android](docs/research/phase3-renderer.md) ·
  [renderer vs shadPS4](docs/renderer-vs-shadps4.md) · [rencana renderer native](docs/research/native-engine-2026-12-10.md) ·
  [render pass di GPU tiled](docs/research/adreno-tbr-audit.md) ·
  [Turnip di Adreno 8xx](docs/research/turnip-gen8-sparse-2026-12-10.md) ·
  [driver Vulkan bawaan HP](docs/research/stock-vulkan-drivers.md) ·
  [tekstur BC di Mali](docs/research/mali-bc-transcode-2026-12-08.md) ·
  [tekstur BC di Xclipse](docs/research/xclipse-bc-2026-12-09.md) ·
  [hitch kompilasi shader (Indonesia)](docs/research/compile-hitch-2026-12-10.md)
- **Performa dan preset:** [rencana performa](docs/research/performance-plan.md) ·
  [preset grafis](docs/research/graphics-presets.md) · [HP low-end dan Kentang](docs/research/lowend-2026-12-10.md) ·
  [1080p dan 2K](docs/research/res-2k-2026-12-10.md) · [FPS Otomatis (Indonesia)](docs/research/fps-rata-2026-12-10.md) ·
  [latensi input](docs/research/input-latency-2026-12-10.md) · [memori](docs/research/memory-adaptive.md) ·
  [ADPF dan panas](docs/research/adpf.md) · [batas termal](docs/research/thermal-hyperos.md) ·
  [hasil uji HP](docs/research/poco-runs-2026-12-07.md)
- **Launcher dan fitur pemain:** [desain launcher](docs/research/launcher-ux-2026-12-10.md) ·
  [launcher berbahasa Inggris](docs/research/i18n-2026-12-10.md) · [gamepad USB/OTG](docs/research/gamepad-otg-2026-12-10.md) ·
  [save data](docs/research/savedata-backup-import.md) · [game dari file .pkg](docs/research/launcher-pkg.md) ·
  [file boot di HP](docs/research/boot-on-device.md) ·
  [layar lebar (Indonesia)](docs/research/widescreen-2026-12-08.md) ·
  [frame generation](docs/research/frame-generation.md)
- Semua yang lain ada di [docs/research/](docs/research/).

## Kredit, dukungan dan lisensi

Basara 4 Sumeragi (dulu B4S-Android) dibuat oleh **DeZer04**. Proyek ini dibangun di atas:

- **Basara-4-Sumeragi-Native-PC** karya krixsan (runtime, renderer dan patch game), dan port PC yang menjadi asalnya:
  SpartanPort (Felipe Prado), bloodborne_pc for Windows (Supermedo) dan bloodborne_pc (deadinside28);
- video core **shadPS4**, dengan perbaikan rendering dari cuesta4; kode dari Basara 4 PC karya **Razz**;
- **FEX-Emu** (FEXCore), **SDL3**, **libadrenotools**, Mesa **Turnip** dan **PanVK** serta build driver yang
  ditawarkan launcher, **Bloodframe** / lsfg-vk untuk frame generation, dan lainnya.

Semua proyek, pembuat dan lisensinya tercantum di [NOTICE.md](NOTICE.md). Terima kasih untuk setiap tester yang sudah
mengirim log.

**Dukungan:** kalau kamu suka proyek ini, dukung pengembangannya di **[Saweria](https://saweria.co/deozz)** atau lewat
**[PayPal](https://paypal.me/dezerox)**.

**Lisensi:** [GPL-2.0-or-later](LICENSE) untuk proyek secara keseluruhan; file dengan header lisensi atau file lisensi
sendiri (kode pihak ketiga, font, ikon) tetap memakai lisensinya ([NOTICE.md](NOTICE.md)).

Sengoku BASARA adalah merek dagang Capcom. Proyek ini tidak berafiliasi dengan dan tidak didukung oleh Capcom maupun
Sony Interactive Entertainment.
