# Progres rekompilasi statis — B4S-Android

**Branch:** `static-recomp` · **Diperbarui:** 3 Desember 2026, 08:00 WIB
**Tracker langsung:** https://claude.ai/artifact/4EqGu3ZHDj6jnCnHCxg4oo
**Rencana:** [static-recomp-plan.md](static-recomp-plan.md) · **Sensus:** [static-recomp-census.md](static-recomp-census.md) · **Jembatan:** [recomp-bridge.md](recomp-bridge.md)

Tujuan: kode x86-64 game (eboot PS4, MT Framework) berjalan sebagai kode ARM64 hasil kompilasi, bukan lewat JIT
FEX. FEX tetap jadi cadangan untuk yang belum diterjemahkan, jadi pekerjaannya bisa bertahap. Hasil terjemahan
tidak masuk repo. Atas keputusan pemilik proyek, modul arm64-nya dibundel di APK sebagai `librecomp.so` (seperti
Utage); data game tetap tidak ikut dan tester memakai file `.pkg` mereka sendiri.

## Ringkasan

**Progres keseluruhan rekompilasi statis: ~85%** (persentase berbobot: tiap target punya bobot sesuai perkiraan
beratnya, total 100). Untuk seluruh port (termasuk jalur GPU dan Vulkan native) perkiraannya ~60%; lihat bagian
3 Desember di bawah.

| Fase | Bobot | Progres | Isi |
|---|---:|---:|---|
| R0 — sensus, kontrak, lifter | 20 | ~97% | sensus ✓, kontrak ✓ (ABI 3), lifter v7 |
| R1 — uji diferensial | 10 | 95% | all7f: 0 gagal di difftest |
| R2 — jembatan runtime | 10 | 100% | jalan di HP |
| R2 — uji HP pertama | 10 | 100% | uji asap, A/B battle, sesi pemilik native vs FEX |
| R3 — pohon panggilan sampai seluruh program | 35 | 65% | all6c (stabil) dibundel di APK tester; all7 (tanpa flag di batas panggilan, 13% lebih kecil) crash sekali di battle, varian diagnosis all7e/e2/f siap |
| R4 — kode native di HP tester | 15 | 100% | diganti: modul dibundel di APK sejak launcher 0.1.0, tanpa terjemahan di HP |

## Angka utama

| | Nilai |
|---|---|
| Fungsi di eboot (dari FDE `.eh_frame`) | 48.537 (48.535 diterjemahkan) |
| Instruksi x86-64 | 3,49 juta (16,4 MB kode, 277 mnemonik) |
| Fungsi tanpa escape ke FEX (lifter v3) | **48.533 dari 48.535** (2 sisanya instruksi `ud2` asli) |
| Fungsi daun lolos uji diferensial (v2) | **13.521 lolos, 0 gagal** (13.633 diuji, 24 input per fungsi) |
| Set panas lolos uji diferensial (v3) | **2.174 lolos, 0 gagal** (2.954 diuji) |
| Modul arm64 set panas | 2.950 fungsi, 13,6 MB, kompilasi 94 detik, 0 warning |
| Modul arm64 semua fungsi | 48.531 fungsi, 86,5 MB |

## A/B battle di HP (2 Desember 2026)

Rute otomatis Free Battle → Osaka (`tools/phone/app_bench_arms.sh`), 60 detik pengukuran per arm, native dan FEX
bergantian, tanpa menunggu HP dingin. "SDLThread" = thread utama game (persen satu core).

| Arm | Batas CPU besar | fps (terendah) | SDLThread | Tunggu label | Perpindahan native ↔ FEX per detik |
|---|---:|---|---:|---:|---|
| hot4 top200 | 1939 MHz | 15,9 (8,5) | 31% | 36% | 127 rb masuk + 87 rb keluar |
| FEX | 1750 MHz | 15,6 (10,8) | 25% | 48% | – |
| FEX | 1498 MHz | 16,8 (14,0) | 28% | 47% | – |
| hot5 semua (3.122 fungsi) | 1498 MHz | 17,5 (14,6) | 42% | 30% | 98 rb masuk + 172 rb keluar |
| FEX | 1498 MHz | 16,8 (15,3) | 27% | 48% | – |
| hot5 top200 | 1363 MHz | 17,4 (15,3) | 40% | – | 135 rb masuk + 84 rb keluar |
| FEX | 1344 MHz | 17,3 (15,5) | 30% | 44% | – |

