# Rencana A: stutter dan frame pacing (planner A, 7 Desember 2026)

Fokus: lebih sedikit lonjakan waktu frame, hitch, dan momen slow-motion. Beban CPU/GPU mentah ada di rencana B.

Semua angka dari log. Tebakan ditandai **(tebakan)**. Skrip analisis (Python, baca log dan zip) ada di scratchpad
sesi ini, tidak di repo. Riset luar: `docs/research/agy-stutter-2026-12-07.md` (agy, model gemini-4-neon-xhigh;
percobaan pertama dengan claude-opus-5-5-high kena kuota 429).

## Ringkasan

- **Di Poco X6, 95 % detik di bawah 18 fps terjadi saat HP sedang reclaim memori dan aplikasi lain dibunuh lalu
  hidup lagi.** 69 dari 73 interval 2 detik < 18 fps di semua run 7 Desember. Tambah lmkd kill / app start: 72 dari 73.
- **Tanpa interval itu, Ringan dan Super Ringan stabil 30** (p10 = 30,0 di hampir semua run). Kualitas tetap di
  bawah 30 (p10 bersih 23,5-28,2): itu kurang tenaga CPU dan throttle, bukan spike.
- **Penyebab kedua di HP tester: kompilasi pipeline di konten baru.** 9-11 % jendela 5 detik battle di Adreno
  730/830, Mali-G57 dan G615 punya ≥ 50 ms kompilasi sinkron; frame terburuk 86-102 ms (di luar itu 40-59 ms).
  Bench Poco menyembunyikannya (1 %): cache hangat, karakter diam di gerbang.
- **Ketiga: freeze di frame pertama battle** (501-947 ms tiap run). **Keempat: pacing di panel 120 Hz** (1 dari 22
  frame tertahan 5 refresh, ±1,4 kali/detik, karena pacing vsync mati secara default).
- **Uji HP hari ini (§4):** `B4S_THREAD_BUDGET=1` tidak punya efek terukur (dua pasangan berlawanan arah). Hitch
  ≥ 100 ms per menit di gerbang Osaka mengikuti aplikasi lain: 7,3-8,4 per menit saat ada kill/start, 0,0-2,2
  tanpa itu. Varian combat menambah 36 kompilasi di Kualitas (diam: 1-2).
- **Detik terburuk 9-13 fps di run Kualitas dev40/41 bukan regresi kode.** Semua fase lambatnya punya 3-27 lmkd
  kill dan kswapd 9.500-21.500 halaman/s, dan cap big core malam itu 1.900-1.965 MHz. p10 bersihnya 24,3-27,2
  (tanpa d40-inframe), setara dev36 tanpa switch lean (cd-base 26,3, cd-base2 25,2). Contoh: d39-smoke 17,3 → 26,0;
  d41-hud 15,9 → 25,2.
- **Urutan usulan:** Q1 bench yang memisahkan latar + varian combat → Q2 simpan cache di luar battle → Q3 pacing
  vsync default → Q4 peringatan "HP sibuk" → L2 hitch kompilasi → L1 governor stabil-30 → L3 frame pertama battle
  → L4 memori 8 GB/Mali.

## 0. Data dan cara hitung

| Sumber | Isi |
|---|---|
| `build/phone-logs/20261207-*/game.log`, `sysstat-summary.txt`, `events.txt`, `.out` | run Poco X6 (Adreno 710, Turnip bawaan, HyperOS, panel 59,86 Hz) |
| `F:\log sumeragi\tester\<GPU - HP>\*.zip` (game.log, game-prev.log, dibaca dengan zipfile) | 14 HP tester |
| `F:\log sumeragi\tester\_PERFORMA_LENGKAP.md`, `_BENCHMARK.md`, `_STATUS.txt` | ringkasan per run |

- **Detik battle** = baris `GPU stats` dengan ≥ 600 draw/frame. fps dari baris `[perf] big cores: ... fps`.
- **Interval reclaim** = interval 2 detik di `sysstat-summary.txt` dengan `scan_k` atau `refault` > 5.000
  halaman/s. **Interval bersih** = tanpa itu dan tanpa lmkd kill / process start.
- **Hitch** = baris `Stall:` (frame > 40 ms) dengan frame ≥ 100 ms.
- **Jendela kompilasi** = baris `Frame stats` 5 detik dengan ≥ 50 ms kompilasi sinkron (diukur di
  `vk_pipeline_cache.cpp:624-635` dan `:777`).

## 1. Stutter hari ini, per kelas HP

