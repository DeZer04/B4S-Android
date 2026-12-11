# Rencana optimasi 1.2: fps stabil dan lebih sedikit nyendat (9 Desember 2026)

Tujuan owner: **"fps stabil dan mengurangi nyendat-nyendat"**. Ini rencana, bukan implementasi. Setiap butir di bawah
dikerjakan nanti sebagai tugas terpisah dan diuji di HP oleh owner.

Dasar rencana:
- semua log tester di `F:\log sumeragi\tester\<GPU - HP>\*.zip`: 450 game.log unik;
- run bench Poco X6 dan POCO X7 Pro di `build/phone-logs/*`: 308 log;
- kode di commit `ce0b69d` (1.1.0 + BGM + Isi layar + menu lebar + diagnosa lapisan file);
- rencana sebelumnya: [opt-plan-final-2026-12-08.md](opt-plan-final-2026-12-08.md),
  [opt-plan-A-stutter.md](opt-plan-A-stutter.md), [compile-hitch-2026-12-08.md](compile-hitch-2026-12-08.md),
  [mali-lowend-2026-12-08.md](mali-lowend-2026-12-08.md), [shader-offline.md](shader-offline.md).

Tanda: **[U]** = diukur (log disebut), **[P]** = perkiraan.

## 0. Posisi sekarang (yang sudah jalan dari rencana 8 Desember)

| Langkah 8 Des | Status di `ce0b69d` |
|---|---|
| 1. Alat ukur bench (fps bersih, hitch per menit, `MASH=1`) | selesai: `tools/phone/bench_clean.py`, `battle_bench.sh MASH=1` |
| 2. Draw prep mati (`BB_PREP_WORKERS=0`) | hanya Ringan/Super/Ultra Ringan (`GameActivity.java:261`). Kualitas/Seimbang belum di-A/B |
| 3. Cache pipeline tidak disimpan di flip battle | selesai (`MaybeSavePipelineCache`, `B4S_CACHE_SAVE=flip` = cara lama) |
| 4. Penempatan thread 8 Elite | selesai di 1.0 |
| 5. `B4S_PACE_VSYNC=1` | default di Adreno (`GameActivity.java:264`). Mali belum diuji |
| L1 governor "stabil 30" | **belum dibuat**. Yang ada hanya governor panas: batas 30 → 25 (default hanya di Adreno 6xx) |
| L2 hitch kompilasi | takeover nyala. `B4S_ASYNC_TRANSLATE` dan `B4S_ASYNC_SPRITES` mati. `ShaderPrepare` (resep dari cache pemain) sudah ada di libmain tapi **belum dipanggil launcher** |
| L3 freeze frame pertama battle | belum |

Pipeline async (`BB_ASYNC_PIPELINES`) **sudah nyala secara default** di Android (`bbport_settings.cpp:240`). Komentar
"opt-in" di `vk_pipeline_cache.cpp:1252` sudah usang.

## 1. Ringkasan

### Temuan utama dari log

1. **Sebagian besar "nyendat" adalah fps yang turun di bawah batasnya, bukan spike.**
   - Di semua kelas kecuali Xclipse 960, 82-100 % frame battle ≥ 50 ms jatuh di detik yang rata-ratanya sudah di
     bawah batas:
     - Adreno 6xx: 27,8 dari 31,6 per menit;
     - Adreno 730: 254 dari 258;
     - Adreno 830: 9,5 dari 11,6;
     - Mali mid: 13,0 dari 15,4.
   - Hitch terisolasi (detik itu tetap di batas, satu frame ≥ 50 ms) hanya 0-4,4 per menit di semua kelas.
   - Penyebab detik yang turun: GPU penuh (Poco di Kualitas/Seimbang, X7 Pro dengan Layar lebar, semua Mali low),
     atau CPU yang di-throttle (Snapdragon 8 Gen 1, 778G, 870, Poco saat panas).
2. **Batas 60 yang tidak tercapai membuat frame paling tidak rata.**
   - Di batas 60, hanya Xclipse 960 yang memegang 60.
   - Di HP lain fps median 28-48. Simpangan frame 3,5-6,1 ms dan 0-7 % jendela rata. Frame > 1,5× median:
     29-120 per menit.
   - Di batas 30 pada HP yang mampu: simpangan 0,3-0,8 ms dan 61-79 % jendela rata.
3. **Hitch kompilasi adalah penyebab terbesar hitch besar (≥ 100 ms) di Adreno 830 dan 730, dan sekitar sepertiga
   di Adreno 6xx dan Mali mid.**
   - Jumlahnya 0,1-4,6 per menit di battle. Menit pertama battle saja menyumbang 38-59 % dari semuanya.
   - Cache baru (sesudah update, ganti driver, atau pasang ulang): 5,5-8,3 per menit di Poco, dengan frame sampai 232 ms.
   - Yang masih sinkron di thread GPU hampir semuanya draw kecil (≤ 12 indeks, tanpa instancing). Di log tester,
     85 % waktu draw kecil itu adalah draw **dengan depth test** (rata-rata 17,5 ms per pipeline), yaitu efek di dunia
     3D, bukan pass layar penuh. Di Poco dengan cache baru porsinya lebih kecil (±26 % dari semua pipeline sinkron).
4. **Layar lebar memakan GPU yang tidak dimiliki HP menengah.**
   - X7 Pro, Seimbang + bayangan:
     - tanpa lebar (7 run bench): 30/30, 0-2 % detik di bawah batas;
     - dengan lebar 1200x540 (log owner 1.1): p10 22-25, 28-71 % detik di bawah batas.
   - Poco, Ringan lebar: 21/9.
5. **Thermal Snapdragon menentukan fps lebih dari pengaturan apa pun.**
   - 8 Gen 1 (Adreno 730): batas big core 1401 → 1056 MHz dalam beberapa menit, fps 28 → 22.
   - Poco X6 di 1.1 Seimbang:
     - dengan batas big core 1190 MHz: 22/13;
     - dengan 1900 MHz: 28/19.

### Perubahan yang paling mungkin membuat fps stabil (urut)

| # | Perubahan | Adreno 6xx/7xx (Snapdragon menengah) | Adreno 8xx | Mali mid (G610-G720) | Mali low (G57/G52/G76) | Xclipse |
|---|---|---|---|---|---|---|
| 1 | **Batas fps yang bisa dipegang.** Batas 60 turun sendiri ke 40 (panel 120 Hz) atau 30 bila 60 tidak tercapai. Pilihan baru "40" untuk panel 120 Hz. Langkah governor ke pembagi refresh | batas 60: frame > 1,5× median 41 → ±5 per menit [P] | batas 60: 29 → ±3 per menit [P] | batas 60: 120 → ±9 per menit [P], atau 40 rata | - | tidak berubah (60 tercapai) |
| 2 | **Layar lebar setara piksel.** Dengan lebar, pakai tingkat resolusi satu di bawah (540p lebar → 1060x480, jumlah piksel −2 % dari 960x540) | Poco Ringan lebar 21/9 → setara Ringan [P] | kecil | X7 Pro lebar p10 22-25 → 29-30 [P] | - | - |
| 3 | **Paket hitch kompilasi**: draw kecil ber-depth ikut async; resep shader dari cache pemain dibangun saat start (`ShaderPrepare`); A/B ulang `B4S_ASYNC_TRANSLATE` | cache baru 5,5-8,3 → ≤ 2 per menit, frame terburuk < 90 ms [P] | 1,2 → ≤ 0,4 per menit [P] | 0,8-1,2 → ≤ 0,4 per menit [P] | 3,4 → ≤ 1,5 per menit [P] | sudah kecil |
| 4 | **Governor "stabil 30"**: beban turun dulu (bayangan, pantulan air, efek), baru batas fps; dipicu waktu frame dan panas | Poco/730/778G saat panas: p10 18-24 → ≥ 26 [P, lemah] | - | X7 lebar: membantu bila #2 belum cukup | tidak cukup (lihat #8) | - |
| 5 | **CPU lebih lega untuk thread game**: `BB_PREP_WORKERS=0` di semua preset (setelah A/B), `B4S_AUDIO_LEAN=1`, thread suara tidak di big core | main thread menunggu CPU 7,6-8,0 ms/frame → −2..−4 ms [P]; +3..7 % fps [U di Ringan Poco] | main menunggu 6,2 ms | main menunggu 13,0 ms/frame | kecil | kecil |
| 6 | **Mali**: `BB_TBR_UPLOAD_ONCE=1 BB_TBR_PREPASS=1` default, `B4S_PACE_VSYNC=1` di Mali | - | - | GPU −0,8 ms/frame [U X7]; pacing dicek | dicek di G57 | - |
| 7 | **PGO + ThinLTO untuk libmain** (resep Utage) | thread GPU −5..−10 % µs/draw [P] | sama | sama | sama | sama |
| 8 | **Preset per HP dari data + batas 20 untuk Mali low** | 730 → Seimbang tanpa bayangan; 778G/870 → Ringan | tetap | G610: batas 30/40, bukan 60 | G57: Ultra Ringan + batas 20 bila 30 tidak tercapai | - |

