# Checklist uji tangan dev45 (Poco X6)

Centang yang lolos. Kalau ada yang aneh, catat **nomornya + jam kejadian**. Yang bertanda 🖥 saya cek sendiri
lewat adb.

## A. Update lewat updater (dev44-updater → dev45)
Saya pasang dev44-updater dulu dan menyalakan server uji di PC.
- [ ] A1. Tentang › **Cek Update** → muncul "Tersedia v0.1.3-dev45 (build 71)".
- [ ] A2. Beranda → ada baris **"Update aplikasi · Tersedia …"**.
- [ ] A3. Ketuk → "Yang baru di v0.1.3-dev45" → **Unduh & Pasang** → progres unduhan jalan.
- [ ] A4. Kalau diminta izin "Instal aplikasi tak dikenal": izinkan, kembali ke aplikasi → proses lanjut sendiri.
- [ ] A5. Dialog pasang Android → **Pasang** → aplikasi terbuka lagi.
- [ ] A6. 🖥 Versi jadi 0.1.3-dev45; save dan setelan tetap ada.

## B. Setelah update
- [ ] B1. "Yang baru" muncul **sekali**. Tutup, buka launcher lagi: tidak muncul lagi.
- [ ] B2. Beranda › Setelan disarankan di Poco X6 tetap **Ringan + bayangan**.

## C. Tombol sentuh (Pengaturan › Kontrol)
- [ ] C1. Opasitas **0 %** → tombol tidak terlihat di game, tapi tetap bisa ditekan.
- [ ] C2. Opasitas 100 % → terlihat lagi.
- [ ] C3. Ukuran **50 %** dan **150 %** → ukuran berubah, tidak ada tombol keluar layar.
- [ ] C4. Getar on/off → terasa bedanya.
- [ ] C5. Saat main: **≡ MENU › Kontrol** → slider yang sama, langsung berlaku tanpa restart.
- [ ] C6. Edit layout tombol → opasitas dan ukuran juga ada di editor.

## D. Notifikasi "Game berjalan"
- [ ] D1. Saat main, tarik panel notifikasi → ada **"Game berjalan"**.
- [ ] D2. Pindah ke aplikasi lain 1–2 menit → ketuk notifikasi → **kembali ke game tanpa restart**.
- [ ] D3. Keluar dari game → notifikasi hilang.

## E. Remap gamepad (lewati kalau tidak ada gamepad)
- [ ] E1. Pengaturan › Kontrol › Tombol gamepad: ketuk satu aksi, tekan tombol lain di gamepad → keduanya **tertukar**.
- [ ] E2. Mulai game → mapping baru berlaku.
- [ ] E3. **Reset ke bawaan** berfungsi. Petunjuk Pemain 2 tampil.

## F. Panduan game
- [ ] F1. Terbuka dari **Tentang** dan dari **≡ MENU › Umum**.
- [ ] F2. Cek artinya, koreksi kalau salah: ネットバサラ屋, 戦友選択, penjelasan gauge Sengoku Drive.

## G. Save dan data
- [ ] G1. 🖥 Mulai game dua kali (main + save di antaranya) → backup baru di `/sdcard/B4S/backup`.
- [ ] G2. Pengaturan › Data game › Impor Save › **Backup otomatis** → daftar backup muncul (cukup dilihat).
- [ ] G3. **Reset & Bersihkan › Hapus log** → berhasil. Setelah main lagi, Kirim Log tetap jalan.

## H. Main (dev45)
- [ ] H1. Battle Osaka atau stage lain 3–5 menit: **tidak crash**, tidak ada badan/kepala yang hilang, sekitar 30 fps.
- [ ] H2. ≡ MENU buka/tutup beberapa kali saat battle → game jeda dan lanjut normal.
- [ ] H3. Cheat 1 Hit Kill masih bekerja (musuh sekali pukul, pemain tidak).
- [ ] H4. **Kirim Log** → zip terbuat.

Perkiraan waktu: 15–20 menit (A dan H paling lama).
