# Catatan tester: 1.1.1-dev8 (2026-12-10)

Draft untuk grup tester. Tidak ada link file game. APK di Pixeldrain (build uji, belum di GitHub):
- b4s-1.1.1-dev8-android-arm64.apk: https://pixeldrain.com/u/RonuapHz (sha256 132de1a9…bf980315)
- b4slite-1.1.1-dev8-android-arm64.apk: https://pixeldrain.com/u/XQCV5twk (sha256 ca7e7597…39cca52fe)
- libmain faa34b76 (main e5c94e9..5869f2f: B4S_SELECT_MEMO, mati secara bawaan)

```
🧪 B4S 1.1.1-dev8 (build 120): build uji untuk tester

📥 Download
• B4S: https://pixeldrain.com/u/RonuapHz
• B4S Lite: https://pixeldrain.com/u/XQCV5twk
Pasang langsung di atas 1.1.0, save aman (di-backup otomatis setiap mulai main).
⚠️ Setelah pasang dev8, kembali ke 1.1.0 harus uninstall dulu. Tetap di dev8 sampai 1.1.1 resmi rilis, nanti update biasa.

✅ Diperbaiki sejak 1.1.0
• Musik latar (BGM) tidak lagi hilang setelah lagu berganti (selesai battle → menu)
• Gambar selalu di tengah layar dengan bar hitam sama lebar (dulu bisa mojok)
• Layar lebar: menu (judul, menu utama, pilih karakter, persiapan, dll.) di tengah, tidak menempel di kiri
• Film yang hilang dari data game tidak lagi bikin macet setelah pilih karakter: diganti layar hitam 0,6 detik lalu lanjut

🆕 Baru (Pengaturan › Grafis / Performa)
• Kualitas bayangan: Otomatis / Rendah 512 / Sedang 1024 / Tinggi 2048. Sedang = tepi bayangan jauh lebih halus, biaya kecil
• Resolusi layar lebar: Sesuai preset / Lebih ringan (satu tingkat di bawah preset, untuk HP yang berat saat Layar lebar)
• Isi layar: Pas (bar hitam, bawaan) / Regang penuh (memenuhi layar 20:9)
• Batas FPS: 20, 25, 30, 40, 45, 50, 60 atau angka sendiri; layar ikut refresh rate yang cocok (40 di 120 Hz, 45 di 90 Hz). Bisa diganti saat main di ≡ MENU › Performa

🔬 CARA TES jalur render baru (opsional, paling dicari: Helio G99/G100, Dimensity 7050/6100, Snapdragon 6xx-7xx)
Persiapan:
• Buka file manager › Penyimpanan internal › B4S › env.txt (B4S Lite: folder B4S-Lite). Buat file baru kalau belum ada.
• Selalu tutup game dulu (≡ MENU › Keluar) sebelum mengubah env.txt.
• Ketiga sesi harus SAMA: preset, Batas FPS 30, stage yang sama, ±5 menit battle. Usahakan HP dingin dan tidak sambil dicas.

Sesi 1: isi env.txt
BB_FRAME_STATS=1
B4S_SELECT_MEMO=check
→ main → Pengaturan › Lanjutan › Kirim Log
(aman: game tetap menggambar dengan cara lama, hanya mencocokkan)

Sesi 2: isi env.txt
BB_FRAME_STATS=1
B4S_SELECT_MEMO=1
→ main → Kirim Log

Sesi 3: isi env.txt
BB_FRAME_STATS=1
B4S_SELECT_MEMO=1
B4S_NDRAW_NATIVE=mesh
→ main → Kirim Log
(battle pertama di sesi ini bisa sedikit nyendat: shader disusun sekali)

Selesai tes: kosongkan env.txt supaya kembali normal.
Kalau ada gambar aneh, kedip, atau crash di sesi mana pun, catat sesi ke berapa dan di layar mana.

🔬 Tes lain (opsional, JANGAN digabung dengan tes di atas): Batas FPS otomatis
Batas FPS 60 + satu baris B4S_FPS_AUTO=1 di env.txt. Kalau 60 tidak tercapai saat battle, batas turun sendiri ke 40/45/30 sampai layar loading berikutnya, jadi nyendat besar berkurang. Kirim Log setelah ±5 menit battle.

📱 CPU lama (ARMv8.0, misalnya Snapdragon 625/660, Helio G35/P35)
Kalau muncul "CPU HP ini butuh APK ARMv8.0", pakai build khusus: https://pixeldrain.com/u/1gWNdqNA (masih dev7, belum pernah dicoba di HP ARMv8.0: mohon kirim log).

🧾 Lapor: Pengaturan › Lanjutan › Kirim Log. Sebutkan HP, driver GPU, preset, dan layar mana masalahnya. Rekaman layar sangat membantu.
🙏 Terima kasih sudah bantu tes!
```
