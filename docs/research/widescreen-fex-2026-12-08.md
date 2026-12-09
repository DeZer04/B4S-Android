# Layar lebar tanpa biaya FEX tiap frame: riset 2026-12-08 (agent WIDEFEX)

**Pertanyaan.** "Layar lebar" (widescreen-2026-12-08.md) membuat layer patch per HP saat start
(`AppFiles.widePatch(w, h)`). Tiga fungsi yang diubah layer itu jalan **tiap frame** dan tidak punya varian di modul
1.0, jadi jalan di FEX:

- `0xaea780`: skala GUI (`--gui-uniform`);
- `0x1d8bc0`: proyeksi HUD dunia (`--gui-uniform`);
- `0xb394e0`: proyeksi `uMotionCamera` (`--hor-plus-motion-camera`).

Di Poco X6 hitch ≥ 50 ms naik dari 11,5 ke 32,6 per menit. Owner ingin fitur ini lepas dari FEX.

**Jawaban singkat.**

- **Byte kode layer sudah sama untuk semua ukuran.** Lebar desain HUD (`1080 × W / H`) dan 16/9 kamera sudah dibaca dari
  slot data (`0x1063e4c`, `0x1063e48`) lewat `vmovss [rip+slot]`. Yang tergantung ukuran hanya 8 tulisan ukuran render
  (3 fungsi init sRender, jalan sekali saat start) dan float lebar desain. Kode tidak perlu diubah.
- **Yang kurang hanya varian modul.** Lifter membaca memori `rip`-relatif saat jalan (`emit.py` `ea()` → `img(t)`,
  `B4S_LDX`), tidak melipat isi slot jadi konstanta. Jadi **satu varian per fungsi** cukup untuk semua HP.
- **Modul baru:** `build/recomp-wide/librecomp.so` (111.817.824 B). Modul 1.0 + 9 varian. Ketiga fungsi per frame
  native untuk semua ukuran yang dicek (8 ukuran, 22 file berlapis). 21 file preset yang dibundel juga lolos semua,
  termasuk fungsi pantulan air ¼ layar.
- **HP:** tidak diukur. Poco X6 sedang dipakai owner: dicek tiga kali 20:59-21:04, selalu ada app lain di depan
  (Discord, aplikasi Claude, Facebook). Kunci HP dilepas tiap kali, `env.txt` tidak disentuh. Cara ujinya di bagian 6.

"Terverifikasi" = dicek di image v1.02 / modul. "Diukur" = log HP (tidak ada di sini).

## 1. Kenapa ketiga fungsi jalan di FEX (terverifikasi)

Bridge memilih kode native per fungsi dengan hash FNV-1a byte fungsi itu setelah semua patch (recomp-bridge.md,
"Patched variants"):

- cocok dengan aslinya atau salah satu varian: native;
- fungsi punya varian tapi tidak ada yang cocok: FEX;
- fungsi tanpa varian yang byte-nya diubah: FEX lewat entry dan `b4s_recomp_call`. `check_patches` menandainya FAIL.

Modul 1.0 (`librecomp.so` cheat-v3, md5 `9250c301`, 85 varian) dengan layer lebar di atas preset:

| Fungsi | Modul 1.0 | Kenapa |
|---|---|---|
| `0xaea780` skala GUI | FEX | Ada varian unclamp krixsan, tidak ada untuk byte `--gui-uniform` |
| `0x1d8bc0` proyeksi HUD | FEX | Ada varian clamp HUD, tidak ada untuk `rel32` ke slot lebar desain |
| `0xb394e0` `uMotionCamera` | FAIL (tanpa varian, 0 B/BL langsung, jadi FEX) | Belum pernah ada patch di fungsi ini |
| `0xdbc2e0`, `0xdbcad0`, `0xdbd080` init sRender | FEX | Ukuran di luar tabel. Sekali saat start |

## 2. Byte layer: yang tergantung ukuran dan yang tidak (terverifikasi)

Layer = 13 tulisan (`G3PATCH2`, 367 B), urutannya sama dengan `AppFiles.widePatch`:

| Tulisan | Isi | Tergantung W x H? |
|---|---|---|
| `0xdbc322`, `0xdbc32d`, `0xdbc362`, `0xdbcbeb`, `0xdbd21d`, `0xdbd227`, `0xdbd28a`, `0xdbd294` | ukuran render (krixsan) | Ya. Fungsi init sRender, sekali saat start |
| `0xaea909` | mode GUI 3/4 seragam (40 B kode) | Tidak |
| `0x1d8f5b` | `rel32` `vmovss xmm4,[rip+0x1063e4c]` | Tidak |
| `0x1063e4c` | float `1080 × W / H` (data) | Ya, tapi data, bukan kode fungsi |
| `0xb3954c` | blok kamera Hor+ (43 B kode, baca `[rip+0x1063e48]`) | Tidak |
| `0x1063e48` | float 16/9 (data) | Tidak |