Kesimpulan:
- fps battle ~16–17,5 apa pun batas CPU-nya (1344–1939 MHz) dan apa pun mode CPU-nya: yang membatasi adalah jalur
  GPU (GpuComm ~15 µs/draw × 1.615 draw, recorder, GPU), bukan kode game.
- Terjemahan sebagian (200 sampai 3 ribu dari 48 ribu fungsi) membuat thread utama **lebih berat** (40–42% vs
  27–30%): kode native dan FEX bolak-balik 200–270 ribu kali per detik, bersarang sampai 33–39 tingkat.
- Game stabil di battle dengan 3.122 fungsi native (0 SIGBUS, 0 crash).
- Langkah berikut: modul **seluruh program** supaya FEX hanya menjalankan fungsi yang dikecualikan.

## Sudah selesai

1. **Sensus kode** (`tools/recomp/census.py`): semua fungsi punya batas pasti dari `.eh_frame`; kode didominasi
   `mov`, aritmetika, dan float skalar VEX; 37 ribu panggilan virtual dan 8 ribu tabel lompat; atomik hanya 648.
2. **Kontrak bersama** (`runtime/recomp/include/b4s_recomp.h`): state CPU (`B4SRecompCtx`), protokol panggilan,
   titik keluar ke runtime (`b4s_recomp_call`, `b4s_recomp_escape`), makro memori dengan kebijakan urutan
   memori x86 (TSO) di satu tempat.
3. **Lifter x86-64 → C** (`tools/recomp/lifter`, agen LIFT): integer dan flag (dihitung hanya bila dibaca),
   panggilan dan ekor-panggilan, tabel `switch`, atomik, float/SIMD dengan semantik x86 persis
   (`b4s_x86_ops.h`: propagasi NaN ala SSE, konversi yang meluap, min/max). Versi 3 juga menangani fungsi yang
   tidak kembali dan semua bentuk tabel lompat (0 fungsi tak terbaca, dari 2.051 di sensus).
4. **Uji diferensial** (`tools/recomp/difftest`, agen TEST): fungsi asli dijalankan langsung di CPU x86-64 (WSL
   rn4qsla), versi C hasil terjemahan dijalankan dengan input yang sama, lalu register, flag, register vektor,
   MXCSR, dan memori dibandingkan. Kegagalan dikelompokkan per penyebab beserta contoh terkecil dan perintah
   ulangnya. Dijalankan otomatis setiap ada output lifter baru (`watch.sh`).
5. **Jembatan runtime** (`runtime/b4s/recomp_bridge.*`, agen BRIDGE): `B4S_RECOMP=<modul>` memuat modul arm64,
   `B4S_RECOMP_FUNCS` memilih titik masuk yang dialihkan dari FEX ke native, panggilan native ↔ FEX bisa
   bersarang, import HLE dipanggil langsung, dan fungsi `libc` game (`memcpy`, `strcmp`, `strcasecmp`, ...)
   dari kode native langsung memakai `libc` HP (`B4S_RECOMP_HOST_LIBC`, default aktif). Uji unit lolos di
   x86-64 dan arm64.
6. **Uji asap di HP (Poco X6) — LULUS:** modul set panas termuat, 20 titik masuk native terpasang, ~6–7 ribu
   masuk native per detik, bersarang native → FEX → native sampai 4 tingkat, game jalan normal di menu.

## Temuan dari HP dan perbaikannya

| Temuan | Dampak | Status |
|---|---|---|
| Akses memori atomik (TSO) di alamat tidak sejajar memicu SIGBUS di ARM (~10–24 ribu per detik) | tiap kejadian ditangani ulang secara lambat | **selesai** (LIFT v4): jalur atomik bila sejajar, salinan biasa + fence bila tidak; 0 SIGBUS di HP |
| Kode native memanggil balik ke FEX ~50 ribu per detik, ternyata `strcasecmp`/`strncasecmp` milik `libc` game | ongkos perpindahan native ↔ FEX | **selesai** (BRIDGE): langsung ke `libc` HP |
| Terjemahan sebagian: 200–270 ribu perpindahan native ↔ FEX per detik di battle | thread utama 40–42% vs 27–30% di FEX, fps sama | **berjalan**: modul seluruh program |
| Rute bench berhenti di menu ネットバサラ屋 (poster 139–164 draw dikira popup) | satu arm A/B gagal | **selesai**: setelah touchpad, langkah berikutnya selalu pindah |

