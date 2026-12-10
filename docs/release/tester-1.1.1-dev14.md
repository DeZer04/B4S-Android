# Catatan tester: 1.1.1-dev14 (2026-12-11)

Draft singkat untuk grup tester. Tidak ada link file game. APK di Pixeldrain (build uji, belum di GitHub; kunci rilis 5cdf4c03…):
- b4s-1.1.1-dev14-android-arm64.apk: https://pixeldrain.com/u/8L2avzSs (sha256 0b2d09c2…)
- b4slite-1.1.1-dev14-android-arm64.apk: https://pixeldrain.com/u/6bjogPGb (sha256 13f19fd0…)
- b4s-1.1.1-dev14-android-armv8.0.apk: https://pixeldrain.com/u/psfyiQeR (sha256 b4df43ca…)
- libmain 168ea1b4 (v8.2) / cd28450e (v8.0): ThinLTO + PGO (profil 4ea26d5c, 5 HP) + perbaikan job guard; librecomp ed167acf (LDAPR) / 7f01dce1 (v8.0)

```
🧪 Basara 4 Sumeragi 1.1.1-dev14 (build 126), build uji untuk tester

B4S sekarang bernama Basara 4 Sumeragi, dengan logo baru. Save, folder dan setelan tetap sama.

📥 Download
• Basara 4 Sumeragi: https://pixeldrain.com/u/8L2avzSs
• Basara 4 Sumeragi Lite: https://pixeldrain.com/u/6bjogPGb
• ARMv8.0: https://pixeldrain.com/u/psfyiQeR
  (hanya kalau launcher menulis "CPU HP ini butuh APK ARMv8.0", misalnya Snapdragon 460/662/665/680, Helio G35/G37, Galaxy S10/Note10/S20)

Pasang langsung di atas 1.1.0 atau build dev sebelumnya, save aman. Kembali ke 1.1.0 harus uninstall dulu.

📝 Yang baru
• Launcher baru: rekomendasi driver dan preset untuk GPU HP-mu, panduan awal, bahasa ID/EN, bisa dipakai dengan gamepad
• Gamepad USB/OTG murah (tombol bernomor) sekarang bisa dipakai
• Perbaikan game tertutup sendiri (kode 139) setelah main lama
• Lebih cepat: kode game pakai instruksi ARMv8.2 (LDAPR), emulator dibangun ulang dengan PGO dari log tester. Di POCO X6 FPS battle naik hingga 14 %
• Musik latar tidak lagi hilang, FPS tidak lagi naik-turun 30 ↔ 20 saat HP agak panas, kontrol lebih responsif
• Batas FPS Otomatis, preset Kentang, preset 1080p/2K (eksperimen)

🧾 Ada masalah? Beranda › Kirim Log. Sebutkan HP, driver GPU dan preset.
🙏 Terima kasih sudah bantu tes!
```