Pemetaan ke §3: #1 = Q2, #2 = Q4, #3 = Q3 + M2-1 + M2-2, #4 = M2-3, #5 = Q5b + Q6, #6 = Q5a + Q5c, #7 = M2-4,
#8 = Q7. Butir Q masuk 1.1.x (A/B lewat env.txt dulu), butir M2 masuk 1.2.

## 2. Bukti

### 2.1 Sumber dan cara hitung

**Log yang dipakai.**
- Tester: build dev44-dev49 dan 1.0-1.1.0 yang punya ≥ 30 detik battle.
- Angka hitch hanya dari log dengan "Statistik performa" (`BB_FRAME_STATS=1`).
- Bench: `build/phone-logs/2026120[7-9]-*`, `x7-*`, `p11-*`.

**Definisi.**
- **Detik battle:** baris `[perf] big cores … N fps` dengan baris `GPU stats` terakhir ≥ 600 draw, dan jam game
  "at 60 fps". Layar persiapan 29,97 fps tidak masuk. 5 detik pertama tiap potongan battle dibuang.
- **Hitch:** baris `Stall:` (frame > 40 ms diukur di flip, `driver.cpp:542`). Hitch ≥ 50 ms dan ≥ 100 ms dihitung per menit battle.
  - **Terisolasi:** detik itu fps ≥ batas − 1,5.
  - **Beruntun:** detik itu fps sudah di bawah batas.
- **Penyebab hitch**, dari baris tambahan `Stall:`:
  - *kompilasi*: translasi + pipeline + tunggu ≥ 10 ms;
  - *upload*: image ≥ 4 MB, atau create/refresh/staging ≥ 8 ms;
  - *CPU*: thread GPU di CPU ≥ 70 % frame;
  - *tunggu*: sisanya (thread GPU menunggu game, GPU, atau present).
- **Kerataan:** baris `Frame pacing:` 5 detik. Dihitung simpangan, p99, frame > 1,5× median, dan berapa persen
  jendela yang simpangannya < 2 ms.

Skrip analisis ada di scratchpad sesi ini (bukan bagian repo). Langkah Q1 di bawah memindahkan intinya ke `bench_clean.py`.

### 2.2 Battle per kelas GPU (log tester, Statistik performa nyala)

| Kelas (HP, log) | Menit battle | Batas | fps median / p10 | Detik < batas | Frame ≥ 50 ms/menit (terisolasi + beruntun) | ≥ 100 ms/menit | Hitch kompilasi ≥ 50 ms/menit | Big core now / limit (MHz) | Headroom maks |
|---|---|---|---|---|---|---|---|---|---|
| Adreno 6xx (642L ×5, 650 ×1) | 31,9 | 30 | 29 / 24 | 45 % (10-78) | 31,6 (3,9 + 27,8) | 1,4 | 2,35 | 1420 / 2208 | 0,97-1,22 |
| Adreno 730 (Xiaomi ingres ×4) | 24,9 | 30 | 24 / 18,5 | 84 % (70-92) | 258 (4,4 + 254) | 2,6 | 4,61 | 940 / 1056 | NaN |
| Adreno 830 (Xiaomi dada ×6) | 31,4 | 30 (×5), 60 (×1) | 30 / 30 di batas 30; 28,5 / 24 di batas 60 | 1 % / 100 % | 11,6 (2,1 + 9,5) | 0,3 | 1,18 | 1017 / 1017 | 0,51-0,66 |
| Mali mid (G610 ×4 batas 60, G720 ×4 batas 30) | 34,9 | 30 / 60 | 29,5 / 25 di batas 30; 48,5 / 40,5 di batas 60 | 33 % / 94 % | 15,4 (2,4 + 13,0) | 1,2 | 1,20 | 1450 / - | 0,44-0,92 |
| Mali low (G57 ×3, G76 ×4) | 28,8 | 30 | G57 13-14 / 10-11; G76 3-5 / 2-4 | 100 % | 407 (0 + 407) | 210 | 3,41 | - | 0,76-0,95 |
| Xclipse 960 (S942B ×2) | 8,3 | 60 | 60 / 60 | 2 % | 0,8 (0,7 + 0,1) | 0,1 | 0,12 | 768 / 3801 | 0,83-0,93 |

**Penyebab frame ≥ 50 ms** (per menit):

| Kelas | Kompilasi | Upload | CPU | Tunggu |
|---|---|---|---|---|
| Adreno 6xx | 2,35 | 0,25 | 0,16 | 28,9 |
| Adreno 730 | 4,61 | 0,16 | 0,32 | 253 |
| Adreno 830 | 1,18 | 0,06 | 0 | 10,4 |
| Mali mid | 1,20 | 0,14 | 0,11 | 14,0 |
| Mali low | 3,41 | 0,94 | 0,14 | 403 |

**Untuk frame ≥ 100 ms, kompilasi lebih besar dari tunggu** di Adreno 830 (0,19 vs 0,06) dan 730 (1,52 vs 1,04).
Di Adreno 6xx 0,47 vs 0,88, dan di Mali mid 0,43 vs 0,69.

**Hitch "tunggu" yang terisolasi:**
- median 55-56 ms;
- thread GPU hanya 11-21 ms di CPU, 1.000-1.900 draw.

Artinya frame biasa yang terlambat setengah frame. Penyebab persisnya (puncak GPU, present, atau thread game) tidak
terlihat di log.

**Sumber per kelas:**
- Adreno 642L: `b4s-log-0.1.3-dev45-20261208-{134119,162553,164931}.zip`, `-dev47-20261208-185629.zip` (game.log dan
  game-prev.log).
- Adreno 650: `-dev45-20261208-142801.zip`.
- Adreno 730: `-dev46-20261208-170025`, `-dev47-20261208-172617`, `-1.0.2-20261208-231931`, `-1.1.0-20261209-181709`.
- Adreno 830 (dada): `-dev45-20261208-{144250,145940,152639}`, `-dev47-20261208-193525`, `cbf399fb-…-1.0.1-…095528`.
- G610 (X6871): `-dev45-…144201`, `2aacdfc8-…1.0-…071933`, `-1.0.2-…182150`, `-1.1-…185925`.
- G720:
  - X7 Pro (rodin): `-1.1-20261209-{104703,110429,115735}`;
  - X6891: `-1.1.0-20261209-223828`.
- G57 (X6882): `-1.0.2-…004123`, `b83a2c89-…010217`, `-1.1-lite-…135450`.
- G76 (S10+): `-dev45-…122045`, `-dev48.1-…194303`, `-dev49-…200256`.
- Xclipse 960: `-1.0-20261208-230934`, `-1.0-20261209-004706`.

