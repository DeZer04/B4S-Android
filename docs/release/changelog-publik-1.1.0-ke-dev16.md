# Changelog publik: 1.1.0 → 1.1.1-dev16 (calon 1.2.0), 2026-12-11

Draft untuk diposting (grup/Discord/GitHub). Ringkasan dari `app/src/main/assets/teks/yang-baru.txt` (# 1.1.1) dan
`CHANGELOG.md`. Tanpa link file game.

```
📢 Basara 4 Sumeragi: perubahan sejak 1.1.0
(build terbaru 1.1.1-dev16, calon rilis 1.2.0)

✨ Baru
• Nama baru: Basara 4 Sumeragi (Lite: Basara 4 Sumeragi Lite) + logo baru. Save, folder dan setelan tetap sama.
• Launcher baru: Beranda dengan Rekomendasi (driver + preset yang teruji untuk HP-mu, sekali ketuk Terapkan), Pengaturan Dasar/Lanjutan, halaman Driver GPU dan Diagnostik.
• Panduan awal 7 langkah untuk pemasangan baru.
• Bahasa launcher: Indonesia / English (tombol ID / EN di Beranda).
• Launcher bisa dipakai dengan gamepad.
• Gamepad USB/OTG murah (tombol bernomor) sekarang terbaca, otomatis dipetakan seperti gamepad PS.
• Mode 2 pemain: sentuh + gamepad (satu pemain pakai layar sentuh, satu pakai gamepad, layar dibagi).
• Cheat Kebal (HP pemain tidak berkurang). Semua cheat sekarang hanya aktif saat battle.
• Batas FPS Otomatis (maks 30 / maks 60) dan Batas FPS kustom 15–60.
• Preset Kentang untuk HP paling lemah; preset 1080p dan 2K (eksperimen) untuk HP flagship.
• Kualitas bayangan (512 / 1024 / 2048), Resolusi layar lebar, Isi layar (Pas / Regang penuh).
• APK ARMv8.0 sekarang juga untuk edisi Lite (Galaxy S10/S10+/Note10/S20 Exynos, Snapdragon 460–685, Helio G35/G37).
• Tombol dukung lewat PayPal di samping Saweria.

⚡ Lebih cepat & lebih adem
• Kode game pakai instruksi ARMv8.2 (LDAPR): kerja CPU lebih ringan.
• Mesin emulator dibangun ulang dengan ThinLTO + PGO dari data main 7 HP tester: di POCO X6 FPS battle naik hingga 14 %.
• "Turunkan FPS saat HP panas" lebih tenang: tidak lagi naik-turun 30 ↔ 20.

🛠️ Diperbaiki
• Game tertutup sendiri (kode 139) setelah main lama.
• Musik latar hilang setelah lagu berganti.
• GPU berhenti (kode 23) di Adreno 8xx dengan driver Turnip (POCO F7 dll.).
• Game ditutup Android ("tidak merespons") saat GPU macet lalu layar disentuh (PowerVR, Mali-G52).
• Galaxy S26 (radv-xclipse): FPS jatuh ke 1–2 di beberapa battle seharusnya sudah hilang.
• Bayangan 512/1024 tidak lagi berbintik dan bergerak-gerak (juga di pantulan air).
• Kontrol lebih responsif: mode latensi rendah di semua GPU.
• Layar lebar: menu di tengah layar; mode 2 pemain: bar HP musuh tepat di atas kepala.
• Gambar game selalu di tengah layar dengan bar hitam sama lebar.
• "Turunkan FPS saat HP panas" yang dimatikan sekarang benar-benar mati di Adreno 6xx.

🎮 Driver
• Rekomendasi driver disusun ulang dari ±560 sesi log di 46 HP, dan sekarang ikut membaca jenis chip HP.
• Mali-G57 sampai G720: malisx2 0.7.0 lebih dulu (Dimensity 8000/8100/9000: PanVK faux123).
• PanVK faux123 v1.1.9 bisa diunduh langsung dari aplikasi.
• Adreno 730: Mainline Turnip v32. Adreno 8xx: Turnip Gen8 V37.
• "Unduh driver" hanya berisi driver yang teruji.

📦 Pasang langsung di atas 1.1.0 atau build dev sebelumnya, save aman.
Butuh Android 11+ dan dump game milik sendiri (CUSA01159 + update 01.02). Tidak ada file game yang disertakan. Bukan produk resmi Capcom.
```