| Kelas | HP (log) | fps battle (median) | p10 | detik < 18 | Bentuk stutter | Bukti |
|---|---|---|---|---|---|---|
| Adreno 7xx menengah | Poco X6, Ringan/SR batas 30 | 29,6-30 | 16-30; **bersih 30** | 0-13 per run | turun ke 8-16 fps selama 4-60 s saat reclaim | rel-sring: p10 16,2 → bersih 30,0; s36-ringan 27,3 → 30,0 |
| | Poco X6, Kualitas batas 30 | 25-28 | 16-26; **bersih 23,5-28** | 0-32 | frame 35-40 ms terus (tampil 2 dan 3 refresh selang-seling) + dip reclaim | `Frame pacing: median 38 ms` di jendela bersih d39-smoke; dev41 malam: cap big core 1.900-1.965 MHz |
| | Redmi Note 13 Pro 5G (710) | ≈26 (batas 60) | ≈22 | - | throttle 1,19-1,34 GHz | `_BENCHMARK.md`, `_STATUS.txt` |
| Adreno 6xx/7xx unggulan | Poco F4 GT (730) dev27/dev36 | 22 | 15 | 162 dari 772 | **throttle**: 133 dari 180 detik < 18 di cap 800-999 MHz | zip dev36-125537 |
| | 730 dev38-dev41, Seimbang | 30 | 28-30 | 0-1 | hampir tidak ada | zip dev38/40/41 |
| | Poco F4 (650) | 28-30 | 23-27 | 0-3 | cap 1.075-1.190 MHz, tetap tahan | zip dev35/dev38 |
| | Poco X3 NFC (618) | ≈27 | ≈20 | - | log tanpa jumlah draw | `_BENCHMARK.md` |
| Adreno 8xx | Xiaomi 15 (830) | 30 | 30 (batas 60: 27) | 0-5 | jendela kompilasi 9 %; panel 121,4 Hz → judder pacing | slow-motion.md:157-161 |
| Mali Valhall | Infinix G57 (G99) | 11-18 | 7-13 | 146-715 per log | vkQueueSubmit 33-76 ms/frame; swap 6,4 dari 7,7 GB; Vulkan 1,6-1,86 GB; major fault proses sampai 10.722/s; 40-80 % detik < 18 saat RSS turun/fault > 200/s; game speed < 95 % di 23 % detik | zip dev40-192842 |
| | Infinix G615 (JimVulkan) | 27 | 19 | 71 dari 1.026 (52 di bawah 12) | bimodal; 394 dari 408 hitch ≥ 100 ms dengan thread GPU tidak jalan | zip dev36-124709 |
| | G610 / G925 | 43 / ≈46 | 35 / ≈30 | 1 | baik | zip dev40-203938 |
| Mali Bifrost | G52, G76 | 2-7 | 0-2 | hampir semua | bukan spike, kurang tenaga (submit 88-301 ms/frame); kompilasi 68 ms per pipeline (G76: 211 = 14,3 s); speed < 95 % di 94 % detik | zip G76 dev38-dev41 |

Slow-motion nyata (game speed < 95 %, pembacaan baru `limit 6`): Poco 2,4 % detik battle, Adreno 830 0,5 %, G615
5,3 %, G57 23 %, G76 94,5 %. Angka lama 830 (limit 4, 50,7 %) adalah salah baca (slow-motion.md:17-21).

## 2. Penyebab, diurutkan menurut porsi stutter yang dijelaskan

| # | Penyebab | Porsi | Kelas HP | Bukti |
|---|---|---|---|---|
| 1 | **Reclaim memori + aplikasi lain dibunuh lalu hidup lagi (lmkd)** | Poco: 95 % interval < 18 fps, 84 % interval < 22, 62 % interval < 25. G57: 40-80 % detik < 18 | semua, terutama HP 8 GB | d41-hud: 27 kill dan 21 start (Office/OneDrive, Instagram, YouTube, Chrome); game turun dari 3,3 ke 1,7-2,4 core, 8 core sibuk semua. **Di Poco mekanismenya rebutan CPU**: fault proses kita maks 1-87/s. **Di G57 mekanismenya fault proses sendiri** (sampai 10.722/s, swap 6,4 GB). Saat reclaim, available masih 4,0-4,5 GB, jadi peringatan launcher (< 3 GB, `LauncherActivity.java:982`) tidak muncul. Aplikasi ditutup + DND: 0 dari 134 sampel < 18 (battle-stutter.md:289) |
| 2 | **Kekurangan tenaga yang berkelanjutan** (Kualitas di 7s Gen 2: GPU 32,9-36 ms/frame menurut rencana B §1.2, dan CPU saat throttle; throttle 8 Gen 1) | semua detik 25-28 fps Kualitas; 74 % detik < 18 di 730 dev36 | Adreno CPU-bound | jendela bersih Kualitas p10 23,5-28,2; thread GPU 15-16 µs/draw × 1.590 draw (gpu-thread-cost.md §1); 730 dev36 cap 800-999 MHz → mean 18,1, p10 13,9. Di 59,86 Hz frame 38 ms tampil 33 dan 50 ms bergantian (tebakan dari median, belum ada histogram per frame tanpa `B4S_PACE_VSYNC`) |
| 3 | **Kompilasi pipeline/shader sinkron di konten baru** | 9-11 % jendela battle tester (G76 31 %); Poco bench 1 % | semua, terberat di Bifrost | sinkron total: 730 8,2 s, 830 10,5 s, G57 8,7 s, G76 23,5 s. Poco d42-poco: 617,6 ms dalam satu jendela, frame 420 ms; rel-ringan: 202 kompilasi, frame 778 ms. Yang sinkron: pass layar penuh (≤ 12 indeks), draw indirect, render sekali, semua saat frame sebelumnya < 300 draw (`vk_pipeline_cache.cpp:916-933`), dan **terjemahan GCN→SPIR-V program baru** (`RefreshGraphicsKey` :984 → `RefreshGraphicsStages` :1178 → `GetProgram` :1204 → `CompileModule` :1414/:1463, sebelum cek async; temuan agy, saya cek rantainya) |
| 4 | **Freeze frame pertama battle** | 1 per battle, 501-947 ms | semua | 165 image, 68 MB upload. pa-tb-base1: frame 947 ms, thread GPU di CPU 501 ms (user 279, kernel 219), **15.170 page fault** thread GPU, image create 121 ms + refresh 54 ms (108 + 52 di kernel). Ditambah ~61-75 image di frame sebelumnya (107-211 ms) |
| 5 | **Simpan cache pipeline di thread GPU saat battle** | 0-2 frame 40-87 ms tiap simpan | semua | `SignalFlip` (`liverpool.cpp:636`) → `MaybeSavePipelineCache` (`vk_pipeline_cache.cpp:601`) → `vkGetPipelineCacheData` 7-12 MB + tulis file. d42-poco: 7 simpan, Stall 40,9-87,1 ms tepat sesudahnya |
| 6 | **Pacing layar tidak dikunci ke vsync** | 121,4 Hz: 1 dari 22 frame 5 refresh (≈1,4/s). 59,86 Hz: 1 frame hanya 1 refresh tiap ±7 s (dihitung) | HP 120 Hz: 650, 730, 830, G57 Infinix/itel, G925 | `display refresh` di log tester: 121,28 / 121,40 / 121,39 / 119,25 / 120,47 Hz. `B4S_PACE_VSYNC` default mati (`b4s_pacing.cpp:206-212`). Dengan pacing: `shown 0/150/0/0` = rata 100 % (d24-vsync) |
| 7 | **Back-pressure driver Mali** | sebagian besar hitch G57/G76 | Mali | G57: vkQueueSubmit 33-76 ms/frame (maks 116); 1.924 dari 2.063 hitch dengan thread GPU tidak jalan. Batas GPU = rencana B |
| 8 | **Log statistik tanpa buffer** | belum diukur | bench, tester dengan "Statistik performa" | `setvbuf(stdout, NULL, _IONBF, 0)` (`runtime/b4s/app_android.c:50`); 5 baris per Stall ke `/sdcard` lewat FUSE; 5-10× lebih banyak saat fase lambat (battle-stutter.md:135-138) |

