# Catatan tester: 1.1.1-dev17 (2026-12-11)

Draft singkat untuk grup tester. Tidak ada link file game. APK di Pixeldrain (build uji, belum di GitHub; kunci rilis 5cdf4c03…).
Semua build dev lama (0.1.3-dev35 … 1.1.1-dev16) sudah dihapus dari Pixeldrain.
- b4s-1.1.1-dev17-android-arm64.apk: https://pixeldrain.com/u/iJqZRho2 (sha256 df44712c…)
- b4slite-1.1.1-dev17-android-arm64.apk: https://pixeldrain.com/u/Bb7C5M2p (sha256 9d7031b5…)
- b4s-1.1.1-dev17-android-armv8.0.apk: https://pixeldrain.com/u/T7pijcRh (sha256 1cadc52c…)
- b4slite-1.1.1-dev17-android-armv8.0.apk: https://pixeldrain.com/u/GjK7GeDZ (sha256 5b804c81…)
- libmain 401275bb (v8.2) / 219afb11 (v8.0), ThinLTO + PGO 7 HP; librecomp 16c8326d / 29c84551. Belum dicoba di HP.

```
🧪 Basara 4 Sumeragi 1.1.1-dev17 (build 129), build uji untuk tester

📥 Download
• Basara 4 Sumeragi: https://pixeldrain.com/u/iJqZRho2
• Basara 4 Sumeragi Lite: https://pixeldrain.com/u/Bb7C5M2p
• ARMv8.0: https://pixeldrain.com/u/T7pijcRh
• Lite ARMv8.0: https://pixeldrain.com/u/GjK7GeDZ
  (ARMv8.0 hanya kalau launcher menulis "CPU HP ini butuh APK ARMv8.0")

Pasang langsung di atas dev16 / dev14 / 1.1.0, save aman. Link build lama sudah dihapus.

📝 Yang baru sejak dev16
• Suara tidak lagi telat setelah pindah aplikasi atau buka ≡ MENU
• Penjaga latensi suara: suara yang mulai telat (dialog, pukulan) kembali pas sendiri
• Kontrol lebih responsif: di batas 30 jeda tombol → layar kira-kira setengahnya
• Stik dan D-pad gamepad tidak ditunda Android
• Batas FPS Otomatis tidak lagi terkunci di 20 di HP yang tidak memberi 120 Hz

🔎 Mohon dicek
• Terasa lebih responsif? FPS sama seperti dev16?
• Suara pas dengan gambar, juga setelah pindah aplikasi?
• Kalau kontrol terasa aneh/patah-patah, tulis B4S_INPUT_JIT=0 di env.txt, bandingkan, lalu kirim log keduanya

🧾 Ada masalah? Beranda › Kirim Log. Sebutkan HP, driver GPU dan preset.
🙏 Terima kasih sudah bantu tes!
```
