# Catatan tester: 1.1.1-dev16 (2026-12-11)

Draft singkat untuk grup tester. Tidak ada link file game. APK di Pixeldrain (build uji, belum di GitHub; kunci rilis 5cdf4c03…):
- b4s-1.1.1-dev16-android-arm64.apk: https://pixeldrain.com/u/YYxV8RuD (sha256 eed8a005…)
- b4slite-1.1.1-dev16-android-arm64.apk: https://pixeldrain.com/u/CNuBKstX (sha256 8e456f91…)
- b4s-1.1.1-dev16-android-armv8.0.apk: https://pixeldrain.com/u/MmSBCN4f (sha256 f8bb2b6b…)
- b4slite-1.1.1-dev16-android-armv8.0.apk: https://pixeldrain.com/u/Emz9TfjY (sha256 88d5a580…)
- main 762c193 (+ docs); libmain f3fc1a5a (v8.2) / 101b3629 (v8.0), ThinLTO + PGO 7 HP (569bd40b);
  librecomp 16c8326d (v8.2 LDAPR) / 29c84551 (v8.0), dengan varian 0x1d8bc0 (bar musuh 2 pemain). Belum dicoba di HP.

```
🧪 Basara 4 Sumeragi 1.1.1-dev16 (build 128), build uji untuk tester

📥 Download
• Basara 4 Sumeragi: https://pixeldrain.com/u/YYxV8RuD
• Basara 4 Sumeragi Lite: https://pixeldrain.com/u/CNuBKstX
• ARMv8.0: https://pixeldrain.com/u/MmSBCN4f
• Lite ARMv8.0 (BARU): https://pixeldrain.com/u/Emz9TfjY
  (ARMv8.0 hanya kalau launcher menulis "CPU HP ini butuh APK ARMv8.0", misalnya Snapdragon 460/662/665/680, Helio G35/G37, Galaxy S10/Note10/S20)

Pasang langsung di atas dev14 / 1.1.0, save aman.

📝 Yang baru sejak dev14
• Mode 2 pemain: sentuh + gamepad (Pengaturan › Kontrol). Pemain 2 masuk dengan Back/Select (Touchpad) di gamepad saat pilih karakter
• Cheat Kebal (HP pemain tidak berkurang); semua cheat sekarang hanya aktif saat battle
• Galaxy S26: drop 1-2 fps di battle seharusnya hilang
• Game tidak lagi ditutup Android saat GPU macet lalu layar disentuh (PowerVR, Mali-G52)
• Bayangan 512/1024 lebih halus (tidak berbintik)
• "Turunkan FPS saat HP panas" yang dimatikan sekarang benar-benar mati (Adreno 6xx)
• Rekomendasi driver diperbarui (per chip); PanVK faux123 bisa diunduh langsung; Dimensity 8000/8100/9000 pakai faux123
• Tombol dukung lewat PayPal

🔎 Mohon dicek
• S26: stage Yukimura/Naotora
• PowerVR / Mali-G52: masih ditutup saat GPU macet?
• Xiaomi 12T / Dimensity 8100: driver faux123 dari Unduh driver
• Yang punya gamepad: mode 2 pemain
• Semua: battle terasa lebih ringan / lebih berat dibanding dev13/dev14?

🧾 Ada masalah? Beranda › Kirim Log. Sebutkan HP, driver GPU dan preset.
🙏 Terima kasih sudah bantu tes!
```