**Bukan penyebab stutter battle di Poco (dicek):**
- Latensi rendah: di battle Kualitas `the GPU thread held 0.00 ms per flip` (baris `Latency:` d39-smoke, cd-lean,
  ll-kq-fa1).
- mprotect: hanya 143 dari 61.129 Stall battle punya `protect` ≥ 10 ms.

## 3. Perubahan yang diusulkan

Cara ukur untuk semua: `FORCE=1 SYSSTAT=1 SERIAL=100.79.75.26:40719 bash tools/phone/battle_bench.sh <label> 150
KEY=VALUE`, urutan A B A B, dibaca dua kali (semua detik, dan interval bersih dari Q1), plus hitch ≥ 100 ms per
menit. Selalu cek `Patches: N writes` dan versionCode di game.log.

### Quick wins (≤ 1 hari)

| # | Apa | File / fungsi | Efek yang diharapkan | Risiko | Ukur / switch |
|---|---|---|---|---|---|
| Q1 | **Bench: pisahkan interval reclaim.** Ringkasan tambah fps/p10/min "bersih" dan hitch ≥ 100 ms per menit. Varian combat: `square` lewat pad file tiap 0,4 s selama pengukuran | `tools/phone/sysstat_summary.py`, `tools/phone/battle_bench.sh` | A/B stutter tidak tenggelam di noise latar. Contoh: d41-hud p10 15,9 → bersih 25,2; base1 hari ini 18,9 → 27,2 | tidak ada | bandingkan dengan run hari ini |
| Q2 | **Jangan simpan cache pipeline di flip saat battle.** Simpan hanya saat frame < 300 draw (loading/menu), saat surface hilang, dan saat `onTrimMemory`; atau di thread `shadPS4:PipelineCacheIO`. Sekalian: `TileManager` pakai `*pipeline_cache`, bukan `VK_NULL_HANDLE` | `PipelineCache::MaybeSavePipelineCache` (`vk_pipeline_cache.cpp:601`), pemanggil `liverpool.cpp:636`; `tile_manager.cpp:186-187` | hilang 0-2 frame 40-87 ms tiap simpan (d42-poco: 7 simpan per run); detiler tidak dikompilasi ulang tiap start | pipeline dari sesi yang mati sebelum loading berikut hilang (sekarang juga hilang untuk < 20 s terakhir) | switch baru `B4S_CACHE_SAVE=flip` (lama) / `loading`; grep `Saved pipeline cache` + Stall sesudahnya; varian combat |
| Q3 | **`B4S_PACE_VSYNC=1` default** + `ANativeWindow_setFrameRateWithChangeStrategy(..., FIXED_SOURCE, ONLY_IF_SEAMLESS)` (API 31) | `B4sPacing::Enabled()` (`shim/b4s_pacing.cpp:206`); `shim/window.cpp:94-115` | 121 Hz: judder 1,4/s → 0; Poco: 1 frame tidak rata per ±7 s → 0. Prior art: Swappy dan PCSX2 menarik cadence ke kelipatan refresh (agy §2.1) | d24-lowlat-vs lebih buruk (28,7 / 11,6 / 6 detik < 18), tapi run itu kena reclaim (14 kill, kswapd 21.675/s): belum terbukti, belum terbantah. Mali (FIFO + present thread PanVK) belum diuji | `B4S_PACE_VSYNC=0/1` + `SFLAT=1`; `Pacing:` ≥ 98 % di satu bucket; tester 830/730 dengan rekaman layar |
| Q4 | **Peringatan "HP sibuk" berbasis aktivitas.** Di game: 2 jendela 5 s berturut-turut dengan RSS turun > 3 MB/s atau CPU contention "other work" tinggi dan fps < 22 → satu baris log, dan teks di HUD bila HUD nyala. Di launcher: saran tetap (tutup aplikasi terbaru, DND, Game Turbo) dan ringkasan sesi "N detik lambat karena aplikasi lain" | `runtime/b4s/mem_pressure.c` (sudah menghitung RSS rate, fault, contention); `LauncherActivity.memoryLow` (:994) | pemain tahu sebabnya dan menutup aplikasi. Ditutup + DND: 0 dari 134 sampel < 18 vs 20 dari 192 dengan 10 kill (battle-stutter.md:285-289) | false positive saat loading (pakai detik battle saja) | blok `slow` sysstat; laporan tester |
| Q5 | **Jangan jadikan `B4S_THREAD_BUDGET=1` default dulu.** Dua pasangan hari ini berlawanan arah (§4); ulang hanya dengan bench yang mengontrol latar (Q1), dan di HP tanpa EPERM afinitas (Adreno 650/730) lewat env.txt tester | `runtime/b4s/thread_placement.c` (`b4s_thread_budget_init`) | tidak ada efek terukur di Poco: hitch mengikuti kill/start aplikasi lain, bukan switch | - | §4 |
| Q6 | **Buffer untuk stdout statistik**: buffer 64 KB, flush tiap detik dari thread perf dan di handler crash | `runtime/b4s/app_android.c:50-51` | I/O FUSE tidak ikut naik saat fase lambat (efek belum diukur) | log terakhir hilang bila handler crash tidak flush | arm `stut-quiet`: `BB_FRAME_STATS=0 B4S_MEM_STATS=1` vs default (battle-stutter.md:263, belum pernah jalan) |
| Q7 | **`GameManager.setGameState(isLoading)`** di sekitar loading (agy §3.1; thermal-hyperos.md §6.6) | `GameActivity` + panggilan dari runtime saat frame < 300 draw | boost CPU sementara saat loading; di HyperOS belum tentu ada efek **(tebakan)** | hampir nol | lama loading + Stall frame pertama |
| Q8 | **Ukur dulu dari mana kernel time frame pertama battle** (image create 46-113 ms di kernel walau hampir semua image dari blok VMA): tambah ke baris Stall jumlah blok VMA baru dan `vkAllocateMemory` di frame itu | statistik `driver.cpp:534`, `vk_instance.cpp` (VMA callback) | dasar untuk L3; `BB_IMAGE_REUSE_MB` terbukti tidak kena (§4) | tidak ada | baris Stall frame pertama |