### 2.3 Poco X6 (Adreno 710, bench `battle_bench.sh`, gerbang Osaka)

| Run (folder `build/phone-logs/`) | Build | Preset, batas | Big core limit | fps median / p10 | Frame ≥ 50 / ≥ 100 ms per menit |
|---|---|---|---|---|---|
| `20261207-hit-fex`, `-lifeprof`, `-d43-menu`, `-pa-mash-rg` | dev43-menu | Ringan, 30 | 2400 | 30 / 30 | 3,6-34 / 0-7,5 |
| `20261207-pb-sr30-base`, `-prep0` | dev43-menu | Super Ringan, 30 | 2400 | 30 / 30 | 6-14 / 0,4-0,9 |
| `ws1060-ringan`, `ws1060-ringan-gui` | dev45 | Ringan, 30 | 1497 | 30 / 26-28 | 12-29 / 0-0,8 |
| 11 run Kualitas `20261207-pa-*`, `pa2-kq30-prep0a/b` | dev43-menu | Kualitas, 30 | 2054-2400 | 23-30 / 13-27 | 10-305 / 0-29 |
| `20261208-sh-a1..c2` (cache baru, `MASH=1`) | dev44 | Kualitas, 30 | 1344-1497 | 22-25 / 11-20 | 149-359 / 16-43 |
| `20261208-m46-A1/C1/SA` | dev45 | Super Ringan tanpa bayangan, 60 | 1190-1344 | 33-36 / 31-33 | 20-53 / 1,3-8,8 |
| `p11-109-seimbang` | 1.1 | Seimbang, 30 | **1190** | **22 / 13** | 344 / 30 |
| `p11-110-seimbang-hud` | 1.1 | Seimbang + HUD minimal, 30 | 1900 | 28 / 19 | 110 / 3,9 |
| `20261208-dev481-wide` | dev48.1 | Ringan **lebar**, 30 | 1344 | **21 / 9** | 342 / 76 |

Kesimpulan untuk Poco:
- Ringan (setelan disarankan) stabil 30 selama HP belum panas.
- Dua hal membuatnya patah: Seimbang/Kualitas/lebar, dan cap big core 1,19-1,5 GHz.

### 2.4 Kerataan frame: batas 30 vs 60 (`Frame pacing:` dalam battle)

| Kelas, batas | Jendela 5 s | Frame median | Simpangan median (p90) | p99 median | Frame > 1,5× median per menit | Jendela rata (sd < 2 ms) |
|---|---|---|---|---|---|---|
| Adreno 8xx, 30 | 359 | 32,9 ms | 0,3 (4,7) | 34 ms | 3,4 | 79 % |
| Mali mid, 30 | 607 | 33,3 | 0,8 (5,5) | 36 | 8,6 | 61 % |
| Adreno 6xx, 30 | 385 | 36,4 | 4,7 (6,6) | 50 | 9,6 | 19 % |
| Adreno 7xx (730 + Poco), 30 | 1166 | 35,9 | 4,9 (13,9) | 54 | 31,8 | 26 % |
| Adreno 7xx, **60** | 669 | 28,0 | 3,5 (9,3) | 43 | 41,3 | 7 % |
| Adreno 8xx, **60** | 20 | 34,4 | 6,1 (10,8) | 55 | 28,8 | 0 % |
| Mali mid, **60** | 209 | 20,7 | 5,4 (7,9) | 41 | **120,5** | **0 %** |
| Xclipse 960, 60 | 100 | 16,7 | 1,6 (2,3) | 21 | 7,0 | 79 % |

Data yang mendukung pilihan "40" (panel 120 Hz: tiap frame tepat 3 refresh):
- X7 Pro di batas 60 (`20261208-x7-m46-C60`): 42 / 39;
- G610 di batas 60: median 46-51, p10 36-43;
- Poco Super Ringan di batas 60: 41-46 / 30-43 (dingin).

Semua di atas 30 tapi di bawah 60. Saat ini satu-satunya hasilnya adalah judder.

Hal lain di pacing:
- `VK_SUBOPTIMAL_KHR` dijawab untuk 100 % present di semua kelas: swapchain sengaja tidak dirotasi.
- Governor panas sekarang turun 30 → 25. 25 bukan pembagi 60/120 Hz (4,8 refresh per frame), jadi justru tidak rata.

### 2.5 Kompilasi di battle

**GPU thread per menit battle** (semua log; jendela 5 s yang punya baris `GPU: compiles on the GPU thread`):

| Kelas | Program diterjemahkan (ms) | Pipeline sinkron (ms); ≤ 12 indeks | Pipeline latar: per menit, rata-rata, maks | Hitch kompilasi ≥ 50 ms: per menit, rata-rata | Porsi waktu: translasi / pipeline / tunggu |
|---|---|---|---|---|---|
| Adreno 6xx | 16,6 (69) | 6,0 (111); 4,7 | 17,7; 45 ms; 305 ms | 2,34; 101 ms | 22 / 68 / 11 % |
| Adreno 7xx (730 + bench Poco) | 5,6 (27) | 1,6 (38); 1,4 | 8,4; 52 ms; 229 ms | 1,28; 95 ms | 25 / 61 / 14 % |
| Adreno 8xx | 11,7 (33) | 6,3 (102); 5,7 | 14,3; 44 ms; 656 ms | 1,17; 85 ms | 12 / 73 / 15 % |
| Mali mid | 10,5 (32) | 7,1 (94); 3,5 | 7,1; 32 ms; 466 ms | 0,82; 140 ms | 18 / 73 / 9 % |
| Mali low | 7,6 (71) | 3,3 (56); 2,7 | 8,2; 58 ms; 203 ms | 3,47; 154 ms | 43 / 46 / 10 % |
| Xclipse | 27,1 (44) | 11,8 (48); 11,0 | 26,5; 7,8 ms; 22 ms | 0,12; 84 ms | 36 / 64 / 0 % |

**Jenis pipeline yang masih sinkron.** Sumbernya baris detail `GPU: pipeline created on the GPU thread` (60 pertama
per sesi, semua log tester):

| Jenis | Jumlah | Total waktu | Rata-rata |
|---|---|---|---|
| ≤ 12 indeks, depth test nyala | 910 | 15.957 ms | 17,5 ms |
| ≤ 12 indeks, depth test mati | 546 | 2.771 ms | 5,1 ms |
| target tidak digambar tiap frame | 114 | 2.202 ms | 19,3 ms |

- **Tidak ada satu pun yang ber-instance**, jadi `B4S_ASYNC_SPRITES=1` (hanya draw ber-instance) tidak akan mengubah apa-apa.
- Contoh dari X7: `5 indices x 1 instances, depth test 1 write 0, blend 1`. Itu partikel atau quad efek di dunia 3D,
  bukan post-process layar penuh.
- Di Poco dengan cache baru (`sh-a1..c2`), per run: 38 tanpa depth (170-201 ms), 8 dengan depth (101-114 ms), dan
  13-14 target sekali (130-154 ms).

**Menit pertama dan cache baru.**
- Hitch kompilasi per menit battle:
  - Adreno 730: 46 dari 115 ada di menit 0;
  - Adreno 830: 22+10 dari 37 ada di menit 0-1;
  - Mali low: 37+25 dari 98 ada di menit 0-1.
- Xclipse 960:
  - sesi pertama (warm-up 83 pipeline): 228 kompilasi per menit;
  - sesi kedua (736 pipeline): 43,6 per menit.