## Modul seluruh program (2 Desember 2026, sore)

- **all5:** 51.319 fungsi (eboot + libc.prx + modul tertaut), 110 MB arm64, kompilasi 31 menit di rn4qsla,
  0 warning. Di HP berhenti saat boot: kode native masuk ke fungsi `long double` libc (`0x154f8e0`, x87) yang
  belum diterjemahkan.
- **all5x:** sama, tetapi 256 fungsi dengan instruksi yang belum diterjemahkan dijalankan FEX (total 284 di
  FEX: 4 di-patch loader, 24 di-patch file patch, 256 tadi). Siap diuji di HP.
- **all6 (sedang dikerjakan LIFT):** x87 dengan float 80-bit tiruan yang persis (140 fungsi), `lock xchg`,
  SSE lama, `cmpxchg16b`, `vhaddpd`, `vpermilpd`, `shld/shrd` 16-bit; fungsi yang hanya punya `ud2/hlt` tetap
  native. Kontrak naik ke **ABI 2** (state x87 di `B4SRecompCtx`).
- **Jembatan (BRIDGE):** escape tidak lagi menghentikan game tetapi dilanjutkan di FEX sampai fungsinya
  kembali; salinan state x87 saat perpindahan; varian fungsi yang di-patch (dipilih dari hash byte-nya);
  ongkos perpindahan diukur dan dipangkas.

## Seluruh program native di HP (2 Desember 2026, 17:20–17:35)

APK F4A53BA8 (55,9 MB) membawa all6b sebagai `librecomp.so` (seperti Utage); `B4S_RECOMP=none` = FEX saja.
Dimainkan langsung oleh pemilik: Free Battle Osaka, bos 1, satu sesi native lalu satu sesi FEX.

| | Native (all6b) | FEX |
|---|---:|---:|
| Detik battle (≥ 600 draw) | 173 | 144 |
| fps rata-rata / median | **16,4 / 17,0** | 15,7 / 16,5 |
| fps persentil 10 (patah-patah) | **11,9** | 9,4 |
| GpuComm µs/draw | 16,7 | 16,7 |
| Thread utama menunggu GPU (median) | **58%** | 31% |
| Panggilan native → FEX per detik | 14–22 | – |
| Escape | 0 | – |

- Boot, menu dan battle normal, tanpa crash; perpindahan ke FEX praktis hilang.
- Thread utama game selesai jauh lebih cepat dan menghabiskan 58% waktunya menunggu GPU (FEX 31%): CPU kode
  game sudah bukan pembatas. Patah-patah berkurang (p10 11,9 vs 9,4 fps), rata-rata naik sedikit.
- Pembatas sekarang jalur GPU: penerjemahan PM4 di GpuComm (~16,7 µs × 800–1.700 draw per frame), recorder,
  dan beban GPU (shadow 2048²).

## Jalur GPU, perbaikan visual, Vulkan native (3 Desember 2026)

Semua sesi dimainkan langsung oleh pemilik di Poco X6 (Free Battle Osaka, modul all6c). Angka fps diambil dari
baris `GPU stats` dengan ≥ 600 draw.

**Membandingkan sesi:** pakai siklus CPU per draw (µs/draw × batas clock core besar di baris perf). Selisih fps
antar sesi pagi ini ternyata datang dari batas clock (2,05 vs 2,35 GHz) dan isi adegan, bukan dari toggle TBR /
recorder; per siklus, toggle-toggle itu netral sampai ~5% lebih hemat.

| Percobaan | Hasil |
|---|---|
| `BB_EARLY_SUBMIT=150` | tidak menaikkan fps: recorder menghabiskan 2,9 → 8,6 ms/frame untuk submit, GPU menunggu salinan 17% → 34% |
| `PoolSmallCopies` (toggle 524288, A/B bergantian tiap 30 detik dalam satu sesi) | recorder 26,8 → 6,7 ms/frame, GPU menunggu salinan 17% → 2%, **+1,9–2,3 fps di adegan ramai** (1000–1800+ draw) |
| `B4S_SHADER_NANSAFE=1` (semantik NaN GCN: legacy mac/mad, rsq_clamp, min/max/clamp) | **bintik hitam di rambut Hanbei hilang** (dikonfirmasi pemilik) |
| `B4S_FLOOR_BIAS=depthonly` (depth bias minimum hanya di pass depth saja) | **kedipan rumput dan background layar persiapan hilang** (dikonfirmasi pemilik) |
| `B4S_NDRAW_NATIVE=1` (post-process layar penuh digambar dari objek game) | cocok 100% dengan jalur PM4, sampai ~96 draw/frame native; crash dua kali di awal battle (objek scene basi di `Walk::RtSet`); dev9 menambah pemulihan fault + jeda native setelah pergantian adegan, belum dites |