### Pekerjaan lebih besar

| # | Apa | File / fungsi | Efek yang diharapkan | Risiko | Ukur |
|---|---|---|---|---|---|
| L1 | **Governor "stabil 30"**: bila median frame > 34 ms selama 10 s di detik bersih, turunkan satu langkah: bayangan mati (memotong draw, jadi CPU dan GPU), lalu pass pantulan 480x270 (langkah Seimbang), baru skala render, terakhir batas fps. Urutan ini dari data rencana B: 9,3 ms geometri tidak turun dengan resolusi, Seimbang −9 ms GPU (§ Diskusi). Naik lagi setelah 30 s stabil. Masukan: cap big core (sudah dibaca), suhu baterai, waktu frame. Urutan ini sama dengan Unity Adaptive Performance / plugin ADPF Unreal (agy §3.1) | `runtime/b4s/perf_android.c` (governor `B4S_THERMAL_GOV`, :817-847) + skala render di renderer | Kualitas/Seimbang di 7s Gen 2 dan 8 Gen 1 yang throttle: p10 dari ±19-24 ke ≥ 27 **(tebakan**, dari d26-noshadow 30,0/30 dan sr-super-ns-gp bersih 30) | kualitas berubah terlihat; butuh persetujuan owner; berbagi dengan B (pemilik pengurangan beban) | `B4S_STABLE30=1` vs 0, 10 menit dari dingin, p10 bersih dan jumlah langkah |
| L2 | **Hitch kompilasi**: (a) terjemahan GCN→SPIR-V untuk draw yang boleh dilewati pindah ke worker; (b) pass layar penuh juga async, frame itu tidak dipresent dan frame sebelumnya tampil lagi; (c) terjemahkan program paket shader saat game memuat paket (`rShaderPackage::load` 0xd54530, shader-offline.md:41), gaya UnleashedRecomp (agy §7); (d) `VK_EXT_graphics_pipeline_library` fast-link di Turnip (agy: Turnip sejak Mesa 22.3, PanVK 24.2; **belum saya cek di HP**) | `PipelineCache::GetGraphicsPipeline` (:738-806), `AsyncSkippable` (:881-933), `GetProgram` (:1351) | jendela kompilasi 9-11 % → ≤ 5 %, frame terburuk di jendela itu ±90 → ±50 ms **(tebakan)** | (b) frame berulang = hitch kecil; (d) besar, dukungan beda per driver; Mali: tanpa LTO varying tidak dibuang (Arm DEN0037, agy §1.1) | varian combat (Q1) dengan folder cache baru; hitung jendela kompilasi |
| L3 | **Frame pertama battle**: (a) sentuh/populate buffer dan memori guest yang dipakai battle saat loading (15.170 fault thread GPU di frame itu); (b) buat image saat guest menulis tekstur di loading, bukan di draw pertama; (c) siapkan blok VMA di loading bila Q8 menunjukkan blok baru (Turnip tidak punya cache BO: tiap alokasi di-zero kernel, agy §4.1) | buffer cache, texture cache | 501-947 ms → < 300 ms **(tebakan)** | memori naik saat loading | Stall ≥ 50 image di awal battle |
| L4 | **Memori HP 8 GB / Mali**: uji `B4S_MEM_ADAPT=1`, `B4S_MEM_PROFILE=low` (memory-adaptive.md, belum pernah jalan), `B4S_FREE_REPLACED_ARENAS=1` default di Mali; `madvise(MADV_WILLNEED)` atas halaman panas `librecomp.so` saat loading (agy §6.1; mlock dibatasi 64 KB) | `runtime/b4s/mem_pressure.c`, `buffer_cache.cpp:479`, `recomp_bridge.cpp` | G57: fault proses 10.722/s dan swap 6,4 GB turun → lebih sedikit detik < 18 | tekstur yang kembali mahal (sampai 490 ms per jendela di dev27) | tester G57: major fault/s, `onTrimMemory`, detik < 18 |