- Poco, Kualitas, `MASH=1`, folder cache baru (`20261208-sh-*`):

  | Run | Switch | Hitch kompilasi per menit | Terburuk | Translasi di thread GPU |
  |---|---|---|---|---|
  | A1, A2 | translate 0, takeover 0 | 6,9 / 8,3 | 168 / 232 ms | 293-294 ms |
  | C1, C2 | default: takeover nyala | 6,5 / 7,5 | 93 / 87 ms | 216-308 ms |
  | B1, B2 | `B4S_ASYNC_TRANSLATE=1` | 5,5 / 7,2 | 99 / 130 ms | 94-109 ms (**−65 %**) |
  | `sh-fail2` | start kedua di folder yang sama | 0,7 | - | - |

  Run ini kena kill/start aplikasi lain 11-37 kali, jadi beda B vs C belum meyakinkan.

**Kesimpulan:**
- Sisa hitch kompilasi = pipeline draw kecil + translasi, terkumpul di menit pertama battle dan di sesi dengan cache baru.
- Cache jadi baru setiap kali ada update yang menaikkan versi shader, ganti driver, atau suffix folder berubah
  (`-nfsg`, `-nx`).

### 2.6 Thermal

| HP | Bukti | Sumber |
|---|---|---|
| Adreno 730 (8 Gen 1) | big core limit 1401 → 1056 MHz; fps 26 → 24 (9 menit) dan 28 → 22 (7 menit); thread GPU menganggur 59 %, jadi yang menunggu adalah thread game | `-dev46-20261208-170025`, `-1.0.2-20261208-231931` |
| Adreno 642L (778G) | limit 2208 → 1862, now 2035 → 1516 MHz; headroom 1,08-1,22 (di atas "severe") | `-dev47-20261208-185629` |
| Adreno 650 (870) | limit 1190 MHz sejak awal; 19 menit di 27 / 24 | `-dev45-20261208-142801` |
| Poco X6 | limit 2400 (dingin) → 1900 → 1497 → 1344 → 1190 MHz antar run; Seimbang 22 / 13 di 1190 | tabel 2.3 |
| Mali mid, batas 60 (G610) | headroom 0,89-0,92, di atas ambang governor 0,85 (governor mati di Mali secara default) | log G610 |
| Mali low (G57) | headroom 0,84-0,95 | log X6882 |
| X7 Pro, batas 30 | headroom 0,44-0,49: tidak panas, jadi fps-nya dibatasi GPU (lebar) | log owner 1.1 |

Governor panas (`perf_android.c:1067-1110`) jarang bekerja di log tester. Hanya 11 langkah tercatat: 618, 650, G57,
G52, dan 710 vivo.

### 2.7 Layar lebar

| HP | Tanpa lebar | Dengan lebar |
|---|---|---|
| X7 Pro, Seimbang + bayangan, batas 30 | 7 run bench dev44-45 (`x7-gpuprof`, `x7-lat-a2/b1/b2`, `x7-m46-A/C`, `x7-seimbang-sh`): **30 / 30**, 0-2 % detik di bawah batas, frame ≥ 50 ms 0-5,5 per menit | log owner 1.1 1200x540: **30 / 25, 29 / 25, 26 / 22**; 28 / 39 / 71 % di bawah batas; ≥ 50 ms 9-40 per menit |
| G720 lain (Infinix X6891), 1.1.0 Seimbang | 30 / 29, 10 % di bawah batas | - |
| Poco, Ringan | 30 / 26-30 | 21 / 9 (`20261208-dev481-wide`, limit 1344) |

1200x540 berarti 25 % piksel lebih banyak dari 960x540. Di X7, frame yang datang dengan kerja GPU belum selesai
naik dari 92-98 % ke 99-100 %, dan thread GPU yang menganggur turun dari 7-26 % ke 9-11 %.

Catatan: stage dan versinya berbeda (bench di gerbang Osaka, log owner dari main biasa). A/B langsung ada di §5.

### 2.8 CPU per frame (baris `CPU per frame`, median battle)

| Kelas | Thread GPU (ms/frame) | Recorder | Main game: jalan + menunggu CPU | Thread suara | Core sibuk / menunggu | Thread GPU menganggur |
|---|---|---|---|---|---|---|
| Adreno 6xx | 13,3 | 8,1 | 16,8 + 8,0 | 10,6 | 3,05 / 1,72 | 52 % |
| Adreno 730 | 15,7 | 9,3 | 22,7 + 7,6 | 14,0 | 3,48 / 1,68 | 59 % |
| Adreno 830 | 10,5 | 7,9 | 13,3 + 6,2 | 6,5 | 2,44 / 1,45 | 2,6 % |
| Mali mid | 11,3 | 8,0 | 15,5 + **13,0** | 6,4 | 2,53 / 2,48 | 13 % |
| Xclipse 960 | 7,1 | 4,2 | 9,5 + 2,0 | 2,3 | 3,22 / 2,86 | 52 % |

- Main thread game menunggu CPU 6-13 ms per frame, padahal hanya 2,4-3,5 core yang sibuk. Thread frame berebut 4 core
  cepat. Draw prep masih nyala di Seimbang/Kualitas: X7 mencatat `draw prep 5x 8.0 + 15.6`.
- Di 730, thread GPU menganggur 59 % dan main thread perlu 22,7 + 7,6 ms. Batasnya adalah CPU game di 806-1056 MHz,
  jadi resolusi tidak akan membantu.
- Thread suara memakai 6-14 ms CPU per frame di Snapdragon. AudioOutThread 21-25 % satu core (`thread-budget.md` §5).
  `B4S_AUDIO_LEAN=1` (−41 % per render di host, keluaran sama persis) belum pernah dicoba di HP.

### 2.9 Mali low, memori, menu, masuk battle

**Infinix X6882 (G57 MC2, Super Ringan tanpa bayangan):**
- battle 13-14 / 9-11;
- layar persiapan 17-20 / 10-12;
- menu 21-28 / 6-18.

**Sebabnya GPU dan driver**, bukan kompilasi:
- thread GPU menganggur 0,2-0,6 %, padahal hanya 22,6 ms di CPU per frame. Selebihnya ia tertahan di `vkQueueSubmit`;
- memori tersedia turun sampai 545 MB, major fault sampai 1.623 per detik.

**Menu:**
- Semua kelas kecuali Mali low sudah 30 / 29-30 di batas 30.
- Mali low: 18 / 12, dengan hitch upload ≥ 50 ms 10,8 per menit di menu.
- Mali mid di batas 60: menu 55 / 30.

**Frame terburuk sekitar awal battle (±4 s):**
- Adreno 7xx (122 awal battle, hampir semuanya run bench Poco): median 415 ms (50 image, 28 MB upload);
- kelas lain: median 57-83 ms.

**Warm-up saat start:** median 1,0-2,4 s. Sesekali 12-30 s di Adreno 830, saat cache driver hilang. Ini soal lama
loading, bukan nyendat.

### 2.10 Yang tidak bisa ditunjukkan data

- **Waktu GPU per frame.** Tidak ada timestamp GPU di log biasa. `BB_GPU_PROFILE=2` di batas 30 ikut menghitung waktu
  menganggur (X7: 33,3 ms per frame). Jadi "GPU penuh" disimpulkan dari:
  - present dengan kerja GPU belum selesai 92-100 %;
  - thread GPU tidak menganggur;
  - fps di bawah batas.
- **Judder di layar (SurfaceFlinger).** Hanya tersedia di bench dengan `SFLAT=1`. Log tester hanya punya waktu flip.
- **Frame 34-40 ms** tidak punya baris `Stall:`. Mereka hanya terlihat lewat `Frame pacing:`.
- **Stage dan adegan** tidak tercatat. Log tester battle bisa berasal dari stage mana pun.
- **Log tanpa Statistik performa** tidak bisa dipisah antara battle dan menu. Akibatnya untuk 1.0-1.1 tidak ada data
  battle Adreno 710 tester, 720, 735, 825, 829, G615, G68, G77, G925 maupun Xclipse 540. Angka kelas mereka diambil
  dari kelas tetangganya.
