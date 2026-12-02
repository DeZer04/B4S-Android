# Progres rekompilasi statis — B4S-Android

**Branch:** `static-recomp` · **Diperbarui:** 2 Desember 2026, 13:40 WIB
**Tracker langsung:** https://claude.ai/artifact/4EqGu3ZHDj6jnCnHCxg4oo
**Rencana:** [static-recomp-plan.md](static-recomp-plan.md) · **Sensus:** [static-recomp-census.md](static-recomp-census.md) · **Jembatan:** [recomp-bridge.md](recomp-bridge.md)

Tujuan: kode x86-64 game (eboot PS4, MT Framework) berjalan sebagai kode ARM64 hasil kompilasi, bukan lewat JIT
FEX. FEX tetap jadi cadangan untuk yang belum diterjemahkan, jadi pekerjaannya bisa bertahap. Hasil terjemahan
adalah turunan kode game: dibuat dari eboot milik pemain sendiri, tidak masuk repo dan tidak masuk APK.

## Ringkasan

**Progres keseluruhan: ~39,7%** (persentase berbobot: tiap target punya bobot sesuai perkiraan beratnya, total 100).

| Fase | Bobot | Progres | Isi |
|---|---:|---:|---|
| R0 — sensus, kontrak, lifter | 20 | ~94% | sensus ✓, kontrak ✓, lifter 88% |
| R1 — uji diferensial | 10 | 75% | fungsi daun dan set panas 0 gagal |
| R2 — jembatan runtime | 10 | 100% | jalan di HP |
| R2 — uji HP pertama | 10 | 40% | uji asap lulus; A/B fps menunggu perbaikan akses tak sejajar |
| R3 — pohon panggilan sampai seluruh program | 35 | 0% | belum mulai |
| R4 — terjemahan di HP tester | 15 | 0% | belum mulai |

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
| Akses memori atomik (TSO) di alamat tidak sejajar memicu SIGBUS di ARM (~10–24 ribu per detik) | tiap kejadian ditangani ulang secara lambat | **sedang diperbaiki** (LIFT): jalur atomik bila sejajar, salinan biasa + fence bila tidak |
| Kode native memanggil balik ke FEX ~50 ribu per detik, ternyata `strcasecmp`/`strncasecmp` milik `libc` game | ongkos perpindahan native ↔ FEX | **selesai** (BRIDGE): langsung ke `libc` HP |

## Berikutnya

1. Lifter merilis set panas dengan akses tidak sejajar yang aman → BRIDGE mem-build ulang modul (20 dan 200 titik
   masuk) → TEST menguji ulang.
2. **A/B fps di HP** dengan rute battle otomatis: FEX saja vs FEX + native (`tools/recomp/phone_recomp_test.sh ab`),
   HP dalam keadaan dingin dan tidak dicas.
3. Perluas titik masuk native (200, lalu seluruh set panas), ukur ulang dengan profiler JIT.
4. R3: pohon panggilan dan subsistem utuh, lalu seluruh program dengan FEX hanya sebagai cadangan.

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