- Pembatas sekarang: thread GPU (decode PM4, ~19 µs/draw × ~1.300 draw) dan present di Turnip (~19 ms).
- Loading masuk battle dengan cache shader baru: 3,9 detik, 3,3 detik di antaranya kompilasi 204 pipeline; baca
  file hanya 22 ms. Jeda awal battle dengan cache hangat ~0,6–0,75 detik, sebagian besar waktu kernel untuk alokasi
  gambar (sedang dikerjakan GPU).
- Porsi native saat ini: ≤ ~10% draw (kelas post-process); 87% draw adalah model ber-indeks yang masih lewat PM4.

## Berikutnya

1. NANSAFE dan FLOOR_BIAS=depthonly jadi default (LIFT, GPU), termasuk jalur Prepare shader; ukur biayanya di HP.
2. Uji ulang Vulkan native dengan dev9; lalu M2: cache descriptor + susunan slot API (DRAW).
3. Jeda awal battle: pakai ulang alokasi gambar besar (GPU); pengukuran transisi dengan cache hangat.
4. PoolSmallCopies + `BB_COPY_INLINE` sebagai kandidat default; `BB_EARLY_SUBMIT` dicoba lagi setelah salinan murah.
5. all7: cari penyebab crash g_22690 dengan all7f + `B4S_DIAG_22690=1`, lalu modul all7 untuk tester.
6. Rilis tester 0.1.3 dengan perbaikan visual sebagai default.

## Catatan penting

- Kode game sendiri bukan pembatas fps saat ini (≈15 ms per frame di battle); keuntungan utama rekompilasi statis
  adalah CPU lebih ringan dan dingin, tanpa patah-patah JIT, dan fondasi untuk `nDraw` → Vulkan native.
- Empat fungsi yang sudah di-patch loader (termasuk tunggu label GPU `0xdbec30`) sengaja tetap lewat FEX.
- Kerja berat (lifting, kompilasi, uji) berjalan di WSL rn4qsla, bukan di PC utama.

## Commit di branch

| Commit | Isi |
|---|---|
| `1d5c27f` | Kondisi proyek sebelum rekompilasi statis |
| `f442131` | Sensus kode eboot dan rencana rekompilasi |
| `71da2ff` | Kontrak kode hasil rekompilasi (`b4s_recomp.h`) |
| `8c2695a` | Lifter, uji diferensial dan jembatan runtime (checkpoint) |
| `52eeddf` | Jembatan v2 (libc HP, nama export, modul sadar patch) |
| `36fdbcf` | A/B battle dan perbaikan rute bench |
| `1e8909b` | Kontrak ABI 2: state x87 |
| `f451ac4`, `9f5bc99`, `8e8e84c` | Kontrak ABI 3 (escape dilanjutkan di FEX), jembatan R3, export opsional |
| `a2977f1`, `7d552b5` | Kode game hasil rekompilasi dibundel di APK |
| `d0ca504`, `2a2f23e`, `b150612` | Difftest seluruh program, lifter v6 (x87 tiruan, ABI 3), lifter v7 |
| `c883540`, `2e18848`, `9063b9e` | Launcher tester 0.1.0–0.1.2 |
| `70d1c2d` | Lifter: fxsave dan segmen native (getcontext), helper Prepare shader, diagnosis 0x22690 |
| `843da83`, `e455785`, `6ae44be` | Jalur GPU: present di luar kunci submit, salinan lebih murah, salinan kecil saat decode |
| `220b5bd`, `0b60b44`, `59e7370`, `36f2c02` | nDraw native M1: replay post-process, perbaikan shadow, pengaman walk |
| `45654e9`, `a43bd4e` | Penerjemah shader: susunan slot API (M2), semantik NaN GCN, invariance posisi |
| `02e0861` | Bench HP: rute menu tahan fps rendah, pengukuran present |