- **Suhu papan dan aplikasi lain di HP tester** tidak tercatat. Baris `Reclaim` di HP tester sering "n/a".
- **Hitch "tunggu" yang terisolasi** (1,8-3,3 per menit) tidak bisa dipilah antara GPU, present, dan thread game.
- **Apakah worker kompilasi latar merebut CPU dari thread game** (HP dengan sedikit core cepat) tidak terlihat. Baris
  `CPU contention` tidak memisahkan worker `shadPS4:Pipelin*`.
- **Biaya video latar menu 1080p** tidak punya baris statistik sendiri (decode MediaCodec, salinan NV12 per frame di
  `avplayer_android.cpp:858-888`, lalu upload).

## 3. Rencana bertahap

Format tiap butir: **apa** (file/fungsi) · **efek** · **usaha / risiko** · **switch** · **ukur**.

Tahap besar:
- **M1:** 1.1.x, butir kecil yang bisa diuji lewat env.txt;
- **M2:** 1.2;
- **Nanti:** sesudah M2.

### M1: 1.1.x (quick wins)

**Q1. Alat ukur yang memisahkan jenis nyendat** (dikerjakan pertama, setengah hari)
- **Apa:**
  - `tools/phone/bench_clean.py`: tambah frame ≥ 50 ms *terisolasi* vs *beruntun*, empat penyebab (kompilasi, upload,
    CPU, tunggu), jendela rata (sd < 2 ms), dan hitch kompilasi di 60 detik pertama.
  - `driver.cpp`, blok `Frame stats`: satu baris `Ringkasan 60 s` tiap menit bila Statistik performa nyala:
    fps median/p10, frame ≥ 50/100 ms, kompilasi. Dengan begitu log tester bisa dibaca tanpa skrip.
- **Efek:** A/B berikutnya bisa membedakan "fps turun" dari "spike".
- **Risiko:** tidak ada.
- **Switch:** tidak perlu.
- **Ukur:** jalankan ulang pada `20261208-sh-*` dan `x7-m46-*`. Angkanya harus sama dengan tabel 2.2-2.5 (±5 %).

**Q2. Batas 60 yang turun sendiri + langkah governor ke pembagi refresh** (1-2 hari)
- **Apa:**
  - `runtime/b4s/perf_android.c`, di loop monitor (tick 1 s, di sebelah blok governor):
    - bila batas 60 dan median 10 s battle < 55 fps, pindah ke batas terbesar yang membagi refresh panel dan
      dipegang oleh p10 10 s: **40** di panel 120 Hz, selain itu **30**;
    - tidak naik lagi sampai layar loading berikutnya (< 300 draw selama 3 s), supaya tidak bolak-balik.
  - Langkah governor panas (`down`, :1068) dipilih dari pembagi refresh: 30 → 20 di 60/120 Hz, bukan 25.
  - Satu baris log setiap kali batas berubah.
  - `bbgpu_set_frame_cap` sudah bekerja saat main.
  - Refresh panel dibaca dari `VK_GOOGLE_display_timing`, yang sudah dipakai `b4s_pacing`.
  - Launcher (`AppFiles.FPS_LIMITS`, `GameActivity` `B4S_FRAME_RATE`): pilihan "40 (layar 120 Hz)", hanya tampil bila
    panel menawarkan mode 120 Hz (`displayDivisibleBy(40)`). Surface lalu meminta 40/120 Hz, bukan 60.
- **Efek** [P, dari tabel 2.4]:

  | Kelas di batas 60 | Frame > 1,5× median per menit sekarang | Sesudahnya |
  |---|---|---|
  | Mali mid | 120 | ±9 (angka batas 30 di kelas yang sama) |
  | Adreno 7xx | 41 | ±5 |
  | Adreno 830 | 29 | ±3 |

  X7 (p10 39 di batas 60) kemungkinan memegang 40 dengan rata. G610 (p10 36-43) sebagian waktu akan turun ke 30.
  Pemain yang memegang 60 (Xclipse 960) tidak terpengaruh.
- **Usaha:** 1-2 hari.
- **Risiko:**
  - 40 butuh panel 120 Hz. HyperOS bisa memilih 60 Hz bila surface meminta 60, jadi baca refresh sebenarnya dulu.
  - Kecepatan game tetap normal karena time step variabel dan `B4S_DELTA_LIMIT`=6.
- **Switch:** `B4S_FPS_AUTO=1` (baru). Default **nyala** bila Batas FPS 60, setelah A/B. `B4S_GOV_MIN_FPS=20` sudah ada.
- **Ukur:**
  - X7 Pro, Seimbang + bayangan, `B4S_FPS_LIMIT=60`, `B4S_FPS_AUTO=0` vs `1`, 4 run.
  - Baris yang dibaca: `Frame pacing:`, `perf … fps`, log perubahan batas.
  - **Lulus:**
    - jendela rata ≥ 60 %;
    - frame > 1,5× median ≤ 10 per menit;
    - fps median ≥ 39 (bila 40) atau ≥ 29,5 (bila 30).

**Q3. Draw kecil ber-depth ikut async** (setengah hari)
- **Apa:** `PipelineCache::AsyncSkippable` (`vk_pipeline_cache.cpp:1278-1283`) memberi pengecualian dari aturan
  "≤ 12 indeks" untuk draw dengan depth test nyala. Draw itu efek di dunia 3D (lihat 2.5). Pass layar penuh tanpa
  depth tetap sinkron.
- **Efek** [P]:
  - waktu pipeline sinkron di battle turun 26 % (Poco, cache baru) sampai 76 % (log tester), dihitung dari tabel
    jenis pipeline di 2.5;
  - hitch kompilasi ≥ 50 ms −30..−60 %;
  - efek baru tampil 1-3 frame terlambat pada kemunculan pertamanya.
- **Usaha:** kecil.
- **Risiko:** pass layar penuh yang kebetulan ber-depth (kabut atau langit dengan depth test) bisa hilang 1-3 frame
  sekali saja. Komentar kode menyebut layar abu-abu untuk pass layar penuh.
- **Switch:** `B4S_ASYNC_SMALL=depth` (baru). Default mati, nyala setelah A/B.
- **Ukur:**
  - Poco Kualitas `MASH=1` dengan **folder cache baru** tiap run (cara `compile-hitch-2026-12-08.md`), A B A B.
  - Juga satu run di event cerita dan saat serangan Basara (gambar: `battle.png`).
  - **Lulus:**
    - hitch kompilasi ≥ 50 ms per menit turun ≥ 30 %;
    - tidak ada frame abu-abu atau hitam di screenshot;
    - `GPU: draws dropped` tidak naik lebih dari ±200 per menit.

**Q4. Layar lebar setara piksel** (1-2 hari)
- **Apa:** di launcher, `AppFiles.patchName`/`wideSize` (`AppFiles.java:573`): bila Layar lebar nyala, tinggi render
  turun satu tingkat yang sudah ada. Lebarnya tetap mengikuti rumus `wideSize`. Angka untuk layar 2712x1220:

  | Preset | Tanpa lebar | Lebar sekarang | Lebar setara |
  |---|---|---|---|
  | Kualitas/Seimbang | 960x540 (518.400 piksel) | 1200x540 (+25 %) | 1060x480 (508.800 piksel, −2 %) |
  | Ringan | 860x480 (412.800) | 1060x480 (+23 %) | 800x360 (288.000, −30 %) |

  - Efek Seimbang tetap; hanya tingginya yang turun.
  - Cek di log: `recomp: … N match none (FEX)`. Bila kombinasi 480p + efek Seimbang belum punya varian di
    `librecomp.so`, fungsi itu jalan di FEX. Varian baru harus dibangun di rn4qsla.
  - "Lebar penuh" tetap ada sebagai pilihan di Kustom.

  Tambah satu catatan di baris Layar lebar: "lebih berat untuk GPU".
- **Efek** [P]: X7 Pro lebar dari p10 22-25 ke 29-30, mendekati 7 run tanpa lebar. Poco lebar dari 21/9 ke setara
  Ringan, selama HP tidak panas.
