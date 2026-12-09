# Post Facebook: update malam 2026-12-09 (setelah rilis 1.1.0)

Draft untuk grup/halaman. Tidak ada link file game.

```
🔥 B4S-Android 1.1.0 + B4S Lite sudah rilis!
Sengoku Basara 4 Sumeragi (PS4) di HP Android

📥 Download (GitHub resmi):
https://github.com/PotatoRecomp/B4S-Android/releases/tag/v1.1.0
• b4s-1.1.0-android-arm64.apk: versi biasa
• b4slite-1.1.0-android-arm64.apk: B4S Lite, untuk HP menengah (aplikasi terpisah, bisa dipasang berdampingan)
Dari 1.0 / 1.1 uji: pasang langsung di atasnya, save aman.

✅ Sudah diperbaiki di 1.1.0
• Tidak macet lagi saat briefing dimuat / setelah pilih karakter (Helio G99, Mali-G57)
• Mali-G925 dan G720: tidak lagi tertahan lama atau macet di layar judul
• Mali: tidak lagi banjir warna biru/magenta saat serangan spesial (misalnya ulti Oda Nobunaga)
• Mali + driver JimVulkan r10: tidak lagi crash (kode 23) saat panel notifikasi ditarik
• Samsung Xclipse: latar gelap (driver Samsung, Galaxy A56) dan cutscene hitam 1-2 fps (radv-xclipse, Galaxy S26)
• Layar hitam di film pembuka (misalnya POCO F4): decoder lain dicoba, lalu film dilewati
• Driver Mali tanpa format tekstur BC (misalnya malisx2): tekstur dikonversi otomatis, tidak hilang lagi

🆕 Fitur baru di 1.1.0
• B4S Lite: edisi ringan, tampilan emas, setelan disarankan lebih ringan, HUD minimal nyala
• HUD minimal: dialog, laporan dan notifikasi disembunyikan saat battle (suara tetap)
• Cheat gauge BASARA dan Sengoku Drive: Mati / Unlimited / Trigger (penuh lagi saat memukul, dipukul, atau mengalahkan musuh)
• Pilih Folder Game: main dari folder hasil ekstrak, tanpa .pkg; DLC juga jalan di mode folder
• Tambah DLC menerima .pkg, .zip berisi .pkg, atau folder/zip DLC hasil ekstrak
• Overlay frame generation menampilkan fps asli dan fps tampil (contoh 30/60 FPS, FG x2)
• Kirim Log ke aplikasi apa saja, pemberitahuan .pkg rusak atau driver tidak cocok
• Orientasi launcher (Ikuti HP / Landscape / Portrait), tombol Dukung di Saweria
• Adreno 8xx: Turnip Gen8 V37 paling atas di daftar Unduh driver

🛠️ Sedang dikerjakan untuk 1.1.1
• Musik latar (BGM) hilang setelah lagu berganti (selesai battle → menu): penyebab sudah ketemu dan sudah diperbaiki, tinggal uji di HP
• Gambar game di B4S Lite kadang tidak di tengah (mojok): sedang diperbaiki
• Opsi baru "Isi layar: Regang penuh": gambar memenuhi layar HP 20:9 tanpa bar hitam
• Bayangan kotak-kotak di preset 540p ke bawah: rencana pilihan kualitas bayangan (Rendah / Sedang / Tinggi)
• Tersendat sesaat saat efek baru pertama kali muncul: rencana kompilasi shader di latar belakang
• Update versi folder bisa dipilih terpisah dari base game (usulan dari GitHub)

⚙️ Driver yang disarankan (Pengaturan › Driver GPU › Unduh driver)
• Snapdragon 8 Elite / 8 Gen 5 / 8s Gen 4 (Adreno 8xx): Turnip Gen8 V37 (V39 sering macet)
• Adreno 6xx / 7xx: Otomatis (Turnip bawaan) atau TurnipZ v0.5.0
• Mali-G6xx / G7xx: JimVulkan PanVK r10
• Mali-G57 / G52 / G68: PanVK faux123 v1.1.9 atau malisx2 (impor file)
• Samsung Xclipse: radv-xclipse v1.9.0

⚠️ Penting
• Download hanya dari GitHub di atas.
• Paket .pkg "Lite Version" yang beredar BUKAN dari kami dan tidak bisa jalan (layar hitam). B4S Lite cukup memakai .pkg lengkap dari dump PS4 sendiri.
• File game TIDAK disertakan: pakai dump milik sendiri (CUSA01159 Jepang, update 01.02).

🧾 Lapor masalah: Pengaturan › Lanjutan › Kirim Log. Sebutkan HP, preset, dan di layar mana masalahnya. Rekaman layar sangat membantu.

🙏 Terima kasih untuk semua tester yang sudah kirim log hari ini!
☕ Dukung pengembangan: https://saweria.co/deozz
```