**Cek di PC** (`tools/app/check_wide_layer.py`, alat baru):

```
1060x480: AppFiles.widePatch 367 B, make_patches --wide-layer 367 B: identical
1560x720: ... identical      800x360: ... identical      1120x540: ... identical
1200x540: ... identical      620x280: ... identical      1100x480: ... identical      1300x540: ... identical
1560x720 vs 1060x480: 9 writes differ (0xdbc322, 0xdbc32d, 0xdbc362, 0xdbcbeb, 0xdbd21d, 0xdbd227, 0xdbd28a, 0xdbd294, 0x1063e4c); code writes identical
(sama untuk 800x360, 1120x540, 1200x540, 620x280, 1300x540; 1100x480 vs 1060x480: 6, tinggi sama)
```

- Alat ini memotong method `widePatch` dan `hex` dari `AppFiles.java`, menjalankannya dengan `javac`/`java` dari JDK
  (`E:/Installers/andr/jbr` atau `JAVA_HOME`), lalu membandingkan byte demi byte dengan
  `make_patches.py --wide-layer` (switch baru).
- Hasil: Java dan Python identik di 8 ukuran. Yang beda antar ukuran hanya 8 tulisan ukuran dan float lebar desain.
- **Tidak ada perubahan byte patch.** `widePatch` tidak diubah kecuali komentarnya. Preset yang dibundel tidak
  berubah: `make_patches` working tree dan HEAD menghasilkan file yang sama, dan Seimbang dibuat ulang byte demi byte.

## 3. Modul baru `build/recomp-wide/librecomp.so` (terverifikasi)

| | |
|---|---|
| Ukuran | 111.817.824 B (unstripped 113.583.032) |
| md5 | `93ecf3aef6dc0ef739b3eb8638812497` |
| SHA-256 | `838971e32eda14abb46b9c97deb6469395ef5cfe5225e9761baf17fad8c5c3d9` |
| Fungsi | 51.443 dibuat, tabel 51.345 entri (sama dengan 1.0) |
| Varian | 94 (1.0: 85). Ke-85 varian lama ada semua, byte demi byte (offset, ukuran hash, FNV) |
| `b4s_recomp_src` | identik dengan 1.0 |
| Chunk | 177 dari 177 identik dengan lift cheat-v3. Hanya `var_*.c` dan `table.c` dikompilasi ulang (5 s) |

**9 varian baru:**

| Varian | Fungsi | Dari |
|---|---|---|
| `g_aea780_pfc2c9ac0` | skala GUI seragam | `+widecode` (semua ukuran) |
| `g_1d8bc0_p9b09ed89` | proyeksi HUD lebar | `+widecode` (semua ukuran) |
| `g_b394e0_p667f7efd` | `uMotionCamera` Hor+ | `+widecode` (semua ukuran) |
| `g_b78940_p1f56a584`, `g_b78c20_p219cdf63`, `g_b79470_p036f43fd` | pantulan air ¼ layar (load-time) | preset 1.0 yang dibundel |
| `g_dbc2e0_p51e1483d`, `g_dbcad0_pdc5219a8`, `g_dbd080_pf253d767` | init sRender 500x280 | Ultra Ringan (270p) yang dibundel |

**Cara lift** (rn4qsla, `~/ag/widefex`, skrip `build/recomp-wide/widefex_build.sh`; kunci `measure.lock` dan
`b4s-ps4.buildlock` dipegang 20:57:37-20:58:43):

- `lift.py` src8 (sama dengan `~/ag/recomp/lift/src8` dan `~/ag/cheatmod/src8`), `--funcs all --image boot-linked.bin
  --loader-variants`, `boot-linked.bin` md5 `38e22faf…` (sama dengan PC).
- `--patches`: 29 file lift cheat-v3 (`~/ag/cheatmod/lift.time`: 16 file all6c, 4 `-menu`, 360p lama, Ringan/Super
  Ringan dev36, 6 file LOD, `patches-cheats.bin`) + 21 file `app/src/main/assets/boot` 1.0 + 6 file `+widecode`.
- File `+widecode` = tiap preset yang bisa diberi layer (Kualitas, Seimbang, Ringan, Tinggi, Super Ringan, Ultra
  Ringan) + layer **tanpa** 8 tulisan ukuran (`check_wide_layer.py --lift-inputs`). Jadi tidak ada varian init sRender
  untuk satu ukuran tertentu. Fungsi init itu tetap di FEX untuk semua ukuran lebar (sekali saat start).