- **Usaha:** kecil.
- **Risiko:**
  - gambar sedikit lebih lembut;
  - HUD dan menu lebar harus dicek di 480p (`check_wide_layer.py`).
- **Switch:** `B4S_WIDE_TIER=same|lower` (baru, env.txt untuk A/B). Default `lower` setelah A/B.
- **Ukur:**
  - X7 Pro, Seimbang + bayangan + lebar, `same` vs `lower`, 4 run.
  - **Lulus:** p10 bersih ≥ 29 dan detik di bawah batas ≤ 10 %.

**Q5. A/B Mali yang tertunda** (hanya uji; kode sudah ada)
- `BB_TBR_UPLOAD_ONCE=1 BB_TBR_PREPASS=1`:
  - X7 menghemat 0,8 ms GPU per frame [U `20261208-x7-m46-A` vs `-C`]: pass sprite −4,2 ms, pass 3D +1,6 ms;
  - arm A60 (batas 60, mati) belum pernah dijalankan;
  - masuk default Mali di `GameActivity` (blok `if (mali())`) bila X7 lebar dan G57 tidak memburuk.
- `BB_PREP_WORKERS=0` di Seimbang/Kualitas:
  - main thread X7 menunggu CPU 13 ms per frame;
  - di Poco Ringan: +3..+7,5 % fps dan CPU −11 % [U].
- `B4S_PACE_VSYNC=1` di Mali: sekarang hanya Adreno.
- `B4S_ADPF=0` vs `1` di X7: X7 menerima hint session, sedangkan Poco tidak pernah.
- **Lulus tiap switch:**
  - p10 bersih tidak turun lebih dari 0,5 fps;
  - frame ≥ 50 ms per menit tidak naik;
  - untuk prep0: CPU proses turun (`CPU per frame … all`).

**Q6. `B4S_AUDIO_LEAN=1`** (hanya uji, lalu default)
- **Efek** [P]:
  - thread suara 6-14 → 4-9 ms CPU per frame di Snapdragon;
  - waktu main thread menunggu CPU turun sedikit.
- **Risiko:** hasil suara sama persis di host test (`tools/bench/ngs2_lean_test.sh`), tapi tetap harus dicek BGM dan
  suara saat ganti lagu (perbaikan BGM 1.1.1).
- **Ukur:**
  - Poco Ringan dan X7 Seimbang, 4 run, `BB_AUDIO_STATS=1`.
  - **Lulus:**
    - `sound` di `CPU per frame` turun ≥ 25 %;
    - tidak ada suara putus (dengarkan dan baca `Ngs2` underrun).

**Q7. Preset yang disarankan, dari data** (`AppFiles.normalRecommendedPreset`, setengah hari, setelah Q2/Q4)

| GPU | Sekarang | Usul | Alasan |
|---|---|---|---|
| Adreno 730 | Seimbang | Seimbang **tanpa bayangan** | Batasnya CPU di ≤ 1056 MHz. Bayangan mati = −221 draw dan −2,38 ms GPU; Super Ringan di batas 60 naik 38,7 → 43,7 fps (+13 %) [U di Poco, `shadows-60fps-720p.md`]. Di 730 belum diukur: uji tester dulu |
| Adreno 642L / 650 | Ringan (630-729) / Ringan | tetap Ringan, governor panas tetap nyala di a6xx | 29/24 dengan headroom > 1 |
| Mali-G610/G615 | Ringan | Ringan, batas 30 (atau 40 dari Q2) | tester memakai 60 dan dapat 46-51 / 36-43 |
| Mali-G57 MC2 | Super Ringan | **Ultra Ringan** dan batas 20 bila p10 < 25 (Q2 + `B4S_GOV_MIN_FPS`) | Super Ringan 13-14 / 10-11: 30 tidak mungkin; 20 yang rata lebih tenang daripada 10-14 yang patah |
| semua | Layar lebar menurut pilihan pemain | Setelan disarankan selalu mematikan lebar, atau memakai lebar setara (Q4) | 2.7 |

### M2: 1.2

**M2-1. Resep shader dari cache pemain (`ShaderPrepare`)** (2-4 hari)
- **Apa:**
  - Kelas Java `ShaderPrepare` memanggil `nativePrepare` (JNI sudah ada di `runtime/b4s/shader_prepare.c:681`) pada
    langkah "Siapkan game" dan sebelum ganti driver. Isinya:
    - zip `*.meta`/`*.key` dari `files/gpu*/cache/<serial>/` menjadi `files/shaders/recipe.zip`;
    - program GCN yang disebut resep diambil dari `.pkg` milik pemain menjadi `gcn_shaders.bin`.
  - `GameActivity` mengisi `BB_SHADER_RECIPE` dan `BB_GCN_SHADERS` bila kedua file ada.
  - `PrebuildFromRecipe` (`vk_pipeline_serialization.cpp:903`) lalu membangun ulang semua pipeline sekali, saat start
    sesudah update, ganti driver, atau ganti suffix.
  - `BB_WARMUP_THREADS=4` dipakai untuk langkah ini. Defaultnya masih 1 dan belum pernah diukur.
  - Aturan [shader-offline.md](shader-offline.md) tetap: tidak ada data game di APK atau git. Resep dan GCN dibuat
    dari file pemain sendiri.
- **Efek** [P]: sesi pertama sesudah update memakai cache yang sudah dibangun ulang. Poco cache baru 5,5-8,3 → setara
  cache hangat 0,7 per menit (`sh-fail2`). Start sesudah update +3-10 s, sekali saja.
- **Usaha:** 2-4 hari.
- **Risiko:**
  - resep yang rusak: penandanya sudah ada (`recipe.attempt`, `recipe.bad`);
  - waktu Siapkan game +2-6 s.
- **Switch:** `BB_SHADER_RECIPE=0` mematikan.
- **Ukur:**
  - X7 dan Poco: hapus folder cache lalu start dengan resep vs tanpa resep, `MASH=1`, 2+2 run.
  - **Lulus:**
    - hitch kompilasi di 2 menit pertama ≤ 1,5 per menit;
    - `Shaders: recipe prepared` di log;
    - start ≤ +10 s.

**M2-2. `B4S_ASYNC_TRANSLATE=1` default** (hanya uji ulang dengan Q1)
- Translasi di thread GPU sudah terbukti −65 % (`sh-b*` vs `sh-c*`).
- Jumlah hitch belum meyakinkan karena run kena 11-37 kill/start aplikasi lain.
- Ulang 4+4 run dengan pesawat/DND dan bench_clean Q1.
- **Lulus:** hitch kompilasi bersih −20 % dan frame terburuk tidak naik.

**M2-3. Governor "stabil 30"** (1-2 minggu)
- **Apa:**
  - `perf_android.c` menurunkan beban sebelum fps bila median frame battle > 34,5 ms selama 10 s, atau headroom
    ≥ 0,85, atau big core limit ≤ 1600 MHz. Urutan:
    1. bayangan mati;
    2. pantulan air ¼;
    3. tier efek;
    4. lebar setara;
    5. batas 20 (Q2).
  - Naik lagi setelah 60 s tenang, paling sering sekali per loading.
  - Prasyarat: bayangan harus bisa diubah saat main. Sekarang `Bayangan Mati` adalah tulisan patch saat boot
    (`make_patches.py`). Perlu riset 1-2 hari apakah nilai itu dibaca game setiap frame (seperti flag HUD minimal di
    `loader.c:538`) atau harus lewat code cave.
  - Bila tidak bisa diubah saat main: versi "sesi berikutnya". Launcher menyarankan preset lebih ringan dari ringkasan
    Q1 sesi terakhir.
- **Efek** [P, lemah]: Poco Seimbang dan 730 saat panas, p10 dari 13-19 ke ≥ 25. Prior art: Unity Adaptive Performance
  dan Utage (panas → 30 fps; lebih panas → resolusi 80 %).