## 4. Uji di Poco X6 hari ini (planner A)

Build terpasang: `0.1.3-dev43-menu` (versionCode 68). Preset Kualitas, batas 30, 150 s.

**Pasangan 1 (APK bersih, `Patches: 23 writes`):**

| Run | Switch | fps | terendah | detik < 18 | p10 semua → bersih | hitch ≥ 100 ms/menit | ≥ 50 ms/menit | GPU path tunggu CPU (median) | kill/start saat lambat | cap big core |
|---|---|---|---|---|---|---|---|---|---|---|
| pa-tb-base1 | - | 26,3 | 11,7 | 12 | 18,9 → 27,2 | 7,3 | 113 | 30,5 % | 4 / 8 | 2.400 MHz |
| pa-tb-on1 | `B4S_THREAD_BUDGET=1` | 27,5 | 14,6 | 4 | 23,8 → 27,2 | 2,2 | 71 | 26 % | 0 / 3 | 2.236 MHz |

- Log `thread budget ... GPU path at nice -8` dan `'shadPS4:GpuComm' at nice -8` muncul: switch jalan.
- base1 punya 58 kompilasi (300 ms), on1 hanya 2: base1 adalah run pertama setelah install, jadi sebagian selisih
  hitch adalah kompilasi.
- Interval bersih sama (p10 27,2): budget tidak menambah tenaga, hanya mengurangi hitch dan dip.

**Pasangan 2 (on2, base2) dibuang:** jalan di APK uji main session (`Patches: 41 writes`, 16 hook probe yang
membuat fungsi jalan di FEX). Diulang setelah APK bersih dipasang lagi (lastUpdateTime 22:45:12):

| Run | Switch | fps | terendah | detik < 18 | p10 semua → bersih | hitch ≥ 100 ms/menit | kill/start saat lambat | cap big core |
|---|---|---|---|---|---|---|---|---|
| pa-tb-on2r | `B4S_THREAD_BUDGET=1` | 26,1 | 8,1 | 10 | 21,5 → 25,6 | 8,4 | 6 / 4 | 2.346 MHz |
| pa-tb-base2r | - | 28,5 | 24,3 | 0 | 27,3 → 27,6 | 0,0 | 0 / 2 (1 interval) | 2.170 MHz |

**Kesimpulan thread budget: tidak ada efek terukur.** Pasangan 1 condong ke "on", pasangan 2 ke "base". Yang
menentukan adalah keadaan latar: run dengan kill/start saat lambat punya 7,3-8,4 hitch ≥ 100 ms per menit, run
tanpa itu 0,0-2,2. p10 bersih semua run 25,6-27,6. Jadi Q5 bukan default; arm ini hanya layak diulang dengan bench
yang mengontrol latar (Q1).

**Varian combat (tombol `square` lewat pad file tiap 0,4 s, 20 tekan per 10 s terbaca game):**

| Run | Preset | fps | terendah | detik < 18 | p10 semua → bersih | hitch ≥ 100 ms/menit | kompilasi | kill/start |
|---|---|---|---|---|---|---|---|---|
| pa-mash-kq | Kualitas | 26,9 | 8,9 | 12 | 20,3 → 26,3 | 9,0 | 36 (188 ms) | 12 / 3 saat lambat |
| pa-mash-rg | Ringan | 29,4 | 13,3 | 3 | 30,0 → 30,0 | 3,8 | 1 (0 ms) | 13 / 10 sepanjang run, tanpa interval lambat |