- Build: `build_module.sh` src8, `EXCLUDE="0xdbec30 0xdbed20"`, `JOBS=6`, objek dipakai ulang dari `~/ag/cheatmod`
  (`flags.txt` sama, path diganti). `-O2 -g0`, 0 warning. Lift 54 s, build 5 s.

## 4. Hasil `check_patches.py --module` (terverifikasi)

**21 file yang dibundel**, modul baru: **semua OK**. Contoh:

```
patches-480p-shadow512-mobile-max.bin: 42 writes, 527 B; module: 28 functions native, 1 under FEX (0xc328e0) ...: OK
patches-540p-shadow512-mobile.bin: 22 writes, 240 B; module: 14 functions native, 1 under FEX (0xc328e0) ...: OK
patches-270p-shadow512-mobile-max.bin: 42 writes, 527 B; module: 28 functions native, 1 under FEX (0xc328e0) ...: OK
```

- Dengan modul 1.0, 4 preset air ¼ (Seimbang, Ringan, Super Ringan, Ultra Ringan) gagal: `0xb78c20` dan `0xb79470`
  tanpa varian, `0xb78940` di FEX. Aman karena load-time dan 0 B/BL langsung. Sekarang ketiganya native.
- Ultra Ringan: init sRender 270p juga native sekarang (dulu 5 fungsi di FEX).
- `0xc328e0` (gua canary font) tetap di FEX, seperti semua preset sejak awal.

**File lama lift** (29 file cheat-v3: all6c, `-menu`, LOD, cheats), dicek di rn4qsla: **semua OK**.

**Layer lebar** (`check_wide_layer.py --layered --module`): 22 file seperti yang dimuat app, yaitu preset [+ noshadow]
+ layer + cheats. Ukurannya 1060x480, 1100x480 (Ringan), 1560x720 (Tinggi), 800x360 (Super Ringan), 1120x540,
1200x540, 1300x540 (Kualitas dan Seimbang), 620x280 (Ultra Ringan). **Semua OK**:

```
patches-480p-shadow512-mobile-max+wide-1060x480+cheats.bin: per-frame 0x1d8bc0, 0xaea780, 0xb394e0: native;
    under FEX: 0x74bf0, 0x1b2130, 0x1b2280, 0x1b2ae0, 0x1b2b70, 0xc328e0, 0xdbc2e0, 0xdbcad0, 0xdbd080
patches-720p+wide-1560x720+cheats.bin: per-frame ...: native; under FEX: (sama)
patches-360p-shadow512-mobile-max+wide-800x360+cheats.bin: per-frame ...: native; under FEX: (sama)
patches-540p-shadow512-mobile+wide-1120x540+cheats.bin: per-frame ...: native; under FEX: (sama)
```

**Sisa yang di FEX dengan layar lebar:**

- 5 gua cheat dan gua canary: sama seperti tanpa layar lebar;
- 3 fungsi init sRender: sekali saat start.

**Tidak ada fungsi per frame dari layer yang tersisa di FEX.**

**Pembanding modul 1.0** (`build/recomp-wide/check_wide_layer-old-module.txt`): semua file lebar
`NOT NATIVE 0x1d8bc0, 0xaea780, 0xb394e0`, exit 1.

Output lengkap: `build/recomp-wide/check_wide_layer.txt`.

## 5. Yang perlu dilakukan untuk rilis (keputusan main session/owner)

- **APK harus membawa modul baru.** Dengan modul 1.0 layar lebar tetap di FEX tiap frame. Contoh:
  `tools/app/build_apk.ps1 -Mode stage -Recomp build\recomp-wide\librecomp.so`.
- Modul baru tidak mengubah apa pun untuk pemain tanpa layar lebar: chunk sama, varian lama sama, `src` sama. Yang
  beda hanya preset air ¼ dan Ultra Ringan: fungsi load-time-nya sekarang native, tidak lagi di FEX.
- Varian itu belum pernah jalan native di HP (dulu di FEX). Isinya patch 1-3 instruksi dari lifter yang sama, jadi
  risikonya kecil. Tetap cek di HP: air Osaka di Seimbang (pantulan ¼) dan start Ultra Ringan.
- **Kalau preset atau layer berubah lagi** di `0xaea780`, `0x1d8bc0` atau `0xb394e0` (misalnya patch posisi menu,
  bagian 7), modul perlu varian baru. `check_wide_layer.py --module` akan gagal dan menunjukkannya.
- **2026-12-09:** itu terjadi. Patch posisi menu (`--gui-center`, widescreen-2026-12-08.md bagian 14) menulis ulang
  `0xaec2d0` (titik jangkar), bukan `0xaea780`. Modul `build/recomp-widemenu` (SHA-256 `af64190e…`) = modul ini +
  varian `g_aec2d0_p94995ff8`.