- **Risiko:**
  - kualitas berubah di tengah battle, jadi owner harus setuju;
  - langkah bolak-balik: dicegah dengan histeresis 60 s.
- **Switch:** `B4S_STABLE30=1` (baru), default mati sampai A/B 10 menit.
- **Ukur:**
  - Poco, Seimbang, 10 menit dari dingin (`MEASURE=600`), 0 vs 1, 2+2 run.
  - **Lulus:**
    - p10 bersih ≥ 26;
    - ≤ 3 langkah per 10 menit;
    - tidak ada langkah di 2 menit pertama saat dingin.

**M2-4. PGO + ThinLTO untuk libmain** (3-5 hari infrastruktur)
- **Apa:** salin cara Utage (`U3Wii-Android/runtime/cmake/PublicProducts.cmake:461-527`, `runtime/src/pgo_dump.cpp`,
  `tools/u-pgo-collect.sh`):
  - `-fprofile-generate` di APK terpisah (`.pgo`);
  - thread yang menulis profil setiap 30 s ke file `.tmp` lalu rename. Jangan ditulis di tempat (bug Utage 9c08a59);
  - `llvm-profdata merge` dengan bobot per HP;
  - path di profil ditulis ulang (Utage: 723 dari 825 key tidak cocok sebelum itu);
  - lalu `-fprofile-use` + `B4S_THINLTO=ON`. Opsi itu sudah ada di `runtime/CMakeLists.txt:47`, release sekarang
    tanpa LTO.
  - **Jangan** pakai `-fsplit-machine-functions`: unwind `.cold` kosong di NDK r28c membuat B2H abort.
  - Profil dikumpulkan dari Poco + X7, Osaka + satu stage cerita + menu.
- **Efek** [P]: thread GPU, recorder dan draw prep −5..−10 % CPU. Utage tidak punya A/B PGO on/off, jadi angka ini
  hanya perkiraan umum. Efeknya terasa di HP yang dibatasi CPU (730, 650, 642L, Poco saat panas).
- **Usaha / risiko:** profil basi tiap ada perubahan kode (kerugian 1-3 % menurut Utage); link ThinLTO butuh RAM 16 GB
  (rn4qsla).
- **Switch:** build-time (`B4S_PGO=off|generate|use`, baru). Tidak ada env.
- **Ukur:**
  - Poco Ringan + Kualitas, APK base vs PGO, 4+4 run.
  - Baris: `Frame stats … GPU thread X us/draw`, `CPU per frame`.
  - **Lulus:** µs/draw −5 % dan fps tidak turun.

**M2-5. Freeze masuk battle (L3a)** (3-5 hari)
- **Apa:** sentuh memori guest dan buffer battle saat loading, dan buat image saat game menulis tekstur, bukan di draw
  pertama. Sasaran pertama Poco: 415 ms median dengan 50 image dan 28 MB.
- **Efek** [P]: < 200 ms.
- **Switch:** `B4S_PREFAULT=1` (baru).
- **Lulus:** frame terburuk ±4 s dari awal battle ≤ 200 ms di 4 run.

### Nanti (sesudah 1.2)

| Butir | Kenapa nanti |
|---|---|
| Resep bersama (dikirim atau diunduh) | Isinya hash + state + nilai user-data, tanpa kode GCN. Utage mengirim seed kunci pipeline sendiri (11,8 MB, bukan blob driver) tanpa catatan lisensi. Di B4S aturannya lebih ketat (`shader-offline.md`), jadi **keputusan owner**. Manfaatnya hanya untuk sesi pertama pemain baru |
| PGO untuk `librecomp.so` (kode game) | Main thread 13-23 ms per frame adalah sasaran terbesar di HP CPU-bound, tapi buildnya ±111 MB kode dan profilnya besar. Mulai setelah M2-4 terbukti |
| `VK_EXT_graphics_pipeline_library` | Ditawarkan PanVK di X7 ("fast linking yes"), Turnip belum dicek. Usaha besar. Sisa hitch setelah Q3 + M2-1 mungkin tidak sebanding |
| nDraw native | 4-6 bulan sampai setara battle; −µs/draw tidak menolong HP yang dibatasi GPU (`ndraw-native-feasibility.md`) |
| Resolusi dinamis gaya Utage | Utage mengubah ukuran EFB saat main. Di B4S ukuran render dikunci patch saat boot (varian modul per tinggi). Penggantinya: Q4 + M2-3 |
| Bayangan 1024 (keluhan bayangan kotak-kotak) | Biaya ±4,2 ms [P] dari fit 512 = 1,6-2,2 ms dan 2048 = 11 ms. Itu pilihan kualitas di rencana 1.1.1 (Rendah/Sedang/Tinggi), bukan alat stabilitas. Tawarkan hanya di HP yang memegang batas 30 dengan sisa: Adreno 8xx, Xclipse 960, dan G720 tanpa lebar |
| Menu dan video latar 1080p | Menu sudah 30 / 29-30 di semua kelas kecuali Mali low (18 / 12, hitch upload 10,8 per menit). Untuk Mali low: tambah dulu baris statistik video (ms decode, MB salinan dan upload per frame), baru putuskan (misalnya frame video yang sama tidak di-upload ulang) |
| Pra-rotasi swapchain (`VK_SUBOPTIMAL_KHR` 100 %) | Belum terbukti ada biaya di compositor. Ukur dulu dengan `SFLAT=1` |
| Fence poll zero-timeout di Turnip/KGSL | Turnip bawaan (Vauzi v4.6) sudah poll dengan benar dan baca lambat dicatat (`vk_semaphore.cpp:64-87`). Tidak ada tanda masalah di log. Cek hanya bila driver unduhan (TurnipZ, Gen8) menunjukkan `vkGetFenceStatus` lambat |

## 4. Metrik target

**Definisi** (semua dari game.log dengan Statistik performa, detik battle seperti di 2.1; untuk bench dari
`clean-summary.txt` + Q1):
- **fps median dan p10 battle:** dari baris `[perf]`.
- **Detik di bawah batas:** fps < batas − 1,5.
- **Frame ≥ 50 ms per menit:** total, dan terisolasi.
- **Hitch ≥ 100 ms per menit.**
- **Hitch kompilasi per menit:** total dan di 2 menit pertama.
- **Frame terburuk:** median dan maksimum dari jendela 5 s.
- **Jendela rata:** sd < 2 ms.

| HP (preset) | Metrik | Sekarang (sumber) | Target 1.1.x | Target 1.2 |
|---|---|---|---|---|
| **POCO X6**, Adreno 710 (Ringan, batas 30) | fps median / p10 | 30 / 26-30 (bench dev43-45); 30 / 28-30 bersih | 30 / ≥ 28 | 30 / ≥ 29 juga di limit 1,5 GHz |
| | frame ≥ 50 ms per menit | 3,6-34 | ≤ 15 | ≤ 8 |
| | hitch ≥ 100 ms per menit | 0-7,5 | ≤ 2 | ≤ 1 |
| | hitch kompilasi, cache baru, 2 menit pertama | 5,5-8,3 per menit (Kualitas `sh-*`) | ≤ 4 (Q3) | ≤ 1,5 (M2-1) |
| | frame terburuk (maks) | 70-130 ms; cache baru 87-232 | ≤ 120 | ≤ 90 |
| **POCO X7 Pro**, Mali-G720 (Seimbang + bayangan, batas 30) | fps median / p10, tanpa lebar | 30 / 30 (7 run bench) | tetap | tetap |
| | fps median / p10, lebar | 30 / 25, 29 / 25, 26 / 22 (log owner 1.1) | 30 / ≥ 29 (Q4) | 30 / ≥ 29 |
| | detik di bawah batas, lebar | 28-71 % | ≤ 10 % | ≤ 5 % |
| | frame ≥ 50 ms per menit | 9-40 (lebar); 0-5,5 (tanpa) | ≤ 8 | ≤ 5 |
| | batas 60 | 42 / 39 dengan judder; jendela rata 0 % | 40 rata (Q2): jendela rata ≥ 60 % | sama |
| **Infinix X6882**, Mali-G57 MC2 (Super/Ultra Ringan, tanpa bayangan) | fps median / p10 | 13-14 / 9-11 (Super Ringan, 1.0.2-1.1) | Ultra Ringan + batas 20: median 20, p10 ≥ 17 [P] | sama, plus memori tersedia ≥ 800 MB |
| | frame ≥ 100 ms per menit | 11-61 | ≤ 10 | ≤ 5 |
| | hitch kompilasi per menit | 2,7-10,1 | ≤ 3 | ≤ 1,5 |