- Pertarungan menambah kompilasi di Kualitas (36 vs 1-2 saat diam) walau cache sudah hangat dari 4 run
  sebelumnya: efek/jurus baru. Ini yang dilihat tester (§2 #3).
- Ringan tetap 30 di interval bersih walau ada 13 kill: ada cadangan CPU, jadi reclaim tidak menjatuhkan fps.

**Image memory reuse untuk frame pertama battle (`BB_IMAGE_REUSE_MB=384 BB_IMAGE_REUSE_S=60`):**

| Run | fps | terendah | detik < 18 | p10 semua → bersih | hitch ≥ 100 ms/menit | frame pertama battle | image create / refresh (kernel) | kill/start saat lambat |
|---|---|---|---|---|---|---|---|---|
| pa-reuse1 | 21,4 | 8,6 | 42 | 14,0 → 19,9 | 25,9 | 501 ms | 69 / 79 ms (46 / 69) | 41 / 27 (16 interval lambat) |
| pa-reuse2 | 27,9 | 16,9 | 1 | 27,2 → 27,4 | 0,9 | 548 ms | 123 / 49 ms (113 / 47) | 0 / 0 |
| (tanpa switch, 4 run bersih hari ini) | | | | | | 692-947 ms | 121-128 / 40-54 ms | |

- **Tidak ada image yang memakai memori parkir**: `Image memory reuse: 0 of 3 images ... took parked memory (0 %)`.
  Hanya 1-5 image per jendela yang ≥ 4 MB (punya memori sendiri); sisanya dari blok VMA. Belum ada image yang
  dibebaskan sebelum battle. Jadi switch ini tidak menyentuh frame pertama; selisih 501-548 vs 692-947 ms adalah noise.
- pa-reuse1 menunjukkan lagi penyebab #1: 41 kill dan 27 start dalam fase lambat → 21,4 fps, 42 detik < 18.

## 5. Yang jangan dilakukan (data menolak)

| Ide | Kenapa tidak | Bukti |
|---|---|---|
| `B4S_CRIT_NICE=-10`, `B4S_MEM_HEADROOM_MB=768` | tidak ada beda terukur | battle-stutter.md:298-300 |
| ADPF hint session di Poco | ditolak 172 dari 172 run, headroom NaN | adpf.md:35-38; v8-adpf 26,9/18,6 dan 29,8/10,7 vs 29,2/12,9 dan 30/23,8 = noise |
| Game mode performance | tidak ada beda | v9-gm 29,9/20,9 dan 29,9/24,5 vs 30/29,9 dan 30/24,5 |
| `BB_FRAMES_AHEAD=2` | tidak ada gain, lebih buruk | ll-rg-fa2 26,2 / 7,8 / 18 detik < 18 |
| Mematikan latensi rendah demi battle | thread GPU ditahan 0,00 ms per flip di battle Kualitas | baris `Latency:` d39-smoke, cd-lean |
| Pin thread ke big core di HyperOS | `sched_setaffinity` EPERM ±8 s setelah start | thread-budget.md:50-56 |
| `TU_DEBUG=sysmem`, `BB_TBR_CLEARATT=1` | tidak ada gain, terendah lebih jelek (11,7 / 16,9) | poco-runs-2026-12-07.md §6 |
| Tekstur hemat memori untuk stutter di Poco | reclaim Poco dipicu aplikasi lain, bukan footprint kita | d28-texlow 29,8 / 16,8 vs base 30 / 27,2 |
| `madvise`/`mlock` librecomp untuk stutter di Poco | fault proses di Poco maks 1-87/s; mlock dibatasi 64 KB (agy §6.1). (Untuk G57 lain cerita: L4) | `Memory pressure` run Poco |
| Menyalahkan renderer untuk menit lambat | kerja per frame sama | battle-stutter.md:29-43 |
| Memperbaiki "slow motion" di timer game | timer benar | slow-motion.md:9-31 |
| Overlay HUD digambar ke frame | lebih banyak stutter | d40-inframe 23,5 / 9,2 / 30 detik vs d40-hud 26,3 / 12,3 / 9 |
| Warm-up pipeline lebih besar saat boot saja | di gerbang Osaka sudah 2-4 kompilasi per run; miss datang dari konten baru | `Frame stats` run Poco |
| Mengirim cache pipeline / recipe jadi di APK (saran agy §1.1) | isinya turunan data game; aturan proyek: dibuat di HP pemain, tidak masuk git/APK | shader-offline.md:5-8 |
| `B4S_THREAD_BUDGET=1` sebagai default sekarang | dua pasangan berlawanan arah; hitch mengikuti aplikasi lain | §4: on 2,2 dan 8,4 hitch/menit, base 7,3 dan 0,0 |
| `BB_IMAGE_REUSE_MB` untuk freeze awal battle | 0 % image memakai memori parkir | §4, baris `Image memory reuse` pa-reuse1/2 |
| Ubershader GCN, `VK_EXT_shader_object`, queue transfer terpisah | GCN terlalu umum untuk ubershader; shader object tidak ada di Turnip/PanVK/driver vendor; HP hanya punya satu keluarga queue | agy §1.1, §5.1 |
| SwappyVk utuh | pacing Choreographer + display timing sudah ada; ambil aturannya saja (Q3) | agy §2.1 |

## 6. Riset luar (agy), yang dipakai

| Temuan | Sumber (dari agy) | Dipakai di |
|---|---|---|
| Async compile + lewati draw non-esensial; tunggu untuk yang esensial | Vita3K PR #3145, Yuzu async shaders, RPCS3 blog 2018-08-08 | L2 |
| GPL fast-link 0,02-0,11 ms per pipeline (RADV); Mali butuh LTO di latar | Khronos blog 2022-03-29, supergoodcode 2023-01-27, Arm DEN0037 | L2(d) |
| Kompilasi PSO saat aset dimuat, bukan saat draw | UnleashedRecomp / XenonRecomp | L2(c) |
| Turnip tidak punya cache BO untuk `vkAllocateMemory`: tiap alokasi di-zero dan di-map kernel | Mesa `tu_knl_kgsl.cc`, KGSL `kgsl_pool.c` | §2 #4, Q8, L3 |
| Pacing: tarik cadence ke kelipatan refresh, cap ke vsync | Swappy, PCSX2 "optimal frame pacing" | Q3 |
| `setFrameRateWithChangeStrategy(FIXED_SOURCE)` (API 31) | developer.android.com frame-rate | Q3 |
| Urutan buang beban: resolusi → bayangan/efek → batas fps | Unity Adaptive Performance, plugin ADPF Unreal | L1 |
| `GameManager.setGameState(isLoading)` | developer.android.com games/gamemode | Q7 |
| App tidak bisa SCHED_FIFO; menurunkan prioritas worker selalu boleh | AOSP `Threads.cpp` | Q5 |
| Fix KGSL wait 0-timeout (Mesa MR !44838) sudah ada di Turnip bawaan | agy §4.1 (tanggal dan nomor MR tidak saya verifikasi) | tidak perlu aksi |

Klaim agy yang tidak saya pakai atau tandai: dukungan GPL di Turnip/PanVK (belum dicek di HP), "kebocoran
~700 MiB GetDenseArena" (sudah ada switch `B4S_FREE_REPLACED_ARENAS`, tidak bocor bila nyala).

## 7. Cara ukur di Poco

- Bench: `FORCE=1 SYSSTAT=1 SERIAL=100.79.75.26:40719 bash tools/phone/battle_bench.sh 20261207-<label> 150 KEY=VALUE...`.
- Urutan A B A B (atau A B B A), satu variabel per arm. Run pertama setelah install punya kompilasi ekstra: buang
  atau beri run pemanasan.
- Baca: baris ringkas bench (fps, lowest, < 18), blok `slow`/`fast` di `sysstat-summary.txt`, fps/p10 bersih (Q1),
  hitch ≥ 100 ms per menit, `Frame pacing` p99, `CPU contention ... GPU path`, dan `Pacing:` bila pacing vsync nyala.
- Sebuah perubahan stutter menang bila p10 bersih tidak turun dan hitch ≥ 100 ms per menit turun di dua pasang run.

## Diskusi dengan rencana B (8 Desember 2026, 00:45)

Bahan: `docs/research/opt-plan-B-ringan.md`, run B `build/phone-logs/20261207-pb-*` (semua APK bersih:
`Patches: 23 writes` Kualitas, `46 writes` Super Ringan), dan 2 run baru saya `20261207-pa2-kq30-prep0a/b`
(Kualitas, batas 30, `BB_PREP_WORKERS=0`, APK bersih 23 writes, lastUpdateTime 22:45:12). Run B saya baca ulang
dengan metode Q1: p10 semua vs bersih, hitch ≥ 100 ms per menit, kill/start saat lambat, dan frame > 1,5× median
per menit (baris `Frame pacing`, jendela battle).

### D1. Usulan B dilihat dari stutter

**B-Q1 `BB_PREP_WORKERS=0` (draw prep mati):**

| Run | Preset / batas | fps (median CPU stats) | p10 semua → bersih | hitch ≥ 100 ms/menit | frame > 1,5× median per menit (stddev) | kill/start saat lambat | GpuComm ms/frame (di CPU + antre) | semua thread ms/frame |
|---|---|---|---|---|---|---|---|---|
| pa-tb-base1 | Kualitas 30 | 28,1 | 18,9 → 27,2 | 7,3 | 45 (9,0 ms) | 4 / 8 | 23,4 + 3,0 | 113,5 + 116,7 |
| pa-tb-base2r | Kualitas 30 | 28,6 | 27,3 → 27,6 | 0,0 | 14 (4,6 ms) | 0 / 2 | 23,7 + 2,2 | 119,4 + 107,0 |
| **pa2-kq30-prep0a** | Kualitas 30 | 29,4 | 21,0 → 26,8 | 8,4 | 52 (6,5 ms) | 6 / 1 | 27,2 + 1,5 | 100,7 + 77,2 |
| **pa2-kq30-prep0b** | Kualitas 30 | 29,3 | 27,0 → 28,4 | 0,0 | 16 (2,9 ms) | 0 / 1 | 27,5 + 1,6 | 100,3 + 80,0 |
| pb-sr30-base | SR 30 | 29,7 (bench) | 30,0 → 30,0 | 1,6 | 14,1 (1,3 ms) | 0 / 5 di run | | |
| pb-sr30-prep0 | SR 30 | 29,9 (bench) | 30,0 → 30,0 | 0,8 | 6,6 (1,0 ms) | 0 / 3 di run | | |
| pb-sr-base / base2 | SR 60 | 41,0 / 40,1 | 35,9 / 30,0 → 39,9 / 40,1 | 0,4 / 1,2 | 65 / 46 (6,0 / 4,6 ms) | 3-11 kill | | |
| pb-sr-prep0 / prep02 | SR 60 | 45,1 / 45,4 | 43,5 / 42,3 → 43,5 / 44,9 | 0,0 / 0,4 | 21 / 27 (2,9 / 3,0 ms) | 0 kill | | |

- **Detik lambat karena reclaim: tidak berubah.** Hitch tetap mengikuti kill/start: prep0a 8,4/menit dengan 6 kill,
  prep0b 0,0 tanpa kill. Sama dengan base (7,3 dengan 4 kill; 0,0 tanpa kill).
- **Hitch kompilasi: tidak berubah.** Draw prep tidak menyentuh kompilasi; semua run ini 0-1 kompilasi (cache hangat).
- **p10 bersih Kualitas 30 sama** (26,8 / 28,4 vs 27,2 / 27,6). fps median naik 28,1-28,6 → 29,3-29,4. CPU proses
  −13 ms/frame, antre −30 ms/frame. Ini cocok dengan hasil B di SR60 dan batas 60.
- **Frame > 1,5× median turun di SR** (SR30 14,1 → 6,6 per menit; SR60 65/46 → 21/27). Di SR60 sebagian karena run
  base kena kill (3-11) dan prep0 tidak; SR30 sebanding (tanpa kill di keduanya). Di Kualitas sama (14 vs 16 tanpa
  kill). Jadi untuk stutter: netral sampai sedikit membantu.
- **Risiko yang belum diukur: Kualitas saat throttle.** GpuComm naik 23,5 → 27,3 ms/frame di cap 2,4 GHz. Di cap
  1,9 GHz (malam dev40/41) itu kira-kira 27,3 × 2,4/1,9 ≈ 34,5 ms **(hitungan, belum diukur)**, di atas 33,3 ms.
  Base di cap yang sama ≈ 29,9 ms. Jadi di Kualitas yang panas, GpuComm bisa jadi batas baru. Run B `pb-kq-prep0/02`
  (cap 2.065-2.163 MHz, batas 60) masih aman (fps interval cepat 28,9), tapi Kualitas di sana dibatasi GPU.

**Usulan B lain:**

| Usulan B | Efek pada stutter | Data |
|---|---|---|
| Q2 penempatan thread HP 2 core prime (8 Elite) | netral di batas 30 (830 sudah p10 30); membantu batas 60 | §1: 830 p10 30 di build baru. Stutter 830 = pacing 121 Hz + jendela kompilasi 9 %: itu A-Q3 dan A-L2 |
| Q3 `B4S_SRT_FAST=pure` | netral (µs per draw) | - |
| Q4 `B4S_RECORDER_SPIN_US=0` | belum tahu. Tidur per chunk menambah latensi bangun 50-200 µs (label-wait-sleep.md, bagian Risks) di jalur frame | A/B harus memuat frame > 1,5× median dan p99, bukan hanya ms CPU |
| Q6 precision shader (`B4S_FS_CONTRACT`) | **merugikan sesi pertama**: suffix folder cache baru (`-fsc`, `b4s_shader_flags.h:236-258`) = semua pipeline dikompilasi ulang, seperti instalasi baru | tester kena jendela kompilasi 9-11 %, frame 86-102 ms; perlu layar "menyiapkan shader" / warm-up sebelum dijadikan preset |
| M2 upload vertex sekali | membantu bila benar; bentuk HOIST sekarang merugikan | pb-kq-hoist: 364 frame ≥ 50 ms per menit, p10 bersih 19,8 |
| L1 BC → ASTC/ETC2 | risiko hitch saat transcode pertama (B sendiri mengutip Arm forum) | transcode harus di loading/disk cache, prinsip yang sama dengan A-L3 |
| §4 "jangan turunkan resolusi lagi untuk Adreno 7xx" | setuju; mengubah urutan governor saya (A-L1) | 9,3 ms geometri tidak turun dengan resolusi; Seimbang −9 ms GPU; SR → SR tanpa bayangan +13 % fps di batas 60 |

### D2. Di mana rencana A dan B bertentangan, dan data memihak siapa

| Topik | A | B | Data | Keputusan |
|---|---|---|---|---|
| Batas Kualitas di Poco | "kurang CPU" | "GPU 33-36 ms" | GPU 32,9 ms di clock penuh (pb-kq-gp); GpuComm 15,5 → 18-19 µs/draw di cap 1,9 GHz (gpu-thread-cost.md §1) | **dua batas berdekatan**: B benar di clock penuh, A benar saat throttle. Tulisan saya di §2 #2 sudah dibetulkan |
| Thread budget | tidak default (2 pasangan berlawanan) | tidak default (mengutip pasangan 1 saja) | §4 | sepakat: tidak default |
| Draw prep dan latensi rendah | latensi rendah bukan penyebab stutter battle | draw siap turun 100 → 77-80 % sejak latensi rendah | GpuComm ditahan 0,00 ms per flip di battle Kualitas | tidak bertentangan: tetap latensi rendah; draw prep mati membuat soal "worker not there yet" hilang |
| Governor vs resolusi | A-L1 mulai dari skala render | resolusi tidak membantu A7 di batas 30 | lihat D1 | **B**: urutan A-L1 diubah (bayangan → pantulan → resolusi → batas fps) |
| Recorder spin 0 | (tidak diusulkan) | Q4 hemat CPU | belum ada run | A/B dengan metrik variansi frame |
| Cara ukur | batas 30, p10 bersih, hitch/menit | batas 60, fps interval cepat | kedua cara memisahkan noise latar | gabungan: laporkan keduanya (CPU di batas 60, pengalaman pemain di batas 30) |
| Draw prep di Kualitas | - | default untuk semua preset | D1: aman di cap 2,4 GHz; belum diukur di 1,9 GHz | default di Ringan/SR sekarang; Kualitas/Seimbang setelah A/B panas atau lewat B-M3 (adaptif) |

### D3. Lima langkah pertama rencana gabungan

| # | Langkah | Asal | A/B yang memutuskan |
|---|---|---|---|
| 1 | **Cara ukur**: ringkasan bench dengan fps/p10 bersih, hitch ≥ 100 ms per menit, kill/start, frame > 1,5× median, dan fps batas 60; varian combat lewat pad file | A-Q1 + B §2 | tanpa HP: hitung ulang run 7 Desember; dengan HP: base dua kali, sebaran p10 bersih ≤ 1 fps (hari ini 27,2 vs 27,6) |
| 2 | **Draw prep mati default di Ringan/Super Ringan** (`BB_PREP_WORKERS=0`, env.txt tetap menang) | B-Q1 | sudah: pb-sr ×2, pb-sr30, pa2 ×2. Sisa: Kualitas batas 30 dalam keadaan panas (board ≥ 40 °C, cap ≤ 1,9 GHz), base vs prep0, p10 bersih; turun > 1 fps → Kualitas tetap pakai worker (atau B-M3). Tester G615 lewat env.txt |
| 3 | **Simpan cache pipeline di luar flip battle** | A-Q2 | varian combat, `B4S_CACHE_SAVE=flip` vs `loading`: jumlah Stall ≥ 40 ms dalam 1 s sesudah `Saved pipeline cache` |
| 4 | **`B4S_PACE_VSYNC=1` default** | A-Q3 | Ringan batas 30, `SFLAT=1`, 0 vs 1, baris `Pacing:`; tester 830/730 (121 Hz) dengan rekaman layar |
| 5 | **Detektor "HP sibuk"** (kode yang sama dengan langkah 1, di `mem_pressure.c`) dan pesan ke pemain | A-Q4 | kecocokan putusan detektor dengan blok `slow` sysstat di run yang sama ≥ 90 % |

Sesudah itu: B-Q2 (penempatan 8 Elite, A/B tester 830), A-L2 (hitch kompilasi), A-L1 governor dengan urutan
baru, B-Q3/Q4, lalu Mali (B-Q5 profil GPU, A-L4 memori).