## 6. Uji HP (belum jalan; HP dipakai owner)

Rencana (skrip di scratchpad sesi: `widefex/ab_run.sh` + `battle_bench_ws.sh`):

1. Kunci `build/phone.lockdir`. Hanya app B4S atau launcher yang boleh di depan.
2. Push modul baru: `adb push build/recomp-wide/librecomp.so /sdcard/B4S/boot/recomp-widefex.so`.
   Bridge menyalinnya ke file app sendiri (`Stage`), APK tidak perlu diganti.
3. Empat run A-B-B-A, Seimbang (1200x540 di X6), `MEASURE=90`, `COOL=40`:
   `B4S_PRESET=seimbang B4S_WIDE=1 B4S_RECOMP_STATS=1`, arm baru + `B4S_RECOMP=/sdcard/B4S/boot/recomp-widefex.so`.
4. Bandingkan:
   - fps median dan hitch ≥ 50 ms/menit (`clean-summary.txt`);
   - baris `recomp: N patched variants ...`: arm baru `94 patched variants`, `0x1d8bc0`, `0xaea780` dan `0xb394e0`
     di daftar "use a variant";
   - baris `functions differ`: tanpa `0xb394e0`;
   - `calls into FEX since start by target`: ketiga offset itu tidak muncul.
5. Kembalikan `env.txt` ke `# default settings`, hapus `recomp-widefex.so`, lepas kunci.

Perkiraan: di modul 1.0 ketiga fungsi menyeberang ke FEX tiap frame (skala GUI per layout yang di-update, proyeksi HUD
per nama/bar musuh, kamera event per kamera aktif). Hitch 32,6/menit di `ws1060-ringan-gui` (HP hangat, bukan A/B
bersih) seharusnya kembali ke tingkat `ws1060-ringan` (11,5/menit). Ini belum diukur.

## 7. Masalah tata letak menu (opsional, temuan singkat, tanpa RE besar)

Layar persiapan dan menu utama tertinggal di area 16:9 kiri dengan `--gui-uniform`.

- Di `0xc28d40..0xc28db3` (update matriks instance GUI): mode `ResolutionAdjust` (`+0x91`) memilih
  `(sx, sy)` dari tabel `cGUI +0x220 + 8*mode`. Mode itu hanya mengalikan baris sumbu x (`+0x10`) dan y (`+0x20`).
  Translasi (`+0x40`) tidak disentuh di sini.
- Jadi posisi anak ikut skala akar. Dengan mode 3 seragam (`sy`), seluruh subpohon akar, posisi anak termasuk,
  menyusut ke lebar 16:9 dari jangkar akar (kiri-atas). Itu yang terlihat di HP.
- Perbaikan butuh salah satu:
  - kode: translasi x anak (bukan ukurannya) dari akar mode 3 dikali `sx/sy`. Perlu menemukan tempat matriks anak
    digabung dengan induk. Itu RE lanjutan, tidak dimulai di sini;
  - data: `Alignment` di file `.gui` layar persiapan (panel kanan = kanan-atas), lewat overlay `BB_MODS_DIR`. Perlu
    repack `.arc`, per file.
- Kalau kodenya berubah di `0xaea780` atau fungsi lain yang sudah punya varian, modul perlu lift ulang (bagian 5).

## 8. File

- `tools/bbprobe/make_patches.py`:
  - `--wide-layer` (dengan `--resolution WxH`): hanya layer "Layar lebar", byte demi byte sama dengan
    `AppFiles.widePatch`;
  - fungsi `wide_layer()`;
  - catatan modul di `--gui-uniform` / `--hor-plus-motion-camera` diperbarui.
- `tools/app/check_wide_layer.py` (baru): Java vs Python, kode tidak tergantung ukuran, file berlapis +
  `check_patches --module` + syarat native untuk 3 fungsi per frame, input lift `+widecode`.
- `app/src/main/java/io/github/dezer04/b4s/AppFiles.java`: hanya komentar `widePatch` (byte tidak berubah).
- `build/recomp-wide/` (tidak di git, turunan game):
  - `librecomp.so`;
  - `widefex_build.sh`, `lift.out`, `build.log`;
  - `check_wide_layer.txt`, `check_wide_layer-old-module.txt`.
- `build/widefex/` (tidak di git):
  - `lift-inputs/*+widecode.bin`;
  - `layered*/` (file berlapis untuk cek);
  - `upload/` (yang dikirim ke rn4qsla).
- rn4qsla: `~/ag/widefex` (lift, objek, modul), `C:\Users\user\widefex_upload`, `C:\Users\user\widefex_out`.