Angka X6882 masih tebakan. Belum ada log Ultra Ringan dengan Statistik performa (log 1.1.0 22:32 tanpa statistik).
Uji pertama di HP itu adalah menyalakan Statistik performa.

## 5. Uji di HP (protokol untuk owner)

**Persiapan setiap sesi:**
- APK yang sama untuk semua arm. Arm hanya beda env.txt (`battle_bench.sh` menulis KEY=VALUE).
- Mode pesawat + Jangan ganggu, aplikasi terbaru ditutup, kecerahan tetap.
- Baterai > 50 %, tidak di-charge.
- Cek `Patches: N writes` dan versionCode di game.log.
- Pendinginan: `COOL=40` (default skrip) menunggu papan < 40 °C sebelum tiap run. Uji panas (M2-3) memakai `MEASURE=600`
  tanpa pendinginan di antara arm.
- Urutan **A B A B** (4 run per switch), 150 s battle, `MASH=1` (combat), `SYSSTAT=1` (pemisahan reclaim).

**Perintah (Git Bash dari repo):**

```sh
# Poco X6 (SERIAL default 6018c441)
COOL=40 SYSSTAT=1 MASH=1 bash tools/phone/battle_bench.sh 20261210-<butir>-a1 150 B4S_PRESET=ringan <KEY=VALUE arm A>
COOL=40 SYSSTAT=1 MASH=1 bash tools/phone/battle_bench.sh 20261210-<butir>-b1 150 B4S_PRESET=ringan <KEY=VALUE arm B>
# ... a2, b2

# POCO X7 Pro
SERIAL=JRTOTCPF5THQW865 COOL=40 SYSSTAT=1 MASH=1 bash tools/phone/battle_bench.sh 20261210-x7-<butir>-a1 150 \
  B4S_PRESET=seimbang B4S_SHADOWS=1 <KEY=VALUE>

# Arm cache baru (Q3, M2-1, M2-2): folder baru per run
  BB_GPU_USER_DIR=/data/user/0/io.github.dezer04.b4s/files/gpu-test-<label> \
  MESA_SHADER_CACHE_DIR=/data/user/0/io.github.dezer04.b4s/cache/mesa-test-<label>
```

| Butir | HP | Arm A | Arm B | Baca |
|---|---|---|---|---|
| Q2 | X7 | `B4S_FPS_LIMIT=60 B4S_FPS_AUTO=0` | `B4S_FPS_LIMIT=60 B4S_FPS_AUTO=1` | `Frame pacing:`, baris perubahan batas, `SFLAT=1` sekali per arm |
| Q2 (40 manual, bisa sekarang) | X7 | `B4S_FPS_LIMIT=60` | `B4S_FRAME_CAP=40 B4S_FRAME_RATE=40` | `B4S: display refresh 120… Hz, frames paced at 40 fps`; `Frame pacing` sd < 2 ms; kecepatan game 100 % di baris `[perf]` |
| Q3 | Poco (Kualitas) | cache baru | cache baru + `B4S_ASYNC_SMALL=depth` | hitch kompilasi, `GPU: draws dropped`, `battle.png` |
| Q4 | X7 (lebar nyala) | `B4S_WIDE_TIER=same` | `B4S_WIDE_TIER=lower` | p10 bersih, detik < batas |
| Q5a | X7 lebar + G57 tester | - | `BB_TBR_UPLOAD_ONCE=1 BB_TBR_PREPASS=1` | fps, `Submit: … vkQueueSubmit` |
| Q5b | X7 Seimbang, Poco Kualitas | - | `BB_PREP_WORKERS=0` | `CPU per frame`, p10 |
| Q5c | X7 | - | `B4S_PACE_VSYNC=1` | `Frame pacing`, `SFLAT=1`; masuk 2 battle tanpa macet |
| Q5d | X7 | `B4S_ADPF=0` | (default) | fps, big core MHz, `ADPF` |
| Q6 | Poco, X7 | - | `B4S_AUDIO_LEAN=1 BB_AUDIO_STATS=1` | `sound` di `CPU per frame`; dengarkan BGM |

**Bila dua run A berbeda p10 bersih > 1 fps**, ulang pasangan itu. Kemungkinan besar HP panas atau ada aplikasi lain.

**Tester (lewat env.txt, Statistik performa nyala, satu battle ≥ 5 menit):**
- Adreno 730: Q7 tanpa bayangan;
- G610: Q2;
- G57 X6882: Ultra Ringan + `B4S_FRAME_CAP=20`.

Log masuk ke `F:\log sumeragi\tester\<GPU - HP>\` seperti biasa.

## 6. Risiko dan yang tidak dikerjakan

**Risiko yang perlu dijaga:**
- **Async lebih luas (Q3, M2-2) menambah kerja paralel di driver.** Di Steam Deck, pipeline async memicu bug
  "clobbered dword" (2 dari 3 start dingin dalam 3-4 menit). Di Android belum pernah terlihat, tapi pantau `GPU macet`
  dan `device lost` di arm B. Pipeline async sendiri sudah nyala di Android sejak awal, jadi risikonya bertambah
  sedikit demi sedikit, bukan baru. Di log tester dev44 ke atas ada 51 `GPU macet` total (Mali low 30, Adreno 830 12).
- **Auto-cap (Q2) jangan berosilasi.** Tidak naik lagi di battle yang sama.
- **Mali + `B4S_PACE_VSYNC`:** Mali dipaksa FIFO karena hang saat masuk battle (G52, G615). Uji minimal dua kali masuk
  battle dan satu event cerita.
- **Lebar setara (Q4)** mengubah gambar pemain yang sudah memilih lebar. Beri catatan di "Yang baru".

**Tidak dikerjakan (data atau aturan menolak):**

| Ide | Alasan |
|---|---|
| Menurunkan resolusi lagi di Adreno 7xx demi CPU | 480p tidak lebih cepat dari 540p di battle; 730 dibatasi CPU (thread GPU menganggur 59 %) |
| `B4S_ASYNC_SPRITES=1` | 0 dari 1.570 pipeline sinkron yang tercatat ber-instance |
| Warm-up lebih besar saat boot saja | warm-up sudah 1-2,4 s dan memuat yang ada di cache; yang hilang adalah konten baru (Q3/M2-1) |
| Mengirim blob VkPipelineCache atau SPIR-V di APK | profil per driver (`profile.bin`), aturan `shader-offline.md`; Utage juga menolaknya |
| `BB_TBR_*` di Adreno | GPU +5 % di Turnip (`mali-lowend-2026-12-08.md` §1.3) |
| `BB_TBR_HOIST`, `B4S_THREAD_BUDGET=1`, `BB_IMAGE_REUSE_MB`, `B4S_PM4_PREP_EARLY` | ditolak di rencana 8 Desember (angka di sana) |
| Batas 25 sebagai langkah governor | bukan pembagi 60/120 Hz; ganti ke 20 (Q2) |
| Frame generation sebagai obat nyendat | menambah 2,5-10 ms per frame asli dan latensi +20-35 ms; hanya untuk HP yang GPU-nya longgar (`frame-generation.md`) |
