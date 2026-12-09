# Mapping tombol B4S-Android

Status 2026-12-09:
- **Bagian 1–3: terverifikasi dari kode** (`runtime/pcport/runtime_pad.c`, `TouchControlsView.java`,
  `GamepadButtons.java`, `PauseMenu.java`, `app/src/main/assets/teks/panduan-game.txt`).
- **Bagian 4 (fungsi tombol saat battle) dan 5 (makro) belum terisi.** Sumbernya manual resmi Capcom, halaman 操作方法
  (<https://game.capcom.com/manual/basara4sumeragi/ps4_manual.pdf>). Isi dari manual atau dari 解説書 di menu game;
  jangan ditebak.

## 1. Tombol PS4 dari layar sentuh, gamepad, dan keyboard

| PS4 | Tombol sentuh | Gamepad (Xbox / umum) | Keyboard |
|---|---|---|---|
| × | × | A (bawah) | Space |
| ○ | ○ | B (kanan) | Shift kiri |
| □ | □ | X (kiri) | E |
| △ | △ | Y (atas) | Q |
| L1 | L1 | LB | 1 |
| R1 | R1 | RB | 3 |
| L2 | L2 | LT | R |
| R2 | R2 | RT | F |
| L3 | L3 | tekan stik kiri | Z |
| R3 | R3 | tekan stik kanan | C |
| OPTIONS | OPTIONS | Start / Menu | Enter |
| TOUCHPAD | TOUCHPAD (tombol lebar, atas tengah) | Back / Select (atau touchpad DualShock/DualSense) | Tab |
| TOUCHPAD sisi kanan | — | — | Backspace |
| D-pad ↑ ↓ ← → | D-pad | D-pad | I / K / J / L |
| Stik kiri (gerak) | stik kiri | stik kiri | W / A / S / D |
| Stik kanan (kamera) | stik kanan, atau geser layar sisi kanan | stik kanan | ↑ ↓ ← → |

Catatan:
- Gamepad bisa diatur ulang di Pengaturan › Kontrol (maksimal 4 tombol per input).
- Tombol sentuh bisa dipindah, diubah ukurannya, dan disembunyikan (Pengaturan › Kontrol › Edit layout tombol).
  Opasitas dan getar juga diatur di sana.
- Tombol sentuh disembunyikan otomatis saat gamepad dipakai.

## 2. Pintasan aplikasi

| Aksi | Sentuh | Gamepad | Keyboard |
|---|---|---|---|
| Menu aplikasi (≡ MENU: cheat, HUD minimal, overlay, kontrol, rescan gamepad) | tombol ≡ MENU | L3 + R3 bersamaan | Insert |
| Di menu ≡: pilih / tutup | ketuk / ketuk di luar jendela atau Back | A / B | — / Esc atau Insert |

## 3. Tombol di menu game (versi Jepang)

- **○ = pilih (決定), × = kembali (戻る).** Pengaturan › Kontrol › **Tukar ○ dan ×** membalik tombol sentuh, sehingga
  × di layar jadi konfirmasi.
- **Film pembuka dan layar judul menunggu TOUCHPAD**, bukan ○. Di gamepad: Back/Select; di keyboard: Tab.
- **OPTIONS** membuka menu pause game (di dalamnya ada 解説書, manual dalam game).

## 4. Fungsi tombol saat battle

**Belum diisi.** Isi kolom "Aksi" persis dari manual (操作方法) atau 解説書, lalu terjemahkan.

| Input PS4 | Aksi (Jepang, dari manual) | Arti |
|---|---|---|
| □ | | |
| △ | | |
| ○ | | |
| × | | |
| L1 | | |
| R1 | | |
| L2 | | |
| R2 | | |
| L3 | | |
| R3 | | |
| Stik kiri | | |
| Stik kanan | | |
| D-pad | | |
| Kombinasi (BASARA技, 戦極ドライブ, 固有技, dsb.) | | |

## 5. Makro (rencana, belum ada di aplikasi)

Tujuan: satu ketukan di layar memicu satu skill yang di PS4 butuh beberapa tombol (misalnya BASARA技 atau
戦極ドライブ). Isi tiap makro diambil dari tabel bagian 4 setelah terisi.

**Usulan format** (satu baris per makro; urutan langkah dengan durasi tahan):

```
nama        | langkah (tombol ditahan bersamaan, lama dalam ms)            | catatan
BASARA技    | <dari manual>                                                 | hanya saat gauge BASARA penuh
戦極ドライブ | <dari manual>                                                 | saat gauge Sengoku Drive penuh
固有技       | <dari manual>                                                 |
Dash/Hindar | <dari manual>                                                 |
```

Contoh notasi langkah (bukan isi sebenarnya): `R1+□ 80ms` = tahan R1 dan □ bersamaan selama 80 ms;
`□ 50ms, jeda 40ms, △ 50ms` = dua tombol berurutan.

**Cara kerja yang direncanakan:**
- Tombol makro tambahan di layout sentuh, bisa ditambah, diberi nama, dipindah dan diubah ukurannya seperti tombol lain.
- Langkahnya dikirim lewat jalur yang sama dengan tombol sentuh (`GameActivity.nativeSetTouchState`).
- Waktu langkah mengikuti frame game (30 fps = 33 ms per frame), jadi tiap langkah ditahan minimal 1–2 frame supaya
  terbaca. Pembacaan tombol game sudah memakai latch (`B4S_PAD_BUFFERED=1`), jadi tekanan singkat tidak hilang.
- Makro tidak menambah kemampuan yang tidak ada di game: hanya menggabungkan tombol yang bisa ditekan manual.
